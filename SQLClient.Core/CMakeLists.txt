# Domain model and pure logic: SQL lexing and statement splitting, the editor's text buffer,
# result data and its copy/export formats, the database engine interface (issue #4), and the
# layout, comparison and deployment of database code kept in git (issue #17), the terminal's screen and VT parser (issue #36), and reading the release manifest for the
# startup update check.
# No UI, no graphics, no Win32 and no database driver headers - the engines live in
# SQLClient.Data - so everything here is exercised by the tests without a server or a window.
add_library(SQLClient.Core STATIC
    Assistant.cpp Assistant.h
    ChangeScripts.cpp ChangeScripts.h
    Code.cpp Code.h
    Completion.cpp Completion.h
    Debugger.cpp Debugger.h
    RoutineCall.cpp RoutineCall.h
    Engine.cpp Engine.h
    Find.cpp Find.h
    GridEdit.cpp GridEdit.h
    Import.cpp Import.h
    TableDesign.cpp TableDesign.h
    SchemaCompare.cpp SchemaCompare.h
    Plan.cpp Plan.h
    ErDiagram.cpp ErDiagram.h
    ValueView.cpp ValueView.h
    Instances.cpp Instances.h
    Json.cpp Json.h
    Mcp.cpp Mcp.h
    Copilot.cpp Copilot.h
    ObjectActions.cpp ObjectActions.h
    ResultData.cpp ResultData.h
    ResultExport.cpp ResultExport.h
    Format.cpp Format.h ServerOutput.cpp ServerOutput.h Variables.cpp Variables.h
    Sql.cpp Sql.h
    Terminal.cpp Terminal.h
    TerminalProfiles.cpp TerminalProfiles.h
    Text.cpp Text.h
    TextBuffer.cpp TextBuffer.h
    Tns.cpp Tns.h
    Update.cpp Update.h
    VsCode.cpp VsCode.h)
target_include_directories(SQLClient.Core PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
target_link_libraries(SQLClient.Core PUBLIC sqc_options)
