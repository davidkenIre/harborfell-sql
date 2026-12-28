# Persistence and database access: the MySQL, SQLite and Oracle engines behind Core's Connection
# interface, the query session (worker threads, cancel, row streaming), saved connection
# profiles, the house HKLM credentials, query history, and the Claude assistant's API client and
# read-only tools (issues #13, #14; WinHTTP, which is in Windows), and the git working copy that
# holds a connection's code (issue #17; the installed git.exe). Win32 is allowed here (registry,
# DPAPI); UI is not - the tests link this library without a window.
#
# The client libraries are fetched at configure time, pinned by version and content hash,
# and linked statically, so the app stays one self-contained exe (issue #3):
#   * MariaDB Connector/C - LGPL, speaks the MySQL protocol including MySQL 8's
#     caching_sha2_password, and uses Windows Schannel for TLS, so there is no OpenSSL to
#     build or ship. Chosen over MySQL's own libmysqlclient for its licence (GPL) and size.
#   * SQLite - the public-domain amalgamation, one C file.
#   * ODPI-C - Oracle's own thin C layer (UPL/Apache 2.0) over OCI, compiled in from one file.
#     It loads oci.dll at the first Oracle connect, so only Oracle users need an Oracle Client
#     (issue #16). OCI itself cannot be linked statically; this is the nearest thing.
include(FetchContent)

# --- MariaDB Connector/C ------------------------------------------------------------------
# Its CMakeLists predates CMAKE_MSVC_RUNTIME_LIBRARY (it asks for CMake 3.12); NEW here makes
# it honour the root's static-CRT choice instead of building /MD objects we cannot link.
set(CMAKE_POLICY_DEFAULT_CMP0091 NEW)
# Built as a subproject it skips its own "ADD_DEFINITIONS(-DWIN32_LEAN_AND_MEAN -DNOGDI)" and
# expects the parent (normally MariaDB Server) to supply them; without them schannel.c pulls
# in winsock.h via windows.h and then collides with winsock2.h.
add_compile_definitions(WIN32_LEAN_AND_MEAN NOGDI)
set(WITH_UNIT_TESTS OFF CACHE BOOL "" FORCE)
set(WITH_CURL OFF CACHE BOOL "" FORCE)
set(WITH_SSL SCHANNEL CACHE STRING "" FORCE)
set(WITH_DYNCOL OFF CACHE BOOL "" FORCE)
set(WITH_EXTERNAL_ZLIB OFF CACHE BOOL "" FORCE)
# 3.4 verifies server certificates by default; most MySQL servers use self-signed ones, so
# the app decides per connection (SslMode) rather than inheriting a default that fails.
set(DEFAULT_SSL_VERIFY_SERVER_CERT OFF CACHE BOOL "" FORCE)
# Auth plugins default to separate DLLs loaded from a plugin folder; built in instead, so a
# MySQL 8 login (caching_sha2_password) works from the single installed exe.
# PVIO_SHMEM too: its registration does not allow OFF, and its default is a loose DLL.
foreach(plugin CACHING_SHA2_PASSWORD SHA256_PASSWORD CLIENT_ED25519 PVIO_SHMEM)
    set(CLIENT_PLUGIN_${plugin} STATIC CACHE STRING "" FORCE)
endforeach()
# Everything else off: legacy or enterprise auth, extra connection plugins - each would
# otherwise be a loose DLL beside the exe.
foreach(plugin DIALOG MYSQL_CLEAR_PASSWORD MYSQL_OLD_PASSWORD AUTH_GSSAPI_CLIENT PARSEC REMOTE_IO
        REPLICATION AURORA ZSTD)
    set(CLIENT_PLUGIN_${plugin} OFF CACHE STRING "" FORCE)
endforeach()

FetchContent_Declare(mariadbcc
    URL https://github.com/mariadb-corporation/mariadb-connector-c/archive/refs/tags/v3.4.8.zip
    URL_HASH SHA256=d8d91088ff33bbfe0d469f0ad50f472a39a2a1d9c9d975aa31c0dbbf504e425f
    DOWNLOAD_EXTRACT_TIMESTAMP ON
    EXCLUDE_FROM_ALL)
FetchContent_MakeAvailable(mariadbcc)

# --- SQLite ---------------------------------------------------------------------------------
FetchContent_Declare(sqlite
    URL https://www.sqlite.org/2026/sqlite-amalgamation-3550000.zip
    URL_HASH SHA3_256=d1ae05ff834bde94ce8d795034d3727ea12fae09711b96703539ba580b824214
    DOWNLOAD_EXTRACT_TIMESTAMP ON)
FetchContent_MakeAvailable(sqlite)
add_library(sqlite3 STATIC ${sqlite_SOURCE_DIR}/sqlite3.c)
target_include_directories(sqlite3 PUBLIC ${sqlite_SOURCE_DIR})
# FTS5 and R*Tree so databases that use them open and query; column metadata so result
# columns can report the declared type of the column they came from. DBSTAT for a table's
# size on disk in the schema browser (issue #34).
target_compile_definitions(sqlite3 PRIVATE
    SQLITE_ENABLE_FTS5 SQLITE_ENABLE_RTREE SQLITE_ENABLE_COLUMN_METADATA SQLITE_ENABLE_MATH_FUNCTIONS SQLITE_ENABLE_DBSTAT_VTAB
    SQLITE_DEFAULT_WAL_SYNCHRONOUS=1 SQLITE_OMIT_DEPRECATED)

# --- Oracle: ODPI-C -------------------------------------------------------------------------
# Oracle's own C wrapper over OCI (the layer under python-oracledb and node-oracledb), UPL or
# Apache 2.0. It compiles into the exe and loads oci.dll at RUN time, so building needs
# nothing from Oracle, and a machine without an Oracle Client still runs the app - only an
# Oracle connection fails, with "DPI-1047: Cannot locate a 64-bit Oracle Client library".
# Rejected: writing to OCI directly (ten times the code for the same result) and ODBC (needs
# Oracle's ODBC driver installed and configured).
#
# Pinned to 5.6.4 on purpose, NOT the newest (issue #16): ODPI-C 6.0 dropped Oracle Clients
# older than 19c (its installation guide still says 11.2 - the release notes are right), and
# 26.1 failed against a workstation's 12.1 client with DPI-1050. 5.6.4 accepts any client
# from 11.2, and nothing this app calls is newer than it. Move up only when 19c+ clients can
# be assumed everywhere.
FetchContent_Declare(odpic
    URL https://github.com/oracle/odpi/archive/refs/tags/v5.6.4.zip
    URL_HASH SHA256=dc42c2ecf36beb6e9d8a85d299de4dd91bd51ba3319dfd4a7a4d14de64e81081
    DOWNLOAD_EXTRACT_TIMESTAMP ON)
FetchContent_MakeAvailable(odpic)
add_library(odpic STATIC ${odpic_SOURCE_DIR}/embed/dpi.c)
target_include_directories(odpic PUBLIC ${odpic_SOURCE_DIR}/include)

add_library(SQLClient.Data STATIC
    AssistantGit.cpp AssistantGit.h
    AssistantTools.cpp AssistantTools.h
    McpHost.cpp McpHost.h
    CopilotClient.cpp CopilotClient.h
    SshTunnel.cpp SshTunnel.h
    ClaudeClient.cpp ClaudeClient.h
    AppPaths.cpp AppPaths.h
    Engines.cpp Engines.h
    Git.cpp Git.h
    HistoryStore.cpp HistoryStore.h
    MySqlConnection.cpp MySqlConnection.h
    ObjectDetails.cpp ObjectDetails.h
    OracleConnection.cpp OracleConnection.h
    OracleDebugger.cpp OracleDebugger.h
    ProfileStore.cpp ProfileStore.h
    Session.cpp Session.h
    SqliteConnection.cpp SqliteConnection.h
    SqlServerConnection.cpp SqlServerConnection.h
    TnsNames.cpp TnsNames.h
    VsCodeCli.cpp VsCodeCli.h)
target_include_directories(SQLClient.Data PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}
    PRIVATE ${mariadbcc_SOURCE_DIR}/include ${mariadbcc_BINARY_DIR}/include)
target_link_libraries(SQLClient.Data PUBLIC SQLClient.Core PRIVATE mariadbclient sqlite3 odpic crypt32 advapi32 ole32 shell32 winhttp iphlpapi ws2_32 odbc32)
