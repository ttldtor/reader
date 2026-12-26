// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "library_service.hpp"
#include <algorithm>
#include <limits>
#include <reader/document.hpp>

namespace reader {
namespace {
constexpr std::size_t MAX_EXPLICIT_QUEUE = 8;
constexpr std::size_t MAX_REGISTERED_ROOTS = 64;
constexpr std::size_t MAX_SCAN_QUEUE = MAX_REGISTERED_ROOTS + MAX_EXPLICIT_QUEUE;
} // namespace

LibraryService::LibraryService(std::filesystem::path database, LibraryLimits limits)
    : database_(std::move(database)), limits_(limits), state_(std::make_shared<LibraryState>()) {
  auto failure = std::make_shared<LibraryState>();

  failure->busy = false;
  failure->failed = true;
  failure->error = "Library worker failed; close Reader and check the catalogue.";
  emergency_ = std::move(failure);
}

LibraryService::~LibraryService() {
  worker_.request_stop();
  cancel();
  wake_.notify_all();

  if (worker_.joinable()) {
    worker_.join();
  }
}

void LibraryService::start() {
  std::lock_guard lock(mutex_);

  if (!worker_.joinable()) {
    worker_ = std::jthread([this](std::stop_token stop) {
      run(stop);
    });
  }
}

void LibraryService::observe(std::function<void(std::shared_ptr<const LibraryState>)> callback) {
  std::lock_guard lock(mutex_);

  observer_ = std::move(callback);

  if (observer_) {
    try {
      observer_(state_);
    } catch (...) {
    }
  }
}

std::shared_ptr<const LibraryState> LibraryService::snapshot() const {
  std::lock_guard lock(mutex_);

  return state_;
}

void LibraryService::publish(std::shared_ptr<const LibraryState> state) {
  std::lock_guard lock(mutex_);

  state_ = std::move(state);

  if (observer_) {
    try {
      observer_(state_);
    } catch (...) {
    }
  }
}

std::uint64_t LibraryService::requestQuery(LibraryQuery query) {
  if (query.text.size() > 512 || query.limit == 0 || query.limit > 200 || query.offset > 100000) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Library search exceeds its input limits.");
  }

  std::lock_guard lock(mutex_);

  if (queryGeneration_ == std::numeric_limits<std::uint64_t>::max()) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Library query identity exhausted.");
  }

  query_ = std::move(query);
  ++queryGeneration_;
  wake_.notify_all();

  return queryGeneration_;
}

std::uint64_t LibraryService::requestResolve(std::filesystem::path path) {
  if (path.empty() || path.native().size() > 4096) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Library book path is empty or too long.");
  }

  std::lock_guard lock(mutex_);

  if (nextResolve_ == std::numeric_limits<std::uint64_t>::max()) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Library lookup identity exhausted.");
  }

  pendingResolve_ = ResolveRequest{++nextResolve_, std::move(path)};
  wake_.notify_all();

  return nextResolve_;
}

std::uint64_t LibraryService::requestRelink(std::uint64_t id, std::filesystem::path oldPath,
                                            std::filesystem::path newPath) {
  if (id == 0 || oldPath.empty() || newPath.empty() || oldPath.native().size() > 4096 ||
      newPath.native().size() > 4096) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Invalid library relink request.");
  }

  std::lock_guard lock(mutex_);

  if (relinkInFlight_ || pendingRelink_ || relocateInFlight_ || pendingRelocate_ || state_->failed) {
    throw ReaderError(ErrorCode::IO_ERROR, "A library file lookup is already in progress.");
  }

  if (nextRelink_ == std::numeric_limits<std::uint64_t>::max()) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Library relink identity exhausted.");
  }

  pendingRelink_ = RelinkRequest{++nextRelink_, id, std::move(oldPath), std::move(newPath)};
  wake_.notify_all();

  return nextRelink_;
}

std::uint64_t LibraryService::requestRelocate(std::uint64_t id, std::filesystem::path oldPath,
                                              std::filesystem::path newPath) {
  if (id == 0 || oldPath.empty() || newPath.empty() || oldPath.native().size() > 4096 ||
      newPath.native().size() > 4096) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Invalid library move request.");
  }
  std::lock_guard lock(mutex_);
  if (pendingRelocate_ || relocateInFlight_ || pendingRelink_ || relinkInFlight_ || state_->failed) {
    throw ReaderError(ErrorCode::IO_ERROR, "Another library file operation is pending or the worker has failed.");
  }
  if (nextRelocate_ == std::numeric_limits<std::uint64_t>::max()) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Library move identity exhausted.");
  }
  pendingRelocate_ = RelinkRequest{++nextRelocate_, id, std::move(oldPath), std::move(newPath)};
  wake_.notify_all();
  return nextRelocate_;
}

void LibraryService::addRoot(std::filesystem::path root) {
  if (root.empty() || root.native().size() > 4096) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Library folder path is empty or too long.");
  }

  std::lock_guard lock(mutex_);

  if (pendingRoots_.size() >= MAX_EXPLICIT_QUEUE) {
    throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Too many queued library folders.");
  }

  pendingRoots_.push_back(std::move(root));
  wake_.notify_all();
}

void LibraryService::rescan() {
  std::lock_guard lock(mutex_);

  rescan_ = true;
  wake_.notify_all();
}

void LibraryService::cancel() {
  std::lock_guard lock(mutex_);

  scanStop_.request_stop();
  ++scanEpoch_;
  pendingRoots_.clear();
  rescan_ = false;
}

void LibraryService::run(std::stop_token stop) noexcept {
  try {
    LibraryStore store(database_, limits_, stop);
    std::uint64_t completedGeneration = std::numeric_limits<std::uint64_t>::max();
    auto latest = std::make_shared<LibraryState>();
    latest->catalogueIdentity = store.identity();
    latest->recoveryNotice = store.recoveryNotice();
    bool firstQuery = true;

    while (!stop.stop_requested()) {
      LibraryQuery query;
      std::uint64_t generation{};
      std::uint64_t scanEpoch{};
      std::filesystem::path root;
      bool rescan{};
      std::optional<ResolveRequest> resolve;
      std::optional<RelinkRequest> relink;
      std::optional<RelinkRequest> relocate;

      {
        std::unique_lock lock(mutex_);

        if (!wake_.wait(lock, stop, [&] {
              return queryGeneration_ != completedGeneration || !pendingRoots_.empty() || rescan_ || pendingResolve_ ||
                     pendingRelink_ || pendingRelocate_;
            })) {
          break;
        }

        query = query_;
        generation = queryGeneration_;
        scanEpoch = scanEpoch_;
        rescan = firstQuery ? false : std::exchange(rescan_, false);

        // Publish cached catalogue rows before any explicitly queued traversal.
        // The scan then retains that immutable page while reporting progress.
        if (!firstQuery && !pendingRoots_.empty()) {
          root = std::move(pendingRoots_.front());
          pendingRoots_.pop_front();
          scanStop_ = std::stop_source{};
        }

        resolve = std::exchange(pendingResolve_, std::nullopt);
        relink = std::exchange(pendingRelink_, std::nullopt);
        relinkInFlight_ = relink.has_value();
        relocate = std::exchange(pendingRelocate_, std::nullopt);
        relocateInFlight_ = relocate.has_value();

        firstQuery = false;
      }

      if (relocate) {
        latest = std::make_shared<LibraryState>(*latest);
        latest->busy = true;
        publish(std::make_shared<LibraryState>(*latest));
        latest->relocateBookId = relocate->id;
        latest->relocateOldPath = relocate->oldPath;
        latest->relocateNewPath = relocate->newPath;
        latest->relocateError.clear();
        latest->relocateNeedsRecovery = false;
        try {
          store.relocate(relocate->id, relocate->oldPath, relocate->newPath, stop);
        } catch (const ReaderError &error) {
          latest->relocateError = error.what();
          // A failed journal inspection is uncertain too; never tell UI to reopen the old path.
          latest->relocateNeedsRecovery = true;
          try {
            latest->relocateNeedsRecovery = store.hasPendingRelocation();
          } catch (const ReaderError &inspection) {
            latest->relocateError += " Journal inspection failed: " + std::string(inspection.what());
          }
        }
        latest->relocateGeneration = relocate->generation;
        latest->recoveryNotice = store.recoveryNotice();
        {
          std::lock_guard lock(mutex_);
          relocateInFlight_ = false;
        }
        if (latest->relocateNeedsRecovery) {
          latest->failed = true;
          latest->busy = latest->scanning = false;
          latest->error = latest->relocateError + " Restart Reader to recover the interrupted move.";
          publish(std::make_shared<LibraryState>(*latest));
          return;
        }
      }

      if (relink) {
        latest = std::make_shared<LibraryState>(*latest);
        latest->relinkGeneration = relink->generation;
        latest->relinkBookId = relink->id;
        latest->relinkOldPath = relink->oldPath;
        latest->relinkNewPath = relink->newPath;
        latest->relinkError.clear();

        try {
          store.relink(relink->id, relink->oldPath, relink->newPath);
        } catch (const ReaderError &error) {
          latest->relinkError = error.what();
        }

        {
          std::lock_guard lock(mutex_);
          relinkInFlight_ = false;
        }
      }

      if (resolve) {
        latest = std::make_shared<LibraryState>(*latest);
        latest->resolveGeneration = resolve->generation;
        latest->resolvePath = resolve->path;
        latest->resolvedBook.reset();
        latest->resolveError.clear();

        try {
          latest->resolvedBook = store.findByPath(resolve->path);
        } catch (const ReaderError &error) {
          latest->resolveError = error.what();
        }
      }

      if (rescan) {
        const auto roots = store.roots();
        std::lock_guard lock(mutex_);

        if (scanEpoch == scanEpoch_) {
          for (const auto &saved : roots) {
            if (std::ranges::find(pendingRoots_, saved.path) == pendingRoots_.end()) {
              if (pendingRoots_.size() >= MAX_SCAN_QUEUE) {
                throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "Library scan queue exceeds its limit.");
              }

              pendingRoots_.push_back(saved.path);
            }
          }
        }
      }

      latest = std::make_shared<LibraryState>(*latest);
      latest->busy = true;
      latest->scanning = !root.empty();
      latest->error.clear();
      latest->recoveryNotice = store.recoveryNotice();
      publish(std::make_shared<LibraryState>(*latest));

      if (!root.empty()) {
        auto source = scanStop_;
        std::stop_callback retire(stop, [source]() mutable {
          source.request_stop();
        });

        try {
          latest->progress = store.scan(root, source.get_token(), [&](const LibraryScanProgress &progress) {
            auto update = std::make_shared<LibraryState>(*latest);

            update->progress = progress;
            publish(std::move(update));
          });
        } catch (const ReaderError &error) {
          latest->error = error.what();
        }
      }

      {
        std::lock_guard lock(mutex_);

        query = query_;
        generation = queryGeneration_;
      }

      try {
        auto page = std::make_shared<LibraryPage>(store.query(query));

        if (query.downloadedOnly) {
          for (auto &book : page->books) {
            for (auto &location : book.locations) {
              std::error_code error;
              location.available = std::filesystem::is_regular_file(location.path, error) && !error;
            }
          }
        }

        latest->page = std::move(page);
        latest->roots = store.roots();
        latest->downloadedOnly = query.downloadedOnly;
        latest->queryGeneration = generation;
      } catch (const ReaderError &error) {
        latest->error = error.what();
      }

      completedGeneration = generation;
      latest->busy = latest->scanning = false;
      publish(std::make_shared<LibraryState>(*latest));
    }
  } catch (const std::exception &error) {
    try {
      auto failure = std::make_shared<LibraryState>(*snapshot());

      failure->busy = false;
      failure->scanning = false;
      failure->failed = true;
      failure->error = error.what();
      publish(std::move(failure));
    } catch (...) {
      try {
        publish(emergency_);
      } catch (...) {
      }
    }
  } catch (...) {
    try {
      publish(emergency_);
    } catch (...) {
    }
  }
}
} // namespace reader
