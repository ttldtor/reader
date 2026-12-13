// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "book_card_service.hpp"

#include <algorithm>
#include <limits>
#include <sstream>

namespace reader {
namespace {
bool relation(const OpdsLink &link, std::string_view expected) {
  std::istringstream words(link.rel);

  for (std::string value; words >> value;) {
    if (value == expected)
      return true;
  }

  return false;
}

std::string coverUrl(const OpdsEntry &entry) {
  std::string thumbnail;

  for (const auto &link : entry.links) {
    if (relation(link, "http://opds-spec.org/image"))
      return link.url;

    if (thumbnail.empty() && relation(link, "http://opds-spec.org/image/thumbnail"))
      thumbnail = link.url;
  }

  return thumbnail;
}

void addFormat(std::vector<std::string> &formats, std::string value) {
  if (value.empty() || std::ranges::find(formats, value) != formats.end())
    return;

  if (value.front() == '.')
    value.erase(value.begin());

  for (auto &character : value) {
    if (character >= 'a' && character <= 'z')
      character -= 'a' - 'A';
  }

  if (std::ranges::find(formats, value) == formats.end())
    formats.push_back(std::move(value));
}
} // namespace

BookCardService::BookCardService(BookDetailsLimits details, HttpLimits http)
    : limits_(std::move(details)), http_(http) {
}

BookCardService::~BookCardService() {
  worker_.request_stop();
  cancel();
  wake_.notify_all();
}

void BookCardService::observe(std::function<void(std::shared_ptr<const BookCardState>)> callback) {
  std::lock_guard lock(mutex_);
  observer_ = std::move(callback);

  if (observer_) {
    try {
      observer_(state_);
    } catch (...) {
    }
  }
}

std::uint64_t BookCardService::local(LibraryBook book, bool cover) {
  Request request;
  request.local = std::move(book);
  request.cover = cover;

  return submit(std::move(request));
}

std::uint64_t BookCardService::remote(OpdsEntry entry, bool cover) {
  Request request;
  request.remote = std::move(entry);
  request.cover = cover;

  return submit(std::move(request));
}

std::uint64_t BookCardService::submit(Request request) {
  // Prepare an allocation-independent failure publication before accepting a request.
  auto job = std::make_shared<Request>(std::move(request));
  job->failure = std::make_shared<BookCardState>();
  job->failure->details.metadata = job->local ? job->local->metadata : job->remote->metadata;
  job->failure->notice = "Book details could not be loaded. Open the card again to retry.";
  std::lock_guard lock(mutex_);

  if (generation_ == std::numeric_limits<std::uint64_t>::max())
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Book details request identity exhausted.");

  if (workerExited_ && worker_.joinable()) {
    worker_.join();
    workerExited_ = false;
  }

  if (!worker_.joinable())
    worker_ = std::jthread([this](std::stop_token stop) {
      run(stop);
    });

  job->generation = ++generation_;
  job->failure->generation = job->generation;
  active_.request_stop();
  pending_ = std::move(job);

  wake_.notify_all();

  return generation_;
}

void BookCardService::cancel() {
  std::lock_guard lock(mutex_);
  active_.request_stop();
  pending_.reset();
  state_ = empty_;
}

void BookCardService::publish(std::shared_ptr<const BookCardState> state) {
  std::lock_guard lock(mutex_);

  if (state->generation != generation_ || active_.stop_requested())
    return;

  state_ = std::move(state);

  if (observer_) {
    try {
      observer_(state_);
    } catch (...) {
    }
  }
}

void BookCardService::run(std::stop_token stop) noexcept {
  std::shared_ptr<Request> request;
  try {
    while (!stop.stop_requested()) {
      {
        std::unique_lock lock(mutex_);

        if (!wake_.wait(lock, stop, [&] {
              return static_cast<bool>(pending_);
            }))
          break;

        request = std::move(pending_);
        pending_.reset();
        active_ = request->cancellation;
      }

      auto active = request->cancellation;
      std::stop_callback retire(stop, [active]() mutable {
        active.request_stop();
      });
      try {
        auto state = std::make_shared<BookCardState>();
        state->generation = request->generation;
        state->busy = true;

        if (request->local) {
          state->details.metadata = request->local->metadata;
          addFormat(state->formats, state->details.metadata.format);

          for (const auto &location : request->local->locations) {
            if (location.available) {
              state->local = location.path;
              break;
            }
          }
        } else {
          state->details.metadata = request->remote->metadata;
          state->details.description = request->remote->description;

          for (const auto &link : request->remote->links) {
            if (isOpdsAcquisition(link))
              addFormat(state->formats, opdsFormatExtension(link.type));
          }
        }

        publish(state);
        auto result = std::make_shared<BookCardState>(*state);

        try {
          if (request->local) {
            if (result->local.empty())
              result->notice = "Local copy unavailable; showing indexed metadata.";
            else {
              auto limits = limits_;
              if (!request->cover)
                limits.maxCoverBytes = 0;
              auto details = readBookDetails(result->local, limits, active.get_token());
              // The catalogue may retain better provider metadata than an opaque local filename.
              details.metadata = request->local->metadata;
              result->details = std::move(details);
              result->notice = result->details.diagnostic;
            }
          } else {
            const auto url = request->cover ? coverUrl(*request->remote) : std::string{};

            if (!url.empty() && limits_.maxCoverBytes) {
              auto limits = http_;
              limits.maxBytes = std::min(limits.maxBytes, limits_.maxCoverBytes);
              const auto response = fetchHttp(url, limits, active.get_token());

              if (response.mediaType != "image/png" && response.mediaType != "image/jpeg" &&
                  response.mediaType != "image/gif" && response.mediaType != "image/webp")
                throw ReaderError(ErrorCode::INVALID_IMAGE, "Unsupported cover media type.");

              result->details.cover = Resource{{response.body.begin(), response.body.end()}, response.mediaType};
            }
          }
        } catch (const std::exception &error) {
          result->notice = error.what();
        }

        result->busy = false;
        publish(std::move(result));
      } catch (...) {
        publish(request->failure);
      }
      request.reset();
    }
  } catch (...) {
    if (!request) {
      std::lock_guard lock(mutex_);
      request = std::move(pending_);
    }
    if (request)
      publish(request->failure);
  }
  std::lock_guard lock(mutex_);
  workerExited_ = true;
}
} // namespace reader
