// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#pragma once

#include <chrono>
#include <memory>
#include <span>
#include <stop_token>
#include <string>

namespace reader::http_detail {
using Clock = std::chrono::steady_clock;

// Parsed, owning HTTP URI components. Host excludes IPv6 brackets, target is encoded.
struct Endpoint {
  std::string host;
  std::string service;
  std::string authority;
  std::string target;
  bool secure{};
};

// One operation's absolute time budget. Transports must be destroyed before this object.
struct Control {
  Clock::time_point deadline;
  std::stop_token stop;
  std::chrono::milliseconds connectTimeout;

  void check() const;
  Clock::time_point connectionDeadline() const;
};

// Owned synchronous byte stream. readSome returns zero only for clean end of stream.
// Errors throw ReaderError(IO_ERROR). Cancellation/deadline are checked between bounded waits.
class Transport {
public:
  virtual ~Transport() = default;
  virtual std::size_t readSome(std::span<char> bytes) = 0;
  virtual std::size_t writeSome(std::span<const char> bytes) = 0;
};

struct ResponseHead {
  unsigned status{};
  std::string location;
  std::string mediaType;
  bool encoded{};
  std::size_t headerBytes{};
};

#ifdef _WIN32
struct WindowsResponse {
  ResponseHead head;
  std::unique_ptr<Transport> body;
};

WindowsResponse requestWindows(const Endpoint &endpoint, const Control &control, std::size_t maxHeaderBytes);
#endif

std::unique_ptr<Transport> connectTcp(const Endpoint &endpoint, const Control &control);
#ifndef _WIN32
std::unique_ptr<Transport> connectMbedTls(const Endpoint &endpoint, const Control &control);
#endif
} // namespace reader::http_detail
