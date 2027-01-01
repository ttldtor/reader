// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "http_mbedtls.hpp"
#include "reader/document.hpp"

#include <algorithm>
#include <array>
#include <exception>
#include <limits>
#include <mutex>
#include <string>
#include <string_view>

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>
#if defined(MBEDTLS_PSA_CRYPTO_C)
#  include <psa/crypto.h>
#endif

namespace reader::http_detail {
namespace {
constexpr std::array SYSTEM_CA_FILES{
  "/etc/ssl/certs/ca-certificates.crt",
  "/etc/pki/tls/certs/ca-bundle.crt",
  "/etc/ssl/ca-bundle.pem",
  "/etc/pki/ca-trust/extracted/pem/tls-ca-bundle.pem",
  "/etc/ssl/cert.pem",
};
constexpr std::array SYSTEM_CA_DIRECTORIES{"/etc/ssl/certs", "/etc/pki/tls/certs"};
constexpr std::string_view RANDOM_PERSONALIZATION = "Reader HTTPS client";
constexpr std::size_t MAX_BIO_TRANSFER = static_cast<std::size_t>(std::numeric_limits<int>::max());

[[noreturn]] void ioFailure(std::string message) {
  throw ReaderError(ErrorCode::IO_ERROR, std::move(message));
}

[[noreturn]] void tlsFailure(std::string_view operation, int code) {
  std::array<char, 256> message{};
  mbedtls_strerror(code, message.data(), message.size());

  ioFailure(std::string(operation) + " " + message.data());
}

void initializePsa() {
#if defined(MBEDTLS_PSA_CRYPTO_C)
  // TLS 1.3 uses the library's global PSA subsystem. It remains alive for other clients.
  static std::once_flag initialized;

  std::call_once(initialized, [] {
    if (psa_crypto_init() != PSA_SUCCESS) {
      ioFailure("Could not initialize the HTTPS TLS library.");
    }
  });
#endif
}

// A fully initialized owner is constructed before any operation that can throw.
struct TlsState {
  mbedtls_ssl_context ssl{};
  mbedtls_ssl_config config{};
  mbedtls_x509_crt trust{};
  mbedtls_ctr_drbg_context random{};
  mbedtls_entropy_context entropy{};

  TlsState() noexcept {
    mbedtls_ssl_init(&ssl);
    mbedtls_ssl_config_init(&config);
    mbedtls_x509_crt_init(&trust);
    mbedtls_ctr_drbg_init(&random);
    mbedtls_entropy_init(&entropy);
  }

  ~TlsState() {
    mbedtls_ssl_free(&ssl);
    mbedtls_ssl_config_free(&config);
    mbedtls_x509_crt_free(&trust);
    mbedtls_ctr_drbg_free(&random);
    mbedtls_entropy_free(&entropy);
  }

  TlsState(const TlsState &) = delete;
  TlsState &operator=(const TlsState &) = delete;

  void resetTrust() noexcept {
    mbedtls_x509_crt_free(&trust);
    mbedtls_x509_crt_init(&trust);
  }
};

bool loadedTrust(const TlsState &state, int result) noexcept {
  // Parsing system bundles may skip unusable certificates. Only parsed certificates enter trust.
  return result >= 0 && state.trust.raw.p != nullptr;
}

void loadTrust(TlsState &state, const Control &control, const std::filesystem::path *explicitFile) {
  control.check();

  if (explicitFile != nullptr) {
    const auto path = explicitFile->string();

    if (path.empty() || path.find('\0') != std::string::npos) {
      ioFailure("The HTTPS trust file path is invalid.");
    }

    const auto result = mbedtls_x509_crt_parse_file(&state.trust, path.c_str());

    control.check();

    if (result != 0 || !loadedTrust(state, result)) {
      ioFailure("Could not load the complete HTTPS trust file.");
    }

    return;
  }

  for (const auto *path : SYSTEM_CA_FILES) {
    state.resetTrust();

    const auto result = mbedtls_x509_crt_parse_file(&state.trust, path);

    control.check();

    if (loadedTrust(state, result)) {
      return;
    }
  }

  for (const auto *path : SYSTEM_CA_DIRECTORIES) {
    state.resetTrust();

    const auto result = mbedtls_x509_crt_parse_path(&state.trust, path);

    control.check();

    if (loadedTrust(state, result)) {
      return;
    }
  }

  ioFailure("No readable system HTTPS certificate trust store was found.");
}

class MbedTransport final : public Transport {
public:
  MbedTransport(const Endpoint &endpoint, const Control &control, const std::filesystem::path *caFile)
      : control_(control) {
    control_.deadline = control.connectionDeadline();
    control_.check();

    if (endpoint.host.empty() || endpoint.host.find('\0') != std::string::npos) {
      ioFailure("The HTTPS server hostname is invalid.");
    }

    initializePsa();
    loadTrust(state_, control_, caFile);
    configure();

    const auto hostnameStatus = mbedtls_ssl_set_hostname(&state_.ssl, endpoint.host.c_str());

    if (hostnameStatus != 0) {
      tlsFailure("Could not configure HTTPS hostname verification.", hostnameStatus);
    }

    tcp_ = connectTcp(endpoint, control_);
    mbedtls_ssl_set_bio(&state_.ssl, this, sendBytes, receiveBytes, nullptr);
    handshake();

    // The connection and handshake consume one fixed connection budget, then body I/O uses total time.
    control_.deadline = control.deadline;
  }

  std::size_t readSome(std::span<char> bytes) override {
    control_.check();

    if (bytes.empty() || peerClosed_) {
      return 0;
    }

    for (;;) {
      const auto result = callTls([&] {
        return mbedtls_ssl_read(&state_.ssl, reinterpret_cast<unsigned char *>(bytes.data()), bytes.size());
      });

      if (result > 0) {
        return static_cast<std::size_t>(result);
      }

      if (result == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) {
        peerClosed_ = true;

        return 0;
      }

      if (result == MBEDTLS_ERR_SSL_WANT_READ || result == MBEDTLS_ERR_SSL_WANT_WRITE) {
        continue;
      }

      // A transport EOF without close_notify cannot authenticate a close-delimited HTTP body.
      if (result == 0) {
        ioFailure("HTTPS ended without an authenticated TLS close notification.");
      }

      tlsFailure("Could not read the HTTPS response.", result);
    }
  }

  std::size_t writeSome(std::span<const char> bytes) override {
    control_.check();

    if (bytes.empty()) {
      return 0;
    }

    for (;;) {
      const auto result = callTls([&] {
        return mbedtls_ssl_write(&state_.ssl, reinterpret_cast<const unsigned char *>(bytes.data()), bytes.size());
      });

      if (result > 0) {
        return static_cast<std::size_t>(result);
      }

      if (result == MBEDTLS_ERR_SSL_WANT_READ || result == MBEDTLS_ERR_SSL_WANT_WRITE) {
        continue;
      }

      tlsFailure("Could not write the HTTPS request.", result);
    }
  }

private:
  // tcp_ retains a reference to this copied budget. Both owners outlive every TLS callback.
  Control control_;
  std::unique_ptr<Transport> tcp_;
  TlsState state_;
  std::exception_ptr callbackFailure_;
  bool peerClosed_{};

  void configure() {
    auto result = mbedtls_ctr_drbg_seed(&state_.random, mbedtls_entropy_func, &state_.entropy,
                                        reinterpret_cast<const unsigned char *>(RANDOM_PERSONALIZATION.data()),
                                        RANDOM_PERSONALIZATION.size());

    if (result != 0) {
      tlsFailure("Could not initialize HTTPS randomness.", result);
    }

    result = mbedtls_ssl_config_defaults(&state_.config, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM,
                                         MBEDTLS_SSL_PRESET_DEFAULT);

    if (result != 0) {
      tlsFailure("Could not configure HTTPS.", result);
    }

    mbedtls_ssl_conf_authmode(&state_.config, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&state_.config, &state_.trust, nullptr);
    mbedtls_ssl_conf_rng(&state_.config, mbedtls_ctr_drbg_random, &state_.random);
    mbedtls_ssl_conf_min_tls_version(&state_.config, MBEDTLS_SSL_VERSION_TLS1_2);

    static const char *PROTOCOLS[]{"http/1.1", nullptr};

    result = mbedtls_ssl_conf_alpn_protocols(&state_.config, PROTOCOLS);

    if (result != 0) {
      tlsFailure("Could not configure HTTPS protocol selection.", result);
    }

    result = mbedtls_ssl_setup(&state_.ssl, &state_.config);

    if (result != 0) {
      tlsFailure("Could not initialize the HTTPS session.", result);
    }
  }

  template <typename Operation> int callTls(Operation operation) {
    control_.check();
    callbackFailure_ = nullptr;

    const auto result = operation();

    if (callbackFailure_) {
      std::rethrow_exception(callbackFailure_);
    }

    control_.check();

    return result;
  }

  void handshake() {
    for (;;) {
      const auto result = callTls([&] {
        return mbedtls_ssl_handshake(&state_.ssl);
      });

      if (result == MBEDTLS_ERR_SSL_WANT_READ || result == MBEDTLS_ERR_SSL_WANT_WRITE) {
        continue;
      }

      if (result != 0) {
        tlsFailure("HTTPS authentication failed.", result);
      }

      break;
    }

    if (mbedtls_ssl_get_verify_result(&state_.ssl) != 0) {
      ioFailure("HTTPS certificate verification failed.");
    }

    const auto *selected = mbedtls_ssl_get_alpn_protocol(&state_.ssl);

    if (selected != nullptr && std::string_view(selected) != "http/1.1") {
      ioFailure("The HTTPS server selected an unsupported protocol.");
    }
  }

  static int sendBytes(void *context, const unsigned char *bytes, std::size_t size) noexcept {
    auto &owner = *static_cast<MbedTransport *>(context);

    try {
      return static_cast<int>(
        owner.tcp_->writeSome({reinterpret_cast<const char *>(bytes), std::min(size, MAX_BIO_TRANSFER)}));
    } catch (...) {
      owner.callbackFailure_ = std::current_exception();

      return MBEDTLS_ERR_NET_SEND_FAILED;
    }
  }

  static int receiveBytes(void *context, unsigned char *bytes, std::size_t size) noexcept {
    auto &owner = *static_cast<MbedTransport *>(context);

    try {
      const auto count = owner.tcp_->readSome({reinterpret_cast<char *>(bytes), std::min(size, MAX_BIO_TRANSFER)});

      return count == 0 ? MBEDTLS_ERR_SSL_CONN_EOF : static_cast<int>(count);
    } catch (...) {
      owner.callbackFailure_ = std::current_exception();

      return MBEDTLS_ERR_NET_RECV_FAILED;
    }
  }
};
} // namespace

std::unique_ptr<Transport> connectMbedTls(const Endpoint &endpoint, const Control &control) {
#ifdef READER_HTTP_CA_BUNDLE
  const std::filesystem::path caFile(READER_HTTP_CA_BUNDLE);

  return connectMbedTls(endpoint, control, caFile);
#else
  return std::make_unique<MbedTransport>(endpoint, control, nullptr);
#endif
}

std::unique_ptr<Transport> connectMbedTls(const Endpoint &endpoint, const Control &control,
                                          const std::filesystem::path &caFile) {
  return std::make_unique<MbedTransport>(endpoint, control, &caFile);
}
} // namespace reader::http_detail
