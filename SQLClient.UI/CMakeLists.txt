set(GENERATED_DIR ${CMAKE_CURRENT_BINARY_DIR}/generated)

# Bumps version.json's Build and regenerates Version.h before every build of the UI - the
# C++ twin of the .NET repos' Directory.Build.targets bump. See cmake/Version.cmake for why
# it runs before the build here rather than after.
if(SQC_SKIP_VERSION_BUMP)
    set(SQC_BUMP 0)
else()
    set(SQC_BUMP 1)
endif()
add_custom_target(SQLClient.Version
    COMMAND ${CMAKE_COMMAND}
        -DVERSION_FILE=${CMAKE_SOURCE_DIR}/version.json
        -DOUTPUT=${GENERATED_DIR}/Version.h
        -DBUMP=${SQC_BUMP}
        -P ${CMAKE_SOURCE_DIR}/cmake/Version.cmake
    BYPRODUCTS ${GENERATED_DIR}/Version.h
    COMMENT "Stamping version from version.json"
    VERBATIM)

add_executable(SQLClient.UI WIN32
    main.cpp
    App.cpp App.h
    AppVersion.cpp AppVersion.h
    AssistantGit.cpp
    AssistantPanel.cpp
    CopilotChat.cpp
    CodeTabs.cpp
    ConnectionsPage.cpp
    ConnectionsPanel.cpp
    InstancesPage.cpp
    EditorPage.cpp
    EditorFind.cpp
    ExportPage.cpp
    Menus.cpp
    FileLog.cpp
    FileLog.h
    FormerName.cpp FormerName.h
    Graphics.cpp Graphics.h
    HistoryPage.cpp
    MonitorPage.cpp
    DebugRun.cpp
    CallDialog.cpp
    VariablesDialog.cpp
    ScriptOutput.cpp
    ResultTools.cpp
    ResultEdit.cpp
    ValueViewer.cpp
    ImportDialog.cpp
    TableDesigner.cpp
    SchemaCompareDialog.cpp
    PlanView.cpp
    ErDiagramDialog.cpp
    Completion.cpp
    DebugPanel.cpp
    ObjectActions.cpp
    AssistantWrites.cpp
    ChangeScriptTools.cpp
    PageCommon.cpp
    SchemaPage.cpp
    SelfUpdate.cpp
    Settings.cpp Settings.h
    SourceControlPanel.cpp
    SettingsPage.cpp
    ShellOps.cpp ShellOps.h
    TerminalPanel.cpp
    TerminalSession.cpp TerminalSession.h
    Theme.cpp Theme.h
    Ui.cpp Ui.h
    VsCodeOffer.cpp VsCodeOffer.h
    Widgets.cpp Widgets.h
    resource.h
    app.rc
    app.manifest)

add_dependencies(SQLClient.UI SQLClient.Version)
target_include_directories(SQLClient.UI PRIVATE ${GENERATED_DIR} ${CMAKE_SOURCE_DIR}/Assets)
set_source_files_properties(app.rc AppVersion.cpp PROPERTIES OBJECT_DEPENDS ${GENERATED_DIR}/Version.h)
target_link_libraries(SQLClient.UI PRIVATE
    SQLClient.Core SQLClient.Data
    d2d1 d3d11 dxgi dwrite dcomp dwmapi windowscodecs
    shell32 shlwapi ole32 uuid comctl32 uxtheme)
