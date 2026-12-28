add_executable(SQLClient.Tests
    TestMain.cpp TestFramework.h
    AssistantTests.cpp
    ChangeScriptTests.cpp
    CodeTests.cpp
    CoreTests.cpp
    DebuggerTests.cpp
    RoutineCallTests.cpp
    ServerTests.cpp
    DataTests.cpp
    InstanceTests.cpp
    TerminalTests.cpp
    UpdateTests.cpp
    VsCodeTests.cpp
    FormerNameTests.cpp ../SQLClient.UI/FormerName.cpp
    TestMySqlServer.cpp TestMySqlServer.h)
target_link_libraries(SQLClient.Tests PRIVATE SQLClient.Core SQLClient.Data SQLClient.ServerCore sqlite3)

# House rule: the test project must depend on the UI, so building the tests (which is what
# the release script's test step does) builds the UI and fires its build-number bump.
add_dependencies(SQLClient.Tests SQLClient.UI)

add_test(NAME SQLClient.Tests COMMAND SQLClient.Tests)
