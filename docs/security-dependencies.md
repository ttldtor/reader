# Dependency inventory and published advisories

The source inventory in `tools/security/inventory.json` includes native libraries,
adapted code, embedded data, optional components and development dependencies.
It records the public identities used to query OSV. Metadata hashes are computed
from UTF-8 text with normalized LF endings, so Windows Git checkout conversion
does not invalidate the inventory.

| Developer command | Purpose and result |
| --- | --- |
| `python tools/security/dependencies.py --help` | Full English and Russian usage, defaults, limits, side effects and exit codes. No working inputs or network required. |
| `python tools/security/dependencies.py check` | Offline metadata and dependency coverage check. |
| `python tools/security/dependencies.py sbom --output NEW_FILE` | Offline CycloneDX 1.6 pre-build SBOM. The output must be new. |
| `python tools/security/dependencies.py audit --output NEW_FILE` | Query the public OSV service and retain a JSON report. Sends public commit hashes or Git repository/tag identities. |
| `python tools/security/test_dependencies.py` | Offline source-drift, pagination, failure and CLI contracts using temporary fixtures. |

The default source root is inferred from the script. `--root` overrides it.
`--inventory` selects a manifest relative to that root. The Python standard
library is sufficient. `audit` uses four concurrent queries, a 20-second request
timeout, at most three attempts per HTTP request and at most twenty pages per
component. Output files are never overwritten.

Exit codes are 0 for successful operation/help, 1 for advisory matches and 2 for
invalid arguments, metadata drift, filesystem errors or incomplete network
queries. A partial response, repeated pagination token or network failure cannot
produce a successful scan result. Withdrawn advisory records are ignored.

The workflow checks pull requests offline. It queries OSV on matching main
updates, weekly and through manual dispatch. The service receives no source
text, build artifacts, credentials or local paths. Actions use complete commit
identities, the checkout persists no credentials, and the workflow has only
read access to repository contents. Reports are retained for fourteen days.

## Coverage and updating dependencies

Every declaration of `FetchContent_Declare` in the configured CMake roots and
every immediate component directory in the configured vendor roots must have an
inventory entry. New declarations/directories fail validation until reviewed.
Changes to recorded metadata also fail validation. Review the new public
version, source URL, archive hash and selected build components before updating
the inventory's identity and normalized metadata SHA-256. A changed checksum
alone does not establish that the dependency selection was reviewed.

The SBOM declares incomplete composition. It covers the source selection before
configuration, including optional and development components, and does not
claim the contents or reachability of a particular shipped executable.
Record build options, SDK overrides, target OS and compiler/runtime provenance
with release evidence. Transitive identities without a separate revision remain
visible as advisory coverage gaps.

An advisory match requires maintainer triage against the selected source subset,
local adaptations and product configuration. The report retains identifiers,
aliases, summaries and references. No automatic dependency update or suppression
is performed. A no-match result only describes records returned by OSV for the
queried identities. OSV coverage, package metadata and upstream version mapping
are incomplete, so it cannot certify that a component is safe.

## Bundled source verification

`tools/security/bundled-sources.json` records the reviewed source snapshots
for five components. The offline check binds each query to its parent version
and OSV identity. When updating a parent, recheck these records before changing
the metadata hash. The SBOM exposes commit queries as `dependency:osv-commit`.

For Portals 0.16.0, compare all 128 entries per index against the
[WHATWG tables](https://github.com/whatwg/encoding/tree/2c3853e461afd718be198772170d024e427aee21)
and the three complete TTF hashes against the
[Noto snapshot](https://github.com/notofonts/noto-fonts/tree/ffebf8c1ee449e544955a7e813c54f9b73848eac).
These commits identify matching data. The original download revision of an
unpinned file cannot be inferred from identical bytes alone.

For PDFium 8244, use the parent commit's `third_party` metadata and review
the build list and local patches alongside the upstream OSV results.

- [Little CMS](https://pdfium.googlesource.com/pdfium/+/2be387ab2df44893ceeafda0a692c20c48bad941/third_party/lcms/README.pdfium)
  and [OpenJPEG](https://pdfium.googlesource.com/pdfium/+/2be387ab2df44893ceeafda0a692c20c48bad941/third_party/libopenjpeg/README.pdfium)
  have explicit upstream revisions. Both carry local modifications.
- [AGG 2.3](https://pdfium.googlesource.com/pdfium/+/2be387ab2df44893ceeafda0a692c20c48bad941/third_party/agg23/README.pdfium)
  is a static fork. Its directory tree hash identifies the retained source
  but cannot serve as an upstream commit query. Keep this gap visible.

### OpenJPEG in the native PDF adapter

The adapter links the static openjp2 codec at
[8314119](https://github.com/uclouvain/openjpeg/tree/8314119b067c0fc77834731168daaebd379fdb12).
This revision includes [the decoder fix](https://github.com/uclouvain/openjpeg/pull/1621)
and [the encoder fix](https://github.com/uclouvain/openjpeg/commit/839936aa33eb8899bbbd80fda02796bb65068951)
described below. The adapter only decodes in-memory codestreams.
It checks sample dimensions, precision and tile count before entering the codec.
OpenJPIP, applications and worker threads are disabled. The standalone PDF core
has no codec dependency. Upstream describes this repository as unmaintained.
Track this source separately from the copy in PDFium and review updates manually.
The sample limit does not bound all internal codec allocations.

### OpenJPEG 2.5.4 in PDFium 8244

The [PDFium build list](https://pdfium.googlesource.com/pdfium/+/2be387ab2df44893ceeafda0a692c20c48bad941/third_party/BUILD.gn)
selects the JPEG 2000 codec without OpenJPIP. CVE-2026-147812,
CVE-2026-157917 and CVE-2026-157918 concern the latter component.
The [import recipe](https://pdfium.googlesource.com/pdfium/+/2be387ab2df44893ceeafda0a692c20c48bad941/third_party/libopenjpeg/copy.bara.sky)
includes patches 0047 and 0050. Patch 0047 corresponds to
[upstream PR 1621](https://github.com/uclouvain/openjpeg/pull/1621)
for [OSV-2025-219](https://osv.dev/vulnerability/OSV-2025-219).
Patch 0050 matches the edits of the
[CVE-2026-6192 fix](https://github.com/uclouvain/openjpeg/commit/839936aa33eb8899bbbd80fda02796bb65068951).
Both added code blocks were checked against the imported source with
whitespace normalized. This assessment applies to the pinned source selection.
Keep all five upstream results visible and repeat the comparison on updates.

## Lexbor source selection

Reader pins Lexbor 2.7.0 at revision
`de30a79397f8db1c22bce2fd5a792d84fd065762` with a verified archive SHA-256.
Upstream lists 2.7.0 as the patched version for
[CVE-2026-29078](https://github.com/lexbor/lexbor/security/advisories/GHSA-mrwr-xh7f-96v3)
and [CVE-2026-29079](https://github.com/lexbor/lexbor/security/advisories/GHSA-mrpr-v36q-2vp8).
The static library remains enabled and upstream examples/tests remain disabled.
The exact upstream LICENSE and NOTICE bytes match the existing release-package
checksums. This dependency update addresses these two published advisory records.
It does not establish that all native parsing is safe.

## Reader binary and adapted components

Portals 0.16.0 metadata in `tools/security/portals-0.16.0.json` comes from the source
archive pinned by `tools/ci/fetch_portals.py`, verified with archive SHA-256
`e88fe44d104be372af8e91d1c44601bf86ce3f405ba26c4110b9c22d25c0d487`.
Update this snapshot from the exact selected SDK source when changing that pin.
The SDK's optional and development components remain included conservatively.

PDFium archive/runtime identities and binary notices come from
`licenses/pdfium-8244/manifest.json`. `tools/security/pdfium-8244-deps.json`
records public revision metadata from the pinned PDFium commit's DEPS file.
The Rust standard library is tracked by the toolchain commit recorded in both archives, without expanding individual crates from its aggregate notice.
Child components with retained notices and separate DEPS revisions are queried
by commit. Components stored within PDFium without a separate pin remain explicit
gaps. Disabled JavaScript/XFA does not imply that other native parsers are safe.
The upstream binary was not reproduced locally, and these metadata cannot prove
its complete link graph. Adapted MOBI, DjVu and CHM code is queried conservatively
using its upstream reference revision. Local changes can alter applicability.

Primary references are [OSV query and pagination](https://google.github.io/osv.dev/post-v1-query/)
and the [CycloneDX 1.6 JSON specification](https://cyclonedx.org/docs/1.6/json/).

## Русская справка

Реестр учитывает библиотеки, адаптированный код, данные и зависимости разработки.
Команда `check` проверяет метаданные и полноту покрытия `FetchContent`/vendor
без сети. Команда `sbom` создаёт предварительный состав CycloneDX 1.6, а `audit`
запрашивает опубликованные advisory по публичным ревизиям и тегам. Новые файлы
результатов обязательны, перезапись исключена. Изменение метаданных или появление
новой зависимости требует обновления реестра после проверки версии и источника.

Коды завершения — 0 для успеха и справки, 1 при совпадении advisory, 2 при ошибках
ввода, метаданных, сети или файловой системы. В запросы не входят исходники,
локальные пути, секреты и пользовательские документы. Для PR выполняются
автономные проверки без сети OSV, для main — проверка advisory, также еженедельно
и вручную. Полнота базы и транзитивных версий ограничена. Успешный запрос
без совпадений не доказывает отсутствие уязвимостей.

## Markdown and HTTP dependency changes

The built-in Markdown parser replaces MD4C 0.6.0. The dependency and its
[OSV-2022-126](https://osv.dev/vulnerability/OSV-2022-126) match leave the
inventory together. This does not resolve the historical ambiguity in the
upstream advisory. The new parser has its own compatibility and limit tests.
Its Unicode tables come from the Unicode 17.0.0 distribution. The inventory
identifies a matching upstream snapshot for both files.

| Input | SHA-256 |
| --- | --- |
| CaseFolding.txt | `ff8d8fefbf123574205085d6714c36149eb946d717a0c585c27f0f4ef58c4183` |
| UnicodeData.txt | `2e1efc1dcb59c575eedf5ccae60f95229f706ee6d031835247d843c11d96470c` |

OPDS no longer builds libcurl. The inventory covers the Boost archive and
the module revisions from the [release tree](https://github.com/boostorg/boost/tree/boost-1.93.0/libs)
for Asio, Beast, URL and their CMake include dependencies. This conservatively
includes headers available to the target even when no code is emitted.
Recheck the target include directories and upstream submodule revisions on
each update. Linux retains Mbed TLS. Windows system providers follow OS servicing.

### Boost advisory applicability

The Boost 1.93.0 archive query returns two matches. Keep both in the audit.

- [OSV-2024-112](https://osv.dev/vulnerability/OSV-2024-112) concerns the
  Graphviz reader in Boost.Graph. OPDS does not select Boost.Graph.
- [OSV-2024-914](https://osv.dev/vulnerability/OSV-2024-914) concerns
  `basic_regex_formatter`. A transitive include directory exposes Boost.Regex,
  but the transport does not call its replacement formatter. The Windows
  Release compiler dependency lists for the HTTP client, TCP transport and
  Schannel adapter contain no Boost.Graph or Boost.Regex headers.

These observations apply to the selected transport. Recheck module selection,
compiler dependencies and call sites after a source or dependency change.
The complete Boost archive contains additional libraries outside this build.
