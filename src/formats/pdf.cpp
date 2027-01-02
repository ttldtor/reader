// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0

#ifdef _WIN32
#  ifndef NOMINMAX
#    define NOMINMAX
#  endif
#endif

#include "reader/pdf.hpp"
#include "../render/scan_jpeg.hpp"
#include "../render/scan_jpx.hpp"
#include "reader/image.hpp"
#include <miniz.h>
#include <reader_pdf/pdf.hpp>

#include <algorithm>
#include <array>
#include <bit>
#include <chrono>
#include <cmath>
#include <cstring>
#include <exception>
#include <fpdf_doc.h>
#include <fpdf_progressive.h>
#include <fpdfview.h>
#include <fstream>
#include <limits>
#include <mutex>
#include <set>
#include <thread>
#include <utility>
#include <variant>

#ifdef _WIN32
#  include <windows.h>
#endif

namespace reader {
namespace {
namespace fs = std::filesystem;
constexpr std::uint64_t FNV_OFFSET = 14695981039346656037ULL;
constexpr std::uint64_t FNV_PRIME = 1099511628211ULL;
constexpr double PDF_POINTS_PER_INCH = 72.0;
constexpr unsigned MAX_OUTLINE_DEPTH = 64;
constexpr auto RENDER_SLICE = std::chrono::milliseconds(2);
constexpr std::size_t COLOR_CANCEL_INTERVAL = 64 * 1024;

[[noreturn]] void fail(ErrorCode code, std::string message) {
  throw ReaderError(code, std::move(message));
}

void stopped(std::stop_token stop) {
  if (stop.stop_requested()) {
    fail(ErrorCode::IO_ERROR, "PDF page rendering cancelled");
  }
}

std::string utf8(const fs::path &path) {
  const auto bytes = path.generic_u8string();

  return {reinterpret_cast<const char *>(bytes.data()), bytes.size()};
}

struct Stamp {
  std::uintmax_t bytes{};
  fs::file_time_type modified;
  bool operator==(const Stamp &) const = default;
};

Stamp stamp(const fs::path &path) {
  std::error_code error;
  const auto status = fs::symlink_status(path, error);

  if (error || !fs::is_regular_file(status) || fs::is_symlink(status)) {
    fail(ErrorCode::IO_ERROR, "PDF source is no longer an ordinary file");
  }

  const auto bytes = fs::file_size(path, error);

  if (error) {
    fail(ErrorCode::IO_ERROR, "Cannot inspect PDF source length");
  }

  const auto modified = fs::last_write_time(path, error);

  if (error) {
    fail(ErrorCode::IO_ERROR, "Cannot inspect PDF source modification time");
  }

  return {bytes, modified};
}

void hash(std::uint64_t &value, std::uint64_t part) {
  for (unsigned byte = 0; byte < sizeof(part); ++byte) {
    value ^= (part >> (byte * 8)) & 0xff;
    value *= FNV_PRIME;
  }
}

class MetadataBudget {
public:
  explicit MetadataBudget(std::size_t limit) : limit_(limit) {
  }

  void take(std::size_t bytes) {
    if (bytes > limit_ - std::min(used_, limit_)) {
      fail(ErrorCode::LIMIT_EXCEEDED, "PDF metadata exceeds the configured byte limit");
    }

    used_ += bytes;
  }

private:
  std::size_t limit_{};
  std::size_t used_{};
};

void appendUtf8(std::string &out, std::uint32_t scalar) {
  if (scalar < 0x80) {
    out += static_cast<char>(scalar);
  } else if (scalar < 0x800) {
    out += static_cast<char>(0xc0 | (scalar >> 6));
    out += static_cast<char>(0x80 | (scalar & 0x3f));
  } else if (scalar < 0x10000) {
    out += static_cast<char>(0xe0 | (scalar >> 12));
    out += static_cast<char>(0x80 | ((scalar >> 6) & 0x3f));
    out += static_cast<char>(0x80 | (scalar & 0x3f));
  } else {
    out += static_cast<char>(0xf0 | (scalar >> 18));
    out += static_cast<char>(0x80 | ((scalar >> 12) & 0x3f));
    out += static_cast<char>(0x80 | ((scalar >> 6) & 0x3f));
    out += static_cast<char>(0x80 | (scalar & 0x3f));
  }
}

std::string metadataText(std::span<const unsigned char> bytes, MetadataBudget &budget) {
  if (bytes.size() % 2 != 0) {
    fail(ErrorCode::INVALID_DOCUMENT, "PDF metadata has an invalid UTF-16 length");
  }

  std::string result;
  bool space{};
  const auto unit = [&](std::size_t offset) {
    return static_cast<std::uint32_t>(bytes[offset]) | (static_cast<std::uint32_t>(bytes[offset + 1]) << 8);
  };

  for (std::size_t index = 0; index < bytes.size(); index += 2) {
    auto scalar = unit(index);

    if (scalar == 0) {
      break;
    }

    if (scalar >= 0xd800 && scalar <= 0xdbff) {
      if (index + 3 < bytes.size() && unit(index + 2) >= 0xdc00 && unit(index + 2) <= 0xdfff) {
        scalar = 0x10000 + ((scalar - 0xd800) << 10) + unit(index + 2) - 0xdc00;
        index += 2;
      } else {
        scalar = 0xfffd;
      }
    } else if (scalar >= 0xdc00 && scalar <= 0xdfff) {
      scalar = 0xfffd;
    }

    if (scalar <= 0x20 || (scalar >= 0x7f && scalar <= 0x9f)) {
      space = !result.empty();

      continue;
    }

    const std::size_t encodedBytes = scalar < 0x80 ? 1 : scalar < 0x800 ? 2 : scalar < 0x10000 ? 3 : 4;

    budget.take(encodedBytes + (space ? 1 : 0));

    if (space) {
      result += ' ';
      space = false;
    }

    appendUtf8(result, scalar);
  }

  return result;
}

template <class Read> std::string readText(Read read, MetadataBudget &budget) {
  const auto count = read(nullptr, 0);

  if (count == 0) {
    return {};
  }

  budget.take(static_cast<std::size_t>(count));

  std::vector<unsigned char> bytes(static_cast<std::size_t>(count));

  if (read(bytes.data(), count) != count) {
    fail(ErrorCode::INVALID_DOCUMENT, "PDF metadata changed during indexing");
  }

  return metadataText(bytes, budget);
}

class PdfiumLibrary {
public:
  PdfiumLibrary() {
    FPDF_LIBRARY_CONFIG config{};

    config.version = 2;
    FPDF_InitLibraryWithConfig(&config);
  }

  ~PdfiumLibrary() {
    const std::lock_guard lock(mutex);

    FPDF_DestroyLibrary();
  }

  std::mutex mutex;
};

std::shared_ptr<PdfiumLibrary> library() {
  // Documents also retain this owner, so global teardown cannot retire PDFium
  // before a still-live source has closed its native document.
  static const auto instance = std::make_shared<PdfiumLibrary>();

  return instance;
}

struct FileAccess {
  std::ifstream stream;
  std::uintmax_t bytes{};
  std::stop_token stop;
  std::exception_ptr failure;

  void begin(std::stop_token token = {}) {
    stop = token;
    failure = {};
  }

  void check() const {
    stopped(stop);

    if (failure) {
      std::rethrow_exception(failure);
    }
  }

  static int read(void *opaque, unsigned long position, unsigned char *output, unsigned long count) noexcept {
    auto &self = *static_cast<FileAccess *>(opaque);

    try {
      stopped(self.stop);

      if (!output || position > self.bytes || count > self.bytes - position) {
        fail(ErrorCode::INVALID_DOCUMENT, "PDF reader requested bytes outside its source");
      }

      self.stream.clear();
      self.stream.seekg(static_cast<std::streamoff>(position));

      if (!self.stream.read(reinterpret_cast<char *>(output), static_cast<std::streamsize>(count))) {
        fail(ErrorCode::IO_ERROR, "Cannot read complete PDF source range");
      }

      return 1;
    } catch (...) {
      self.failure = std::current_exception();

      return 0;
    }
  }
};

[[noreturn]] void nativeFailure(std::string_view operation) {
  const auto error = FPDF_GetLastError();

  if (error == FPDF_ERR_PASSWORD || error == FPDF_ERR_SECURITY) {
    fail(ErrorCode::UNSUPPORTED_FORMAT, "Encrypted or password-protected PDFs are unsupported");
  }

  fail(error == FPDF_ERR_FILE ? ErrorCode::IO_ERROR : ErrorCode::INVALID_DOCUMENT,
       std::string(operation) + " (PDFium error " + std::to_string(error) + ")");
}

struct Pause {
  IFSDK_PAUSE api{};
  std::stop_token stop;
  std::chrono::steady_clock::time_point deadline;

  explicit Pause(std::stop_token token) : stop(token) {
    api.version = 1;
    api.NeedToPauseNow = [](IFSDK_PAUSE *api) -> FPDF_BOOL {
      const auto &self = *static_cast<Pause *>(api->user);

      return self.stop.stop_requested() || std::chrono::steady_clock::now() >= self.deadline;
    };
    api.user = this;
  }

  void nextSlice() {
    deadline = std::chrono::steady_clock::now() + RENDER_SLICE;
  }
};

class PageSession {
public:
  explicit PageSession(std::shared_ptr<PdfiumLibrary> runtime) : runtime_(std::move(runtime)) {
  }

  ~PageSession() {
    close();
  }

  void close() noexcept {
    const std::lock_guard lock(runtime_->mutex);

    if (rendering) {
      FPDF_RenderPage_Close(page);
      rendering = false;
    }

    if (bitmap) {
      FPDFBitmap_Destroy(bitmap);
      bitmap = nullptr;
    }

    if (page) {
      FPDF_ClosePage(page);
      page = nullptr;
    }
  }

  FPDF_PAGE page{};
  FPDF_BITMAP bitmap{};
  bool rendering{};

private:
  std::shared_ptr<PdfiumLibrary> runtime_;
};

class IndexedPdfSource : public PageSource {
public:
  const fs::path &sourcePath() const noexcept override {
    return path_;
  }

  const std::string &title() const noexcept override {
    return title_;
  }

  BookFormat format() const noexcept override {
    return BookFormat::PDF;
  }

  std::span<const PageInfo> pages() const noexcept override {
    return pages_;
  }

  std::uint64_t fingerprint() const noexcept override {
    return fingerprint_;
  }

  std::span<const PageOutline> outline() const noexcept override {
    return outline_;
  }

protected:
  IndexedPdfSource(fs::path path, PdfOptions options)
      : path_(std::move(path)), options_(options), sourceStamp_(stamp(path_)) {
    if (sourceStamp_.bytes == 0 || sourceStamp_.bytes > options_.maxFileBytes ||
        sourceStamp_.bytes > std::numeric_limits<unsigned long>::max() ||
        sourceStamp_.bytes > static_cast<std::uintmax_t>(std::numeric_limits<std::streamoff>::max())) {
      fail(ErrorCode::LIMIT_EXCEEDED, "PDF source exceeds the configured file limit or native offset range");
    }
  }

  void checkStamp() const {
    if (stamp(path_) != sourceStamp_) {
      fail(ErrorCode::IO_ERROR, "PDF source changed since indexing");
    }
  }

  PixelSize checkedDimensions(std::size_t index, const Limits &limits, const PagePixelAdmission &admit,
                              std::stop_token stop) const {
    if (index >= pages_.size()) {
      fail(ErrorCode::INVALID_DOCUMENT, "PDF page index is out of range");
    }

    stopped(stop);
    checkStamp();

    const auto dimensions = dimensions_[index];
    if (!admit || static_cast<std::size_t>(dimensions.width) >
                    limits.maxImagePixels / static_cast<std::size_t>(dimensions.height)) {
      fail(ErrorCode::LIMIT_EXCEEDED, "PDF page exceeds the configured pixel limit");
    }

    const auto pixels = static_cast<std::size_t>(dimensions.width) * dimensions.height;

    if (pixels > std::numeric_limits<std::size_t>::max() / 3) {
      fail(ErrorCode::LIMIT_EXCEEDED, "PDF page exceeds the configured pixel limit");
    }

    return dimensions;
  }

  template <typename Geometry> void indexGeometry(int count, MetadataBudget &budget, Geometry getPoints) {
    if (count <= 0) {
      fail(ErrorCode::INVALID_DOCUMENT, "PDF contains no readable pages");
    }

    if (static_cast<std::size_t>(count) > options_.maxPages) {
      fail(ErrorCode::LIMIT_EXCEEDED, "PDF exceeds the configured page count");
    }

    if (static_cast<std::size_t>(count) > options_.maxMetadataBytes / (sizeof(PageInfo) + sizeof(PixelSize))) {
      fail(ErrorCode::LIMIT_EXCEEDED, "PDF page index exceeds the configured metadata limit");
    }

    budget.take(static_cast<std::size_t>(count) * (sizeof(PageInfo) + sizeof(PixelSize)));
    pages_.reserve(static_cast<std::size_t>(count));
    dimensions_.reserve(static_cast<std::size_t>(count));
    hash(fingerprint_, sourceStamp_.bytes);
    hash(fingerprint_, static_cast<std::uint64_t>(sourceStamp_.modified.time_since_epoch().count()));
    hash(fingerprint_, static_cast<std::uint64_t>(count));

    for (int index = 0; index < count; ++index) {
      const auto points = getPoints(index);
      const auto width = std::ceil(static_cast<double>(points.width) * options_.dpi / PDF_POINTS_PER_INCH);
      const auto height = std::ceil(static_cast<double>(points.height) * options_.dpi / PDF_POINTS_PER_INCH);

      if (!std::isfinite(width) || !std::isfinite(height) || width <= 0 || height <= 0 ||
          width > std::numeric_limits<int>::max() / 3 || height > std::numeric_limits<int>::max()) {
        fail(ErrorCode::LIMIT_EXCEEDED, "PDF page dimensions are invalid or unrepresentable");
      }

      const auto id = "page-" + std::to_string(index + 1);

      budget.take(id.size());
      pages_.push_back({id, 0});
      dimensions_.push_back({static_cast<int>(width), static_cast<int>(height)});
      hash(fingerprint_, std::bit_cast<std::uint32_t>(points.width));
      hash(fingerprint_, std::bit_cast<std::uint32_t>(points.height));
    }
  }

  void defaultTitle(MetadataBudget &budget) {
    if (title_.empty()) {
      title_ = utf8(path_.stem());
      budget.take(title_.size());
    }
  }

  fs::path path_;
  PdfOptions options_;
  Stamp sourceStamp_;
  std::string title_;
  std::vector<PageInfo> pages_;
  std::vector<PixelSize> dimensions_;
  std::vector<PageOutline> outline_;
  std::uint64_t fingerprint_{FNV_OFFSET};
};

class PdfSource final : public IndexedPdfSource {
public:
  PdfSource(fs::path path, PdfOptions options) : IndexedPdfSource(std::move(path), options), runtime_(library()) {
    io_.stream.open(path_, std::ios::binary);
    io_.bytes = sourceStamp_.bytes;

    if (!io_.stream) {
      fail(ErrorCode::IO_ERROR, "Cannot open PDF source");
    }

    FPDF_FILEACCESS access{};

    access.m_FileLen = static_cast<unsigned long>(sourceStamp_.bytes);
    access.m_GetBlock = FileAccess::read;
    access.m_Param = &io_;

    const std::lock_guard lock(runtime_->mutex);

    try {
      io_.begin();
      document_ = FPDF_LoadCustomDocument(&access, nullptr);
      io_.check();

      if (!document_) {
        nativeFailure("Cannot open PDF document");
      }

      if (FPDF_GetSecurityHandlerRevision(document_) >= 0) {
        fail(ErrorCode::UNSUPPORTED_FORMAT, "Encrypted PDFs are unsupported, including empty-password protection");
      }

      index();
      checkStamp();
    } catch (...) {
      if (document_) {
        FPDF_CloseDocument(document_);
        document_ = nullptr;
      }

      throw;
    }
  }

  ~PdfSource() override {
    const std::lock_guard lock(runtime_->mutex);

    if (document_) {
      FPDF_CloseDocument(document_);
    }
  }

  std::shared_ptr<const RgbImage> renderPage(std::size_t index, const Limits &limits, const PagePixelAdmission &admit,
                                             std::stop_token stop) const override {
    const auto dimensions = checkedDimensions(index, limits, admit, stop);
    const auto pixels = static_cast<std::size_t>(dimensions.width) * dimensions.height;
    const auto bytes = pixels * 3;

    // Admission is deliberately outside the PDFium lock: application callbacks
    // must not run while native document state or the process-wide mutex is held.
    admit(bytes);
    stopped(stop);

    auto image = std::make_shared<RgbImage>();

    image->size = dimensions;
    image->pixels.resize(bytes);

    Pause pause(stop);
    PageSession session(runtime_);
    int status{};

    {
      const std::lock_guard lock(runtime_->mutex);

      checkStamp();
      io_.begin(stop);
      session.page = FPDF_LoadPage(document_, static_cast<int>(index));
      io_.check();

      if (!session.page) {
        nativeFailure("Cannot load PDF page");
      }

      session.bitmap = FPDFBitmap_CreateEx(dimensions.width, dimensions.height, FPDFBitmap_BGR, image->pixels.data(),
                                           dimensions.width * 3);

      if (!session.bitmap) {
        fail(ErrorCode::INVALID_IMAGE, "Cannot create PDF page bitmap");
      }

      FPDFBitmap_FillRect(session.bitmap, 0, 0, dimensions.width, dimensions.height, 0xffffffff);
      pause.nextSlice();
      session.rendering = true;
      status = FPDF_RenderPageBitmap_Start(session.bitmap, session.page, 0, 0, dimensions.width, dimensions.height, 0,
                                           FPDF_ANNOT | FPDF_NO_NATIVETEXT, &pause.api);
      io_.check();
    }

    while (status == FPDF_RENDER_TOBECONTINUED) {
      stopped(stop);
      std::this_thread::yield();

      const std::lock_guard lock(runtime_->mutex);

      io_.begin(stop);
      pause.nextSlice();
      status = FPDF_RenderPage_Continue(session.page, &pause.api);
      io_.check();
    }

    if (status != FPDF_RENDER_DONE) {
      stopped(stop);
      fail(ErrorCode::INVALID_IMAGE, "PDF page rendering failed");
    }

    session.close();

    for (std::size_t pixel = 0; pixel < pixels; ++pixel) {
      if (pixel % COLOR_CANCEL_INTERVAL == 0) {
        stopped(stop);
      }

      std::swap(image->pixels[pixel * 3], image->pixels[pixel * 3 + 2]);
    }

    stopped(stop);
    checkStamp();

    return image;
  }

private:
  void index() {
    const auto count = FPDF_GetPageCount(document_);

    MetadataBudget budget(options_.maxMetadataBytes);
    indexGeometry(count, budget, [&](int index) {
      FS_SIZEF points{};

      if (!FPDF_GetPageSizeByIndexF(document_, index, &points)) {
        io_.check();
        nativeFailure("Cannot read PDF page geometry");
      }

      io_.check();

      return points;
    });
    title_ = readText(
      [&](void *buffer, unsigned long bytes) {
        return FPDF_GetMetaText(document_, "Title", buffer, bytes);
      },
      budget);
    io_.check();

    defaultTitle(budget);
    indexOutline(budget);
  }

  void indexOutline(MetadataBudget &budget) {
    std::set<FPDF_BOOKMARK> visited;
    std::vector<std::pair<FPDF_BOOKMARK, unsigned>> pending;
    auto current = FPDFBookmark_GetFirstChild(document_, nullptr);
    unsigned depth{};

    while (current || !pending.empty()) {
      if (!current) {
        const auto next = pending.back();

        pending.pop_back();
        current = next.first;
        depth = next.second;
      }

      if (visited.contains(current)) {
        current = nullptr;

        continue;
      }

      if (visited.size() >= options_.maxOutlineEntries || depth > MAX_OUTLINE_DEPTH) {
        fail(ErrorCode::LIMIT_EXCEEDED, "PDF outline exceeds the configured entry or depth limit");
      }

      budget.take(sizeof(PageOutline) + 8 * sizeof(void *));
      visited.insert(current);

      auto title = readText(
        [&](void *buffer, unsigned long bytes) {
          return FPDFBookmark_GetTitle(current, buffer, bytes);
        },
        budget);
      auto destination = FPDFBookmark_GetDest(document_, current);

      if (!destination) {
        const auto action = FPDFBookmark_GetAction(current);

        if (action && FPDFAction_GetType(action) == PDFACTION_GOTO) {
          destination = FPDFAction_GetDest(document_, action);
        }
      }

      const auto page = destination ? FPDFDest_GetDestPageIndex(document_, destination) : -1;

      if (!title.empty() && page >= 0 && static_cast<std::size_t>(page) < pages_.size()) {
        outline_.push_back({std::move(title), static_cast<std::size_t>(page), depth});
      }

      const auto sibling = FPDFBookmark_GetNextSibling(document_, current);
      const auto child = FPDFBookmark_GetFirstChild(document_, current);

      io_.check();

      if (sibling) {
        pending.emplace_back(sibling, depth);
      }

      current = child;
      ++depth;
    }
  }

  std::shared_ptr<PdfiumLibrary> runtime_;
  mutable FileAccess io_;
  FPDF_DOCUMENT document_{};
};

[[noreturn]] void scanFailure(const reader_pdf::Error &error) {
  switch (error.code()) {
  case reader_pdf::ErrorCode::LIMIT:
    fail(ErrorCode::LIMIT_EXCEEDED, error.what());
  case reader_pdf::ErrorCode::UNSUPPORTED:
    fail(ErrorCode::UNSUPPORTED_FORMAT, error.what());
  case reader_pdf::ErrorCode::CANCELLED:
    fail(ErrorCode::IO_ERROR, error.what());
  case reader_pdf::ErrorCode::INVALID:
    fail(ErrorCode::INVALID_DOCUMENT, error.what());
  }

  fail(ErrorCode::INVALID_DOCUMENT, "Unknown PDF scan failure");
}

// Some writers count the end-of-line before endstream in /Length.
// Never accept concatenated streams, arbitrary padding or a missing zlib terminator.
bool flateEnd(std::span<const std::uint8_t> tail) {
  return tail.empty() || (tail.size() == 1 && (tail[0] == '\n' || tail[0] == '\r')) ||
         (tail.size() == 2 && tail[0] == '\r' && tail[1] == '\n');
}

std::vector<std::uint8_t> decodeScan(std::span<const std::uint8_t> data, reader_pdf::ImageEncoding encoding,
                                     std::size_t width, std::size_t height, unsigned components, std::stop_token stop) {
  stopped(stop);
  // The core checks and caps both products before invoking this callback.
  const auto count = width * height * components;

  if (encoding == reader_pdf::ImageEncoding::FLATE) {
    std::vector<std::uint8_t> output(count);
    auto bytes = static_cast<mz_ulong>(count);
    auto input = static_cast<mz_ulong>(data.size());

    if (mz_uncompress2(output.data(), &bytes, data.data(), &input) != MZ_OK || bytes != count ||
        !flateEnd(data.subspan(input))) {
      fail(ErrorCode::INVALID_IMAGE, "Invalid PDF Flate stream or sample count");
    }

    stopped(stop);

    return output;
  }

  if (encoding == reader_pdf::ImageEncoding::JPX) {
    return decodeScanJpx(data, width, height, components, stop);
  }

  return decodeScanJpeg(data, width, height, components, stop);
}

// Inflate in fixed chunks so compressed streams cannot dictate an unbounded allocation.
std::vector<std::uint8_t> inflatePdf(std::span<const std::uint8_t> input, std::size_t limit, std::stop_token stop) {
  stopped(stop);
  if (input.size() > std::numeric_limits<unsigned>::max()) {
    fail(ErrorCode::LIMIT_EXCEEDED, "Compressed PDF stream exceeds the decoder limit");
  }

  mz_stream state{};
  state.next_in = input.data();
  state.avail_in = static_cast<unsigned>(input.size());
  if (mz_inflateInit(&state) != MZ_OK) {
    throw std::bad_alloc();
  }

  struct End {
    mz_stream &state;

    ~End() {
      mz_inflateEnd(&state);
    }
  } end{state};

  std::array<std::uint8_t, 16384> chunk;
  std::vector<std::uint8_t> output;
  for (;;) {
    stopped(stop);
    state.next_out = chunk.data();
    state.avail_out = static_cast<unsigned>(chunk.size());
    const auto remaining = state.avail_in;
    const auto result = mz_inflate(&state, MZ_NO_FLUSH);
    const auto produced = chunk.size() - state.avail_out;

    if (produced > limit - output.size()) {
      fail(ErrorCode::LIMIT_EXCEEDED, "Decoded PDF stream exceeds the content limit");
    }
    output.insert(output.end(), chunk.data(), chunk.data() + produced);
    if (result == MZ_STREAM_END && flateEnd(input.last(state.avail_in))) {
      return output;
    }
    if (result == MZ_MEM_ERROR) {
      throw std::bad_alloc();
    }
    if (result != MZ_OK || (!produced && remaining == state.avail_in)) {
      fail(ErrorCode::INVALID_DOCUMENT, "Cannot decode PDF Flate stream");
    }
  }
}

using NativeDocument = std::variant<reader_pdf::Document, reader_pdf::IndexedDocument>;

NativeDocument loadNative(const fs::path &path, Stamp source, const PdfOptions &options) {
  reader_pdf::Limits limits;
  limits.basicStructureOnly = options.engine == PdfEngine::PREFER_NATIVE;
  limits.maxPages = std::min(limits.maxPages, options.maxPages);
  limits.maxOutlineEntries = std::min(limits.maxOutlineEntries, options.maxOutlineEntries);

  const bool indexed = source.bytes > limits.maxFileBytes;

  if (indexed && (options.engine != PdfEngine::NATIVE_ONLY || source.bytes > options.maxIndexedBytes)) {
    throw reader_pdf::Error(reader_pdf::ErrorCode::UNSUPPORTED, "PDF exceeds the native file profile");
  }

  // A small compressed scan can contain more samples than a large file.
  // Apply the same bounded work and storage profile on both sides of the
  // size boundary for explicit native requests. Keep eager classification
  // for small files and the original compatibility profile for automatic use.
  if (options.engine == PdfEngine::NATIVE_ONLY) {
    constexpr std::size_t INDEX_STORAGE = 128 * 1024 * 1024;
    constexpr std::size_t INDEX_WORK = 256 * 1024 * 1024;
    constexpr std::size_t INDEX_VALUES = 256 * 1024;
    if (indexed) {
      limits.maxFileBytes = std::min(options.maxFileBytes, options.maxIndexedBytes);
    }
    limits.maxSyntaxBytes = INDEX_STORAGE;
    limits.maxWorkUnits = INDEX_WORK;
    limits.maxObjects = INDEX_VALUES;
  }

  std::ifstream input(path, std::ios::binary);
  std::vector<std::uint8_t> bytes(static_cast<std::size_t>(source.bytes));

  if (!input.read(reinterpret_cast<char *>(bytes.data()), static_cast<std::streamsize>(bytes.size()))) {
    fail(ErrorCode::IO_ERROR, "Cannot read PDF scan source");
  }

  if (indexed) {
    return reader_pdf::IndexedDocument::open(std::move(bytes), limits, {}, inflatePdf);
  }

  return reader_pdf::Document::open(std::move(bytes), limits, {}, inflatePdf);
}

class NativePdfSource final : public IndexedPdfSource {
public:
  NativePdfSource(fs::path path, PdfOptions options)
      : IndexedPdfSource(std::move(path), options), document_(loadNative(path_, sourceStamp_, options_)) {
    std::visit([this](const auto &document) { indexDocument(document); }, document_);
    checkStamp();
  }

private:
  NativeDocument document_;

  template <class Document> void indexDocument(const Document &document) {
    MetadataBudget budget(options_.maxMetadataBytes);
    const auto pages = document.pages();

    indexGeometry(static_cast<int>(pages.size()), budget, [&](int index) {
      const auto &page = pages[static_cast<std::size_t>(index)];

      if (page.widthPoints > std::numeric_limits<float>::max() ||
          page.heightPoints > std::numeric_limits<float>::max()) {
        fail(ErrorCode::LIMIT_EXCEEDED, "Native PDF dimensions are unrepresentable");
      }

      FS_SIZEF points{static_cast<float>(page.widthPoints), static_cast<float>(page.heightPoints)};

      if (page.rotation == 90 || page.rotation == 270) {
        std::swap(points.width, points.height);
      }

      return points;
    });
    budget.take(document.title().size());
    title_ = document.title();
    defaultTitle(budget);
    const auto bookmarks = document.outline();
    if (bookmarks.size() > options_.maxOutlineEntries) {
      fail(ErrorCode::LIMIT_EXCEEDED, "PDF outline exceeds the configured entry limit");
    }
    for (const auto &item : bookmarks) {
      budget.take(sizeof(PageOutline) + item.title.size());
      outline_.push_back({item.title, item.page, item.depth});
    }
  }

  std::shared_ptr<const RgbImage> renderPage(std::size_t index, const Limits &limits, const PagePixelAdmission &admit,
                                             std::stop_token stop) const override {
    const auto dimensions = checkedDimensions(index, limits, admit, stop);

    // The caller can itself use the core and throw its Error. Translate only
    // exceptions from this document and preserve the caller's original type.
    bool inAdmission{};
    const auto admission = [&](std::size_t bytes) {
      inAdmission = true;
      admit(bytes);
      inAdmission = false;
    };

    try {
      const auto width = static_cast<std::size_t>(dimensions.width);
      const auto height = static_cast<std::size_t>(dimensions.height);
      const auto *indexed = std::get_if<reader_pdf::IndexedDocument>(&document_);
      auto rendered = indexed ? indexed->renderPage(index, width, height, inflatePdf, decodeScan, admission, stop)
                              : std::get<reader_pdf::Document>(document_).renderPage(index, width, height, decodeScan,
                                                                                     admission, stop);
      checkStamp();
      stopped(stop);
      auto image = std::make_shared<RgbImage>();

      image->size = dimensions;
      image->pixels = std::move(rendered.pixels);

      return image;
    } catch (const reader_pdf::Error &error) {
      if (inAdmission) {
        throw;
      }

      scanFailure(error);
    }
  }
};
} // namespace

std::shared_ptr<const PageSource> openPdf(const fs::path &path, PdfOptions options) {
  if (options.dpi < MIN_PDF_DPI || options.dpi > MAX_PDF_DPI || !options.maxFileBytes || !options.maxPages ||
      !options.maxMetadataBytes || !options.maxOutlineEntries) {
    fail(ErrorCode::LIMIT_EXCEEDED, "PDF options must have positive limits and a resolution between 36 and 300 DPI");
  }

  try {
    std::error_code error;
    const auto status = fs::symlink_status(path, error);

    if (error) {
      fail(ErrorCode::IO_ERROR, "Cannot inspect PDF source path");
    }

    if (fs::is_symlink(status) || !fs::is_regular_file(status)) {
      fail(ErrorCode::INVALID_DOCUMENT, "PDF source must be an ordinary file, not a symbolic link");
    }

#ifdef _WIN32
    const auto attributes = GetFileAttributesW(path.c_str());

    if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT)) {
      fail(ErrorCode::INVALID_DOCUMENT, "PDF source must not be a reparse point");
    }
#endif

    const auto canonical = fs::canonical(path);

    if (options.engine != PdfEngine::PDFIUM) {
      try {
        return std::make_shared<NativePdfSource>(canonical, options);
      } catch (const reader_pdf::Error &error) {
        if (options.engine != PdfEngine::PREFER_NATIVE || error.code() != reader_pdf::ErrorCode::UNSUPPORTED) {
          scanFailure(error);
        }
      }
    }

    return std::make_shared<PdfSource>(canonical, options);
  } catch (const fs::filesystem_error &) {
    fail(ErrorCode::IO_ERROR, "Cannot access PDF source path");
  }
}
} // namespace reader
