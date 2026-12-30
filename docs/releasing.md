# Reader continuous integration and release

The downloaded-book UI smoke uses each existing binary and retains its own report; it does not add a build.

The release UI gate also checks document headings, filename/path scrolling and the VT wide-cell observer on each built configuration.


Reader uses the `Documentation` workflow for Markdown/documentation-only changes;
it checks local file links without compiling C++. PRs affecting other inputs run
`Reader native CI`: Windows x64 (MSVC) and Linux x64 (Ubuntu 24.04, GCC 14),
Release builds against the SHA-256-pinned Portals 0.16.0 release SDK and the
settings/keymaps/themes/OPDS UI smokes. Known keymap/preferences-only changes build
Reader and five focused test targets; all other code/build changes, including
shared UI and page viewport changes, run the full CTest suite. Two build threads are used per job. A merge to `main` repeats
the applicable selected workflow. No WASM build is part of Reader CI.

A manually dispatched `Release qualification` workflow performs four independent
Windows/Linux Debug/Release builds and CTest at an existing tag that is already an
ancestor of `origin/main`. The tag version must equal `project(Reader VERSION ...)`.
Release builds use the installed package SDK. Debug builds use the verified 0.16.0
source archive in SOURCE mode, so Debug never links the Release SDK/CRT. Portals'
tests, examples, docs and tools remain disabled. The release job also runs the
existing settings/keymaps/UX/OPDS, PDF/DjVu/comic and native Markdown graphics UI
scenarios. Native math and diagrams are enabled in both CI and release profiles;
source-build defaults remain OFF. Release qualification also runs the native CI
helper checks and the themes UI scenario. For an unprotected release merge at the
same commit, the duplicate push-triggered native CI may be cancelled before its
build once this qualification run has been dispatched successfully; documentation
checks remain separate. Do not cancel required branch checks or qualification
jobs. Record the superseded run and replacement qualification together.
Release packages retain the drawing component
notices and record the enabled features. Windows graphical
smokes require a modern SIXEL-capable ConPTY; an inbox runtime that filters SIXEL
is not an equivalent pass. A separate reference-terminal pixel gate replays the
retained Windows Release output in real xterm on Xvfb. It checks light/dark/AUTO
backgrounds through narrow, scroll and resize frames; it does not qualify
Windows Terminal-specific behavior. Windows binaries use the static MSVC runtime (`/MT`); Linux packages
are built on Ubuntu 24.04 and require a compatible x64 runtime environment.

For the 0.14.1 release, after all requested changes have merged and the
release notes are reviewed, create a matching immutable tag on that commit. Then:

```powershell
git tag -a v0.14.1 -m "Reader v0.14.1"
git push origin v0.14.1
gh workflow run release.yml --ref main -f tag=v0.14.1
gh run list --workflow release.yml --limit 5
```

After all four configurations and the reference-terminal pixel gate pass, the
workflow verifies the downloaded artifact hashes and creates a GitHub Release draft; it does not publish the draft.
For the normal path, wait for the particular run to succeed. If a harness-only
failure occurs, use the strict retained-artifact recovery procedure below.
Download the successful Release jobs' `reader-windows` and
`reader-linux` artifacts, validate both SHA256SUMS independently and inspect
`build-provenance.json` inside each archive. The artifacts are portable Release
packages with PDFium, original sample, Reader/third-party licenses and notices.
The SDK fetch receipt records every installed file hash; the packager checks it
and the CMakeCache SDK/source paths, then verifies each required license inside
the actual archive against `required-notices.json`. The complete pinned miniz C
sources are included under `licenses/miniz-source` to preserve their per-file
notices, including the additional miniz_zip copyright.
The workflow tests `--help` and `--inspect` from a freshly unpacked archive with
an isolated state directory. The pixel gate verifies that the captured executable,
retained Release executable and packaged Windows executable have the same SHA-256;
then it checks actual xterm framebuffer pixels rather than reconstructed text.
See [virtual-terminal verification](virtual-terminal.md) for scope and limitations.
Windows Terminal-specific compatibility checks remain separate when that host
changes; this release does not require a second manual replay of the same fixture.
Validate the Linux binary on the intended Linux environment.
Do not treat a workflow configuration or uploaded artifact as a successful run.

Edit the draft to add reviewed release notes. The workflow attaches both verified
archives and a combined `SHA256SUMS`; inspect the draft assets and tag, then
publish the draft with GitHub CLI. Never overwrite an existing tag or
claim a release until the published page and asset hashes have been checked.

The helper commands and side effects are documented by their `--help` flags.
They pin the official Portals SDK archive SHA-256 and source commit; changing the
SDK requires updating these values and requalifying both configurations. Record
an actual passing run ID, source commit, version, toolchain and package hashes
with the release. Source revision, SDK and runtime versions must stay coherent.

## Retained-artifact recovery

A failed qualification run remains failed. If only the test harness or runner
failed, preserve successful configuration results and the exact Release packages.
A separate successful server recovery or UI continuation may supply only the
missing gates; do not rebuild already qualified Release packages. Record the
original run and each recovery, source tag/commit, test harness revisions and
binary SHA-256 separately. Product changes require a new version/tag and full
qualification; test-only recovery must not change product or dependency inputs.

The retained Debug UI continuation verifies the producer runs, artifact identity,
executable hash, source tag, prior full CTest and completed UI summaries before
running the missing UX/PDF/DjVu/comic/two-page scenarios on that same executable.
Its test overlay is restricted to reviewed workflow, release-guide and smoke-test
paths. Publication requires independent review of complete successful coverage
for all four configurations and verified packages, plus the same reference-terminal
pixel gate on the retained Release output. A local diagnostic pass alone cannot replace a server gate.

## Harness-only qualification corrections

The release tag identifies product source. The dispatch commit identifies the
qualification workflow and test harness. When they differ, admission requires
both commits to be on `main`, the product commit to precede the harness, and all
differences to be limited to the release/continuation workflows, the comic palette smoke and its two
contract-test files, the deterministic settings-smoke contract fixture, the isolated host scene fixture, the three canonical-path storage fixtures, the reviewed packaging helper and its focused tests, and this
release guide in English/Russian. CMake, dependency pins and product changes are
rejected before compilation. The allowlisted workflow/test/packaging files are
restored from the exact dispatch commit and checked against their Git blob identities; source/harness identities are retained
with each configuration. This uses the immutable dispatch commit described in
[GitHub's workflow_dispatch reference](https://docs.github.com/en/actions/reference/workflows-and-actions/events-that-trigger-workflows#workflow_dispatch).

Run `python tests/comic_palette_contract_tests.py` and
`python tests/release_harness_contract_tests.py` for the focused offline contracts.
The latter executes the actual admission block in disposable Git repositories;
it requires Bash (Git for Windows on Windows), and performs no build or network
request. The full comic smoke must then pass on an existing Reader binary.

Release archives are packaged and uploaded immediately after successful build and
CTest, before subsequent UI checks. The draft still waits for every native job,
including all UI/native graphics checks. Early upload does not qualify a release;
it preserves the exact archives for a reviewed harness-only continuation.
After a successful build, raw executables, DLLs and the unchanged CMake cache
are retained even if CTest fails. The snapshot records the actual CTest outcome
and whether its log exists, with source/harness identities and per-file hashes.
Packaging, UI, graphics and draft publication still require all their successful gates. Release
snapshots additionally contain the verified SDK and only the notice/source files
read by the packager from its four dependencies, without Git metadata or object files. These inputs are not qualified UI
results. Identity, gate outcomes and available UI evidence are uploaded even on
failure. The original cache retains absolute paths; a recovery must verify those
paths rather than assume that the snapshot relocates a build. If a prior failed
job retained no executable/archive, a fresh build is necessary; it cannot
be reconstructed from a log or represented as reuse.

The pinned Portals SDK may import `portals::drawing` through its main package
without a separate `PortalsDrawing_DIR` cache entry. Packaging accepts this only
after verifying the complete SDK receipt/inventory and the same-prefix automatic
export relationship. An explicitly mismatched drawing package remains an error.
Comic scroll assertions inspect painted page colors rather than the first color
plane, so background/padding cannot masquerade as a page-position failure.

### Reader 0.5.0 retained Windows Debug continuation

`release-ui-continuation.yml` is a fixed continuation of qualification run
`51210862231`: it requires the three other native profiles to have succeeded,
checks the exact retained Windows Debug executable and every snapshot file hash,
verifies 75 prior CTest passes and the completed settings/keymaps/themes/UX/PDF/DjVu
summaries, and runs only the missing comic/two-page/native-graphics scenarios.
It has no build or packaging step. The product tag stays `v0.5.0`; the producer
and continuation harness identities are recorded separately. The original run
remains failed. A release draft may be assembled from the retained Release
archives after this continuation succeeds. Publication still requires the separate
physical terminal check; include both evidence runs with the release.

Comic raster predicates wait for the committed visual endpoint within the same
8-second wait: a page caption and any new raster can precede deferred bottom
placement. Normal fit-width setup observes its red top before distance checks;
intentional input bursts during preparation remain unchanged. VT/SIXEL traces
are retained on wait failure too.

A test-only settings fixture correction may adapt its fake session to the existing
observer API. The exact fixture path is admitted and overlaid with its Git blob
identity; product UI, CMake and SDK pins remain rejected. Existing negative palette
assertions and all four configuration gates remain required.

### Reader 0.6.1 isolated Windows Debug recovery

`release-061-debug-recovery.yml` is fixed to the existing 0.6.1 source tag and
the failed qualification producer. It requires successful Windows/Linux Release
and Linux Debug profiles, verified producer identity and all 80 prior CTest
results, with only the known library-service deadline failure. The original run
remains failed. No library implementation, test source or deadline is overlaid.

The recovery builds only Windows Debug with the same source SDK and /MTd profile.
It runs the same 80 tests sequentially to isolate filesystem-heavy catalogue
checks, then all existing UI/native-graphics scenarios. Debug binaries and their
hashes are uploaded before CTest. A new failure therefore retains diagnostic
inputs. Release archives from the producer are reused without rebuilding or
repackaging. Publication requires a reviewed combined ledger of those three
profiles, this recovery and the physical Release-package check. A duplicate
non-required main-push native CI may be cancelled before compilation after this
bounded recovery has been dispatched; documentation checks remain active.

The ordinary release workflow uses this same sequential CTest schedule for
Windows Debug; other profiles retain two test jobs, and all configurations
retain two build jobs. Per-test deadlines and the catalogue workload are unchanged.

### Reader 0.6.1 retained Debug graphics continuation

If the fixed Debug recovery passes build, all 80 CTest and every ordinary UI
scenario but fails only the graphics fixture's End/Home observation, use
`release-061-graphics-continuation.yml`. It validates that exact recovery,
its source tag, retained executable hash, complete test/UI evidence and the
original three-profile producer coverage. Only reviewed test/workflow/guide
changes are admitted. The graphics fixture observes the actual canonical
last/first block before sending the next navigation or resize input.

The continuation runs the full native-graphics smoke on the same retained
Debug executable in both themes and wide/narrow terminals. It does not invoke
CMake, compile, repeat CTest or repeat the already successful ordinary UI suite.
Keep both failed runs, the successful continuation and their harness identities
in the release ledger. Release archives and the physical package check are reused.

### Reader 0.8.0 host-fixture qualification correction

The first 0.8.0 qualification failed in `reader.portals_host`: its isolated
`SceneFixture` did not install the mandatory file-mutation dispatch callback.
The harness correction installs a no-op only in that fixture; production code
and existing assertions remain unchanged. The exact `tests/portals_host_tests.cpp`
path is admitted and restored from the immutable dispatch commit, with its Git
blob recorded alongside the other overlay inputs. Product paths and SDK pins
remain rejected. The v0.8.0 product tag is unchanged.

That original workflow retained binaries only after a successful full CTest,
so the failed configurations have logs but no executable/archive to reuse. They
require a fresh qualified build; logs cannot reconstruct a missing binary.
The corrected workflow retains raw successful-build inputs after failed CTest
without labelling them qualified. The offline contracts execute successful,
failed, missing-log and failed-build cases; no required test or deadline is removed.

The same first qualification exposed Windows TEMP short-name aliases in the
library, library-service and position fixtures. They now canonicalize their
newly created roots, matching the registered locations returned by LibraryStore.
Exact stored-path and legacy-registration assertions remain unchanged, including
negative ownership/version/alias cases. Only `tests/library_tests.cpp`,
`tests/library_service_tests.cpp` and `tests/position_tests.cpp` are additionally
admitted and overlaid with recorded Git blobs. Local qualification repeats the
four affected targets with normal and genuine 8.3 TEMP spellings before dispatch;
this does not modify product paths, weaken validation or require a new product tag.

Reader 0.8.0 remained unpublished. The confirmed Portals startup stack overflow required a new dependency pin and product tag; Reader 0.8.1 uses the published, verified Portals 0.14.2 SDK and its own qualification run.

## Reader 0.9.0 unpublished qualification

All four configurations built and passed CTest, but UI qualification caught a lost chapter-selection request. Reader 0.9.0 was not published; its immutable tag and failed qualification remain as evidence. The product correction requires a new Reader 0.9.1 build and qualification. The verified Portals 0.15.0 SDK remains unchanged.

## Reader 0.9.1 retained graphics qualification

`release-091-graphics-continuation.yml` is a fixed continuation of original
qualification run `52181273272`, attempt 1, for the unchanged `v0.9.1` source
`6cb02b274556c55ca9814df4142b8c0c90c11d01`. The original run must have passed
build, all 83 CTest cases and every ordinary UI/paged-reader scenario in all
four Windows/Linux Release/Debug configurations. Its only native failures must
be the justified-prose readiness observation in the graphics fixture. That
observation accepts interword whitespace; SIXEL, source, palette and geometry
checks remain required.

Admission pins the original artifact IDs/digests, retained identity/file hashes,
CTest logs, successful UI summaries and failed graphics summaries. The tag must
still identify the original source, which must be an ancestor of the dispatched
harness on main. Only this continuation workflow, its policy/contracts, the two
native-graphics test files and these two release guides may differ. Each restored
overlay file is checked against its dispatch Git blob and recorded separately
from the product source and original harness.

The continuation runs the full graphics suite on the same four retained
executables, then verifies all retained bytes again. It does not build, repeat
CTest or rerun the already successful UI suite. After all four graphics gates
succeed, the real xterm/Xvfb framebuffer gate checks 21 frames from newly captured
Windows Release VT output, tied to the original executable and portable archive.
The final job verifies and attaches the original two Release archives and their
unchanged checksums to a **draft**. It never repackages or publishes the release.

Keep the failed original run and the successful continuation as separate evidence;
the latter supplies only missing graphics, reference-terminal pixels and draft
creation. Independent admission review is required before dispatch and publication.
Only after the continuation has actually been dispatched may redundant ordinary
main native CI for that same harness be cancelled. Required PR checks must finish.
The same workflow exposes a separate pull-request job that runs only observer and
admission Python contracts for these seven paths; qualification and draft jobs
are dispatch-only. For this narrowly reviewed post-tag harness correction, an
optional duplicate PR native build may be cancelled before compilation only after
checking that production source, CMake and dependency pins are unchanged and that
it is not a required check. Relevant contracts and documentation CI must pass
before merge. Any source/build/pin change requires normal full CI. The separate
main-CI cancellation boundary above still requires an actual continuation dispatch.

## Reader 0.10.0 retained Debug qualification

The producer's two Release profiles succeeded. Linux Debug linked Reader but
failed while copying shared PDFium notices; an isolated copy-only probe
reproduced a concurrent-copy failure, while serial controls passed. The runner's
exact filesystem error code was not retained. Windows Debug built and passed all
87 CTest and ten UI suites, then the two-page observer rejected an unchanged old
Settings frame before an already accepted Down key was rendered. The retained VT
contains the subsequent correct focus. The observer now waits for that progress
within its existing eight-second budget, without resending input.

`release-0100-debug-recovery.yml` is fixed to the immutable source and producer.
It checks tag/ancestry and a strict harness-only allowlist. Only Linux Debug is
rebuilt, with all 87 CTest and UI/native-graphics gates. Ninja's pool
`reader_release_link=1` serializes complete link edges and post-build copies;
compilation stays at two jobs. The three generated executable edges are checked
before compilation. Ordinary future release runs use the same link pool.

Windows Debug instead downloads its retained runtime and qualification records,
checks every snapshot hash, its complete CTest log and ten successful UI receipts,
and runs only the interrupted two-page suite and the missing native-graphics
suite on the same executable. No Windows build, CTest rerun or repeat of those
ten completed suites is part of the continuation. Cache source/CRT identities
are checked; relocation of a usable build tree is never assumed.

The pixel gate requires both replacements and verifies the producer's two
successful Release profiles and both specifically diagnosed Debug failures.
It replays original Windows Release output in xterm/Xvfb with the original
package/executable hashes. The producer and the first, pre-build guard rejection
remain failed; they are not relabelled successful. Release archives are never
rebuilt or repackaged. Verify the combined producer/retained/recovery/pixel ledger
before creating a draft from those archives and SHA256SUMS. Ordinary asset checks
before and after publication remain required. Duplicate non-required push CI may
be cancelled before compilation after the bounded recovery is dispatched;
documentation and qualification stay active.


## Reader 0.11.0 retained integration-test qualification

The original four-profile producer built Reader successfully and passed 86 of
87 CTest checks per profile. Its remaining test still classified a newly supported
Mermaid branch as unsupported source. The corrected test uses a genuinely
unsupported shared-child graph and adds positive adapter checks for a tree,
square root and matrix. No product, dependency, version or input limit changed.

`release-0110-test-recovery.yml` is fixed to that producer, immutable tag and
source. It verifies every retained file and the exact 86 passing tests plus the
known line-167 failure before accepting a profile. Its allowlist admits only
the test, recovery workflow/helpers and these guides. Negative admission tests
reject other failures and changes to production/CMake/dependency inputs.

The continuation builds only `reader_portals_document_tests` and its necessary
libraries, then runs only `reader.portals_document`. Release test builds reuse
the producer's verified SDK; Debug needs the same pinned source SDK for matching
CRT. The original Reader executable is never rebuilt. Its hash is checked
before and after the missing UI/native-graphics suites. Release archives are
packaged for the first time from the unchanged retained executable, cache, SDK
and notice inputs. The normal reference-terminal pixel gate and draft checks
remain required. Source, producer harness and recovery harness stay separate.

Preserve the failed producer and combine its 86 passes with the corrected test,
missing UI gates and pixel qualification; do not relabel the producer successful.
Only after the continuation is dispatched may its duplicate non-required push
native CI be cancelled before compilation. Do not rerun the original producer.

For later native-grammar changes, include `reader_portals_document_tests` in the
focused component qualification: it checks supported/fallback behavior at the
Reader-to-SDK boundary, which standalone engine tests cannot establish.


## Chemistry in 0.12.0

Official CI/release profiles enable `READER_ENABLE_NATIVE_CHEMISTRY`; source-build defaults remain OFF. Each of the four release binaries runs `chemistry_smoke.py`: both themes, 80/32 columns, scroll, source and resize, including `samples/chemistry.md`. Evidence is retained alongside other graphics checks. The packager records the feature in `build-provenance.json` and includes the original sample. Publication uses the same package built and checked by that release job.

The release graphics gate also runs `phenol_smoke.py` and `polyhydroxy_smoke.py` on each existing binary, retaining their evidence. `samples/phenol.md` and `samples/polyhydroxy.md` are included in the same portable packages.
