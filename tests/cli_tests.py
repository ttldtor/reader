"""Process tests: python cli_tests.py <reader executable> <samples directory>."""
import pathlib
import shutil
import subprocess
import sys
import tempfile

exe = pathlib.Path(sys.argv[1]).resolve()
samples = pathlib.Path(sys.argv[2]).resolve()

def run(*args):
    return subprocess.run([str(exe), *map(str, args)], capture_output=True, timeout=20)

def check(condition, message):
    if not condition:
        raise AssertionError(message)

with tempfile.TemporaryDirectory(prefix="reader-cli-") as temporary:
    root = pathlib.Path(temporary)
    state = root / "never-created" / "state"
    help_result = run("--state-dir", state, "missing.fb2", "--help")
    check(help_result.returncode == 0, "help exit")
    help_text = help_result.stdout.decode("utf-8")
    for text in ("Usage:", "--inspect", "--cell-size", "--columns", "--alignment",
                 "--no-images", "--state-dir", "--no-state", "Exit codes:"):
        check(text in help_text, f"help missing {text}")
    check(not state.exists(), "help created state")
    for args in ((), ("--unknown",), ("--columns", "9", "book.fb2"),
                 ("--columns", "201", "book.fb2"), ("--columns", "abc", "book.fb2"),
                 ("--cell-size", "0x2", "book.fb2"), ("--cell-size", "1x257", "book.fb2"),
                 ("--cell-size", "1X2", "book.fb2"), ("--alignment", "middle", "book.fb2"),
                 ("--state-dir",), ("a.fb2", "b.fb2")):
        result = run(*args)
        check(result.returncode == 2, f"invalid arguments: {args}: {result.returncode}")
    for name in ("format-original.fb2", "format-original.fb2.zip", "format-original.epub",
                 "format-original.mobi", "format-кириллица.fb2"):
        result = run("--inspect", "--state-dir", state, samples / name)
        check(result.returncode == 0, f"inspect {name}: {result.stderr!r}")
        output = result.stdout.decode("utf-8")
        for label in ("Format:", "Blocks:", "Resources:", "Contents:", "Links:"):
            check(label in output, f"inspect {name}: missing {label}")
        check(not state.exists(), "inspect created state")
    book = root / "книга.fb2"
    shutil.copyfile(samples / "format-original.fb2", book)
    check(run("--inspect", book).returncode == 0, "Unicode book path")
    check(run("--inspect", samples / "format-invalid.fb2").returncode == 3, "invalid book exit")
    check(run("--inspect", root / "missing.fb2").returncode == 3, "missing book exit")
    check(run("--inspect", "--", "--help").returncode == 3, "end of options")
print("CLI process tests passed")
