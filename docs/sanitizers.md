# Runtime sanitizer checks

The `Runtime sanitizers` workflow builds two separate Linux GCC 14 configurations.
`READER_SANITIZER=ADDRESS` enables AddressSanitizer and UndefinedBehaviorSanitizer.
`READER_SANITIZER=THREAD` enables ThreadSanitizer. These runtimes must use separate
build directories. The default `NONE` keeps ordinary build flags unchanged.
Unsupported compilers, operating systems and option combinations fail configuration.

Pull requests and main pushes run a bounded set of 7 existing CTest cases.
The workflow checks the exact selected test inventory before execution. Scheduled
runs on Tuesdays and Fridays, and manual full runs, build and run the complete
registered CTest suite. Example applications and documentation are not selected
as standalone build groups. The job limit is 90 minutes per configuration and
build/test parallelism is two. CTest failures, sanitizer findings and timeouts fail
the job. Configuration, build, CTest and JUnit diagnostics are retained for 14 days.

Every source target in the configured tree receives instrumentation, frame pointers,
level-one optimization, debug lines and fatal sanitizer errors. The verified Portals source archive is selected through Reader's SOURCE provider, so its native code is instrumented as well. Fetched C/C++ dependencies are built with the same directory options. The prebuilt PDFium shared library and operating-system libraries are not instrumented.

To configure on Linux with GCC 14 or Clang, use a fresh build directory and the
normal project options together with `-DREADER_SANITIZER=ADDRESS` or `THREAD`.
Build the desired targets and run CTest with the environment documented in
[the workflow](../.github/workflows/sanitizers.yml). Source dependencies require
the normal network access or populated dependency cache. A runtime that cannot
initialize fails the job and requires diagnosis. No suppressions are installed.

These checks detect executed memory errors, undefined behavior and data races.
They do not prove the absence of arbitrary in-process execution, and a passing
result applies to the inputs and code actually exercised. Source coverage and
binary-only dependency coverage must be reported separately.

The offline configuration tests run with `python tools/ci/test_sanitizers.py`.
`--help` is the standard unittest help and requires no compiler or input files.
They use temporary CMake fixtures, write no user state, and exit 0 on success,
1 on a failed assertion, or 2 for invalid unittest arguments.

See the primary [ASan](https://clang.llvm.org/docs/AddressSanitizer.html),
[UBSan](https://clang.llvm.org/docs/UndefinedBehaviorSanitizer.html), and
[TSan](https://clang.llvm.org/docs/ThreadSanitizer.html) documentation.
