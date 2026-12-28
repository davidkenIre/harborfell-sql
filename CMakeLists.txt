cmake_minimum_required(VERSION 3.25)

# Native C++ (Win32, Direct2D) by explicit request, on the layout of an earlier native app
# (DiskSpaceMap) rather than a second invented one.
# The house *shape* is kept: <App>.Core (pure logic, no UI, no database driver) / <App>.UI /
# <App>.Tests, version.json at the root with a build-number bump wired to the UI target,
# Build\BuildAndPackage.ps1 and a WiX installer (issue #1).
project(SQLClient LANGUAGES C CXX RC)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Static CRT: the installed app is one exe with no VC++ redistributable to chase. Revisit
# when the MySQL client library is chosen (issue #3) - if it ships as a DLL, the installer
# gains a file but the CRT can stay static.
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

option(SQC_SKIP_VERSION_BUMP "Build without advancing version.json's Build number" OFF)

if(MSVC)
    # CXX only: add_compile_options would hand these to rc.exe too, which rejects them.
    add_compile_options(
        "$<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/utf-8;/Zc:__cplusplus;/EHsc>"
        "$<$<AND:$<COMPILE_LANGUAGE:CXX>,$<CONFIG:Release>>:/O2;/GL>")
    add_link_options("$<$<CONFIG:Release>:/LTCG;/OPT:REF;/OPT:ICF>")
    # Issue #102: __FILE__ (an assert, a log line - MariaDB Connector/C's win_crypt.c has one)
    # puts the source file's full path into the exe, and with it the build machine's profile
    # path, in every public installer. /d1trimfile strips the build and source roots off it.
    # C and CXX, and set here so the fetched dependencies' targets get it too. The binary dir
    # first: it is usually inside the source dir, and the longer prefix has to win.
    file(TO_NATIVE_PATH "${CMAKE_BINARY_DIR}" sqc_binary_root)
    file(TO_NATIVE_PATH "${CMAKE_SOURCE_DIR}" sqc_source_root)
    add_compile_options(
        "$<$<COMPILE_LANGUAGE:C,CXX>:/d1trimfile:${sqc_binary_root}>"
        "$<$<COMPILE_LANGUAGE:C,CXX>:/d1trimfile:${sqc_source_root}>")
endif()
# On our targets only, through an interface library rather than add_compile_definitions:
# the fetched MariaDB Connector/C sources are compiled in this tree too, and UNICODE (which
# turns CreateFile into CreateFileW) and NOMINMAX are not definitions they were written for.
add_library(sqc_options INTERFACE)
target_compile_definitions(sqc_options INTERFACE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00 WINVER=0x0A00)

enable_testing()

add_subdirectory(SQLClient.Core)
add_subdirectory(SQLClient.Data)
add_subdirectory(SQLClient.Server)
add_subdirectory(SQLClient.UI)
add_subdirectory(SQLClient.Tests)
