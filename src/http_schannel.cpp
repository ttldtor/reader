// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#define SECURITY_WIN32
#define SCHANNEL_USE_BLACKLISTS
#include "http_transport.hpp"
#include "reader/document.hpp"
#include <algorithm>
#include <array>
#include <cstddef>
#include <cstring>
#include <limits>
#include <span>
#include <string_view>
#include <utility>
#include <vector>
// Windows SDK prerequisites must precede Schannel declarations.
// clang-format off
#include <windows.h>
#include <winternl.h>
#include <security.h>
#include <schannel.h>
// clang-format on

namespace reader::http_detail {
namespace {
constexpr std::size_t MAX_TLS_INPUT_BYTES = 1024 * 1024;
constexpr std::size_t TLS_READ_BYTES = 16 * 1024;
constexpr std::string_view HTTP_PROTOCOL = "http/1.1";
constexpr DWORD CONTEXT_FLAGS = ISC_REQ_SEQUENCE_DETECT | ISC_REQ_REPLAY_DETECT | ISC_REQ_CONFIDENTIALITY |
                                ISC_REQ_EXTENDED_ERROR | ISC_REQ_ALLOCATE_MEMORY | ISC_REQ_STREAM;

[[noreturn]] void tlsFailure(std::string_view operation, SECURITY_STATUS status) {
  throw ReaderError(ErrorCode::IO_ERROR, "Schannel TLS " + std::string(operation) + " failed (native status " +
                                           std::to_string(static_cast<unsigned long>(status)) + ").");
}

[[noreturn]] void streamFailure(std::string message) {
  throw ReaderError(ErrorCode::IO_ERROR, std::move(message));
}

std::wstring targetName(std::string_view host) {
  const auto size =
    MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, host.data(), static_cast<int>(host.size()), nullptr, 0);

  if (size == 0) {
    streamFailure("The HTTPS peer hostname is not valid UTF-8.");
  }

  std::wstring result(size, L'\0');

  if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, host.data(), static_cast<int>(host.size()), result.data(),
                           size)) {
    streamFailure("Could not encode the HTTPS peer hostname.");
  }

  return result;
}

struct SecurityState {
  CredHandle credentials{};
  CtxtHandle context{};

  SecurityState() noexcept {
    SecInvalidateHandle(&credentials);
    SecInvalidateHandle(&context);
  }

  ~SecurityState() {
    if (SecIsValidHandle(&context)) {
      DeleteSecurityContext(&context);
    }

    if (SecIsValidHandle(&credentials)) {
      FreeCredentialsHandle(&credentials);
    }
  }

  SecurityState(const SecurityState &) = delete;
  SecurityState &operator=(const SecurityState &) = delete;
};

struct OutputBuffers {
  std::array<SecBuffer, 2> values{{{0, SECBUFFER_TOKEN, nullptr}, {0, SECBUFFER_ALERT, nullptr}}};

  ~OutputBuffers() {
    for (std::size_t index = 0; index < values.size(); ++index) {
      if (values[index].pvBuffer && (index == 0 || values[index].pvBuffer != values[0].pvBuffer)) {
        FreeContextBuffer(values[index].pvBuffer);
      }
    }
  }
};

std::vector<std::byte> applicationProtocols() {
  const auto listBytes = offsetof(SEC_APPLICATION_PROTOCOL_LIST, ProtocolList) + 1 + HTTP_PROTOCOL.size();
  std::vector<std::byte> bytes(offsetof(SEC_APPLICATION_PROTOCOLS, ProtocolLists) + listBytes);
  auto *protocols = reinterpret_cast<SEC_APPLICATION_PROTOCOLS *>(bytes.data());

  protocols->ProtocolListsSize = static_cast<unsigned long>(listBytes);
  auto &list = protocols->ProtocolLists[0];

  list.ProtoNegoExt = SecApplicationProtocolNegotiationExt_ALPN;
  list.ProtocolListSize = static_cast<unsigned short>(1 + HTTP_PROTOCOL.size());
  list.ProtocolList[0] = static_cast<unsigned char>(HTTP_PROTOCOL.size());
  std::memcpy(list.ProtocolList + 1, HTTP_PROTOCOL.data(), HTTP_PROTOCOL.size());

  return bytes;
}

// Schannel owns all TLS algorithms and native chain/hostname validation.
// The transport owns its native contexts, ciphertext, plaintext and TCP operation state.
class SchannelTransport final : public Transport {
public:
  SchannelTransport(const Endpoint &endpoint, const Control &control)
      : control_(control), target_(targetName(endpoint.host)) {
    const auto totalDeadline = control_.deadline;

    control_.deadline = control.connectionDeadline();
    acquireCredentials();
    tcp_ = connectTcp(endpoint, control_);
    negotiate(true);
    control_.deadline = totalDeadline;
  }

  std::size_t readSome(std::span<char> bytes) override {
    if (bytes.empty()) {
      return 0;
    }

    for (;;) {
      control_.check();

      if (plainOffset_ < plaintext_.size()) {
        const auto count = std::min(bytes.size(), plaintext_.size() - plainOffset_);

        std::copy_n(plaintext_.data() + plainOffset_, count, bytes.data());
        plainOffset_ += count;

        return count;
      }

      plaintext_.clear();
      plainOffset_ = 0;

      if (closed_) {
        return 0;
      }

      if (encrypted_.empty()) {
        receiveCiphertext();
      }

      std::array<SecBuffer, 4> buffers{};

      for (auto &buffer : buffers) {
        buffer.BufferType = SECBUFFER_EMPTY;
      }

      buffers[0] = {static_cast<unsigned long>(encrypted_.size()), SECBUFFER_DATA, encrypted_.data()};
      SecBufferDesc message{SECBUFFER_VERSION, static_cast<unsigned long>(buffers.size()), buffers.data()};
      const auto status = DecryptMessage(&security_.context, &message, 0, nullptr);

      if (status == SEC_E_INCOMPLETE_MESSAGE) {
        receiveCiphertext();

        continue;
      }

      if (status != SEC_E_OK && status != SEC_I_RENEGOTIATE && status != SEC_I_CONTEXT_EXPIRED) {
        tlsFailure("record authentication", status);
      }

      for (const auto &buffer : buffers) {
        if (buffer.BufferType == SECBUFFER_DATA && buffer.cbBuffer) {
          const auto *begin = static_cast<const char *>(buffer.pvBuffer);

          plaintext_.insert(plaintext_.end(), begin, begin + buffer.cbBuffer);
        }
      }

      retainExtra(buffers);

      if (status == SEC_I_CONTEXT_EXPIRED) {
        closed_ = true;
      } else if (status == SEC_I_RENEGOTIATE) {
        // Schannel also reports TLS 1.3 post-handshake messages through this status.
        // Re-establish the native context before any further record calls.
        negotiate(false);
      }
    }
  }

  std::size_t writeSome(std::span<const char> bytes) override {
    control_.check();

    if (closed_) {
      streamFailure("The HTTPS peer has already closed the TLS stream.");
    }

    if (bytes.empty()) {
      return 0;
    }

    const auto count = std::min<std::size_t>(bytes.size(), sizes_.cbMaximumMessage);
    const auto capacity = static_cast<std::size_t>(sizes_.cbHeader) + count + sizes_.cbTrailer;

    if (!count || capacity > MAX_TLS_INPUT_BYTES) {
      streamFailure("Schannel returned invalid TLS record buffer sizes.");
    }

    std::vector<char> record(capacity);

    std::copy_n(bytes.data(), count, record.data() + sizes_.cbHeader);

    std::array<SecBuffer, 4> buffers{{
      {sizes_.cbHeader, SECBUFFER_STREAM_HEADER, record.data()},
      {static_cast<unsigned long>(count), SECBUFFER_DATA, record.data() + sizes_.cbHeader},
      {sizes_.cbTrailer, SECBUFFER_STREAM_TRAILER, record.data() + sizes_.cbHeader + count},
      {0, SECBUFFER_EMPTY, nullptr},
    }};
    SecBufferDesc message{SECBUFFER_VERSION, static_cast<unsigned long>(buffers.size()), buffers.data()};
    const auto status = EncryptMessage(&security_.context, 0, &message, 0);

    if (status != SEC_E_OK) {
      tlsFailure("record encryption", status);
    }

    for (const auto &buffer : buffers) {
      if (buffer.BufferType != SECBUFFER_EMPTY && buffer.cbBuffer) {
        sendBytes({static_cast<const char *>(buffer.pvBuffer), buffer.cbBuffer});
      }
    }

    return count;
  }

private:
  void acquireCredentials() {
    // No implicit client certificate is selected. Native Schannel validates the
    // remote certificate against Windows policy and the supplied peer hostname.
    constexpr DWORD FLAGS = SCH_CRED_AUTO_CRED_VALIDATION | SCH_CRED_NO_DEFAULT_CREDS |
                            SCH_CRED_REVOCATION_CHECK_CHAIN | SCH_USE_STRONG_CRYPTO;
    TLS_PARAMETERS protocols{};

    protocols.grbitDisabledProtocols =
      SP_PROT_SSL2_CLIENT | SP_PROT_SSL3_CLIENT | SP_PROT_TLS1_0_CLIENT | SP_PROT_TLS1_1_CLIENT;
    SCH_CREDENTIALS credentials{};

    credentials.dwVersion = SCH_CREDENTIALS_VERSION;
    credentials.dwFlags = FLAGS;
    credentials.cTlsParameters = 1;
    credentials.pTlsParameters = &protocols;
    TimeStamp expiration{};
    auto status = AcquireCredentialsHandleW(nullptr, const_cast<wchar_t *>(UNISP_NAME_W), SECPKG_CRED_OUTBOUND, nullptr,
                                            &credentials, nullptr, nullptr, &security_.credentials, &expiration);

    if (status == SEC_E_UNKNOWN_CREDENTIALS || status == SEC_E_UNSUPPORTED_FUNCTION) {
      // Older Windows 10 systems understand the legacy structure and TLS 1.2.
      if (SecIsValidHandle(&security_.credentials)) {
        FreeCredentialsHandle(&security_.credentials);
        SecInvalidateHandle(&security_.credentials);
      }

      SCHANNEL_CRED legacy{};

      legacy.dwVersion = SCHANNEL_CRED_VERSION;
      legacy.dwFlags = FLAGS;
      legacy.grbitEnabledProtocols = SP_PROT_TLS1_2_CLIENT;
      status = AcquireCredentialsHandleW(nullptr, const_cast<wchar_t *>(UNISP_NAME_W), SECPKG_CRED_OUTBOUND, nullptr,
                                         &legacy, nullptr, nullptr, &security_.credentials, &expiration);
    }

    if (status != SEC_E_OK) {
      tlsFailure("credential initialization", status);
    }
  }

  void sendBytes(std::span<const char> bytes) {
    while (!bytes.empty()) {
      control_.check();
      const auto count = tcp_->writeSome(bytes);

      if (!count || count > bytes.size()) {
        streamFailure("The HTTPS socket made no valid write progress.");
      }

      bytes = bytes.subspan(count);
    }
  }

  void receiveCiphertext() {
    control_.check();

    if (encrypted_.size() >= MAX_TLS_INPUT_BYTES) {
      streamFailure("The HTTPS handshake or TLS record exceeds its bounded input buffer.");
    }

    std::array<char, TLS_READ_BYTES> bytes;
    const auto count = tcp_->readSome({bytes.data(), std::min(bytes.size(), MAX_TLS_INPUT_BYTES - encrypted_.size())});

    if (!count) {
      streamFailure("The HTTPS peer closed without a TLS close notification.");
    }

    encrypted_.insert(encrypted_.end(), bytes.data(), bytes.data() + count);
  }

  template <std::size_t Size> void retainExtra(const std::array<SecBuffer, Size> &buffers) {
    std::size_t extra{};

    for (const auto &buffer : buffers) {
      if (buffer.BufferType == SECBUFFER_EXTRA) {
        extra = buffer.cbBuffer;
      }
    }

    if (extra > encrypted_.size()) {
      streamFailure("Schannel returned an invalid remaining TLS input size.");
    }

    if (extra) {
      std::memmove(encrypted_.data(), encrypted_.data() + encrypted_.size() - extra, extra);
    }

    encrypted_.resize(extra);
  }

  void negotiate(bool initial) {
    auto alpn = applicationProtocols();
    bool first = initial;
    bool needInput = initial;
    auto flags = CONTEXT_FLAGS;

    for (;;) {
      control_.check();
      std::array<SecBuffer, 2> input{{{0, SECBUFFER_EMPTY, nullptr}, {0, SECBUFFER_EMPTY, nullptr}}};

      if (first) {
        input[0] = {static_cast<unsigned long>(alpn.size()), SECBUFFER_APPLICATION_PROTOCOLS, alpn.data()};
      } else {
        if (needInput && encrypted_.empty()) {
          receiveCiphertext();
        }

        input[0] = {static_cast<unsigned long>(encrypted_.size()), SECBUFFER_TOKEN, encrypted_.data()};
      }

      SecBufferDesc incoming{SECBUFFER_VERSION, static_cast<unsigned long>(input.size()), input.data()};
      OutputBuffers output;
      SecBufferDesc outgoing{SECBUFFER_VERSION, static_cast<unsigned long>(output.values.size()), output.values.data()};
      DWORD attributes{};
      TimeStamp expiration{};
      const auto status = InitializeSecurityContextW(&security_.credentials, first ? nullptr : &security_.context,
                                                     target_.data(), flags, 0, SECURITY_NATIVE_DREP, &incoming, 0,
                                                     &security_.context, &outgoing, &attributes, &expiration);

      first = false;

      if (status == SEC_E_INCOMPLETE_MESSAGE) {
        receiveCiphertext();
        needInput = false;

        continue;
      }

      if (status == SEC_I_INCOMPLETE_CREDENTIALS && !(flags & ISC_REQ_USE_SUPPLIED_CREDS)) {
        // Continue with the explicitly empty credential set, never an ambient identity.
        flags |= ISC_REQ_USE_SUPPLIED_CREDS;
        needInput = false;

        continue;
      }

      if (status != SEC_E_OK && status != SEC_I_CONTINUE_NEEDED) {
        tlsFailure("handshake or peer certificate validation", status);
      }

      if (output.values[0].cbBuffer) {
        sendBytes({static_cast<const char *>(output.values[0].pvBuffer), output.values[0].cbBuffer});
      }

      retainExtra(input);

      if (status == SEC_E_OK) {
        const auto query = QueryContextAttributesW(&security_.context, SECPKG_ATTR_STREAM_SIZES, &sizes_);

        if (query != SEC_E_OK) {
          tlsFailure("stream size query", query);
        }

        if (!(attributes & ISC_RET_CONFIDENTIALITY) || !sizes_.cbMaximumMessage) {
          streamFailure("The HTTPS context did not establish encrypted stream protection.");
        }

        SecPkgContext_ConnectionInfo connection{};
        const auto connectionStatus =
          QueryContextAttributesW(&security_.context, SECPKG_ATTR_CONNECTION_INFO, &connection);

        if (connectionStatus != SEC_E_OK) {
          tlsFailure("protocol query", connectionStatus);
        }

        if (!(connection.dwProtocol & (SP_PROT_TLS1_2_CLIENT | SP_PROT_TLS1_3_CLIENT))) {
          streamFailure("The HTTPS peer did not negotiate TLS 1.2 or newer.");
        }

        SecPkgContext_ApplicationProtocol protocol{};
        const auto protocolStatus =
          QueryContextAttributesW(&security_.context, SECPKG_ATTR_APPLICATION_PROTOCOL, &protocol);

        if (protocolStatus != SEC_E_OK) {
          tlsFailure("application protocol query", protocolStatus);
        }

        if (protocol.ProtoNegoStatus == SecApplicationProtocolNegotiationStatus_Success &&
            (protocol.ProtocolIdSize != HTTP_PROTOCOL.size() ||
             std::memcmp(protocol.ProtocolId, HTTP_PROTOCOL.data(), HTTP_PROTOCOL.size()) != 0)) {
          streamFailure("The HTTPS peer did not negotiate HTTP/1.1.");
        }

        control_.check();

        return;
      }

      needInput = true;
    }
  }

  Control control_;
  std::unique_ptr<Transport> tcp_;
  SecurityState security_;
  std::wstring target_;
  SecPkgContext_StreamSizes sizes_{};
  std::vector<char> encrypted_;
  std::vector<char> plaintext_;
  std::size_t plainOffset_{};
  bool closed_{};
};
} // namespace

std::unique_ptr<Transport> connectSchannel(const Endpoint &endpoint, const Control &control) {
  return std::make_unique<SchannelTransport>(endpoint, control);
}
} // namespace reader::http_detail
