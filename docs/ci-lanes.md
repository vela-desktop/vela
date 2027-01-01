# CI lanes: native and Qt

> **Status:** Implemented. Updated on 29 December 2026 for 0.3.0.
>
> **Remaining:** lowering the remaining Qt-lane Clazy and `qmllint`
> [ceilings](#ceilings), and a Memcheck harness for the wrapper-launched
> tests ([Stage 3](#stage-3-memcheck-per-lane)).

## Decision in one paragraph

The CPU checks in CI treat Vela's code as two families with different tools,
costs and failure profiles: **native** code (no Qt) and **Qt** code. A
script assigns every test and every first-party translation unit to one
lane, mechanically, by whether it is linked or compiled against Qt. Every
analyser then covers all the code of its lane. Before this plan, cppcheck and
clang-tidy read 20 of 353 C and C++ files, Clazy did not run, and qmllint
could not resolve most of Vela's own QML types. Findings that existed when an
analyser was extended are held to a per-check **ceiling** that can only come
down: a check with more findings than its ceiling fails CI. The ceiling holds a
count, not a list, so a change that fixes one finding of a check and adds
another passes; see [Ceilings](#ceilings). The aim is coverage and
attribution, not speed; see [Wall time](#wall-time).

## The lanes

Counts are at `889acefa`, from a full Debug build with the GPU test tools.

| Lane | Tests | Translation units |
|---|---:|---:|
| Native | 369 | 223 (177 C, 46 C++) |
| Qt | 80 | 132 (130 C++, 2 C also compiled natively) |
| Scripts | 11 | – |
| GPU (`gpu`, `rhi` labels; in no CPU lane) | 28 | – |

### Rule for tests

[`scripts/ci-lanes.py`](../scripts/ci-lanes.py) reads
`ctest --show-only=json-v1`. For each test, it looks at every command
argument that is an ELF file inside the build tree, wrappers included
(`dbus-run-session -- <test>`, `tests/audio/fixture.py -- <test>`). It
follows `DT_NEEDED` through the build tree's shared libraries.

- **GPU** groups tests with the `gpu`, `rhi` or `lavapipe` label. They
  depend on a working graphics driver. The full Arch build and the CPU
  coverage job install `vulkan-swrast` to run `compositor.lavapipe`.
  Only the `gpu` label counts toward hardware coverage. Driver-independent
  renderer tests stay in the native sanitizer and Memcheck lanes.
- **Qt**: one of those programs needs a `libQt6*` library.
- **Native**: there is such a program, and none needs Qt.
- **Scripts**: the test runs no program of the build tree.

The rule follows linkage, not directories: `vela-bluetooth-daemon-test` links
QtDBus and is in the Qt lane; the polkit agent's GoogleTest suite is native.
Labels written by hand would drift: 456 of the 488 tests have none. With the
rule, a new test lands in its lane when it is built.

### Rule for translation units

An entry of `compile_commands.json` is first-party when its file is in the
source tree, outside the build directory and not under `*_autogen`. It is
**Qt** when its include paths hold Qt 6's headers, and **native** otherwise.

`ci-lanes.py check BUILD` fails when a test is in no lane or in two, when a
lane is empty, or when the CPU lanes together do not hold exactly what
`ctest -LE "gpu|rhi|lavapipe"` selects. With `--sources` it also fails when a tracked
`.c` or `.cpp` file is missing from the compilation database, because an
analyser would then never see it.

Enable `VELA_BUILD_SECRETS` for the full source check. Static analysis and
sanitizer jobs include the prototype and its isolated CPU tests. Delivery
builds keep it off. Neither job needs a running password manager.

## Stage 1: sanitizers per lane (done)

On main (0.3.0), `asan-ubsan` builds `vela-cpu-tests` once. The target
includes the launchers' helpers, audio fixtures and applications checked
for private Qt imports. `ci-lanes.py check` rejects missing CPU commands,
undiscovered GoogleTest binaries and missing build-tree inputs. When adding
a fixture, declare its dependency and compare all three test lists against
a complete build with the same options.

[`sanitizer-tests.sh`](../scripts/ci/sanitizer-tests.sh) runs Scripts in
parallel with Native and Qt. Scripts uses a separate CTest root to avoid
concurrent writes to the same logs and cost data. Native and Qt run in
sequence, starting expensive cases early. All three produce JUnit reports
and each can fail the job. Build owns the packaging suite on PRs and
branch pushes. A manual sanitizer run includes `packaging-update` in
Scripts. It uses the same four-worker runner as Build. CTest gives it
600 seconds because the parallel suite alone took 153 seconds in CI
before adding the concurrent sanitizer load.

On a Ryzen 9 9950X with GCC 16.2.1, Ninja, Debug, ASan and UBSan, the full
build used 2.65 GB for 698 compilation commands. The CPU target used 2.55 GB
for 652 commands and 2.26 GB with `-gz=zstd` compressing debug information.
All three registered the same 450 Native, 107 Qt and 13 Scripts tests with
GPU tools disabled. These sizes exclude ccache.

Summed test times under ASan/UBSan, from the JUnit report of the `main`
push of `889acefa` (run 45840870212):

| Lane | Tests | Time |
|---|---:|---:|
| Native | 368 | 41 s |
| Qt | 80 | 474 s |
| Scripts | 10 | 60 s |

## Stage 2: every analyser over all of its lane (done)

[`scripts/static-analysis.sh`](../scripts/static-analysis.sh) runs one lane
over a Clang compilation database. In the Static Analysis workflow:

- Both lanes split clang-tidy across three runners (`--only clang-tidy
  --shard I/3`). Native shards generate protocol
  headers and embedded shaders with `bash scripts/ci/native-headers.sh BUILD`.
- Native cppcheck runs alongside those shards. Its full Clang build still
  checks every executable and the ELF-based test partition.
- Qt cppcheck and Clazy run together (`--only cppcheck-clazy`). A separate
  runner builds and checks every QML module (`--only qmllint`).
- `static-analysis` and `static-analysis-qt` collect their respective logs
  and compare the entire lane with its ceilings. Each clang-tidy log must
  match its assignment. The three assignments together must cover every
  file of the cppcheck runner's database exactly once. A failed job or a
  missing log fails the comparison. The native check retains the name required by
  the `Main protection` ruleset.

The [partitioner](../scripts/ci-tidy.py) replaces alphabetical round-robin.
It assigns the most expensive remaining file to the lightest shard. Ties
use the source path and shard number. New files get the upper quartile of
known costs in their lane. Only the current database determines membership.
Each worker on a runner takes the most expensive remaining file in its
shard. The script calls clang-tidy directly with the same checks and
compilation database because run-clang-tidy discards input order. On run
52530675774 the 158-second touch sequence test started about 87 seconds
into the analysis. Starting it first lets other files run alongside it.
To refresh [costs in tenths of a second](../scripts/ci-tidy-costs.json)
from a successful Static Analysis run, download into an empty directory.

```sh
gh run download RUN --pattern 'static-analysis-*-logs-*' --dir REPORTS
python3 scripts/ci-tidy.py update REPORTS
```

With estimates from run 52433516852, replaying the timings from main run
52425523652 reduced the largest sum of file times from 888 to 742 seconds
for native and from 1,267 to 1,014 for Qt. Files execute concurrently.
Use actual step durations to assess elapsed time.

On main (0.3.0), the shards check tracked sources with
`ci-lanes.py check BUILD --sources-only`. To reproduce Qt preparation:

```sh
cmake -S . -B build-analysis-qt -G Ninja -DCMAKE_BUILD_TYPE=Debug \
    -DCMAKE_C_COMPILER=clang -DCMAKE_CXX_COMPILER=clang++ \
    -DCMAKE_GLOBAL_AUTOGEN_TARGET=ON -DCMAKE_AUTOGEN_ORIGIN_DEPENDS=OFF \
    -DCMAKE_EXPORT_COMPILE_COMMANDS=ON
cmake --build build-analysis-qt --target autogen vela-capture-protocols vela-languages vela-theme-tokens
```

The global target generates moc output without first linking the applications.
The protocol target generates the capture headers needed by the Qt sources.
Build the language and theme registries directly so their headers are
available without linking the lock screen. Only the qmllint shard restores
the compiler cache and builds the dependencies of `all_qmllint`.
Keep normal build dependencies in the full Clang job. Verify changes to
generated headers with a clean Qt build
and compare the Qt compilation database and findings against a full build.

| Analyser | Native lane | Qt lane |
|---|---|---|
| Clang Static Analyzer, through clang-tidy | scan-build's default checkers, plus `bugprone-sizeof-expression` | the same, including `cplusplus.NewDeleteLeaks` |
| cppcheck (`--enable=warning`) | every translation unit | every translation unit, with `--library=qt` |
| Clazy (`level0`, `level1`) | – | every translation unit, without `connect-not-normalized` |
| qmllint (`all_qmllint`) | – | every QML module |

The exceptions, and why:

- **Qt ownership.** On main (0.3.0), the full Qt lane checks
  `cplusplus.NewDeleteLeaks`. The single exception in
  [dbuscall.h](../common/dbuscall.h) covers the return from the helper that
  parents its watcher to the receiver and schedules deletion on completion.
  [The test](../common/tests/dbuscall_test.cpp) checks that the watcher
  disappears after a reply while the receiver is alive, and immediately
  if the receiver is destroyed first.
- **Clazy's `connect-not-normalized`.** clang-format puts back the spaces in
  `SLOT(f(A, B))`, and Qt normalizes the signature when it connects.
- **Clazy and `-Werror`.** Clazy runs with `-Wno-error`. Its findings count
  against the ceilings like the other tools' findings. In a target built
  with `-Werror`, such as the fuzz replay targets, they would otherwise be
  errors, and the run would fail as if Clazy could not analyse the file.
- **cppcheck and system headers.** cppcheck reads each file with the
  definitions and project include paths of its compile command, but not
  system headers.
  [`scripts/cppcheck/vela.cfg`](../scripts/cppcheck/vela.cfg) spells out the
  system macros that change control flow: Wayland's list macros, Vulkan's
  calling-convention macros and Qt Test's checks. Without them, cppcheck
  reported 129 uninitialized variables in `wl_list_for_each` loops. In the
  Qt lane, the script passes Qt's moc revision; without it, 59 files that
  include their `.moc` stopped at an `#error` before analysis. cppcheck
  messages that mean a file was not analysed (`syntaxError`,
  `preprocessorErrorDirective`, `unknownMacro` and the internal errors)
  count wherever they point, generated files included.
- **Tests.** cppcheck's `assertWithSideEffect`, `assignmentInAssert` and
  `nullPointerOutOfMemory` are off under `tests/`: Vela's tests `#undef NDEBUG`
  so their asserts always run, and a test that cannot allocate may crash.

### What extending the analysers found

Fixed in this change:

- **The analyzer.** Two `getenv` calls for one value in `vela-testlock`.
  `unlinkat(-1, …)` in two failure-injection preloads. A test file stream
  that a failed `ASSERT` left open. A `CMSG_FIRSTHDR` result used unchecked.
  A fuzz replay reading a stream already at its end. A dead variable in the
  shell's caffeine command. A screen-sharing test that leaked its object on
  failure. Test fixtures with fields a real object always has.
  `alloc.h`'s helpers now say `returns_nonnull`.
- **cppcheck.** Tests that read `back()` of a possibly empty list, an array
  index that could be −1, two `realloc` calls that lost the block on failure,
  a pointer dereferenced before the test checked it, 32 struct members
  without initializers, and a class owning descriptors that could be copied.
- **Clazy, level 0 at zero.** 8 temporary `QRegularExpression`s, 10 copied
  key lists, 4 mixed iterators, 3 `<QtTest>` module includes, an empty
  `QStringLiteral`, and a lambda that captured a local by reference past its
  scope. From level 1: 4 connections without a context object, 5 properties
  without `NOTIFY` (one is now `CONSTANT`; the D-Bus ones are excluded inline,
  with the reason), and 3 range loops copying strings.
- **qmllint.** The QML modules did not pass qmllint the build directories of
  `Vela.Controls` and `Vela.Bluetooth.Ui`. With `IMPORT_PATH`, `[import]` went
  from 515 to 14 warnings, `[unresolved-type]` from 434 to 1, `[required]`
  from 233 to 0 and `[unqualified]` from 3,363 to 1,709. Each of those
  warnings had been a place where qmllint could check nothing.

### Rechecking the exceptions

The [#496 audit](https://github.com/vela-desktop/vela/issues/496) on
`94c3a439` supersedes the earlier Qt exclusion. Enabling only the leak
checker in a Debug build with clang-tidy 23.1.7 and Qt 6.12.1 gave 14
reports across 203 Qt translation units. Twelve pointed to the same
pending watcher. The other two were the service watcher parented to
`SleepGuard` and the translation callback retained by the application's
file watcher. The guard checks its parent relationship and the shell moves
a named callback into the watcher. Tests check both lifetimes through
destruction. With the full check set, the Qt lane has zero clang-tidy findings.

Removing the three renderer annotations and the capture test's cppcheck
exception reproduced four reports. The readback fixture now supplies
initialized bytes, the Vulkan stub checks the enumeration capacity, and
the capture test registers real frames and emits their destroy signals.
Removing the free from that callback leaked four allocations under
LeakSanitizer. These CPU fixtures exercise ownership and byte copies.
They cannot validate pixels produced by a GPU. See the
[exception policy](static-checks.md#analyzer-exceptions) for remaining sites.

### Ceilings

[`scripts/ci-findings.py`](../scripts/ci-findings.py) counts first-party
findings per tool and check, and compares each count with
[`scripts/ci-findings-ceilings.json`](../scripts/ci-findings-ceilings.json).
A check without a ceiling has a ceiling of 0. A count above its ceiling
fails and prints that check's findings. A count below it also fails, so that
the ceiling comes down in the same change as the fix; `--update` writes the
new counts.

A finding is its check, file, line, column and message. Two findings that
differ only in the column count twice; a header's finding that several
translation units report counts once. The comparison is by count: in a
check with a ceiling above 0, a new finding goes unnoticed if the same change
fixes another. Comparing lists instead would fail on every edit that moves
the lines above a finding, since its location is the only identity the
analysers give. Checks at 0, which are
all checks of the native lane and all but a few of the Qt lane, catch every
new finding.

`qmllint` exits with status 0 when it only warns. Any other status fails the
job whatever the counts: a module that could not be linted, or a finding at
error level.

At the #496 audit, the native lane has no findings and no ceilings. The Qt lane
has ceilings for three Clazy checks about copies and statics
(`range-loop-detach` 131, `detaching-temporary` 141,
`non-pod-global-static` 86). It also has ceilings for qmllint's remaining
categories, mostly `unqualified` (1,671) and `missing-property` (235).
[Issue #495](https://github.com/vela-desktop/vela/issues/495) tracks this
separate count-based baseline and the risk of equal-count substitution. These
counts tell findings apart by column; the qmllint figures in
[What extending the analysers found](#what-extending-the-analysers-found)
were counted by line, before the column was part of a finding. The 14
remaining `[import]` warnings are modules registered from C++ at run time
(`Vela.Audio`, `Vela.Bluetooth`, `Vela.Updates`, `Vela.Files.Backend`,
`Vela.Shell.Test`). qmllint can only see them once they are declared with
`qt_add_qml_module`.

The workflow installs the current Arch packages. A new release of an
analyser can therefore move a count without any change in Vela. The job on
`main` shows that first; the fix is to adjust the code or the ceiling in a
separate change.

## Stage 3: Memcheck per lane

`valgrind.yml` runs nightly, by hand and on PRs touching the workflow,
the compiler cache actions, Memcheck target definitions, selection scripts,
launcher or suppressions.
On main (0.3.0), three runners build `vela-memcheck-native`,
`vela-memcheck-qt` and `vela-memcheck-notifications` separately. They run
`scripts/memcheck.sh LANE BUILD --split` with identical defect checks. CTest
starts expensive cases first when timeouts are scaled. The notification
replay shares its runner with all Shell and Settings programs, the common
controls and the theme file replay. Files starts its three slow tab suites
first on the other Qt runner. The nightly run 52511816892 spent 1,097 s
in the original Qt group and 521 s in notifications. Moving Shell and
Settings takes about 1,382 s of summed test times off the busier runner.
Moving whole executables keeps each test program in
one build. Without `--split` a local Qt run on a full build includes both groups.

Files registers each `explorer/tests/tst_*.qml` suite as a separate CTest
entry. Run `ctest --test-dir build -R '^files-'` for the full group.
The tab, destination and arrival cases share [one fixture](../explorer/tests/TabTestCase.qml)
and start a new window for every row. Together they used most of a
single 1,200 second Memcheck timeout on the hosted runner. Separate
entries let CTest schedule them in parallel with the same time limit
and leak checks. [Conflicts](../explorer/tests/tst_conflicts.qml) and
[rename commands](../explorer/tests/tst_rename.qml) share a
[fixture](../explorer/tests/FileActionTestCase.qml) with the
[rename layout tests](../explorer/tests/tst_renamelayout.qml). Each
suite runs in its own process and repeats with expressive controls
and motion disabled. The layout tests insert files above a selection
and rebuild the view during editing. Keeping them separate leaves
room for slower workers without changing the Memcheck timeout.
The earlier combined expressive test took up to 280 of its 300 seconds
on the hosted runner before the new rename coverage.

The full Arch build runs `ci-lanes.py check BUILD --memcheck-targets`
to catch new programs missing from the partial builds. When adding a helper,
declare the dependency on its test target. To verify the split, compare
`ci-lanes.py memcheck BUILD --lane LANE --split` across three clean builds
with the two unsplit lists on a full build using the same options
(`-DVELA_BUILD_GPU_TEST_TOOLS=OFF`). On PR #403 the same 531 tests
were selected once each (446 native, 72 Qt and 13 in the notifications job).
With the new split, three local Debug builds selected the same 705 direct
tests as a complete build on the same host (598 native, 37 Qt and 70 in
notifications). Counts vary with the installed dependencies.

`scripts/memcheck.sh LANE BUILD` takes the lane's tests from `ci-lanes.py`
and keeps those that directly run a build-tree program, including tests
with [XDG isolation](testing.md#qt-unit-test-isolation). For these,
[`valgrind-ctest.sh`](../scripts/valgrind-ctest.sh) moves Valgrind inside
the temporary environment so it checks the Qt binary. Tests started through
other Python wrappers or `dbus-run-session` remain excluded
([#493](https://github.com/vela-desktop/vela/issues/493)).

### Checking what Memcheck suppresses

The standard run checks both the test result and CTest's defect count.
It saves JUnit output and a per-test TSV under `BUILD/Testing/memcheck-LANE.*`.
The [reporter](../scripts/memcheck-report.py) reconciles Valgrind's `-s`
records with the final summary for each process, including default library
rules. A forked child can lack the startup banner and emit only warnings
before exec. Any other diagnostic from that child requires a final error
summary for its PID, even if the log stops before the heap summary.
Missing reports, unsuppressed errors even in children, and uses of
Vela rules outside the [named tests](../scripts/memcheck-allowlist.json)
fail the run. The two definite-loss rules allow at most one record per
process, librsvg four. The GLib queue rule is restricted to forked children.
Qt vector reads depend on alignment, so the list includes named variants
of the same test executables and does not pin the number of reads.

On the native runner [the canary](../scripts/tests/memcheck-canary.sh)
builds an isolated C fixture. A clean run must pass. An invalid read, a
definite leak and an invalid read in a child whose parent returns success
must each fail with the expected stack and diagnosis.

Nightly and manual runs repeat only tests that used Vela rules, plus
`shell-searchresults`. To reproduce locally in the same build tree, run
`bash scripts/memcheck.sh LANE BUILD --split` followed by
`bash scripts/memcheck.sh LANE BUILD --diagnose`. This second pass omits
the Vela file, restores child diagnostics and keeps Valgrind's own defaults.
Expected memory reports are diagnostic. The standard notifications run
must include `shell-searchresults` so it always reaches diagnosis. Each of its two
detached launches must produce a distinct child summary in that pass.
Test failures or any use of Vela rules still fail the diagnostic run. The
artifact includes the package versions, ordinary logs and a separate
`Testing/diagnose-LANE` tree with up to 40 frames per trace. Review the
stacks when libraries change before extending a limit or the test list.
CTest can count a repeated diagnostic twice with `-s`. Use the final
summary per PID to quantify errors and the TSV to quantify suppression use.

The #496 local Debug audit of main (0.3.0) used GCC 16.2.1, CMake 4.5.2,
Valgrind 3.25.1, Qt 6.12.1, GLib 2.90.3, glibc 2.44, libglvnd 1.7.1 and
librsvg 2.63.5 on Arch x86-64. The three standard runs selected 598 native,
94 Qt and 13 notifications tests. They reported zero unsuppressed memory
errors and 318 uses of seven Vela rules in 54 tests. All 55 targeted
tests passed without the Vela file. The 330 occurrences in those summaries
included 225 vector reads, 51 probes, 35 TLS reports, the same 18 records
for the other four rules and one inherited connection. The table counts
ordinary uses and describes the rerun stacks.

| Rule | Uses | Evidence without Vela rules |
|---|---:|---|
| Qt AES hash | 219 | Whole-vector reads in `aeshash128` beyond the key, masked by Qt |
| Qt forkfd | 49 | `waitid(infop)` with a null output pointer in the kernel support probe |
| libglvnd | 4 | `RegisterStubCallbacks` at library load in `shell-desktop-clipboard`, retained for process lifetime |
| librsvg | 4 | `compositor.icons` had three interior-pointer reports in CSS selectors (2,320 bytes) and one process-wide element factory table in `OnceLock` (2,128 bytes) |
| glibc TLS | 32 | `allocate_dtv` on thread creation, including parent threads absent from forked children |
| glibc scopes | 2 | `resize_scopes` under `dl_open_worker_begin`, 64 bytes each in the two Settings controls runs |
| GLib thread defaults | 8 | `g_queue_new` from the Qt event dispatcher in `QThreadPrivate::start`, 24 direct and 24 indirect bytes per child of `shell-service-models`, none in the parent |

The hosted runner also used the AES rule once in `shell-appearance-effects`.
A subsequent local run of 95 Qt tests after #525 caught the same rule in
`shell-notification-limits`. With the same package versions and different
temporary directory names, five of eight unsuppressed runs of the first
test and three of eight of the second reproduced the 16-byte read in
`aeshash128` from `findMetaTypeByName`. In the second test, the call came
from `QGuiApplicationPrivate::init` before the first assertion. Only this
rule applies to those two tests.

Under Memcheck, `shell-controls-no-effects` intermittently stopped at 718
or 719 pixels after ten wheel notches, including with the previous options.
The menu test now waits for each short flick to finish when effects are off
and checks all ten 72-pixel steps. The animated case still sends overlapping
events. Both check the final 720 pixels and the row under the pointer.

With child diagnostics restored, the `shell-searchresults` parent was
clean. Its two children reported the Qt probe and TLS, and one showed the
416-byte connection from the live `SearchResults` constructor described
below. This checks the observed pre-exec paths on each diagnostic run.

[Instrumentation checks](../scripts/check-instrumentation.py) require the
ordinary build to pass the allocator, descriptor, secret-wiping and failed
launch cases. Memcheck reports eight instrumentation skips in the native
lane (six `polkit.Secret` cases, `alloc.new-handler`, `compositor.damage-fallback`)
and separately allows two environment-dependent tests. Other CTest skips
fail Memcheck. The log also lists nested Qt skips. ASan/UBSan requires the
secret, descriptor and launcher checks, but replaces allocation functions
itself. It omits damage injection, skips the new handler and cannot exercise
the address-space limit in `alloc.helpers`. The two non-Valgrind jobs retain
enough JUnit output to verify the individual `brokenFolderOpener` assertion.

### Earlier Memcheck results

Failures in the first full run (45841386812) and after this stage (run
46031469788, `073ffa14`):

| Lane | Tests | First run | Now | Memcheck defects now | Memcheck step |
|---|---:|---:|---:|---:|---:|
| Native | 367 | 8 | 0 | 0 | 7 min |
| Qt | 71 | 45, including 13 timeouts | 0 | 0 | 13 min |

What the failures were, and what removed them:

- **What Valgrind cannot emulate.** It does not implement
  `pidfd_send_signal` (3.25), which `security_policy.c` used to confirm a
  peer was still alive: the check now polls the pidfd, which turns readable
  when the process exits, and works under Memcheck. Valgrind also replaces
  `operator new` and `malloc` with its own, keeps descriptors above the limit
  it reports, refuses to move the hard descriptor limit, and ends a process
  whose `execve` fails. The tests of those behaviours skip that one check
  under Valgrind (`common/tests/undervalgrind.h`), or, for the descriptor
  limit, lower only the soft limit, which works in both. Last, a process
  under Valgrind is Valgrind's tool in `/proc/PID/exe`, where the test
  build of `vela-bluetooth` looks for the UI it trusts: the Bluetooth tests
  name the tool to it under Valgrind (`tests/bluetooth/trust.h`). The test
  build reads that name; the installed daemon never does.
- **Code generated at run time** has no symbols, and PCRE2's reads whole
  vectors past the end of a string: the script sets
  `QT_ENABLE_REGEXP_JIT=0` and `QV4_FORCE_INTERPRETER=1`.
- **Detached launches.** In `shell-searchresults`, Qt forks a helper to
  launch `true`. The helper exits with a copy of the live model connections.
  Memcheck reported 416 bytes as possibly lost there, while the parent
  freed the connections when the test ended. Only this test sets
  `--child-silent-after-fork=yes` to silence child diagnostics between
  fork and exec or exit. Both launches still run and Memcheck checks the
  parent as usual.
- **Debug information.** Memcheck needs glibc's, through debuginfod, and
  reads every library's the same way. With every test process downloading
  the same 500 MB at once, the Qt tests spent their timeouts waiting; the
  script now fetches each library's once, before the tests.
- **Timeouts.** CTest's default timeout does not reach tests that declare
  their own. `-DVELA_TEST_TIMEOUT_SCALE=10` multiplies every declared
  `TIMEOUT` at configure time.
- **Other projects' code.** `scripts/valgrind.supp` suppresses what is not
  a defect, each entry with its reason: Qt's vector loads and its `waitid`
  probe, libglvnd's and librsvg's blocks, the TLS of threads that are
  alive at exit or absent in a forked child, and the search scopes glibc's
  loader still has queued at exit. It never names a frame of Vela's code.
- **Waits.** `tst_controls.qml` read the expressive check box's fill
  while it still faded out from the test before; it now waits for the
  fade, as it already did for the other colours. `bluetooth-daemon` read
  the last operation before its first signal could arrive, and aborted on
  the empty list; and an aborted Bluetooth test left its buses and daemon
  running, which kept CTest waiting for the whole timeout. The test's
  children now end with it (`tests/bluetooth/children.h`).

## Compiler caches

On main (0.3.0), the [restore action](../.github/actions/restore-ccache/action.yml)
keeps the existing Ninja archive per build configuration. It tries the
base SHA on PRs and the current SHA on branches, then the newest matching
prefix. Keep separate prefixes for different distributions, build flags,
generators and Memcheck lanes. Compilation directories affect debug objects.

The old base-only key left every new PR object uncached on an exact base
hit. A PR now also restores its latest archive by configuration and PR
number, even after the base changes. The second ccache store is a directory
on the same runner. Local hits stay local. On a miss in both stores ccache
writes the new result to both. The PR can only upload the second store,
under the merge SHA. Branch and tag builds never request PR archives.
The compiler still validates inputs on every lookup.

The [save action](../.github/actions/save-ccache/prepare.sh) runs after
successful checks. The runner allows 2 GB during compilation to avoid
evicting objects before the build reaches them. The archived budgets
are smaller because all revisions compete for repository storage.

- PRs keep up to 192 MB of the newest writes. Exact hits, builds with
  no misses and runs without new PR writes skip the upload. A PR archive
  must grow by at least 1% before trimming to merit a new upload.
  Otherwise timestamps in generated Qt resources can duplicate a large
  archive on every push. Small changes below the threshold may recompile.
- Pushes to `main` and `release/**` and nightly Memcheck refresh a branch
  archive when at least 5% of cacheable calls miss. Otherwise the next
  build can still use the previous archive. Before saving, ccache drops
  entries unused by this run and cleans up with a 750 MB target.
- Manual runs, release tags and rehearsals only restore. GitHub expires
  older archives. The workflows need no cache deletion privileges.

Each Memcheck runner caches its own subset. Six consecutive Qt nightlies
missed the repository cache in December 2026. A successful scheduled job on
main now keeps up to 160 MiB of compiler objects for two days as an Actions
artifact. On a branch cache miss only, the runner looks up the latest
successful scheduled workflow on main. It uses a separate staging directory
and accepts only a complete download for its lane. Expired, missing or
failed downloads leave the normal compile and all Memcheck checks in place.

In Static Analysis only the full Clang job publishes the cache. Of the Qt
jobs only qmllint restores it. The four other Qt jobs and native clang-tidy
shards skip the download.

For comparison, 44 of 45 successful Arch PR builds sampled on December
27–29, 2026 ran cache cleanup during compilation. In a local four-worker
test on a Ryzen 9 9950X with ccache 4.14.2, five clean builds of six C and
Qt sources per configuration went from 15 to 5 misses per 30 calls, including
a change of base. This held for GCC 16.2.1 with RelWithDebInfo, coverage or
sanitizers and for Clang 23.1.7 Debug.

On the same machine, an eight-worker RelWithDebInfo build with the full
base cache took about 10.4 s with either policy. Trimming that base to
150 MB to simulate eviction left 218 misses out of 812 calls. Both first
builds took 58.2 s. A clean rebuild reusing the PR archive took 10.6 s
with 13 misses. The 355 KB of new data would have caused a second upload
of nearly 97 MB. These measurements exclude configuration and transfers.

To evaluate hosted runs, compare
successive PR revisions with unchanged compiler inputs. Check local and
secondary hits, cleanups, archive bytes and transfer times alongside build
and queue times. A cold run after eviction is a separate measurement.

## Wall time

Durations of successful jobs over the last ten or so runs of each workflow,
before this change:

| Job | Warm cache | Cold cache |
|---|---|---|
| Code coverage | 6–7 min | 23–27 min |
| Fedora 45 tests | 4–6 min | 16–20 min |
| Ubuntu 26.10 compile and test | 4–5 min | 23 min |
| `asan-ubsan` | 6–8 min | – |
| `static-analysis` | 1–2 min | – |

`asan-ubsan` is not on a PR's critical path, so separate runners per lane
would save about 20 s, at the cost of a second build. They are not part of
this plan.

The static-analysis jobs originally built everything with Clang. Their first run on a
hosted runner, before the Qt lane was split, with a cold compiler cache:

| Job | Build | Analysis | Total |
|---|---:|---:|---:|
| `static-analysis` (native) | 7 min | 3 min (clang-tidy; cppcheck in seconds) | 11 min |
| `static-analysis-qt` | 15 min | 16.5 min (clang-tidy 11.6, Clazy and qmllint 4.8, cppcheck 7 s) | 33 min |

The counts were the same as on a local machine. With a warm cache, on the
next push, the builds took under a minute and the jobs 6 (native) and 11 (Qt)
minutes, of which the Qt lane's clang-tidy took most. That run is now split
over three runners, each with its own build from the shared compiler cache.
On the first run after the split, with a warm cache:

| Job | Build | Analysis |
|---|---:|---:|
| `static-analysis` (native) | 1 min | 6.4 min |
| `static-analysis-qt-part`, each clang-tidy shard | 0.6–0.9 min | 2.1–3.2 min |
| `static-analysis-qt-part`, cppcheck, Clazy, qmllint | 0.6 min | 2.5 min |
| `static-analysis-qt`, the comparison | – | seconds |

From its first job's start to its comparison, the Qt lane took 6 minutes.
The native lane, in one job, was the longer of the two. These measurements
predate the change to generate only the inputs needed by the Qt jobs.

### Build comparison for 0.3.0

All three clean builds with tests enabled compiled the same 419 distinct
first-party files. Repeats count compilations beyond the first per source.

| Build | Compile commands | First-party repeats | Elapsed |
|---|---:|---:|---:|
| Baseline (`6652e30c`) | 953 | 137 | 295 s |
| Shared models, protocols and QML bytecode batches (`82955b14`) | 710 | 63 | 206 s |
| Additional shared models and inline moc output | 705 | 38 | 170 s |

One run per tree on a Ryzen 9 9950X with four cores, GCC 16.2.1, Ninja,
`RelWithDebInfo` and no compiler cache. This includes linking and excludes
configuration. Other local checks ran during the measurements. Use hosted
runs to judge workflow wall time. The total includes empty AUTOMOC files,
which are cheap to compile. Fixtures with different instrumentation still
need separate compilations.

With `VELA_BUILD_TOOLS=OFF` on the same machine and settings, clean builds
took 124 s at `6652e30c`, 76 s at `82955b14` and 73 s with the additional
models. The first and last builds compiled the same 220 distinct first-party
files, with 18 and 2 repeats respectively.

For ordinary runs the AMD, Intel and NVIDIA workflows build `vela-gpu-tests`
before selecting the `gpu` label. Locally this required 418 compile commands,
including 367 for `vela-desktop`. The filtered CTest listing matched all 37 entries
from the full build. GPU coverage runs build `all` so unexecuted sources
still contribute to the coverage denominator. Use `vela-cpu-tests` for
the CPU suites and the default build for RHI.

Before the switch to `vela-capture-protocols`, with Clang 23 in Debug mode,
each Qt shard prepared 15 objects. The tools
job built another 152 for `all_qmllint`. All 167 Qt translation units passed
a syntax check after preparation. The local QML findings matched the full
baseline after normalizing paths.

On Fedora and Ubuntu PRs, build `vela-desktop`, `vela-cpu-tests` and
`vela-text-rendering-test` for the non-GPU suite. Keep GPU tools enabled
at configure time because two CPU benchmarks also depend on them. The
separate RHI target preserves the glyph check. Package builds, pushes, tags,
manual builds and coverage still use the full targets for their configuration.
Compare `ctest --show-only=json-v1` with each distribution's filters before
and after building `all` in the same clean build directory. On a Ryzen 9
9950X with GCC 16.2.1, Ninja and RelWithDebInfo, the partial build avoided
37 compilations and 22 executable links. Test names, commands and properties
matched for both filters in two environments (766 and 761 tests).

Qt Quick fixtures can dismiss an open dialog immediately between tests.
Keep real entrance and exit animations, input, timers and intermediate
assertions in the tests that exercise them. Wait for the panel to finish
moving before measuring geometry. In three alternating offscreen runs on
the same CPU with Qt 6.12.1, the median sum for the six default and
no-effects Controls suites fell from 198.4 to 175.5 s. Each run passed the
same 939 cases and data rows and skipped the same 137 across variants.

## Not in this plan

- **Splitting coverage.** A split would add a second build, and Codecov
  already merges the reports uploaded for a commit.
- **Skipping lanes by path.** `common/`, CMake and the workflows feed both
  lanes.
