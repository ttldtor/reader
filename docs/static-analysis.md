# Native static analysis

Pull requests, main pushes, manual dispatches and a weekly job compile Linux production targets with GCC 14. CodeQL uses the manual build and publishes its standard C/C++ results to code scanning. Windows-only translation units and precompiled dependencies are outside that build.

Clang-Tidy 20 additionally checks these translation units against the generated compilation database.

- src/main.cpp
- src/formats/load.cpp
- src/formats/archive.cpp
- src/formats/fb2.cpp

The job retains the diagnostic log for seven days. Compiler or tool errors fail the job. Review the initial warnings as a baseline before choosing which warnings should block releases. An empty log alone does not establish coverage.
