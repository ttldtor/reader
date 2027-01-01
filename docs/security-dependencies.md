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

## MD4C advisory review, 2027-01-01

Reader pins MD4C 0.6.0, commit
7fc1815a5eeba2af7d6120a76202bf59f3b6e6e4, which is the latest published tag
observed during this review. Its archive SHA-256 and the retained MIT license
were checked against that exact upstream source archive. The license is now
included among the inventory metadata checks.

[OSV-2022-126](https://osv.dev/vulnerability/OSV-2022-126) lists v0.6.0 and an
introduced Git revision without a fixed boundary. The original
[OSS-Fuzz issue](https://issues.oss-fuzz.com/issues/42508248#comment6) is
marked Fixed (Verified) for a build range from December 2023 to January 2024.
The pinned tag [includes the upstream history through that interval](https://github.com/mity/md4c/compare/e25ea3d...7fc1815).
[All six published revisions of the OSV source](https://github.com/google/oss-fuzz-vulns/commits/main/vulns/md4c/OSV-2022-126.yaml)
through the [October 2026 update](https://github.com/google/oss-fuzz-vulns/blob/f67bc8b6e0a3c4239043b35f33c7941c37e4d722/vulns/md4c/OSV-2022-126.yaml)
lack a fixed boundary. Versions continued to be added after verification.
Queries for both the tag and the pinned commit return the same ID. These
are two views of one advisory. The affected version list alone cannot
establish that a regression occurred after the tracker verification.

Reader uses the native parser with tables enabled. Keep the current tag
and the visible audit result until the provider identifies a fixed revision
or corrects the range. On a metadata change, recheck both the commit and
the tag, compare the fixed revision with the selected source and run the
Markdown tests. A tracker status or successful compatibility run alone
cannot establish applicability to this build.
