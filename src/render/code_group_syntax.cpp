// Copyright (c) 2026 ttldtor.
// SPDX-License-Identifier: BSL-1.0
#include "code_group_syntax.hpp"
#include "../syntax/transcript.hpp"
#include "code_group_source.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <cstring>
#include <limits>
#include <mutex>
#include <new>
#include <portals/background.hpp>
#include <portals/text_annotations.hpp>
#include <reader/syntax_annotations.hpp>
#include <string>
#include <thread>
#include <utility>
#include <vector>

namespace reader::detail {
namespace {
using namespace portals;
constexpr std::size_t ENTRY_COUNT = 4;
constexpr std::size_t CACHE_BYTES = 64 * 1024;
constexpr std::size_t JOB_BYTES = 8192;
constexpr std::size_t SOURCE_RESIDENT_BYTES = 512 * 1024;
constexpr std::size_t SOURCE_EXTRA_BYTES = 256 * 1024;
constexpr std::size_t MAX_FRAGMENT_BYTES = 64 * 1024;
constexpr std::size_t SCALAR_BATCH = 256;
constexpr std::uint64_t PREVIEW_SCRATCH_BYTES = 2 * 1024 * 1024;
constexpr std::size_t TRANSCRIPT_BYTES = 128 * 1024;
constexpr std::size_t TRANSCRIPT_METADATA_BYTES = 64 * 1024;
constexpr std::size_t TRANSCRIPT_BRIDGE_BYTES_PER_BYTE = 80;
constexpr std::size_t TRANSCRIPT_ROLE_KEY_BYTES = 512;
using SourceFactory = std::expected<std::shared_ptr<ByteDocumentSource>, DocumentError> (*)(
  const CodeGroupDescriptor &, std::shared_ptr<SourceBudget>, void *);

CodeSyntaxFailure failure(SourceError error) {
  return DocumentError{error, {}, {}};
}

SourceError backgroundFailure(BackgroundError error) noexcept {
  switch (error) {
  case BackgroundError::WOULD_BLOCK:
    return SourceError::WOULD_BLOCK;
  case BackgroundError::NO_MEMORY:
    return SourceError::NO_MEMORY;
  case BackgroundError::LIMIT_EXCEEDED:
    return SourceError::PAGE_TOO_LARGE;
  case BackgroundError::CLOSED:
    return SourceError::CLOSED;
  case BackgroundError::WRONG_THREAD:
    return SourceError::WRONG_THREAD;
  case BackgroundError::CALLBACK_FAILED:
    return SourceError::CALLBACK_FAILED;
  default:
    return SourceError::UNSUPPORTED;
  }
}

bool staticProfile(const CodeLanguageProfile *profile) noexcept {
  for (const auto &candidate : codeLanguageProfiles())
    if (&candidate == profile)
      return true;

  return false;
}

enum class EntryPhase {
  EMPTY,
  PENDING,
  IN_FLIGHT,
  READY,
  FAILED
};

struct BuildCompletion {
  std::optional<CodeSyntaxFailure> failure;
  bool storageBlocked{};
  std::uint64_t storageEpoch{};
};

struct Entry {
  std::optional<CodeGroupDescriptor> descriptor;
  std::weak_ptr<const Document> book;
  const Document *identity{};
  const CodeLanguageProfile *profile{};
  EntryPhase phase{EntryPhase::EMPTY};
  std::uint64_t generation{};
  std::uint64_t touched{};
  BackgroundWorkerStorage *storage{};
  WorkerStorageId slot;
  std::optional<BuildCompletion> completion;
  bool previewAvailable{};
  bool projectionBlocked{};
  std::uint64_t projectionEpoch{};
  bool transcript{};
};

struct UiSlot {
  std::uint64_t generation{};
  std::unique_ptr<BackgroundLatest> latest;
  WorkerStorageLease lease;
  std::shared_ptr<ByteDocumentSource> source;
  bool attempted{};
  bool storageBlocked{};
  std::uint64_t storageEpoch{};

  void retire() noexcept {
    // Release the borrowed executor holder during UI cancellation, even when
    // a source keeps this closed light state alive after the pool shuts down.
    latest.reset();

    lease.retire();
    lease = {};
    source.reset();
    attempted = storageBlocked = false;
  }
};
} // namespace

/** @brief Charged light coordination state; workers never retain a strong book here. */
struct CodeGroupSyntaxState {
  SourceCredit credit;
  std::shared_ptr<SourceBudget> root;
  CodeGroupSyntaxOptions options;
  const std::thread::id owner{std::this_thread::get_id()};
  mutable std::mutex mutex;
  std::array<Entry, ENTRY_COUNT> entries;
  std::array<UiSlot, ENTRY_COUNT> ui;
  BackgroundExecutor *executor{};
  SourceFactory sourceFactory{};
  void *factoryContext{};
  std::uint64_t clock{};
  std::optional<CodeSyntaxFailure> lastFailure;
  std::atomic<std::uint64_t> epoch{1};
  std::atomic<bool> refining{};
  std::atomic<bool> closed{};

  CodeGroupSyntaxState(SourceCredit reservation, std::shared_ptr<SourceBudget> budget, CodeGroupSyntaxOptions policy)
      : credit(std::move(reservation)), root(std::move(budget)), options(policy) {
  }

  void changed() noexcept {
    auto value = epoch.load(std::memory_order_relaxed);

    while (value != std::numeric_limits<std::uint64_t>::max() &&
           !epoch.compare_exchange_weak(value, value + 1, std::memory_order_release, std::memory_order_relaxed)) {
    }
  }

  void updateRefining() noexcept {
    refining = std::ranges::any_of(entries, [](const auto &entry) {
      return entry.phase == EntryPhase::PENDING || entry.phase == EntryPhase::IN_FLIGHT;
    });
  }
};

namespace {
/** @brief Worker-local finite text whose reservation outlives its string. */
struct GroupText {
  SourceCredit credit;
  std::string text;
};

/** @brief Copy at most a fixed prefix, or one admitted finite transcript group.
 * @param book Immutable book strongly borrowed only on this worker.
 * @param descriptor Validated group coordinates within that book.
 * @param root Shared capacity root charged before string allocation.
 * @param cap Maximum bytes to copy, including existing synthetic group separators.
 * @param stop Cancellation between source spans.
 * @return Owning finite copy or a typed failure; source bytes remain unchanged.
 */
std::expected<GroupText, SourceError> groupText(const Document &book, const CodeGroupDescriptor &descriptor,
                                                const std::shared_ptr<SourceBudget> &root, std::size_t cap,
                                                std::stop_token stop) {
  const auto size = static_cast<std::size_t>(std::min<std::uint64_t>(descriptor.extent(), cap));
  auto credit = root->reserve({JOB_BYTES + size, 0, 0, 0});

  if (!credit)
    return std::unexpected(credit.error());

  GroupText result{std::move(*credit), {}};

  result.text.reserve(size);

  for (auto block = descriptor.firstBlock(); block < descriptor.endBlock() && result.text.size() < size; ++block) {
    if (stop.stop_requested())
      return std::unexpected(SourceError::CANCELLED);

    const auto *paragraph = std::get_if<Paragraph>(&book.blocks[block]);

    if (!paragraph)
      return std::unexpected(SourceError::INVALID_REPLY);

    if (block != descriptor.firstBlock())
      result.text.push_back('\n');

    for (const auto &span : paragraph->spans) {
      if (stop.stop_requested())
        return std::unexpected(SourceError::CANCELLED);

      const auto count = std::min(size - result.text.size(), span.text.size());

      result.text.append(span.text.data(), count);

      if (result.text.size() == size)
        break;
    }
  }

  if (result.text.size() != size)
    return std::unexpected(SourceError::INVALID_REPLY);

  return result;
}

struct TranscriptPolicy {
  CodeAnnotationOptions annotations;
  std::size_t resident{};
  std::size_t scratch{};
};

/** @brief Bound the existing finite adapter and report conservative retained capacity.
 * @param extent Validated original UTF-8 group extent.
 * @param lexerBytes Existing shared-engine heap allowance.
 * @return Tight run-arena capacity plus explicit snapshot/key/owner allowances.
 * These are per-artifact bounds, never a concurrent global budget delta.
 */
std::expected<TranscriptPolicy, SourceError> transcriptPolicy(std::uint64_t extent, std::size_t lexerBytes) {
  if (extent > TRANSCRIPT_BYTES)
    return std::unexpected(SourceError::PAGE_TOO_LARGE);

  TranscriptPolicy policy;
  const auto size = static_cast<std::size_t>(extent);

  policy.annotations.maxSourceBytes = TRANSCRIPT_BYTES;
  policy.annotations.maxRuns = std::max(std::size_t{1}, size);
  policy.annotations.maxLexerBytes = lexerBytes;
  const auto resultBytes = TextAnnotationBuilder::storageBytes(static_cast<std::size_t>(CodeToken::DIFF_HEADER),
                                                               TRANSCRIPT_ROLE_KEY_BYTES, policy.annotations.maxRuns);

  if (!resultBytes)
    return std::unexpected(resultBytes.error());

  policy.annotations.maxResultBytes = *resultBytes;
  policy.annotations.maxBridgeBytes = TRANSCRIPT_METADATA_BYTES + size * TRANSCRIPT_BRIDGE_BYTES_PER_BYTE;
  policy.resident = JOB_BYTES + TRANSCRIPT_METADATA_BYTES + size + *resultBytes;
  const auto transient = policy.annotations.maxBridgeBytes + JOB_BYTES + size;

  if (lexerBytes > std::numeric_limits<std::size_t>::max() - transient)
    return std::unexpected(SourceError::PAGE_TOO_LARGE);

  policy.scratch = transient + lexerBytes;

  return policy;
}

/** @brief Project finite annotations using only static Reader role keys.
 * @param annotations Worker-owned immutable source and intervals.
 * @param begin Inclusive requested original group byte.
 * @param end Exclusive requested original group byte.
 * @param output Finite borrowed run storage.
 * @param stop Independent projection cancellation.
 * @return Dense clipped coverage; gaps use syntax.normal, never intern-pool views.
 */
std::expected<CodeSyntaxProjection, SourceError> projectTranscript(const TextAnnotations &annotations,
                                                                   std::uint64_t begin, std::uint64_t end,
                                                                   std::span<CodeSyntaxRun> output,
                                                                   std::stop_token stop) {
  if (begin > end || end > annotations.snapshot()->text().size() || (begin != end && output.empty()))
    return std::unexpected(SourceError::INVALID_ARGUMENT);

  const auto runs = annotations.runs();
  const auto roles = annotations.roles();
  auto found = std::lower_bound(runs.begin(), runs.end(), begin, [](const auto &run, std::uint64_t offset) {
    return run.byteOffset + run.byteLength <= offset;
  });
  auto cursor = begin;
  std::size_t produced{};

  while (cursor < end) {
    if (stop.stop_requested())
      return std::unexpected(SourceError::CANCELLED);

    auto key = std::string_view{"syntax.normal"};
    auto next = end;

    if (found != runs.end()) {
      if (found->byteOffset > cursor) {
        next = std::min(end, found->byteOffset);
      } else {
        if (found->role >= roles.size())
          return std::unexpected(SourceError::INVALID_REPLY);

        const auto token = codeAnnotationToken(roles[found->role].key);
        const auto semantic = codeAnnotationRole(token);

        if (!semantic.key.empty())
          key = semantic.key;

        next = std::min(end, found->byteOffset + found->byteLength);
        ++found;
      }
    }

    if (next <= cursor)
      return std::unexpected(SourceError::INVALID_REPLY);

    if (produced && output[produced - 1].role == key) {
      output[produced - 1].sourceLength = next - output[produced - 1].sourceOffset;
    } else {
      if (produced == output.size())
        return CodeSyntaxProjection{produced, cursor, false};

      output[produced++] = {cursor, next - cursor, key};
    }

    cursor = next;
  }

  return CodeSyntaxProjection{produced, end, true};
}

/** @brief Sealed finite compatibility artifact, owned and destroyed only in worker storage. */
class TranscriptArtifact final : public WorkerStorageValue {
public:
  /** @param source Cold group source; each worker batch independently pins its immutable book.
   * @param profile Selected static profile; the transcript intent was already validated.
   * @param extent Exact immutable virtual group size, at most128KiB.
   * @param options Existing engine allowance and finite adapter bounds.
   * @param stop Build-only cancellation, never retained by the artifact.
   * @return Complete finite annotations only after the final source seal succeeds.
   */
  static std::expected<std::unique_ptr<TranscriptArtifact>, CodeSyntaxFailure>
  create(std::shared_ptr<ByteDocumentSource> source, const CodeLanguageProfile *profile, std::uint64_t extent,
         const TranscriptPolicy &options, std::stop_token stop) {
    auto root = source->budget();
    auto credit = root->reserve({JOB_BYTES, 0, 0, 0});

    if (!credit)
      return std::unexpected(failure(credit.error()));

    auto batch = DocumentReadBatch::create(source, stop);

    if (!batch)
      return std::unexpected(CodeSyntaxFailure{batch.error()});

    const auto metadata = batch->metadata();

    if (metadata.revision.source != source->stamp() || metadata.revision.dataRevision != 1 ||
        metadata.byteExtent != extent)
      return std::unexpected(failure(SourceError::REVISION_CHANGED));

    auto textCredit = root->reserve({JOB_BYTES + static_cast<std::size_t>(extent), 0, 0, 0});

    if (!textCredit)
      return std::unexpected(failure(textCredit.error()));

    std::string text(static_cast<std::size_t>(extent), '\0');
    std::uint64_t offset{};

    while (offset < extent) {
      const auto amount =
        static_cast<std::size_t>(std::min<std::uint64_t>(extent - offset, std::min(JOB_BYTES, source->maxPageBytes())));
      auto page = batch->read({metadata.revision, offset, amount, 1}, stop);

      if (!page)
        return std::unexpected(CodeSyntaxFailure{page.error()});

      const auto bytes = page->bytes();

      if (bytes.empty())
        return std::unexpected(failure(SourceError::NO_PROGRESS));

      if (bytes.size() > amount)
        return std::unexpected(failure(SourceError::INVALID_REPLY));

      std::memcpy(text.data() + static_cast<std::size_t>(offset), bytes.data(), bytes.size());
      offset += bytes.size();
    }

    const CodeAnnotationContext context{{source->stamp(), 1}, source->stamp(), 1, 1};
    auto annotations = annotateCodeRegion(text, profile->name, context, root, options.annotations, stop);

    if (!annotations)
      return std::unexpected(failure(annotations.error()));

    auto sealed = batch->seal(stop);

    if (!sealed)
      return std::unexpected(CodeSyntaxFailure{sealed.error()});

    if (stop.stop_requested())
      return std::unexpected(failure(SourceError::CANCELLED));

    return std::unique_ptr<TranscriptArtifact>(new TranscriptArtifact(std::move(*credit), std::move(source), metadata,
                                                                      std::move(*annotations), options.resident));
  }

  /** @return Conservative retained capacity, including annotation arena and snapshot allowances. */
  std::size_t workspaceBytes() const noexcept {
    return workspaceBytes_;
  }

  /** @return Captured source metadata, valid for this artifact's worker borrow. */
  const DocumentMetadata &metadata() const noexcept {
    return metadata_;
  }

  /** @param begin Original group byte begin. @param end Exclusive group byte end.
   * @param output Finite caller output; all written runs are discarded on any failure.
   * @param stop Independent viewport cancellation.
   * @return Clipped static roles after a fresh matching read-session seal.
   */
  std::expected<CodeSyntaxProjection, CodeSyntaxFailure>
  project(std::uint64_t begin, std::uint64_t end, std::span<CodeSyntaxRun> output, std::stop_token stop) const {
    if (stop.stop_requested())
      return std::unexpected(failure(SourceError::CANCELLED));

    if (begin > end || !metadata_.byteExtent || end > *metadata_.byteExtent || (begin != end && output.empty()))
      return std::unexpected(failure(SourceError::INVALID_ARGUMENT));

    if (begin == end)
      return CodeSyntaxProjection{0, end, true};

    auto batch = DocumentReadBatch::create(source_, stop);

    if (!batch)
      return std::unexpected(CodeSyntaxFailure{batch.error()});

    if (batch->metadata().revision != metadata_.revision || batch->metadata().byteExtent != metadata_.byteExtent)
      return std::unexpected(failure(SourceError::REVISION_CHANGED));

    const auto result = projectTranscript(*annotations_, begin, end, output, stop);
    const auto discard = [&] {
      std::fill(output.begin(), output.end(), CodeSyntaxRun{});
    };

    if (!result) {
      discard();
      return std::unexpected(failure(result.error()));
    }

    const auto sealed = batch->seal(stop);

    if (!sealed) {
      discard();
      return std::unexpected(CodeSyntaxFailure{sealed.error()});
    }

    return *result;
  }

private:
  TranscriptArtifact(SourceCredit credit, std::shared_ptr<ByteDocumentSource> source, DocumentMetadata metadata,
                     std::shared_ptr<const TextAnnotations> annotations, std::size_t bytes)
      : credit_(std::move(credit)), source_(std::move(source)), metadata_(metadata),
        annotations_(std::move(annotations)), workspaceBytes_(bytes) {
  }

  SourceCredit credit_;
  std::shared_ptr<ByteDocumentSource> source_;
  DocumentMetadata metadata_;
  std::shared_ptr<const TextAnnotations> annotations_;
  std::size_t workspaceBytes_{};
};

/** @brief Full-source job; its source/provider keep only weak book coordinates. */
class GroupBuildJob final : public BackgroundJob {
public:
  GroupBuildJob(SourceCredit credit, std::weak_ptr<CodeGroupSyntaxState> state, std::size_t index,
                std::uint64_t generation, std::shared_ptr<ByteDocumentSource> source,
                const CodeLanguageProfile *profile, std::uint64_t extent, CodeGroupSyntaxOptions options,
                BackgroundWorkerStorage &storage, WorkerStorageId slot, bool transcript)
      : BackgroundJob(BackgroundWorkClass::LONG_RUNNING), credit_(std::move(credit)), state_(std::move(state)),
        index_(index), generation_(generation), source_(std::move(source)), profile_(profile), extent_(extent),
        options_(options), storage_(storage), slot_(slot), transcript_(transcript) {
  }

  void run(std::stop_token stop) noexcept override {
    try {
      bool entered = false;
      std::optional<TranscriptPolicy> transcriptOptions;

      if (transcript_) {
        auto policy = transcriptPolicy(extent_, options_.lexerBytes);

        if (!policy) {
          completion_.failure = failure(policy.error());
          return;
        }

        transcriptOptions = *policy;
      }

      completion_.storageEpoch = storage_.changeEpoch();
      const auto built = storage_.withBuild(
        slot_, transcriptOptions ? transcriptOptions->resident : SOURCE_RESIDENT_BYTES,
        transcriptOptions ? transcriptOptions->scratch : options_.lexerBytes + SOURCE_EXTRA_BYTES,
        [&](WorkerStorageBuild &build) -> std::expected<void, BackgroundError> {
          entered = true;

          if (transcriptOptions) {
            auto artifact = TranscriptArtifact::create(source_, profile_, extent_, *transcriptOptions, stop);

            if (!artifact) {
              completion_.failure = artifact.error();
              return std::unexpected(BackgroundError::CALLBACK_FAILED);
            }

            const auto bytes = (*artifact)->workspaceBytes();
            std::unique_ptr<WorkerStorageValue> value = std::move(*artifact);

            return build.commit(value, bytes);
          }

          CodeSyntaxOptions options;

          options.language = profile_;
          options.decoder.explicitEncoding = DocumentEncoding::UTF8;
          options.decoder.policy = DocumentDecodePolicy::STRICT_MODE;
          options.decoder.recognizeBom = false;
          options.lexerBytes = options_.lexerBytes;
          options.scratchBytes = options_.scratchBytes;
          options.projectionBytes = MAX_FRAGMENT_BYTES;

          const auto observed = source_->inspect(stop);

          if (!observed || observed->revision.dataRevision != 1 || observed->byteExtent != extent_) {
            completion_.failure =
              observed ? failure(SourceError::REVISION_CHANGED) : CodeSyntaxFailure{observed.error()};
            return std::unexpected(BackgroundError::CALLBACK_FAILED);
          }

          auto artifact = CodeSyntaxDocument::create(source_, options, stop);

          if (!artifact) {
            completion_.failure = artifact.error();
            return std::unexpected(BackgroundError::CALLBACK_FAILED);
          }

          const auto &metadata = (*artifact)->metadata();

          if (metadata.revision.source != source_->stamp() || metadata.revision.dataRevision != 1 ||
              metadata.byteExtent != extent_ || &(*artifact)->language() != profile_) {
            completion_.failure = failure(SourceError::REVISION_CHANGED);
            return std::unexpected(BackgroundError::CALLBACK_FAILED);
          }

          const auto bytes = (*artifact)->workspaceBytes();
          std::unique_ptr<WorkerStorageValue> value = std::move(*artifact);

          return build.commit(value, bytes);
        });

      if (!built && !completion_.failure) {
        completion_.failure = failure(backgroundFailure(built.error()));
        completion_.storageBlocked = !entered && built.error() == BackgroundError::WOULD_BLOCK;
      }
    } catch (const std::bad_alloc &) {
      completion_.failure = failure(SourceError::NO_MEMORY);
    } catch (...) {
      completion_.failure = failure(SourceError::CALLBACK_FAILED);
    }
  }

  std::expected<void, AsyncError> publish() override {
    if (stopToken().stop_requested())
      return std::unexpected(AsyncError::CANCELLED);

    auto state = state_.lock();

    if (!state || state->closed)
      return std::unexpected(AsyncError::CLOSED);

    // BackgroundJob::publish runs on the worker. Only fixed completion state
    // changes here; UI service alone owns leases/latest/admission transitions.
    std::lock_guard lock(state->mutex);
    auto &entry = state->entries[index_];

    if (state->closed)
      return std::unexpected(AsyncError::CLOSED);

    if (entry.generation == generation_) {
      entry.completion = completion_;
      state->changed();
    }

    return {};
  }

private:
  SourceCredit credit_;
  std::weak_ptr<CodeGroupSyntaxState> state_;
  std::size_t index_{};
  std::uint64_t generation_{};
  std::shared_ptr<ByteDocumentSource> source_;
  const CodeLanguageProfile *profile_{};
  std::uint64_t extent_{};
  CodeGroupSyntaxOptions options_;
  BackgroundWorkerStorage &storage_;
  WorkerStorageId slot_;
  bool transcript_{};
  BuildCompletion completion_;
};

std::expected<void, SourceError> matchesParagraph(const Paragraph &paragraph, std::uint64_t offset,
                                                  std::string_view bytes, std::stop_token stop) {
  std::uint64_t begin{};
  std::size_t copied{};

  for (const auto &span : paragraph.spans) {
    if (stop.stop_requested())
      return std::unexpected(SourceError::CANCELLED);

    if (span.text.size() > std::numeric_limits<std::uint64_t>::max() - begin)
      return std::unexpected(SourceError::POSITION_EXHAUSTED);

    const auto end = begin + span.text.size();

    if (offset >= begin && offset < end) {
      const auto within = static_cast<std::size_t>(offset - begin);
      const auto amount = std::min(bytes.size() - copied, span.text.size() - within);

      if (std::string_view(span.text).substr(within, amount) != bytes.substr(copied, amount))
        return std::unexpected(SourceError::INVALID_REPLY);

      copied += amount;
      offset += amount;

      if (copied == bytes.size())
        return {};
    }

    begin = end;
  }

  return bytes.empty() && offset == begin ? std::expected<void, SourceError>{}
                                          : std::unexpected(SourceError::INVALID_ARGUMENT);
}

struct EntryBorrow {
  std::size_t index{};
  std::uint64_t generation{};
  CodeGroupDescriptor descriptor;
  bool ready{};
  BackgroundWorkerStorage *storage{};
  WorkerStorageId slot;
  bool projectionBlocked{};
  std::uint64_t projectionEpoch{};
  bool transcript{};
};

std::optional<std::size_t> findEntry(const CodeGroupSyntaxState &state, const Document &book, std::size_t block,
                                     const CodeLanguageProfile *profile) {
  for (std::size_t index = 0; index < ENTRY_COUNT; ++index) {
    const auto &entry = state.entries[index];

    if (entry.descriptor && entry.identity == &book && entry.profile == profile && !entry.book.expired() &&
        block >= entry.descriptor->firstBlock() && block < entry.descriptor->endBlock())
      return index;
  }

  return {};
}

EntryBorrow borrowEntry(CodeGroupSyntaxState &state, std::size_t index) {
  auto &entry = state.entries[index];

  if (state.clock != std::numeric_limits<std::uint64_t>::max())
    entry.touched = ++state.clock;

  return {index,           entry.generation, *entry.descriptor,       entry.phase == EntryPhase::READY,
          entry.storage,   entry.slot,       entry.projectionBlocked, entry.projectionEpoch,
          entry.transcript};
}

std::expected<std::optional<EntryBorrow>, SourceError>
requestEntry(CodeGroupSyntaxState &state, const std::shared_ptr<const Document> &book, std::size_t block,
             const CodeLanguageProfile *profile, std::stop_token stop) {
  {
    std::unique_lock lock(state.mutex);

    if (state.closed)
      return std::unexpected(SourceError::CLOSED);

    if (const auto found = findEntry(state, *book, block, profile))
      return std::optional<EntryBorrow>{borrowEntry(state, *found)};
  }

  auto descriptor = describeCodeGroup(book, block, stop);

  if (!descriptor)
    return std::unexpected(descriptor.error());

  bool transcript{};

  if (syntax::transcriptLanguage(profile->name)) {
    auto prefix = groupText(*book, *descriptor, state.root, TRANSCRIPT_BYTES, stop);

    if (!prefix)
      return std::unexpected(prefix.error());

    syntax::normalizeCodeSpaces(prefix->text);
    const auto probe = syntax::probeTranscript(prefix->text, descriptor->extent() == prefix->text.size());

    // Missing whitespace/banner/prompt evidence cannot admit a competing raw
    // lexer. Inconclusive oversized groups keep the same honest finite limit.
    transcript =
      !probe.conclusive || syntax::transcriptKindForLanguage(prefix->text, profile->name) != syntax::PromptKind::NONE;
  }

  std::unique_lock lock(state.mutex);

  if (state.closed)
    return std::unexpected(SourceError::CLOSED);

  if (const auto found = findEntry(state, *book, block, profile))
    return std::optional<EntryBorrow>{borrowEntry(state, *found)};

  std::optional<std::size_t> chosen;

  for (std::size_t index = 0; index < ENTRY_COUNT; ++index) {
    const auto &entry = state.entries[index];
    const bool changedProfile = entry.descriptor && entry.identity == book.get() && entry.profile != profile &&
                                block >= entry.descriptor->firstBlock() && block < entry.descriptor->endBlock();

    if (entry.phase == EntryPhase::EMPTY || entry.book.expired() || changedProfile) {
      chosen = index;
      break;
    }

    if ((entry.phase == EntryPhase::READY || entry.phase == EntryPhase::FAILED) &&
        (!chosen || entry.touched < state.entries[*chosen].touched))
      chosen = index;
  }

  if (!chosen) {
    state.lastFailure = failure(SourceError::WOULD_BLOCK);

    if (transcript)
      return std::unexpected(SourceError::WOULD_BLOCK);

    return std::optional<EntryBorrow>{};
  }

  auto &entry = state.entries[*chosen];

  if (entry.generation == std::numeric_limits<std::uint64_t>::max())
    return std::unexpected(SourceError::IDENTITY_EXHAUSTED);

  const auto generation = entry.generation + 1;

  entry = {};
  entry.descriptor = std::move(*descriptor);
  entry.book = book;
  entry.identity = book.get();
  entry.profile = profile;
  entry.generation = generation;
  entry.phase = EntryPhase::PENDING;
  entry.transcript = transcript;

  if (transcript && entry.descriptor->extent() > TRANSCRIPT_BYTES) {
    entry.phase = EntryPhase::FAILED;
    state.lastFailure = failure(SourceError::PAGE_TOO_LARGE);
  }
  state.updateRefining();
  state.changed();

  return std::optional<EntryBorrow>{borrowEntry(state, *chosen)};
}

void recordFailure(CodeGroupSyntaxState &state, CodeSyntaxFailure error) {
  std::unique_lock lock(state.mutex, std::try_to_lock);

  if (lock)
    state.lastFailure = std::move(error);
}

std::expected<CodeSyntaxProjection, CodeSyntaxFailure>
preview(CodeGroupSyntaxState &state, const CodeLanguageProfile *profile, std::uint64_t paragraphOffset,
        std::string_view bytes, std::span<CodeSyntaxRun> output, std::uint64_t begin, std::stop_token stop) {
  if (bytes.size() > (std::numeric_limits<std::size_t>::max() - JOB_BYTES) / sizeof(DecodedScalar))
    return std::unexpected(failure(SourceError::PAGE_TOO_LARGE));

  const SourceBudgetUsage usage{JOB_BYTES + bytes.size() * sizeof(DecodedScalar), 0, 0, 0};
  auto credit = state.root->reserve(usage);

  if (!credit) {
    auto error = failure(credit.error());

    error.source.budgetDemand = usage;
    return std::unexpected(error);
  }

  std::vector<DecodedScalar> input;

  input.reserve(bytes.size());
  DocumentDecoderOptions decoderOptions;

  decoderOptions.explicitEncoding = DocumentEncoding::UTF8;
  decoderOptions.policy = DocumentDecodePolicy::STRICT_MODE;
  decoderOptions.recognizeBom = false;
  DocumentDecoder decoder(decoderOptions);
  std::array<DecodedScalar, SCALAR_BATCH> decoded{};
  const auto raw = std::as_bytes(std::span(bytes.data(), bytes.size()));
  std::size_t offset{};

  for (;;) {
    if (stop.stop_requested())
      return std::unexpected(failure(SourceError::CANCELLED));

    auto result = decoder.feed(raw.subspan(offset), offset, true, decoded);

    if (result.status == DocumentDecodeStatus::MALFORMED || result.status == DocumentDecodeStatus::INVALID_OFFSET ||
        result.status == DocumentDecodeStatus::ENCODING_UNRESOLVED ||
        result.status == DocumentDecodeStatus::UNSUPPORTED_POLICY) {
      result.errorOffset += paragraphOffset;
      return std::unexpected(CodeSyntaxFailure{DocumentError{SourceError::INVALID_REPLY, {}, {}}, result});
    }

    offset += result.inputConsumed;

    for (std::size_t index = 0; index < result.outputProduced; ++index) {
      auto scalar = decoded[index];

      scalar.byteOffset += paragraphOffset;
      input.push_back(scalar);
    }

    if (result.status == DocumentDecodeStatus::DONE)
      break;

    if (!result.inputConsumed && !result.outputProduced)
      return std::unexpected(failure(SourceError::NO_PROGRESS));
  }

  CodeSyntaxPreviewOptions options;

  options.language = profile;
  options.maxCanonicalBytes = state.options.previewBytes;
  options.lexerBytes = state.options.previewLexerBytes;
  options.scratchBytes = PREVIEW_SCRATCH_BYTES;
  options.projectionBegin = begin;

  return portals::previewCodeSyntax(input, state.root, options, output, stop);
}

void recordExactFailure(CodeGroupSyntaxState &state, const EntryBorrow &borrow, CodeSyntaxFailure error, bool entered,
                        std::uint64_t beforeEpoch, bool missing) {
  std::unique_lock lock(state.mutex, std::try_to_lock);

  if (!lock || state.entries[borrow.index].generation != borrow.generation)
    return;

  auto &entry = state.entries[borrow.index];

  state.lastFailure = std::move(error);

  if (missing) {
    entry.phase = EntryPhase::PENDING;
    entry.slot = {};
    entry.storage = nullptr;
    state.changed();
  } else if (state.lastFailure->source.code == SourceError::WOULD_BLOCK) {
    entry.projectionBlocked = true;
    // The entered withRead callback releases exactly one borrow. Preserve all
    // external progress while excluding that own release from retry admission.
    entry.projectionEpoch = beforeEpoch + (entered ? std::uint64_t{1} : std::uint64_t{0});
  } else if (state.lastFailure->source.code != SourceError::CANCELLED) {
    entry.phase = EntryPhase::FAILED;
  }

  state.updateRefining();
}

void serviceSlot(const std::shared_ptr<CodeGroupSyntaxState> &state, std::size_t index, BackgroundExecutor &executor) {
  std::unique_lock lock(state->mutex, std::try_to_lock);

  if (!lock)
    return;

  auto &entry = state->entries[index];
  auto &ui = state->ui[index];

  if (!entry.descriptor)
    return;

  if (entry.generation != ui.generation) {
    ui.retire();
    ui.generation = entry.generation;
  }

  if (entry.completion) {
    const auto result = std::exchange(entry.completion, {});

    ui.storageBlocked = result->storageBlocked;
    ui.storageEpoch = result->storageEpoch;
    entry.phase = result->failure ? EntryPhase::FAILED : EntryPhase::READY;
    state->lastFailure = result->failure;
    state->updateRefining();
    // Publication can wake UI before its nonblocking service acquires this
    // entry. Advance again when availability is actually accepted, so an
    // already observed publication epoch cannot consume the final reflow.
    state->changed();
  }

  if (entry.phase == EntryPhase::READY) {
    // A stationary mixed-document viewport requests projection again only
    // after our availability epoch changes. Observe external borrow retirement
    // here as well as in project(), otherwise PREVIEW could remain forever.
    if (entry.projectionBlocked && entry.storage && entry.storage->changeEpoch() != entry.projectionEpoch) {
      entry.projectionBlocked = false;

      if (state->lastFailure && state->lastFailure->source.code == SourceError::WOULD_BLOCK)
        state->lastFailure.reset();

      state->changed();
    }

    return;
  }

  if (ui.storageBlocked && executor.workerStorage() && executor.workerStorage()->changeEpoch() != ui.storageEpoch) {
    ui.storageBlocked = false;
    ui.attempted = false;
    entry.phase = EntryPhase::PENDING;
  }

  if (entry.phase == EntryPhase::FAILED && !ui.storageBlocked) {
    ui.retire();
    return;
  }

  if (entry.phase == EntryPhase::IN_FLIGHT) {
    if (ui.latest) {
      const auto serviced = ui.latest->service();

      if (!serviced) {
        state->lastFailure = failure(backgroundFailure(serviced.error()));
        entry.phase = EntryPhase::FAILED;
        state->updateRefining();
        state->changed();
      }
    }

    return;
  }

  if (entry.phase == EntryPhase::PENDING && !entry.slot.value)
    ui.attempted = false;

  if (ui.attempted)
    return;

  auto *storage = executor.workerStorage();

  if (!executor.supportsWorkClass(BackgroundWorkClass::LONG_RUNNING) || !storage) {
    entry.phase = EntryPhase::FAILED;
    state->lastFailure = failure(SourceError::UNSUPPORTED);
    state->updateRefining();
    state->changed();
    return;
  }

  const auto reject = [&](CodeSyntaxFailure error) {
    state->lastFailure = std::move(error);
    entry.phase = EntryPhase::FAILED;
    ui.attempted = true;
    state->updateRefining();
    state->changed();
  };

  if (!ui.source) {
    const auto create = [&]() -> std::expected<std::shared_ptr<ByteDocumentSource>, DocumentError> {
      if (state->sourceFactory)
        return state->sourceFactory(*entry.descriptor, state->root, state->factoryContext);

      auto source = CodeGroupSource::create(*entry.descriptor, state->root);

      return source ? std::expected<std::shared_ptr<ByteDocumentSource>, DocumentError>{source->source()}
                    : std::unexpected(source.error());
    };
    auto source = create();

    if (!source) {
      reject(source.error());
      return;
    }

    if (!*source) {
      reject(failure(SourceError::INVALID_REPLY));
      return;
    }

    const auto capabilities = (*source)->capabilities();

    if (!capabilities.immutable || !capabilities.seekable || !capabilities.readSessions ||
        !capabilities.independentReadSessions) {
      reject(failure(SourceError::UNSUPPORTED));
      return;
    }

    ui.source = std::move(*source);
  }

  if (!ui.lease.id().value) {
    const auto epoch = storage->changeEpoch();
    auto lease = storage->registerSlot();

    if (!lease) {
      reject(failure(backgroundFailure(lease.error())));
      ui.storageBlocked = lease.error() == BackgroundError::WOULD_BLOCK;
      ui.storageEpoch = epoch;
      return;
    }

    ui.lease = std::move(*lease);
  }

  auto credit = state->root->reserve({JOB_BYTES, 0, 0, 0});

  if (!credit) {
    reject(failure(credit.error()));
    return;
  }

  if (!ui.latest)
    ui.latest = std::make_unique<BackgroundLatest>(executor);

  auto job = std::make_unique<GroupBuildJob>(std::move(*credit), state, index, entry.generation, ui.source,
                                             entry.profile, entry.descriptor->extent(), state->options, *storage,
                                             ui.lease.id(), entry.transcript);
  const auto admitted = ui.latest->replace(std::move(job));

  ui.attempted = true;

  if (!admitted) {
    reject(failure(backgroundFailure(admitted.error())));
    return;
  }

  entry.storage = storage;
  entry.slot = ui.lease.id();
  entry.phase = EntryPhase::IN_FLIGHT;
  state->updateRefining();
}
} // namespace

CodeGroupSyntaxCache::CodeGroupSyntaxCache(std::shared_ptr<CodeGroupSyntaxState> state) noexcept
    : state_(std::move(state)) {
}

CodeGroupSyntaxCache::~CodeGroupSyntaxCache() {
  cancel();
}

std::expected<void, SourceError> CodeGroupSyntaxCache::setSourceFactory(SourceFactory factory, void *context) noexcept {
  if (state_->closed)
    return std::unexpected(SourceError::CLOSED);

  if (std::this_thread::get_id() != state_->owner)
    return std::unexpected(SourceError::WRONG_THREAD);

  std::unique_lock lock(state_->mutex, std::try_to_lock);

  if (!lock)
    return std::unexpected(SourceError::WOULD_BLOCK);

  if (state_->executor || std::ranges::any_of(state_->entries, [](const auto &entry) {
        return entry.descriptor.has_value();
      }))
    return std::unexpected(SourceError::INVALID_ARGUMENT);

  state_->sourceFactory = factory;
  state_->factoryContext = context;

  return {};
}

std::expected<std::shared_ptr<CodeGroupSyntaxCache>, SourceError>
CodeGroupSyntaxCache::create(std::shared_ptr<SourceBudget> budget, CodeGroupSyntaxOptions options) {
  if (!budget || !options.lexerBytes || !options.previewLexerBytes || !options.scratchBytes || !options.previewBytes ||
      options.previewBytes > MAX_FRAGMENT_BYTES ||
      options.lexerBytes > std::numeric_limits<std::size_t>::max() - SOURCE_EXTRA_BYTES)
    return std::unexpected(SourceError::INVALID_ARGUMENT);

  auto credit = budget->reserve({CACHE_BYTES, 0, 0, 1});

  if (!credit)
    return std::unexpected(credit.error());

  try {
    static_assert(sizeof(CodeGroupSyntaxState) < CACHE_BYTES / 2);

    auto state = std::make_shared<CodeGroupSyntaxState>(std::move(*credit), std::move(budget), options);

    return std::shared_ptr<CodeGroupSyntaxCache>(new CodeGroupSyntaxCache(std::move(state)));
  } catch (const std::bad_alloc &) {
    return std::unexpected(SourceError::NO_MEMORY);
  }
}

std::expected<CodeGroupSyntaxProjection, SourceError>
CodeGroupSyntaxCache::project(std::shared_ptr<const Document> book, std::size_t block, std::uint64_t paragraphOffset,
                              std::string_view bytes, std::span<CodeSyntaxRun> output, std::stop_token stop,
                              std::optional<std::uint64_t> projectionBegin) {
  if (state_->closed)
    return std::unexpected(SourceError::CLOSED);

  if (std::this_thread::get_id() == state_->owner)
    return std::unexpected(SourceError::WRONG_THREAD);

  if (stop.stop_requested())
    return std::unexpected(SourceError::CANCELLED);

  if (!book || block >= book->blocks.size() || (!bytes.empty() && output.empty()))
    return std::unexpected(SourceError::INVALID_ARGUMENT);

  if (bytes.size() > state_->options.previewBytes)
    return std::unexpected(SourceError::PAGE_TOO_LARGE);

  if (bytes.size() > std::numeric_limits<std::uint64_t>::max() - paragraphOffset)
    return std::unexpected(SourceError::POSITION_EXHAUSTED);

  const auto end = paragraphOffset + bytes.size();
  const auto begin = projectionBegin.value_or(paragraphOffset);
  const auto *paragraph = std::get_if<Paragraph>(&book->blocks[block]);

  if (!paragraph || begin < paragraphOffset || begin > end || !staticProfile(paragraph->codeProfile))
    return std::unexpected(SourceError::INVALID_ARGUMENT);

  const auto matched = matchesParagraph(*paragraph, paragraphOffset, bytes, stop);

  if (!matched)
    return std::unexpected(matched.error());

  if (bytes.empty() || begin == end)
    return CodeGroupSyntaxProjection{{0, end, true}, DocumentSyntaxAccuracy::NONE};

  try {
    auto requested = requestEntry(*state_, book, block, paragraph->codeProfile, stop);

    if (!requested)
      return std::unexpected(requested.error());

    const auto borrow = std::move(*requested);

    if (borrow && borrow->ready && borrow->storage &&
        (!borrow->projectionBlocked || borrow->storage->changeEpoch() != borrow->projectionEpoch)) {
      const auto groupStart = borrow->descriptor.offset(*book, block, paragraphOffset, stop);

      if (!groupStart)
        return std::unexpected(groupStart.error());

      if (*groupStart > borrow->descriptor.extent() || bytes.size() > borrow->descriptor.extent() - *groupStart)
        return std::unexpected(SourceError::INVALID_ARGUMENT);

      const auto rawBegin = *groupStart + (begin - paragraphOffset);
      const auto rawEnd = *groupStart + bytes.size();
      const auto beforeEpoch = borrow->storage->changeEpoch();
      bool entered = false;
      std::optional<CodeSyntaxFailure> error;
      CodeSyntaxProjection projection;
      const auto read = borrow->storage->withRead(
        borrow->slot, [&](const WorkerStorageValue &value) -> std::expected<void, BackgroundError> {
          entered = true;

          if (borrow->transcript) {
            const auto &artifact = static_cast<const TranscriptArtifact &>(value);

            if (artifact.metadata().byteExtent != borrow->descriptor.extent()) {
              error = failure(SourceError::REVISION_CHANGED);
              return std::unexpected(BackgroundError::CALLBACK_FAILED);
            }

            const auto result = artifact.project(rawBegin, rawEnd, output, stop);

            if (!result) {
              error = result.error();
              return std::unexpected(BackgroundError::CALLBACK_FAILED);
            }

            projection = *result;
            return {};
          }

          const auto &artifact = static_cast<const CodeSyntaxDocument &>(value);

          if (&artifact.language() != paragraph->codeProfile ||
              artifact.metadata().byteExtent != borrow->descriptor.extent()) {
            error = failure(SourceError::REVISION_CHANGED);
            return std::unexpected(BackgroundError::CALLBACK_FAILED);
          }

          const auto result = artifact.project(rawBegin, rawEnd, output, stop);

          if (!result) {
            error = result.error();
            return std::unexpected(BackgroundError::CALLBACK_FAILED);
          }

          projection = *result;
          return {};
        });

      if (read) {
        if (projection.produced > output.size() || projection.nextSourceOffset < rawBegin ||
            projection.nextSourceOffset > rawEnd || (projection.complete && projection.nextSourceOffset != rawEnd) ||
            (!projection.complete && projection.nextSourceOffset == rawBegin))
          return std::unexpected(SourceError::INVALID_REPLY);

        std::size_t produced{};

        for (std::size_t index = 0; index < projection.produced; ++index) {
          const auto &run = output[index];

          if (run.sourceLength > std::numeric_limits<std::uint64_t>::max() - run.sourceOffset)
            return std::unexpected(SourceError::INVALID_REPLY);

          const auto first = std::max(rawBegin, run.sourceOffset);
          const auto last = std::min(rawEnd, run.sourceOffset + run.sourceLength);

          if (first < last)
            output[produced++] = {paragraphOffset + (first - *groupStart), last - first, run.role};
        }

        if (state_->closed || stop.stop_requested())
          return std::unexpected(state_->closed ? SourceError::CLOSED : SourceError::CANCELLED);

        return CodeGroupSyntaxProjection{
          {produced, paragraphOffset + (projection.nextSourceOffset - *groupStart), projection.complete},
          DocumentSyntaxAccuracy::EXACT};
      }

      if (!error)
        error = failure(backgroundFailure(read.error()));

      if (error->source.code == SourceError::WRONG_THREAD)
        return std::unexpected(SourceError::WRONG_THREAD);

      recordExactFailure(*state_, *borrow, *error, entered, beforeEpoch,
                         !entered && read.error() == BackgroundError::WOULD_BLOCK);

      if (stop.stop_requested())
        return std::unexpected(SourceError::CANCELLED);
    }

    if (borrow && borrow->transcript) {
      const auto policy = transcriptPolicy(borrow->descriptor.extent(), state_->options.previewLexerBytes);

      if (!policy) {
        recordFailure(*state_, failure(policy.error()));
        return std::unexpected(policy.error());
      }

      const auto groupStart = borrow->descriptor.offset(*book, block, paragraphOffset, stop);

      if (!groupStart)
        return std::unexpected(groupStart.error());

      const auto text = groupText(*book, borrow->descriptor, state_->root, TRANSCRIPT_BYTES, stop);

      if (!text)
        return std::unexpected(text.error());

      const auto resource = ModelResource::create();

      if (!resource)
        return std::unexpected(resource.error());

      const CodeAnnotationContext context{*resource, resource->identity, 1, borrow->descriptor.firstBlock() + 1};
      const auto annotations =
        annotateCodeRegion(text->text, paragraph->codeProfile->name, context, state_->root, policy->annotations, stop);

      if (!annotations) {
        recordFailure(*state_, failure(annotations.error()));
        return std::unexpected(annotations.error());
      }

      const auto projected = projectTranscript(**annotations, *groupStart + (begin - paragraphOffset),
                                               *groupStart + bytes.size(), output, stop);

      if (!projected) {
        std::fill(output.begin(), output.end(), CodeSyntaxRun{});
        recordFailure(*state_, failure(projected.error()));
        return std::unexpected(projected.error());
      }

      for (auto &run : output.first(projected->produced))
        run.sourceOffset = paragraphOffset + (run.sourceOffset - *groupStart);

      if (state_->closed || stop.stop_requested()) {
        std::fill(output.begin(), output.end(), CodeSyntaxRun{});
        return std::unexpected(state_->closed ? SourceError::CLOSED : SourceError::CANCELLED);
      }

      {
        std::unique_lock lock(state_->mutex, std::try_to_lock);

        if (lock && state_->entries[borrow->index].generation == borrow->generation &&
            !state_->entries[borrow->index].previewAvailable) {
          state_->entries[borrow->index].previewAvailable = true;
          state_->changed();
        }
      }

      return CodeGroupSyntaxProjection{
        {projected->produced, paragraphOffset + (projected->nextSourceOffset - *groupStart), projected->complete},
        DocumentSyntaxAccuracy::PREVIEW};
    }

    const auto projected = preview(*state_, paragraph->codeProfile, paragraphOffset, bytes, output, begin, stop);

    if (!projected) {
      recordFailure(*state_, projected.error());
      return std::unexpected(projected.error().source.code);
    }

    if (state_->closed || stop.stop_requested())
      return std::unexpected(state_->closed ? SourceError::CLOSED : SourceError::CANCELLED);

    if (projected->produced > output.size() || projected->nextSourceOffset < begin ||
        projected->nextSourceOffset > end || (projected->complete && projected->nextSourceOffset != end) ||
        (!projected->complete && projected->nextSourceOffset == begin))
      return std::unexpected(SourceError::INVALID_REPLY);

    std::size_t produced{};

    for (std::size_t index = 0; index < projected->produced; ++index) {
      const auto &run = output[index];

      if (run.sourceLength > std::numeric_limits<std::uint64_t>::max() - run.sourceOffset)
        return std::unexpected(SourceError::INVALID_REPLY);

      const auto first = std::max(begin, run.sourceOffset);
      const auto last = std::min(end, run.sourceOffset + run.sourceLength);

      if (first < last)
        output[produced++] = {first, last - first, run.role};
    }

    if (borrow) {
      std::unique_lock lock(state_->mutex, std::try_to_lock);

      if (lock && state_->entries[borrow->index].generation == borrow->generation &&
          !state_->entries[borrow->index].previewAvailable) {
        state_->entries[borrow->index].previewAvailable = true;
        state_->changed();
      }
    }

    return CodeGroupSyntaxProjection{{produced, projected->nextSourceOffset, projected->complete},
                                     DocumentSyntaxAccuracy::PREVIEW};
  } catch (const std::bad_alloc &) {
    recordFailure(*state_, failure(SourceError::NO_MEMORY));
    return std::unexpected(SourceError::NO_MEMORY);
  } catch (...) {
    recordFailure(*state_, failure(SourceError::CALLBACK_FAILED));
    return std::unexpected(SourceError::CALLBACK_FAILED);
  }
}

void CodeGroupSyntaxCache::service(BackgroundExecutor &executor) noexcept {
  if (state_->closed || std::this_thread::get_id() != state_->owner)
    return;

  try {
    if (state_->executor != &executor) {
      std::unique_lock lock(state_->mutex, std::try_to_lock);

      if (!lock)
        return;

      for (std::size_t index = 0; index < ENTRY_COUNT; ++index) {
        auto &entry = state_->entries[index];

        state_->ui[index].retire();
        state_->ui[index].latest.reset();

        if (entry.descriptor) {
          if (entry.generation == std::numeric_limits<std::uint64_t>::max()) {
            state_->lastFailure = failure(SourceError::IDENTITY_EXHAUSTED);
            entry.phase = EntryPhase::FAILED;
          } else {
            ++entry.generation;

            // An executor attachment changes admission availability, not the
            // immutable finite-adapter limit. Do not queue an impossible job.
            if (entry.transcript && entry.descriptor->extent() > TRANSCRIPT_BYTES) {
              entry.phase = EntryPhase::FAILED;
              state_->lastFailure = failure(SourceError::PAGE_TOO_LARGE);
            } else {
              entry.phase = EntryPhase::PENDING;
            }
          }

          entry.storage = nullptr;
          entry.slot = {};
          entry.completion.reset();
          entry.projectionBlocked = false;
        }
      }

      state_->executor = &executor;
      state_->updateRefining();
    }

    for (std::size_t index = 0; index < ENTRY_COUNT; ++index) {
      const auto reject = [&](SourceError code) {
        if (state_->ui[index].latest)
          state_->ui[index].latest->cancel();

        std::unique_lock lock(state_->mutex, std::try_to_lock);

        if (lock) {
          state_->lastFailure = failure(code);
          state_->entries[index].phase = EntryPhase::FAILED;
          state_->ui[index].attempted = true;
          state_->updateRefining();
          state_->changed();
        }
      };

      try {
        serviceSlot(state_, index, executor);
      } catch (const std::bad_alloc &) {
        reject(SourceError::NO_MEMORY);
      } catch (...) {
        reject(SourceError::CALLBACK_FAILED);
      }
    }
  } catch (const std::bad_alloc &) {
    recordFailure(*state_, failure(SourceError::NO_MEMORY));
  } catch (...) {
    recordFailure(*state_, failure(SourceError::CALLBACK_FAILED));
  }
}

std::uint64_t CodeGroupSyntaxCache::epoch() const noexcept {
  return state_->epoch.load(std::memory_order_acquire);
}

CodeGroupSyntaxStatus CodeGroupSyntaxCache::status() const noexcept {
  CodeGroupSyntaxStatus result;

  result.refining = state_->refining;
  std::unique_lock lock(state_->mutex, std::try_to_lock);

  if (lock)
    result.failure = state_->lastFailure;

  return result;
}

void CodeGroupSyntaxCache::cancel() noexcept {
  if (state_->closed.exchange(true))
    return;

  // Only UI-owned light slots are touched. Worker-visible descriptors remain
  // immutable under their mutex, and jobs retain merely a weak state handle.
  for (auto &slot : state_->ui)
    slot.retire();

  state_->refining = false;
  state_->changed();
}
} // namespace reader::detail
