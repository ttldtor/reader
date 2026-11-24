#include "internal.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <iomanip>
#include <memory>
#include <mobi.h>
#include <sstream>

namespace reader::formats {
namespace {
void checkMobi(MOBI_RET status, std::string_view action) {
  if (status == MOBI_SUCCESS)
    return;
  if (status == MOBI_MALLOC_FAILED)
    throw std::bad_alloc{};
  if (status == MOBI_FILE_ENCRYPTED || status == MOBI_DRM_UNSUPPORTED) {
    throw ReaderError(ErrorCode::UNSUPPORTED_DRM, "DRM-protected MOBI is unsupported");
  }

  throw ReaderError(ErrorCode::INVALID_DOCUMENT,
                    std::string(action) + " failed (libmobi status " + std::to_string(status) + ")");
}

std::string resourceName(const MOBIPart &part) {
  const auto meta = mobi_get_filemeta_by_type(part.type);
  std::ostringstream name;

  name << "resource" << std::setfill('0') << std::setw(5) << part.uid << '.' << meta.extension;

  return name.str();
}

std::string takeMetadata(char *value) {
  const std::unique_ptr<char, decltype(&std::free)> owner(value, std::free);

  return value ? value : "";
}
} // namespace

Document loadMobi(const std::filesystem::path &path, const Limits &limits) {
  std::error_code error;
  const auto size = std::filesystem::file_size(path, error);

  if (error)
    throw ReaderError(ErrorCode::IO_ERROR, "Cannot determine MOBI file size");

  requireSize(static_cast<std::size_t>(size), limits.maxFileBytes, "MOBI file");

#ifdef _WIN32
  FILE *handle{};

  (void)_wfopen_s(&handle, path.c_str(), L"rb");
#else
  auto *handle = std::fopen(path.c_str(), "rb");
#endif
  const std::unique_ptr<FILE, decltype(&std::fclose)> file(handle, std::fclose);

  if (!file)
    throw ReaderError(ErrorCode::IO_ERROR, "Cannot open MOBI file");

  const std::unique_ptr<MOBIData, decltype(&mobi_free)> mobi(mobi_init(), mobi_free);

  if (!mobi)
    throw std::bad_alloc{};

  checkMobi(mobi_load_file(mobi.get(), file.get()), "MOBI container loading");

  if (mobi_is_encrypted(mobi.get()))
    throw ReaderError(ErrorCode::UNSUPPORTED_DRM, "DRM-protected MOBI is unsupported");
  if (!mobi->rh)
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "MOBI text header is missing");

  // Reject declared expansion before libmobi reconstructs/decompresses the text.
  requireSize(mobi_get_text_maxsize(mobi.get()), limits.maxExpandedBytes, "MOBI text");

  if (mobi->next && mobi->next != mobi.get()) {
    if (mobi_is_encrypted(mobi->next))
      throw ReaderError(ErrorCode::UNSUPPORTED_DRM, "DRM-protected KF8 is unsupported");
    requireSize(mobi_get_text_maxsize(mobi->next), limits.maxExpandedBytes, "KF8 text");
  }

  // Font resources are decoded by libmobi even though Reader does not render fonts.
  // Bound their declared expansion before the library allocates a decoded buffer.
  std::size_t preflightBytes = mobi_get_text_maxsize(mobi.get());
  auto firstResource = mobi_get_first_resource_record(mobi.get());

  if (firstResource == MOBI_NOTSET)
    firstResource = 0;

  for (auto *record = mobi_get_record_by_seqnumber(mobi.get(), firstResource); record;
       record = record->next) {
    std::size_t expandedSize = record->size;

    if (record->size >= 8 && std::memcmp(record->data, "FONT", 4) == 0) {
      expandedSize = (static_cast<std::size_t>(record->data[4]) << 24) |
                     (static_cast<std::size_t>(record->data[5]) << 16) |
                     (static_cast<std::size_t>(record->data[6]) << 8) |
                     static_cast<std::size_t>(record->data[7]);
    }

    requireSize(expandedSize, limits.maxExpandedBytes - preflightBytes, "MOBI expanded resources");
    preflightBytes += expandedSize;
  }

  const std::unique_ptr<MOBIRawml, decltype(&mobi_free_rawml)> raw(mobi_init_rawml(mobi.get()),
                                                                   mobi_free_rawml);

  if (!raw)
    throw std::bad_alloc{};

  // libmobi reconstructs KF8 fragments in reading order and converts CP1252 to UTF-8.
  checkMobi(mobi_parse_rawml_opt(raw.get(), mobi.get(), true, false, true), "MOBI content reconstruction");

  Document document;

  document.title = takeMetadata(mobi_meta_get_title(mobi.get()));
  document.author = takeMetadata(mobi_meta_get_author(mobi.get()));

  std::size_t expanded{};

  for (auto *part = raw->resources; part; part = part->next) {
    requireSize(part->size, limits.maxExpandedBytes - expanded, "MOBI resources");
    expanded += part->size;

    const auto meta = mobi_get_filemeta_by_type(part->type);

    if (std::string_view(meta.mime_type).starts_with("image/")) {
      requireSize(part->size, limits.maxImageBytes, "MOBI image");

      Bytes bytes(part->data, part->data + part->size);

      document.resources.emplace(resourceName(*part), Resource{std::move(bytes), meta.mime_type});
    }
  }

  BlockWriter writer(document, limits);
  const auto image = [&](std::string_view uri) {
    const auto name = resolvePath({}, uri);

    if (!document.resources.contains(name))
      throw ReaderError(ErrorCode::INVALID_IMAGE, "MOBI image references a missing resource: " + name);

    return name;
  };

  for (auto *part = raw->markup; part; part = part->next) {
    if (part->type != T_HTML)
      continue;

    requireSize(part->size, limits.maxExpandedBytes - expanded, "MOBI reconstructed content");
    expanded += part->size;

    std::ostringstream base;

    base << "part" << std::setfill('0') << std::setw(5) << part->uid << ".html";
    appendHtml({part->data, part->size}, writer, image, base.str());
  }

  auto fallbackContents = std::move(document.contents);

  document.contents.clear();

  // With TOC parsing enabled libmobi emits the original NCX and guide targets
  // into reconstructed XML resources, using the same part names as its HTML links.
  for (auto *part = raw->resources; part; part = part->next) {
    if (part->type != T_NCX)
      continue;

    pugi::xml_document navigation;

    parseXml(navigation, {part->data, part->size});
    appendNcx(descendant(navigation, "navMap"), document, {}, limits);
  }

  if (document.contents.empty()) {
    for (auto *part = raw->resources; part; part = part->next) {
      if (part->type != T_OPF)
        continue;

      pugi::xml_document package;

      parseXml(package, {part->data, part->size});

      for (auto reference : descendant(package, "guide").children()) {
        const auto target = internalTarget({}, reference.attribute("href").value());
        const std::string title = reference.attribute("title").value();

        if (!target.empty() && !title.empty()) {
          if (document.contents.size() >= limits.maxBlocks)
            throw ReaderError(ErrorCode::LIMIT_EXCEEDED, "MOBI contents exceed the configured limit");
          document.contents.push_back({title, target, 0});
        }
      }
    }
  }

  retainResolvedContents(document);

  if (document.contents.empty())
    document.contents = std::move(fallbackContents);

  if (document.blocks.empty())
    throw ReaderError(ErrorCode::INVALID_DOCUMENT, "MOBI has no readable HTML content");

  retainResolvedContents(document);

  return document;
}
} // namespace reader::formats
