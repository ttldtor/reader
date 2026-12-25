"""Run `python tests/pdfium_platforms_test.py` to verify PDFium platform selection without a compiler."""

import pathlib
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[1]

PROJECT = '''cmake_minimum_required(VERSION 3.25)
project(probe NONE)
set(CMAKE_SIZEOF_VOID_P "${TEST_SIZE}")
set(CMAKE_SYSTEM_NAME "${TEST_OS}")
set(CMAKE_SYSTEM_PROCESSOR "${TEST_CPU}")
set(CMAKE_OSX_ARCHITECTURES "${TEST_ARCH}")
if(TEST_OS STREQUAL "Windows")
  set(WIN32 TRUE)
else()
  set(WIN32 FALSE)
endif()
function(FetchContent_Declare name)
  set(ARCHIVE_ARGS "${ARGN}" PARENT_SCOPE)
endfunction()
function(FetchContent_MakeAvailable name)
  set(reader_pdfium_SOURCE_DIR "${CMAKE_CURRENT_SOURCE_DIR}/fake" PARENT_SCOPE)
endfunction()
include("${PDFIUM_MODULE}")
file(WRITE "${CMAKE_CURRENT_SOURCE_DIR}/dummy.c" "int main(void) { return 0; }")
add_executable(probe "${CMAKE_CURRENT_SOURCE_DIR}/dummy.c")
set_target_properties(probe PROPERTIES LINKER_LANGUAGE C)
reader_pdfium_runtime(probe)
get_target_property(location reader_pdfium IMPORTED_LOCATION)
get_target_property(implib reader_pdfium IMPORTED_IMPLIB)
get_target_property(rpath probe INSTALL_RPATH)
file(WRITE "${CMAKE_BINARY_DIR}/result.txt" "${ARCHIVE_ARGS}|${location}|${implib}|${rpath}")
'''


class PdfiumPlatforms(unittest.TestCase):
    def test_platforms(self):
        cases = [
            ("Windows", "AMD64", "", "8", "win-x64", "836a77c9053f624839c66010cddea7b675628a36b8831d2330178bb169d241b6", "bin/pdfium.dll", "lib/pdfium.dll.lib", None),
            ("Linux", "x86_64", "", "8", "linux-x64", "b4766a6bf2856efbcc6c3cc7d6ae9022bdc6bb36ddc1acdd92d1f1873f773f4b", "lib/libpdfium.so", None, "$ORIGIN"),
            ("Darwin", "arm64", "", "8", "mac-arm64", "44b7c6f55dd33454d0909728bd0adf6c86a8e141b36f07a6b6f50e228e1dfb46", "lib/libpdfium.dylib", None, "@loader_path"),
            ("Darwin", "aarch64", "arm64", "8", "mac-arm64", "44b7c6f55dd33454d0909728bd0adf6c86a8e141b36f07a6b6f50e228e1dfb46", "lib/libpdfium.dylib", None, "@loader_path"),
            ("Darwin", "x86_64", "", "8", None, "supports Windows/Linux x64 and macOS ARM64 only", None, None, None),
            ("Linux", "aarch64", "", "8", None, "supports Windows/Linux x64 and macOS ARM64 only", None, None, None),
            ("Darwin", "arm64", "x86_64", "8", None, "requires the arm64 architecture only", None, None, None),
            ("Darwin", "arm64", "arm64;x86_64", "8", None, "requires the arm64 architecture only", None, None, None),
            ("Darwin", "arm64", "", "4", None, "requires a 64-bit target", None, None, None),
        ]
        with tempfile.TemporaryDirectory() as temporary:
            directory = pathlib.Path(temporary)
            source = directory / "source"
            source.mkdir()
            (source / "CMakeLists.txt").write_text(PROJECT, encoding="utf-8")

            for index, (os_name, cpu, arch, size, archive, sha, location, implib, rpath) in enumerate(cases):
                with self.subTest(os=os_name, cpu=cpu, arch=arch, size=size):
                    build = directory / str(index)
                    command = ["cmake", "-S", str(source), "-B", str(build), "-G", "Ninja",
                               f"-DTEST_OS={os_name}", f"-DTEST_CPU={cpu}", f"-DTEST_ARCH={arch}",
                               f"-DTEST_SIZE={size}", f"-DPDFIUM_MODULE={(ROOT / 'cmake/Pdfium.cmake').as_posix()}"]
                    result = subprocess.run(command, capture_output=True, text=True)
                    if archive is None:
                        self.assertNotEqual(result.returncode, 0)
                        self.assertIn(sha, result.stdout + result.stderr)
                        continue

                    self.assertEqual(result.returncode, 0, result.stdout + result.stderr)
                    arguments, actual_location, actual_implib, actual_rpath = (build / "result.txt").read_text().split("|")
                    self.assertIn("pdfium-" + archive + ".tgz", arguments)
                    self.assertIn("SHA256=" + sha, arguments)
                    self.assertEqual(actual_location, (source / "fake" / location).as_posix())
                    if implib:
                        self.assertEqual(actual_implib, (source / "fake" / implib).as_posix())
                    else:
                        self.assertEqual(actual_implib, "implib-NOTFOUND")
                    self.assertEqual(actual_rpath, rpath or "")


if __name__ == "__main__":
    unittest.main()

