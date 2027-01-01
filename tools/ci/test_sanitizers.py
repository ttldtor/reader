"""Offline sanitizer configuration contracts.

Run python tools/ci/test_sanitizers.py. Standard unittest --help starts no builds.
Requires CMake and Python. Creates temporary CMake fixtures only. Exit 0 passes,
1 fails, 2 reports invalid arguments. No product binary or network is used.
"""
import pathlib
import shutil
import subprocess
import tempfile
import unittest

ROOT = pathlib.Path(__file__).resolve().parents[2]
PREFIX = "READER"


class SanitizerContracts(unittest.TestCase):
    def configure(self, mode, system="Linux", c="GNU", cxx="GNU"):
        with tempfile.TemporaryDirectory(prefix="sanitizer-contract-") as temporary:
            source = pathlib.Path(temporary)
            cmake = ["cmake_minimum_required(VERSION 3.25)", "project(SanitizerContract NONE)",
                     f'set(CMAKE_SYSTEM_NAME "{system}")',
                     f'set(CMAKE_C_COMPILER_ID "{c}")',
                     f'set(CMAKE_CXX_COMPILER_ID "{cxx}")',
                     f'include("{(ROOT / "cmake/Sanitizers.cmake").as_posix()}")',
                     'get_directory_property(compile COMPILE_OPTIONS)',
                     'get_directory_property(link LINK_OPTIONS)',
                     'file(WRITE "${CMAKE_BINARY_DIR}/flags.txt" "${compile}\n${link}\n")']
            (source / "CMakeLists.txt").write_text("\n".join(cmake) + "\n", encoding="utf-8")
            build = source / "build"
            result = subprocess.run([shutil.which("cmake"), "-S", str(source), "-B", str(build),
                                     "-G", "Ninja", f"-D{PREFIX}_SANITIZER={mode}"],
                                    text=True, capture_output=True)
            flags = (build / "flags.txt").read_text() if (build / "flags.txt").exists() else ""
            return result.returncode, result.stdout + result.stderr, flags

    def test_default_does_not_instrument_normal_builds(self):
        code, output, flags = self.configure("NONE", "Windows", "MSVC", "MSVC")
        self.assertEqual(code, 0, output)
        self.assertNotIn("sanitize", flags)
        self.assertNotIn("-O1", flags)

    def test_address_undefined_are_one_separate_configuration(self):
        code, output, flags = self.configure("ADDRESS")
        self.assertEqual(code, 0, output)
        self.assertIn("-fsanitize=address,undefined", flags)
        self.assertIn("-fno-sanitize-recover=all", flags)
        self.assertNotIn("-fsanitize=thread", flags)

    def test_thread_is_a_separate_configuration(self):
        code, output, flags = self.configure("THREAD", c="Clang", cxx="Clang")
        self.assertEqual(code, 0, output)
        self.assertIn("-fsanitize=thread", flags)
        self.assertNotIn("-fsanitize=address", flags)

    def test_combining_or_misspelling_modes_fails(self):
        for mode in ("ADDRESS,THREAD", "ADDRESS;THREAD", "address", "UNKNOWN"):
            with self.subTest(mode=mode):
                code, output, _ = self.configure(mode)
                self.assertNotEqual(code, 0)
                self.assertIn("must be NONE, ADDRESS or THREAD", output)

    def test_unsupported_platforms_and_compilers_fail(self):
        for system, c, cxx in (("Windows", "Clang", "Clang"), ("Linux", "GNU", "MSVC"),
                               ("Linux", "MSVC", "GNU"), ("Darwin", "Clang", "Clang")):
            with self.subTest(system=system, c=c, cxx=cxx):
                code, output, _ = self.configure("ADDRESS", system, c, cxx)
                self.assertNotEqual(code, 0)
                self.assertIn("requires Linux with GCC or Clang", output)


if __name__ == "__main__":
    unittest.main()
