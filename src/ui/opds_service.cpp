// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "opds_service.hpp"
#include <algorithm>
#include <fstream>
#include <limits>
#include <random>
#include <reader/document.hpp>
#include <sstream>
#include <system_error>
#ifdef _WIN32
#  define WIN32_LEAN_AND_MEAN
#  include <windows.h>
#else
#  include <unistd.h>
#endif
namespace reader {
namespace {
constexpr std::size_t MAX_HISTORY = 16;
constexpr std::size_t MAX_DOWNLOAD = 128 * 1024 * 1024;

[[noreturn]] void fail(std::string message) {
  throw ReaderError(ErrorCode::IO_ERROR, std::move(message));
}

bool relation(const OpdsLink &link, std::string_view rel) {
  std::istringstream words(link.rel);
  for (std::string word; words >> word;)
    if (word == rel)
      return true;
  return false;
}

bool mediaType(const OpdsLink &link, std::string_view type) {
  std::string_view value = link.type;
  value = value.substr(0, value.find(';'));
  while (!value.empty() && (value.back() == ' ' || value.back() == '\t'))
    value.remove_suffix(1);
  while (!value.empty() && (value.front() == ' ' || value.front() == '\t'))
    value.remove_prefix(1);
  return value.size() == type.size() && std::equal(value.begin(), value.end(), type.begin(), [](char a, char b) {
           return (a >= 'A' && a <= 'Z' ? a + ('a' - 'A') : a) == b;
         });
}

bool atom(const OpdsLink &link) {
  return mediaType(link, "application/atom+xml");
}

std::string formatName(std::string extension) {
  if (extension == ".fb2.zip")
    return "FB2.ZIP";
  if (!extension.empty())
    extension.erase(0, 1);
  for (auto &c : extension)
    if (c >= 'a' && c <= 'z')
      c -= 'a' - 'A';
  return extension;
}

std::string nonce() {
  std::random_device random;
  std::ostringstream text;
  text << "reader-opds-" << std::hex;
  for (unsigned i = 0; i != 4; ++i)
    text << random() << '-';
  return text.str();
}

void commitFile(const std::filesystem::path &partial, const std::filesystem::path &target) {
  // Publish without replacing a preexisting file on either platform.
#ifdef _WIN32
  if (!MoveFileExW(partial.c_str(), target.c_str(), MOVEFILE_WRITE_THROUGH))
    fail("Cannot publish downloaded book without replacing a file.");
#else
  if (::link(partial.c_str(), target.c_str()) != 0)
    fail("Cannot publish downloaded book without replacing a file.");
  (void)::unlink(partial.c_str());
#endif
}

struct OwnedFile {
  std::filesystem::path path;
  bool active{};

  ~OwnedFile() {
    if (!active)
      return;
#ifdef _WIN32
    (void)DeleteFileW(path.c_str());
#else
    (void)::unlink(path.c_str());
#endif
  }
};
} // namespace

OpdsService::OpdsService(std::filesystem::path database, std::filesystem::path downloads, HttpLimits http)
    : database_(std::move(database)), downloads_(std::move(downloads)), http_(http) {
}

OpdsService::~OpdsService() {
  worker_.request_stop();
  cancel();
  wake_.notify_all();
}

void OpdsService::start() {
  std::lock_guard lock(mutex_);
  if (!worker_.joinable()) {
    if (!pending_)
      pending_ = Job{Operation::HOME};
    worker_ = std::jthread([this](std::stop_token stop) {
      run(stop);
    });
  }
}

void OpdsService::observe(std::function<void(std::shared_ptr<const OpdsState>)> callback) {
  std::lock_guard lock(mutex_);
  observer_ = std::move(callback);
  if (observer_) {
    try {
      observer_(state_);
    } catch (...) {
    }
  }
}

std::shared_ptr<const OpdsState> OpdsService::snapshot() const {
  std::lock_guard lock(mutex_);
  return state_;
}

void OpdsService::publish(std::shared_ptr<const OpdsState> state) {
  std::lock_guard lock(mutex_);
  state_ = std::move(state);
  if (observer_) {
    try {
      observer_(state_);
    } catch (...) {
    }
  }
}

void OpdsService::submit(Job job) {
  {
    std::lock_guard lock(mutex_);
    jobStop_.request_stop();
    pending_ = std::move(job);
  }
  wake_.notify_all();
}

void OpdsService::connect(std::string url) {
  submit({Operation::CONNECT, std::move(url)});
}

void OpdsService::activate(std::size_t row, std::uint64_t revision) {
  {
    std::lock_guard lock(mutex_);
    if (state_->busy || state_->revision != revision || row >= state_->rows.size())
      return;
    jobStop_.request_stop();
    pending_ = Job{Operation::ACTIVATE, {}, row, revision};
  }
  wake_.notify_all();
}

void OpdsService::search(std::string terms) {
  submit({Operation::SEARCH, std::move(terms)});
}

void OpdsService::page(int direction) {
  submit({direction < 0 ? Operation::PREVIOUS : Operation::NEXT});
}

void OpdsService::back() {
  submit({Operation::BACK});
}

void OpdsService::home() {
  submit({Operation::HOME});
}

std::optional<std::uint64_t> OpdsService::saveCatalogue(std::string title, std::string url, std::uint64_t id) {
  std::uint64_t ticket{};
  {
    std::lock_guard lock(mutex_);
    if (state_->busy || !state_->manager || saveTicket_ == (std::numeric_limits<std::uint64_t>::max)())
      return {};
    Job job{Operation::SAVE, std::move(url)};
    job.title = std::move(title);
    job.catalogueId = id;
    job.revision = state_->revision;
    job.saveTicket = ++saveTicket_;
    ticket = job.saveTicket;
    jobStop_.request_stop();
    pending_ = std::move(job);
  }
  wake_.notify_all();
  return ticket;
}

void OpdsService::removeCatalogue(std::size_t row, std::uint64_t revision) {
  {
    std::lock_guard lock(mutex_);
    if (state_->busy || !state_->manager || state_->revision != revision || row >= state_->rows.size() ||
        state_->rows[row].kind != OpdsRow::Kind::CATALOGUE)
      return;
    jobStop_.request_stop();
    pending_ = Job{Operation::REMOVE, {}, row, revision};
  }
  wake_.notify_all();
}

void OpdsService::cancel() {
  std::lock_guard lock(mutex_);
  jobStop_.request_stop();
  pending_.reset();
}

void OpdsService::retry() {
  {
    std::lock_guard lock(mutex_);

    if (state_->busy || !state_->canRetry) {
      return;
    }

    jobStop_.request_stop();
    pending_ = Job{Operation::RETRY};
  }

  wake_.notify_all();
}

void OpdsService::run(std::stop_token stop) noexcept {
  try {
    LibraryStore store(database_, {}, stop);
    auto current = std::make_shared<OpdsState>();
    std::vector<std::shared_ptr<const OpdsState>> history;
    std::uint64_t revision = 0, acquisition = 0;
    std::optional<Job> failedJob;
    auto remember = [&](std::size_t selectedRow) {
      auto previous = std::make_shared<OpdsState>(*current);

      previous->selectedRow = selectedRow;
      previous->error.clear();
      previous->canRetry = false;

      if (history.size() == MAX_HISTORY) {
        history.erase(history.begin());
      }

      history.push_back(std::move(previous));
    };
    auto manager = [&](std::uint64_t selected) {
      auto result = std::make_shared<OpdsState>();
      for (const auto &saved : store.catalogues())
        result->rows.push_back({OpdsRow::Kind::CATALOGUE, saved.title, saved.url, 0, 0, saved.id});
      result->savedCatalogueId = selected;
      history.clear();
      return result;
    };
    const auto refreshFormatLabels = [&](OpdsState &state) {
      if (!state.formats || !state.feed) {
        return;
      }

      // Availability is an observation of this worker snapshot, not a paint-time file lookup.
      // Activation rechecks the path, so a copy removed after preparation can still be downloaded.
      bool lookupAvailable = true;

      for (auto &row : state.rows) {
        if (row.kind != OpdsRow::Kind::DOWNLOAD) {
          continue;
        }

        const auto &entry = state.feed->entries.at(row.entry);
        const auto &link = entry.links.at(row.link);
        const auto format = formatName(opdsFormatExtension(link.type));
        row.title = "Download " + format;

        if (!lookupAvailable) {
          continue;
        }

        try {
          const auto cached = store.findAcquisition(state.catalogue, entry.id, format);
          std::error_code error;
          const bool available = cached && !cached->locations.empty() &&
                                 std::filesystem::is_regular_file(cached->locations.front().path, error);

          if (available) {
            row.title = "Open " + format;
          }
        } catch (const ReaderError &) {
          // Optional hints must not replace a usable page or multiply SQLite busy waits.
          // The explicit activation retains the authoritative lookup and error reporting.
          lookupAvailable = false;
        }
      }
    };

    while (!stop.stop_requested()) {
      Job job;
      std::stop_source active;
      {
        std::unique_lock lock(mutex_);
        if (!wake_.wait(lock, stop, [&] {
              return pending_.has_value();
            }))
          break;
        job = std::move(*pending_);
        pending_.reset();
        jobStop_ = std::stop_source{};
        active = jobStop_;
      }
      if (job.operation == Operation::RETRY) {
        if (!failedJob) {
          publish(current);

          continue;
        }

        job = *failedJob;
      }

      bool retryable = false;
      std::stop_callback retire(stop, [active]() mutable {
        active.request_stop();
      });
      auto busy = std::make_shared<OpdsState>(*current);
      busy->busy = true;
      busy->saveTicket = job.saveTicket;
      busy->error.clear();
      busy->canRetry = false;
      busy->status = "Loading";
      publish(busy);
      try {
        auto next = std::make_shared<OpdsState>(*current);
        next->error.clear();
        next->canRetry = false;
        next->busy = false;
        next->status = "Ready";
        std::string url;
        bool root = false;
        if (job.operation == Operation::HOME) {
          next = manager(0);
        } else if (job.operation == Operation::SAVE) {
          if (!current->manager || job.revision != current->revision)
            fail("Catalogue changed before saving. Retry Save.");
          const auto address = normalizeHttpUrl(job.text);
          auto id = job.catalogueId;
          if (id) {
            if (!store.updateCatalogue(id, address, job.title))
              fail("Saved catalogue no longer exists.");
          } else
            id = store.saveCatalogue(address, job.title);
          next = manager(id);
        } else if (job.operation == Operation::REMOVE) {
          if (!current->manager || job.revision != current->revision || job.row >= current->rows.size() ||
              current->rows[job.row].kind != OpdsRow::Kind::CATALOGUE) {
            publish(current);
            continue;
          }
          const bool removed = store.removeCatalogue(current->rows[job.row].catalogueId);
          next = manager(0);
          if (!removed)
            next->status = "Catalogue was already removed.";
        } else if (job.operation == Operation::BACK) {
          if (!history.empty()) {
            next = std::make_shared<OpdsState>(*history.back());
            history.pop_back();
          }
        } else if (job.operation == Operation::CONNECT) {
          url = normalizeHttpUrl(job.text);
          next->catalogue = url;
          root = true;
        } else if (job.operation == Operation::ACTIVATE) {
          if (job.revision != current->revision || job.row >= current->rows.size()) {
            publish(current);
            continue;
          }
          const auto row = current->rows[job.row];
          if (row.kind == OpdsRow::Kind::CATALOGUE) {
            url = row.url;
            next->catalogue = url;
            root = true;
          } else if (row.kind == OpdsRow::Kind::ENTRY) {
            const auto &entry = current->feed->entries.at(row.entry);
            next->rows.clear();
            next->formats = true;
            next->selectedRow = 0;
            next->title = entry.metadata.title;
            for (std::size_t i = 0; i < entry.links.size(); ++i) {
              const auto &link = entry.links[i];
              if (isOpdsAcquisition(link))
                next->rows.push_back({OpdsRow::Kind::DOWNLOAD,
                                      "Download " + formatName(opdsFormatExtension(link.type)),
                                      {},
                                      row.entry,
                                      i});
            }
            if (next->rows.empty()) {
              const auto navigation = std::ranges::find_if(entry.links, [](const auto &l) {
                return atom(l) && !relation(l, "search");
              });
              if (navigation == entry.links.end())
                fail("No supported direct download or OPDS entry link.");
              url = navigation->url;
            } else
              remember(job.row);
          } else {
            const auto &entry = current->feed->entries.at(row.entry);
            const auto &link = entry.links.at(row.link);
            auto metadata = entry.metadata;
            const auto extension = opdsFormatExtension(link.type);
            metadata.format = formatName(extension);
            const auto cached = store.findAcquisition(current->catalogue, entry.id, metadata.format);
            std::filesystem::path file;
            const bool reused =
              cached && !cached->locations.empty() && std::filesystem::is_regular_file(cached->locations.front().path);

            if (reused)
              file = cached->locations.front().path;
            else {
              if (downloads_.empty()) {
                fail("Downloads need --download-dir when --no-state is used.");
              }

              std::filesystem::create_directories(downloads_);
              const auto directory = std::filesystem::canonical(downloads_);
              file = directory / (nonce() + extension);
              if (cached && !cached->locations.empty() && cached->locations.front().path.parent_path() == directory)
                file = cached->locations.front().path;
              auto partial = file;
              partial += ".part-" + nonce();
              auto limits = http_;
              limits.maxBytes = MAX_DOWNLOAD;
              // Allocate both guard paths before creating any file. Ownership transitions below cannot throw.
              OwnedFile cleanup{partial};
              OwnedFile published{file};
              downloadHttp(link.url, partial, limits, active.get_token());
              cleanup.active = true;
              if (active.stop_requested())
                fail("OPDS download cancelled.");
              commitFile(partial, file);
              published.active = true;
              std::string cover;
              for (const auto &image : entry.links) {
                if (relation(image, "http://opds-spec.org/image")) {
                  cover = image.url;
                  break;
                }
                if (cover.empty() && relation(image, "http://opds-spec.org/image/thumbnail"))
                  cover = image.url;
              }
              store.importAcquisition(file, metadata,
                                      {"opds", entry.id, current->catalogue, link.url, link.type, cover});
              published.active = false;
            }
            next->acquired = file;
            next->acquisition = ++acquisition;
            next->status = reused ? "Opening local book" : "Downloaded; opening local book";
          }
        } else if (job.operation == Operation::SEARCH) {
          if (job.text.empty() || job.text.size() > 512)
            fail("OPDS search needs 1..512 UTF-8 bytes.");
          auto search = current->searchTemplate;
          if (search.empty() && current->feed) {
            for (const auto &link : current->feed->links)
              if (relation(link, "search") && atom(link)) {
                search = link.url;
                break;
              }
            if (search.empty())
              for (const auto &link : current->feed->links)
                if (relation(link, "search") && mediaType(link, "application/opensearchdescription+xml")) {
                  retryable = true;

                  const auto response = fetchHttp(link.url, http_, active.get_token());
                  search = parseOpdsSearch(response.body, response.url);
                  break;
                }
          }
          if (search.empty() && !current->searchDescription.empty()) {
            retryable = true;

            const auto response = fetchHttp(current->searchDescription, http_, active.get_token());
            search = parseOpdsSearch(response.body, response.url);
          }
          if (search.empty())
            fail("This catalogue does not advertise an OPDS search.");
          next->searchTemplate = search;
          url = expandOpdsSearch(search, job.text);
        } else {
          if (!current->feed || current->formats)
            fail("No feed pagination on this page.");
          for (const auto &link : current->feed->links)
            if (relation(link, job.operation == Operation::NEXT ? "next" : "previous") ||
                (job.operation == Operation::PREVIOUS && relation(link, "prev"))) {
              url = link.url;
              break;
            }
          if (url.empty())
            fail("This feed has no requested page.");
        }
        if (!url.empty()) {
          retryable = true;

          const auto response = fetchHttp(url, http_, active.get_token());

          auto feed = std::make_shared<OpdsFeed>();

          try {
            *feed = parseOpdsFeed(response.body, response.url);
          } catch (const ReaderError &error) {
            // Some catalogues mislabel valid Atom. MIME only clarifies an already invalid body;
            // limit failures and all parser admission checks keep their original semantics.
            if (error.code == ErrorCode::INVALID_DOCUMENT &&
                (response.mediaType == "text/html" || response.mediaType == "application/xhtml+xml")) {
              throw ReaderError(error.code, "The server returned an HTML page instead of an OPDS catalogue.");
            }

            throw;
          }
          if (active.stop_requested())
            fail("OPDS request cancelled.");
          if (root) {
            const auto saved = store.catalogues();
            if (std::ranges::none_of(saved, [&](const auto &item) {
                  return item.url == next->catalogue;
                }))
              store.saveCatalogue(next->catalogue, feed->title);
            next->searchTemplate.clear();
            next->searchDescription.clear();
          }
          // Search belongs to the catalogue context, not only to a child page that repeats its link.
          bool ownTemplate = false, ownDescription = false;
          for (const auto &link : feed->links) {
            if (relation(link, "search") && atom(link)) {
              next->searchTemplate = link.url;
              ownTemplate = true;
            }
            if (relation(link, "search") && mediaType(link, "application/opensearchdescription+xml")) {
              next->searchDescription = link.url;
              ownDescription = true;
            }
          }
          if (ownDescription && !ownTemplate)
            next->searchTemplate.clear();
          remember(job.operation == Operation::ACTIVATE ? job.row : 0);
          next->selectedRow = 0;
          next->feed = std::move(feed);
          next->manager = false;
          next->formats = false;
          next->title = next->feed->title;
          next->rows.clear();
          for (std::size_t i = 0; i < next->feed->entries.size(); ++i) {
            const auto &entry = next->feed->entries[i];
            std::string title = entry.metadata.title;
            if (!entry.metadata.authors.empty())
              title += " — " + entry.metadata.authors.front();
            next->rows.push_back({OpdsRow::Kind::ENTRY, std::move(title), {}, i});
          }
        }
        next->canBack = !history.empty();
        next->canSearch =
          !next->manager && !next->formats && (!next->searchTemplate.empty() || !next->searchDescription.empty());
        next->canNext = false;
        next->canPrevious = false;
        if (next->feed && !next->manager && !next->formats) {
          for (const auto &link : next->feed->links) {
            next->canNext = next->canNext || relation(link, "next");
            next->canPrevious = next->canPrevious || relation(link, "previous") || relation(link, "prev");
          }
        }
        refreshFormatLabels(*next);
        next->saveTicket = job.saveTicket;
        next->revision = ++revision;
        next->busy = false;
        current = std::move(next);
        failedJob.reset();
        publish(current);
      } catch (const std::exception &error) {
        auto failure = std::make_shared<OpdsState>(*current);
        failure->error = active.stop_requested() ? "OPDS operation cancelled." : error.what();
        failure->canRetry = retryable && !active.stop_requested();
        failedJob = failure->canRetry ? std::optional<Job>(job) : std::nullopt;
        failure->saveTicket = job.saveTicket;
        failure->status = "Ready";
        failure->busy = false;
        refreshFormatLabels(*failure);
        current = std::move(failure);
        publish(current);
      }
    }
  } catch (const std::exception &error) {
    try {
      auto failure = std::make_shared<OpdsState>();
      failure->error = error.what();
      publish(failure);
    } catch (...) {
    }
  } catch (...) {
  }
}
} // namespace reader
