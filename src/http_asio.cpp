// Copyright (c) 2027 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#include "http_transport.hpp"
#include "reader/document.hpp"
#include <boost/asio.hpp>
#include <algorithm>
#include <utility>
#include <vector>

namespace reader::http_detail {
namespace {
namespace asio = boost::asio;
using Tcp = asio::ip::tcp;
constexpr auto CANCELLATION_POLL = std::chrono::milliseconds(25);

[[noreturn]] void networkFailure(std::string message) {
  throw ReaderError(ErrorCode::IO_ERROR, std::move(message));
}

// Every handler is drained before its captured operation state leaves the stack.
// Cancellation and timeout are observed on the caller thread, with no user callbacks in Asio.
class TcpTransport final : public Transport {
public:
  TcpTransport(const Endpoint &endpoint, const Control &control)
      : control_(control), resolver_(context_), socket_(context_) {
    const auto deadline = control.connectionDeadline();
    Tcp::resolver::results_type addresses;

    run(
      [&](auto complete) {
        resolver_.async_resolve(endpoint.host, endpoint.service, [&, complete](auto error, auto result) {
          addresses = std::move(result);
          complete(error, 0);
        });
      },
      deadline);
    connectAddresses(addresses, deadline);
  }

  std::size_t readSome(std::span<char> bytes) override {
    return run(
      [&](auto complete) {
        socket_.async_read_some(asio::buffer(bytes.data(), bytes.size()), complete);
      },
      control_.deadline, true);
  }

  std::size_t writeSome(std::span<const char> bytes) override {
    return run(
      [&](auto complete) {
        socket_.async_write_some(asio::buffer(bytes.data(), bytes.size()), complete);
      },
      control_.deadline);
  }

private:
  void connectAddresses(const Tcp::resolver::results_type &addresses, Clock::time_point deadline) {
    std::vector<Tcp::endpoint> ipv4;
    std::vector<Tcp::endpoint> ipv6;

    for (const auto &entry : addresses) {
      auto &family = entry.endpoint().address().is_v4() ? ipv4 : ipv6;

      family.push_back(entry.endpoint());
    }

    if (ipv4.empty() || ipv6.empty()) {
      run(
        [&](auto complete) {
          asio::async_connect(socket_, addresses, [complete](auto error, const auto &) {
            complete(error, 0);
          });
        },
        deadline);

      return;
    }

    // Avoid waiting for a stalled address family before trying the other.
    // Both handlers retire before the alternate socket and captured state leave this frame.
    Tcp::socket alternate(context_);
    unsigned remaining = 2;
    unsigned winner{};
    boost::system::error_code lastError;

    run(
      [&](auto complete) {
        auto finish = [&, complete](unsigned family, boost::system::error_code error) {
          if (!error && !winner) {
            winner = family;
            boost::system::error_code ignored;

            (family == 1 ? alternate : socket_).close(ignored);
          }

          if (error) {
            lastError = error;
          }

          if (--remaining == 0) {
            complete(winner ? boost::system::error_code{} : lastError, 0);
          }
        };

        asio::async_connect(socket_, ipv4, [finish](auto error, const auto &) mutable {
          finish(1, error);
        });
        asio::async_connect(alternate, ipv6, [finish](auto error, const auto &) mutable {
          finish(2, error);
        });
      },
      deadline, false, &alternate);

    if (winner == 2) {
      socket_ = std::move(alternate);
    }
  }

  template <class Start>
  std::size_t run(Start start, Clock::time_point deadline, bool allowEnd = false, Tcp::socket *alternate = nullptr) {
    control_.check();
    context_.restart();
    bool completed{};
    boost::system::error_code error;
    std::size_t count{};

    try {
      start([&](boost::system::error_code result, std::size_t bytes) {
        error = result;
        count = bytes;
        completed = true;
      });
      while (!completed) {
        control_.check();

        if (Clock::now() >= deadline) {
          networkFailure("HTTP connection or transfer timed out.");
        }

        context_.run_for(CANCELLATION_POLL);
      }
    } catch (...) {
      // Completion owns references into this frame. Cancel and drain before unwinding.
      resolver_.cancel();
      boost::system::error_code ignored;

      socket_.close(ignored);

      if (alternate) {
        alternate->close(ignored);
      }

      context_.restart();

      while (!completed && context_.run_one() != 0) {
      }

      throw;
    }

    control_.check();

    if (Clock::now() >= deadline) {
      networkFailure("HTTP connection or transfer timed out.");
    }

    if (error == asio::error::eof && allowEnd) {
      return count;
    }

    if (error) {
      networkFailure("HTTP network operation failed: " + error.message());
    }

    return count;
  }

  const Control &control_;
  asio::io_context context_;
  Tcp::resolver resolver_;
  Tcp::socket socket_;
};
} // namespace

void Control::check() const {
  if (stop.stop_requested()) {
    networkFailure("HTTP request cancelled.");
  }

  if (Clock::now() >= deadline) {
    networkFailure("HTTP operation timed out.");
  }
}

Clock::time_point Control::connectionDeadline() const {
  check();

  return std::min(deadline, Clock::now() + connectTimeout);
}

std::unique_ptr<Transport> connectTcp(const Endpoint &endpoint, const Control &control) {
  return std::make_unique<TcpTransport>(endpoint, control);
}
} // namespace reader::http_detail
