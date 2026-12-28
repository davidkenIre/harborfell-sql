# The engine without the window, for the VS Code extension (issue #142). A library and a thin
# exe, so the tests can drive the protocol without starting a process.
#
# No version resource and no version bump: it is never shipped on its own. The extension that
# carries it has a version of its own (SQLClient.VSCode\package.json).
add_library(SQLClient.ServerCore STATIC Server.cpp Server.h)
target_include_directories(SQLClient.ServerCore PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(SQLClient.ServerCore PUBLIC SQLClient.Core SQLClient.Data)

add_executable(SQLClient.Server main.cpp)
target_link_libraries(SQLClient.Server PRIVATE SQLClient.ServerCore)
