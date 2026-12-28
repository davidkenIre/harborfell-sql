#pragma once

// The window shell (ported from DiskSpaceMap: custom title bar, collapsible nav, Mica, one
// immediate-mode frame per input event) and the state the pages share: the connection
// session, the open editor tabs, the object tree, history and the dialogs.

#include <windows.h>

#include <atomic>
#include <deque>
#include <functional>
#include <map>
#include <memory>
#include <optional>
#include <set>
#include <string>
#include <vector>

#include "Assistant.h"
#include "ChangeScripts.h"
#include "ClaudeClient.h"
#include "CopilotClient.h"
#include "McpHost.h"
#include "Code.h"
#include "Debugger.h"
#include "RoutineCall.h"
#include "Engine.h"
#include "Engines.h"
#include "Git.h"
#include "Json.h"
#include "ObjectActions.h"
#include "Update.h"
#include "Graphics.h"
#include "HistoryStore.h"
#include "McpHost.h"
#include "ProfileStore.h"
#include "ResultData.h"
#include "Session.h"
#include "TableDesign.h"
#include "SchemaCompare.h"
#include "Plan.h"
#include "ErDiagram.h"
#include "Settings.h"
#include "Terminal.h"
#include "TerminalSession.h"
#include "TextBuffer.h"
#include "Theme.h"
#include "Ui.h"
#include "Variables.h"
#include "VsCodeOffer.h"
#include "GridEdit.h"
#include "ResultExport.h"
#include "Widgets.h"

// Instances is last, not beside Connections: the value may be stored, and appending keeps old values meaning the same.
// Source control was a page until it moved into the SQL editor's dock (issue #27).
// Sessions and Locks are the Monitor group's pages (issue #48).
enum class Page { Editor, Schema, History, Connections, Settings, Instances, Export, Sessions, Locks, TopSql };

constexpr UINT WM_APP_SESSION = WM_APP + 1;    // the session has events waiting
constexpr UINT WM_APP_TESTED = WM_APP + 2;     // lParam: TestResult*, wParam: test number
constexpr UINT WM_APP_ASSISTANT = WM_APP + 3;  // a Claude request has events waiting
constexpr UINT WM_APP_KEYTEST = WM_APP + 4;    // lParam: KeyTestResult*
constexpr UINT WM_APP_CALLBACK = WM_APP + 5;   // lParam: std::function<void()>* to run on the UI thread

constexpr float kTitleBarHeight = 48;
constexpr float kNavExpandedWidth = 220;  // house OpenPaneLength
constexpr float kNavCompactWidth = 48;

// Editing a result's rows (issue #85, ResultEdit.cpp). The grid shows the rows as edited:
// data.rows holds the new values, originals the fetched value of each cell changed, and rows
// from fetchedRows on were added here. Save turns that into statements (sqc::edit).
struct ResultEdit {
    enum class Status { Off, Checking, On, ReadOnly };
    Status status = Status::Off;
    std::wstring reason;  // ReadOnly: why
    sqc::edit::Target target;
    uint64_t request = 0;  // the Columns event Checking waits for
    bool forEdit = true;       // Checking to edit, or only to read a whole value (issue #97)
    bool targetReady = false;  // target is the table and key (editing or not)
    size_t fetchedRows = 0;
    std::map<std::pair<int, int>, sqc::Cell> originals;
    std::set<int> deleted;
    int row = -1, col = -1;  // the cell in the edit box
    std::wstring text;
    TextBoxState box;
    size_t Added(const sqc::ResultData& data) const { return data.rows.size() > fetchedRows ? data.rows.size() - fetchedRows : 0; }
    // Rows to save: changed, deleted or added (a row both changed and deleted is one delete).
    size_t Pending(const sqc::ResultData& data) const {
        std::set<int> changed(deleted);
        for (const auto& [cell, value] : originals)
            if (static_cast<size_t>(cell.first) < fetchedRows) changed.insert(cell.first);
        return changed.size() + Added(data);
    }
};

// One result set from a run, in its own result tab.
struct ResultSet {
    sqc::ResultData data;
    GridState grid;
    std::wstring statement;  // the SQL that produced it
    int statementIndex = -1;  // its statement in the run (a MySQL CALL can produce several)
    double elapsed = 0;
    bool explain = false;
    // Issue #89 (ResultTools.cpp): sort and filter of the fetched rows, and the record view.
    sqc::RowView view;
    std::wstring sourceTable;  // the table it is the rows of, quoted, when known (issue #92: INSERT export)
    ResultEdit edit;           // issue #85
    std::wstring filterText;
    TextBoxState filterState;
    bool recordView = false;
    float recordScroll = 0;  // (the editor turns grid.sortable on; the schema browser's grids stay as they were)
    // Issue #96 (PlanView.cpp): an explain's rows read as a plan tree, once all are in.
    std::shared_ptr<const sqc::plan::Plan> plan;
    std::vector<double> planShares;
    size_t planRows = 0;  // the rows plan was read from
    bool planGrid = false;  // the user asked for the rows as a grid
    std::set<int> planCollapsed;  // node ids
    float planScroll = 0;
    int planSelected = 0;
};

// One tab of the schema browser's object panel (issue #34), loaded when first opened. A grid tab
// keeps its rows as a ResultSet so it is shown with the results grid - columns that size and
// scroll, selection, Ctrl+C and the grid's own menu - rather than a second, lesser grid.
struct BrowsedDetail {
    ResultSet result;
    std::string text;   // text tabs (Source, Body, DDL)
    std::string error;  // the server's reason the tab could not be read
    bool loading = false, loaded = false;
    int schemaColumn = -1, nameColumn = -1, typeColumn = -1;  // which cells name an object to open
    sqc::ObjectType linkType = sqc::ObjectType::Table;
    float textScroll = 0;
    double loadedAt = 0;  // Monitor pages: when it last arrived, for auto-refresh (issue #48)
    int sessionColumn = -1, serialColumn = -1;  // Monitor pages: the cells naming a row's session (issue #59)
    size_t hiddenOwn = 0;  // Monitor pages: this app's own rows left out, when they are hidden (issue #56)
};

// A map (not a vector) so a tab's ResultSet keeps its address while a grid menu points at it.
using BrowsedDetails = std::map<sqc::DetailTab, BrowsedDetail>;
// The Monitor pages' grids (issue #48), per connection: the same loaded-grid shape.
using MonitorGrids = std::map<sqc::MonitorView, BrowsedDetail>;


struct MessageLine {
    enum class Kind { Info, Ok, Error } kind = Kind::Info;
    std::wstring text;
    std::wstring sql;  // the statement, for errors (shown under the message)
};

// --- The Claude assistant (issues #13, #14, #15) -------------------------------------------

struct EntryLayout;  // AssistantPanel.cpp's cached text layouts for one entry

// One line of the chat as the panel shows it. The conversation sent to the API is kept
// separately (Chat::messages): the panel shows tool calls as one-line summaries, while the
// API needs the full blocks, thinking signatures included.
struct ChatEntry {
    enum class Kind { User, Assistant, Tool, Notice, Error } kind = Kind::Notice;
    std::wstring text;    // Markdown for User and Assistant; the summary for Tool
    std::wstring detail;  // User: the SQL attached; Tool: exactly what went back to Claude
    bool streaming = false;  // Assistant: still arriving; Tool: still running
    bool expanded = false;   // Tool: showing its detail
    // Error: a button under the message that opens where to fix it (the Claude Console for an
    // out-of-credit account or a refused key). Empty for no button. Issue #62.
    std::wstring actionLabel, actionUrl;
    std::shared_ptr<EntryLayout> layout;
};

struct Chat {
    sqc::json::Value messages = sqc::json::Value::MakeArray();  // the API conversation
    std::vector<ChatEntry> entries;

    // The question in progress. A failed or stopped turn is rolled back to turnStart (and its
    // entries removed, the question put back in the box), so what the panel shows is always
    // what Claude will see next time.
    bool busy = false;
    size_t turnStart = 0, turnEntries = 0;
    std::wstring turnText, turnAttachment;
    std::unique_ptr<sqc::ClaudeRequest> request;
    sqc::assistant::StreamAccumulator reply;
    int replyEntry = -1;
    double requestStarted = 0;
    int toolCalls = 0;  // this turn, against kMaxToolCalls
    struct PendingTool {
        uint64_t id;
        std::string toolUseId;
        int entry;
        bool done;
        sqc::json::Value result;
        uint64_t bridge = 0;  // Copilot (issue #105): the ChatToolPipe call to answer instead
    };
    std::vector<PendingTool> pending;

    sqc::assistant::Usage usage;  // this conversation, for the panel header
    std::wstring input, attachment;
    TextBoxState inputState;
    float scroll = 0;
    bool follow = true;  // keep the newest line in view while a reply streams in

    // GitHub Copilot (issue #105). A chat keeps the provider it was started with. Copilot holds
    // the conversation itself, in its session, so `messages` stays empty; the panel's entries
    // are kept when a turn fails or is stopped, because Copilot remembers it either way.
    bool copilot = false;
    std::unique_ptr<sqc::CopilotProcess> agent;
    std::string token;           // this chat's, for its tool calls (ChatToolPipe)
    std::string session;         // Copilot's session id, once session/new has answered
    std::string queued;          // the prompt waiting for the session to open
    std::string lastContext;     // the context Copilot was last sent (copilot::PromptText)
    int nextId = 1, initId = 0, newId = 0, promptId = 0;
    std::set<std::string> ourCalls;  // toolCallIds of calls to the app's own tools
};

struct KeyTestResult {
    int status = 0;
    std::wstring message;
};

// A tab that holds one database object's code (issue #17): which object, and how its text
// compares with the database's own copy. The file, if any, is the tab's path.
struct CodeLink {
    sqc::ObjectInfo object;
    sqc::code::Kind kind = sqc::code::Kind::Procedure;
    bool body = false;
    enum class State {
        Loading,        // waiting for the database's source
        Same,           // the tab says what the database says
        Differs,        // they differ: offer Compare / Sync / Use database version
        NotInRepo,      // no file for it on this branch yet: the tab shows the database's copy
        NotInDatabase,  // a file, but no such object in the database
        NoRepo,         // the connection has no git folder: just the database's copy
        Failed,         // the source could not be read; message says why
    } state = State::Loading;
    std::wstring dbScript;      // the database's copy as a script, from the last load
    std::wstring dbNormalized;  // its sqc::code::Normalize form, cached
    std::wstring message;
    uint64_t request = 0;        // the LoadSource answer this tab is waiting for
    bool fill = false;           // put the database's copy in the tab when it arrives
    bool syncing = false;        // the run in progress is a sync
    // A run changed the object inside an open transaction (SQLite DDL is transactional; with
    // autocommit off it waits for Commit). The comparison reads through the metadata
    // connection, which sees only committed definitions, so until then it would say the old
    // thing: the banner says why instead, and Commit/Rollback compares again.
    bool uncommitted = false;
    uint64_t comparedRevision = 0;  // the buffer revision the state was worked out for
};

// An editor tab: the SQL, its file (if saved), and the results of its last run.
struct Document {
    std::wstring title, path;
    sqc::TextBuffer buffer;
    EditorView view;
    std::vector<std::unique_ptr<ResultSet>> results;
    // Fetch more (issue #89): the last run's binds, to run its query again with them; the
    // limit for that one run; and the sort and filter to put back when it is in.
    std::vector<std::vector<sqc::BindValue>> runBinds;
    size_t fetchLimitOnce = 0;
    std::optional<sqc::RowView> restoreView;
    struct PendingExport {
        std::wstring path;
        sqc::ExportFormat format;
    };
    std::optional<PendingExport> exportAfterRun;  // Export every row (issue #92)
    bool editWhenRun = false;  // Edit data (issue #85): turn editing on when the rows are in
    // The edited rows while their Save runs (a run clears the results): put back if a statement
    // fails, so the edits are not lost with it.
    std::unique_ptr<ResultSet> unsavedEdits;
    std::vector<MessageLine> messages;
    int resultTab = 0;  // 0..results.size()-1 = result sets; results.size() = Messages; -1 = Output (issue #104)

    // The run in progress, or the last one.
    uint64_t runId = 0;
    bool running = false;
    double runStarted = 0;
    std::vector<std::wstring> runStatements;
    std::vector<int> runResultOf;  // statement index -> its result set, -1 if none yet
    bool runExplain = false;
    std::wstring explainedText;  // issue #96: what Explain was last asked about, for "Run with statistics"
    bool explainActual = false;  // the explain on its way is to run the statement
    int runOk = 0, runFailed = 0;
    double runSeconds = 0;
    std::wstring runSummary;  // the status bar's left-hand text after a run
    // The values last given for its variables (issue #87), by vars::Variable::key: the dialog
    // starts from them. Kept for the tab, not saved: a value is often a one-off, sometimes
    // sensitive, and a tab's file is plain text on disk.
    struct VariableValue {
        sqc::BindValue::Type type = sqc::BindValue::Type::Text;
        std::wstring text;
    };
    std::map<std::wstring, VariableValue> variables;
    // Run script as text (issue #104; ScriptOutput.cpp): the run's results as one log, in
    // script order, rather than a grid each. The results are still kept (results), so one
    // can be opened in a grid from the log; the Output tab replaces their tabs.
    bool textOutput = false;
    struct OutputLine {
        enum class Style : uint8_t { Plain, Statement, Note, Error };
        std::wstring text;
        Style style = Style::Plain;
        int result = -1;  // a line of this result's table: double-click opens it in a grid
    };
    std::vector<OutputLine> output;
    size_t outputWidest = 0;
    float outputScroll = 0, outputScrollX = 0;

    std::unique_ptr<Chat> chat;  // its assistant conversation, created on first use (issue #13)
    std::unique_ptr<CodeLink> code;  // set when the tab holds a database object's code (issue #17)
    bool lineFeeds = false;          // its file used LF line ends, so saving keeps them

    bool restoredDirty = false;  // differed from its file when the app last closed
    bool Dirty() const { return buffer.Modified() || restoredDirty; }
    std::wstring DisplayTitle() const;
};

// The SQL editor's find bar (issue #83). One for the app, as in Toad and Notepad: it searches
// whichever tab is showing, and keeps what was typed when the tab changes.
struct EditorFind {
    bool open = false, replace = false;  // replace: the second row, Ctrl+H
    std::wstring text, with;
    TextBoxState textState, withState;
    sqc::FindOptions options;
    // Find in the selection: offsets into the tab's text, taken when it was turned on (or when the
    // bar opened over a selection of several lines, as in VS Code).
    bool inSelection = false;
    uint32_t rangeFrom = 0, rangeTo = 0;
    uint32_t origin = 0;  // typing selects the first match from here: where the caret was
    std::wstring notice;  // "Replaced 4", shown for a moment in place of the count
    double noticeAt = -10;
    // What the matches were found for. Any difference searches again; a change of the text
    // alone (an edit) keeps the selection, a change of the query moves it to the first match.
    const Document* doc = nullptr;
    uint64_t revision = ~0ull;
    std::wstring searched = L"\x1f";
    sqc::FindOptions searchedOptions;
    bool searchedInSelection = false;
    uint32_t searchedFrom = 0, searchedTo = 0;
    sqc::FindResult result;
    int current = -1;  // the match the selection is, -1 when it is none of them
};

// A package or type opened in the object tree (issue #22): its parts, loaded the first time
// it is expanded and again on each refresh while it stays open.
struct MembersNode {
    bool expanded = false, loading = false, loaded = false;
    std::vector<sqc::ObjectMember> members;
};

// The object tree's model: schemas, filled lazily as they are expanded.
struct SchemaNode {
    std::string name;
    bool expanded = false, loading = false, loaded = false;
    std::vector<sqc::ObjectInfo> objects;
    bool groupExpanded[sqc::kObjectTypeCount] = {true};  // by ObjectType: Tables open, the rest closed
    // Keyed by MembersKey(object). Only objects that have been expanded have an entry.
    std::map<std::string, MembersNode> members;
};
std::string MembersKey(const sqc::ObjectInfo& object);

// The value viewer (issue #97, ValueViewer.cpp): one cell's value as text, as JSON or XML laid
// out, as hex or as an image. When the grid has only the start of a binary value, the whole of
// it is read by the row's key.
struct ValueViewer {
    enum class Mode { Text, Formatted, Hex, Image };
    bool open = false;
    Document* doc = nullptr;  // where it came from: checked against docs before use
    ResultSet* rs = nullptr;
    int row = -1, col = -1;
    std::wstring title, columnType;
    sqc::Cell cell;           // the value: whole, or the grid's preview of it
    std::string bytes;        // a binary value's bytes (from the preview until the whole is read)
    bool whole = true;
    bool loading = false;
    uint64_t request = 0;
    std::wstring note;        // only part of it, and why; or a read that failed
    Mode mode = Mode::Text;
    std::wstring formatKind;  // L"JSON", L"XML" or empty
    std::wstring formatted, formatError;
    std::string imageFormat;
    // What is drawn, as lines (wrapped to the width): rebuilt when the mode or width changes.
    std::wstring shown;
    std::vector<std::pair<size_t, size_t>> lines;
    float linesWidth = 0;
    Mode linesMode = Mode::Hex;
    float scroll = 0;
    ComPtr<ID2D1Bitmap> bitmap;
    ID2D1DeviceContext* bitmapDc = nullptr;
    bool decodeFailed = false;
    UINT imageW = 0, imageH = 0;
    double openedAt = 0;
};

// The import dialog (issue #91, ImportDialog.cpp): a CSV or Excel file into a new table or one
// that is there.
struct ImportDialog {
    bool open = false;
    uint64_t workspace = 0;     // the connection it imports into
    std::string schema;         // where a new table goes
    sqc::ObjectInfo existing;   // opened on a table: it (name empty: opened on a schema)
    std::wstring path;
    bool xlsx = false;
    std::string text;           // a CSV file, as UTF-8
    std::string bytes;          // an Excel file
    std::vector<std::string> sheets;
    int sheet = 0;
    int delimiter = 0;          // Auto , ; Tab |
    char detected = ',';
    bool header = true;
    int dates = 0;              // as sqc::import::DateOrder
    std::wstring readError;
    std::shared_ptr<sqc::import::Table> table;
    sqc::ResultData preview;    // its first rows, for the grid
    GridState previewGrid;
    std::vector<sqc::import::Guess> guesses;
    bool toNew = true;
    std::wstring tableName;
    TextBoxState tableBox;
    struct NewColumn {
        bool include = true;
        std::wstring name, type;
        TextBoxState nameBox, typeBox;
    };
    std::vector<NewColumn> newColumns;  // by file column
    std::vector<sqc::ColumnInfo> tableColumns;
    std::vector<int> mapping;           // by table column: the file column it takes, or -1
    bool columnsLoading = false;
    uint64_t columnsRequest = 0;
    std::wstring columnsError;
    int commit = 0;                     // at the end, every 1,000 rows, not at all
    float scroll = 0;
    bool running = false, finished = false, resultError = false, created = false;
    uint64_t run = 0, done = 0, total = 0, refusedCount = 0;
    std::wstring result;
    std::vector<std::string> refused;
    double openedAt = 0;
};

// The table designer (issue #90, TableDesigner.cpp): a table's columns, keys and indexes,
// foreign keys and checks, as rows to edit; Review SQL runs them as an object action.
struct DesignerDialog {
    bool open = false;
    uint64_t workspace = 0;
    bool creating = true;
    sqc::ObjectInfo object;      // the table; creating: its schema in object.schema
    sqc::design::Table before;   // as loaded (creating: empty but for the schema)
    int loading = 0;             // catalog answers still to come
    uint64_t columnsRequest = 0, fkRequest = 0, checkRequest = 0, extrasRequest = 0, commentRequest = 0;
    std::wstring loadError, checksNote;
    std::wstring tableName, comment;
    TextBoxState nameBox, commentBox;
    struct ColumnRow {
        std::wstring name, type, def, comment;
        bool nullable = true, key = false;
        std::string original, extra;
        TextBoxState nameBox, typeBox, defBox, commentBox;
    };
    struct IndexRow {
        std::wstring name, columns;
        bool unique = false, constraint = false;
        std::string original;
        TextBoxState nameBox, columnsBox;
    };
    struct ForeignKeyRow {
        std::wstring name, columns, refTable, refColumns;
        std::string onDelete, original;
        TextBoxState nameBox, columnsBox, refBox, refColumnsBox;
    };
    struct CheckRow {
        std::wstring name, expression;
        std::string original;
        bool loaded = false;
        TextBoxState nameBox, expressionBox;
    };
    std::vector<ColumnRow> columns;
    std::vector<IndexRow> indexes;
    std::vector<ForeignKeyRow> foreignKeys;
    std::vector<CheckRow> checks;
    int tab = 0;
    float scroll = 0;
    bool awaiting = false, awaitingRebuild = false;  // its action is out for confirmation or running
    double openedAt = 0;
};

// The ER diagram (issue #99, ErDiagramDialog.cpp): a schema, or focus and its neighbours.
struct DiagramDialog {
    bool open = false;
    uint64_t workspace = 0;
    std::string schema, focus;
    uint64_t request = 0;
    bool loading = false;
    std::wstring error;
    sqc::er::Diagram diagram;
    bool laidOut = false, fitPending = true;
    float zoom = 1, panX = 0, panY = 0;
    int dragTable = -1, selected = -1;
    float lastX = 0, lastY = 0;
    std::wstring note;  // "Saved ...", for a few seconds
    double noteAt = 0, openedAt = 0;
};

// Schema compare (issue #95, SchemaCompareDialog.cpp). Its two sides may be two workspaces.
struct CompareDialog {
    bool open = false;
    uint64_t sourceWs = 0, targetWs = 0;  // Workspace::id; targetWs 0 = not picked
    std::string sourceSchema, targetSchema;
    uint64_t sourceRequest = 0, targetRequest = 0;
    int loading = 0;  // answers still to come
    std::wstring error;
    std::vector<sqc::design::Table> source, target;
    // The target is the git folder's table files for targetSchema (issue #111), not a
    // connection: targetWs is then the source's, and the files are read when Compare is pressed.
    bool targetGit = false;
    std::wstring gitFolder;  // the source workspace's instance root when opened; empty = none
    std::map<std::string, std::string> files;  // table name -> its file's bytes
    sqc::Dialect dialect = sqc::Dialect::MySql;
    std::vector<sqc::compare::Entry> entries;
    int selected = 0;
    bool showSame = false;
    float listScroll = 0, diffScroll = 0;
    int diffFor = -1;  // the entry left/right/diff were made for
    std::vector<std::string> left, right;
    std::vector<std::pair<int, int>> diff;
    double openedAt = 0;
};

struct DialogState {
    bool open = false;
    std::wstring title, message, primary, secondary;
    bool destructive = false;
    std::function<void()> onPrimary, onSecondary;
    // A third button, after the other two (issue #63: Commit, Edit first, Cancel). When there is
    // one, Escape presses it rather than the second.
    std::wstring tertiary;
    std::function<void()> onTertiary;
    double openedAt = 0;
    bool monospace = false;  // message is SQL or a long value: show it in the editor font
    // Monospace only: prose shown above the text box. Without it a dialog explaining what some
    // SQL does had to put the explanation in the editor font too, and squeezed the SQL out of the
    // box it was sized for (found screen-testing issue #41).
    std::wstring note;
    float scroll = 0;
    // A box to type in, under the message (issue #77: a breakpoint's condition and hit count):
    // Enter or the first button hands the text to onInput; Escape or the second cancels.
    bool input = false;
    std::wstring inputText, placeholder;
    TextBoxState inputState;
    std::function<void(std::wstring)> onInput;
};

// The connection's git working copy (issue #17), as last read by the git worker.
struct GitState {
    std::wstring folder;  // the instance root: the profile's git folder; empty = none
    uint64_t generation = 0;  // bumps when the folder changes, so a stale answer is dropped
    bool loading = false;
    sqc::git::RepoInfo info;
    std::vector<sqc::git::Change> changes;
    sqc::git::Branches branches;
    std::vector<std::wstring> excluded;  // changes the user unticked for the next commit
    std::wstring busy;                   // the operation running ("Pushing..."), empty when idle
    std::wstring result;                 // what the last operation said
    bool resultOk = true;
    std::wstring commitMessage;
    TextBoxState commitState;
    float scroll = 0;
    float contentH = 0;  // as the panel last measured it: the scroll is clamped to it before drawing (issue #66)
    bool Ready() const { return !folder.empty() && info.ok; }
    std::wstring BranchLabel() const { return info.branch.empty() ? (info.head.empty() ? L"" : L"detached at " + info.head) : info.branch; }
};

// The Source control panel's branch picker (issue #29): a dropdown drawn by the app, anchored
// under the branch button. See PaintBranchFlyout for why it is not a native menu.
struct BranchFlyout {
    bool open = false;
    Rect anchor{};  // the branch button, as last drawn
    Rect rect{};    // the flyout as last drawn: the page doesn't see the mouse while it is open
    std::wstring filter;  // finds a branch, or names a new one
    TextBoxState filterState;
    int hot = 0;  // the highlighted row, by keyboard or mouse
    float scroll = 0;
    bool scrollToHot = false;  // the keyboard moved hot: bring it into view
    bool anchorSeen = false;   // the button was drawn this frame; if not (dock hidden, page left), close
    float lastMouseX = 0, lastMouseY = 0;  // hover moves hot only when the mouse moves, not under the keyboard
};

// One entry of an app-drawn menu (Menus.cpp, issue #30). An item with no label is a separator.
struct MenuItem {
    std::wstring label;
    std::wstring hint;  // right-aligned and dimmed: a shortcut ("Ctrl+C") or a detail
    bool checked = false;
    bool enabled = true;
    std::function<void()> action;  // runs after the menu has closed
    static MenuItem Separator() { return {}; }
};

// leading: the page's own commands for the row, shown first (issue #59).
void ShowResultGridMenu(class App& app, ResultSet* rs, std::vector<MenuItem> leading = {});  // EditorPage.cpp

// The open menu: right-click menus open at the mouse, dropdowns under their control.
struct MenuState {
    bool open = false;
    std::vector<MenuItem> items;
    bool anchored = false;  // under `anchor` (a dropdown), else at `at` (the mouse)
    Rect anchor{};
    float atX = 0, atY = 0;
    Rect rect{};
    int hot = -1;  // the highlighted item, by keyboard or mouse; -1 = none
    float scroll = 0;
    bool scrollToHot = false;
    float lastMouseX = 0, lastMouseY = 0;
    bool fresh = false;  // opened during this frame
};

// The Database export page (issue #28). Export used to write straight into the git folder,
// from a section of the Source control panel, which mixed the database's drift with whatever
// was being edited there and overwrote files before anyone saw what had changed. Now it
// writes to a temporary folder, the page lists how that differs from the branch's commit,
// and only the ticked differences are copied into the git folder - to be committed from the
// Source control panel like any other change.
struct ExportEntry {
    sqc::code::ExportDifference diff;
    std::wstring schema, type, name;  // for the table, from the path
    bool ticked = true;
    bool localEdits = false;  // the git folder's file has uncommitted edits, which copying overwrites
    bool copied = false;
};

struct ExportState {
    std::vector<std::string> schemas;  // ticked; the session's own to start with
    bool schemasChosen = false;
    bool exporting = false, comparing = false;
    uint64_t request = 0;
    size_t done = 0, total = 0;
    std::wstring current;  // the object being exported
    std::shared_ptr<std::atomic<bool>> cancel;
    std::wstring tempFolder;  // where the last export went; replaced by the next
    bool compared = false;    // entries hold a comparison
    std::vector<ExportEntry> entries;
    size_t same = 0;          // files the export and the branch agree on
    std::wstring branch;      // what the comparison was against
    std::wstring result;      // what the last step said
    bool resultOk = true;
    TableState table{0, -1, -1, false};
    int sortedBy = -2;
    bool sortedDesc = false;
};

// One open connection and everything that belongs to it: its session, its editor tabs, its
// object tree and schema browser, and its git working copy. The connections panel lists
// them; switching connection switches all of it at once, so a tab only ever runs against the
// connection it was opened under. Before any connection is open there is one workspace with
// no profile, holding the scratch tabs; the first connection to open takes those tabs over.
// A git_compare_database call (issue #67) waiting for its schema's export: the session's
// ExportFinished carries the request id it is filed under in Workspace::assistantCompares.
struct AssistantCompare {
    uint64_t tool = 0;  // the tool call to answer
    std::wstring schema, object, folder;  // folder: the temporary one the export writes
    std::function<void(std::string, std::string, bool)> answer;
};

namespace sqc {
class OracleDebugger;
}

// A PL/SQL debug run (issues #49, #50; DebugRun.cpp). One at a time, app-wide: it holds two
// sessions of its own and, while stopped, the target's locks. Each command - start, continue,
// a step - runs on a thread of its own, because each waits until the code stops again; the
// answer comes back through WM_APP_CALLBACK. busy is set while one is out, so commands never
// overlap on the debugger's session.
// What the Debug panel shows of a stop (issue #52), gathered on the command's own thread right
// after the stop, so a stop and its values arrive together.
struct DebugInspection {
    std::vector<sqc::debug::Frame> stack;
    int frame = 0;  // the frame the locals and watches are of: 0, or one picked in the stack
    std::vector<sqc::debug::Variable> locals, watches;
    std::vector<sqc::debug::PackageValues> packages;
    std::vector<std::string> output;  // DBMS_OUTPUT written since the last read
    std::wstring error;
};

struct DebugRun {
    enum class State { Starting, Running, Stopped, Ending } state = State::Starting;
    uint64_t workspace = 0;  // the workspace it was started in
    std::wstring profileId;
    std::wstring title;       // the tab the block came from, for the bar's caption
    const Document* origin = nullptr;  // that tab, compared but never followed (it may be closed)
    int originLine = 0;       // the tab line the block starts on: an anonymous block's line 1
    std::shared_ptr<sqc::OracleDebugger> engine;
    bool busy = false;
    sqc::debug::Stop stop;     // the last stop
    // Issue #77: by breakpoint number, the stops so far whose condition held, for hit counts.
    std::map<int, int> hits;
    // Issue #78: the locals opened in the panel, by name ("R", "R.ITEMS(2)"). Kept while the run
    // lasts, so a record stays open from stop to stop as the user steps.
    std::set<std::string> expanded;
    std::wstring where;        // "ACME.SQC_T_DBG, line 7", for the bar
    std::wstring note;         // the last error or warning, shown in the bar
    // The breakpoints set in this run, by "OWNER.NAME.body:line", and DBMS_DEBUG's number for each.
    std::map<std::wstring, int> set;
    bool stopping = false;     // the user chose Stop: the error the abort causes is not a failure
    // The Debug panel (issue #52).
    DebugInspection seen;
    std::map<std::string, std::string> before;  // "L|unit|NAME", "P|PKG.NAME", "W|EXPR" -> value at the previous stop
    std::vector<std::string> changed;           // those keys whose value changed at this stop
    std::vector<std::wstring> output;           // the run's DBMS_OUTPUT so far
    std::string editing;                        // the local whose value is being changed
    std::wstring editText, watchText;
    TextBoxState editState, watchState;
    float panelScroll = 0;
    Settings::DockTab returnTab = Settings::DockTab::Assistant;  // the dock tab to go back to after
    bool returnHidden = false;                                    // the dock was hidden before the run
};

// The Execute / Debug dialog (issue #51; CallDialog.cpp): a routine's arguments, a value for
// each, and the block calling it with them.
struct CallDialog {
    bool open = false, loading = false;
    bool debug = false;  // opened as Debug...: Debug is the main button
    sqc::Dialect dialect = sqc::Dialect::Oracle;  // SQL Server's arguments and call (issue #122)
    uint64_t workspace = 0, request = 0;
    std::wstring profileId, error;
    sqc::ObjectInfo object;
    std::string member;  // the package's routine; empty: choose among them all
    std::vector<sqc::call::Routine> routines;
    int selected = -1;
    struct Field {
        sqc::call::Value value;
        TextBoxState state;
    };
    std::vector<Field> fields;  // one per argument of the selected routine
    float listScroll = 0, argsScroll = 0;
};

// The values asked for before a run whose statements have bind or substitution variables
// (issue #87; VariablesDialog.cpp).
struct VariablesDialog {
    bool open = false;
    Document* doc = nullptr;  // checked against docs before use: the tab may have closed
    bool explain = false;     // for an explain plan: the one statement, wrapped once filled in
    bool script = false;      // from Run script: may show as text (issue #104)
    sqc::vars::Scan scan;
    struct Field {
        sqc::vars::Variable var;
        sqc::BindValue::Type type = sqc::BindValue::Type::Text;
        std::wstring text, error;
        TextBoxState state;
    };
    std::vector<Field> fields;  // one per variable, in the order they appear
    float scroll = 0;
};

// A schema browser action running (issue #41): its run's events come here, not to a tab.
struct ObjectActionRun {
    uint64_t runId = 0;  // 0: none
    sqc::ObjectInfo object;
    sqc::actions::Action action;
    std::wstring error, failedSql;  // the first failure
};

using AssistantCompares = std::map<uint64_t, AssistantCompare>;

// The assistant changing the database (AssistantWrites.cpp, issue #69). Its run_statement,
// commit and rollback calls queue here and go one at a time: each may need a dialog, and the
// editor's session runs one thing at a time anyway.
struct AssistantWrite {
    uint64_t tool = 0;  // the tool call to answer
    sqc::assistant::ToolCall call;
};
struct AssistantRun {
    uint64_t runId = 0, tool = 0;  // runId 0: none running
    std::wstring statement;
    std::vector<sqc::Column> columns;
    std::vector<sqc::Row> rows;  // the first kAssistantRows
    bool more = false, error = false, results = false;
    int64_t affected = -1;
    std::string message;
    double elapsed = 0;
    // run_step (issue #71): the step's statements, expanded, and what each did so far.
    bool step = false;
    std::wstring stepFile;
    std::vector<sqc::scripts::ExpandedStatement> script;
    size_t finished = 0;  // statements reported so far
    std::string log;
    std::wstring schemaBefore;  // CURRENT_SCHEMA before the step, put back after it
};
// The active change request (issue #71), per connection: set_change_request sets it, and the
// step tools work in its folder.
struct ChangeRequest {
    std::wstring id;
    std::wstring folder;  // relative to the instance root: _Scripts\2026\1234
    // Files (relative to the instance root, upper case) the assistant wrote on this connection.
    // A file with uncommitted changes the user made is never overwritten; one the assistant
    // wrote itself may be rewritten as it fixes its work.
    std::set<std::wstring> written;
    std::set<std::wstring> branchDeclined;  // IDs (upper case) the user kept off their own branch (issue #72)
};

// How the open transaction is described: "uncommitted changes", or "an open transaction holding locks"
// when it changed nothing but holds locks (issue #54). Empty when there is none.
std::wstring TransactionWords(bool pendingChanges, bool locksOnly);

struct Workspace {
    uint64_t id = 0;  // routes session events (WM_APP_SESSION's wParam) to this workspace

    sqc::ConnectionProfile current;  // the profile of this workspace's session; empty id = unconnected
    bool connected = false, connecting = false;
    std::wstring serverVersion, schemaName, connectError;
    // Issue #117: the SQL Server database the session is in, and the ones it can switch to
    // (empty for the engines with one catalog per connection).
    std::wstring databaseName;
    std::vector<std::wstring> databases;
    bool pendingChanges = false, autocommit = false;
    // With pendingChanges: nothing changed, but the transaction holds locks (issue #54). The
    // prompts are the same; only the words differ.
    bool pendingLocksOnly = false;

    std::vector<std::unique_ptr<Document>> docs;
    size_t activeDoc = 0;

    std::vector<SchemaNode> schemas;
    bool schemasLoading = false;
    float treeScroll = 0;
    sqc::ObjectInfo browsed;
    bool browsedLoaded = false, browsedLoading = false;
    std::vector<sqc::ColumnInfo> browsedColumns;
    std::vector<sqc::IndexInfo> browsedIndexes;
    std::string browsedDdl;
    std::string browsedDdlError;  // why the DDL could not be produced (issue #34)
    BrowsedDetails browsedDetails;  // issue #34
    MonitorGrids monitor;           // issue #48
    std::string browsedSchema;

    GitState git;
    ExportState dbExport;  // issue #28
    AssistantCompares assistantCompares;  // issue #67, by export request
    ObjectActionRun objectAction;  // issue #41
    std::deque<AssistantWrite> assistantWrites;  // issue #69: waiting their turn
    AssistantRun assistantRun;                   // the one running
    uint64_t assistantTxnTool = 0;               // a commit or rollback the assistant asked for
    bool assistantAsking = false;                // its dialog is open
    ChangeRequest changeRequest;                 // issue #71
    uint64_t assistantRestoreRun = 0;            // putting CURRENT_SCHEMA back after a step
    std::wstring objectActionNote;  // what the last action did, for the schema browser's caption
    bool objectActionNoteOk = true;

    std::unique_ptr<sqc::Session> session_;
    std::shared_ptr<std::atomic<bool>> notifyPending_ = std::make_shared<std::atomic<bool>>(false);

    bool Unconnected() const { return current.id.empty(); }
};

class App;

// App's per-connection state lives in the active Workspace, but several hundred lines across
// the pages and App itself read it as app.docs, app.current, git.folder... Rather than rewrite
// every one of them (and risk a local of the same name quietly capturing a rewritten use), each
// is an MSVC property that forwards to the active workspace. This build is MSVC-only already
// (Win32, Direct2D, cl through Ninja), so the extension costs nothing in portability. Code
// that must act on a workspace other than the active one switches to it with WorkspaceScope.
#define SQC_WORKSPACE_FIELD(type, name)                       \
    type& WorkspaceGet_##name() const { return ws_->name; }   \
    type& WorkspacePut_##name(type v) { return ws_->name = std::move(v); } /* chains: a = b = false */ \
    __declspec(property(get = WorkspaceGet_##name, put = WorkspacePut_##name)) type name;

// The Connections page: saved connections on the left, the chosen one's form on the right.
// It was a dialog over the page (issue #5) until the form outgrew one - the assistant's access,
// the instance picker and a new instance's fields made it taller than a small window - and
// became the page itself (issue #74), which also gave the list room to say what is connected.
class ConnectionEditor {
public:
    explicit ConnectionEditor(App& app) : app_(app) {}
    // asNew starts on a blank "New connection" form rather than a saved one.
    void Open(const std::wstring& selectId, bool asNew = false);
    bool Started() const { return started_; }
    void Forget() { started_ = false; }  // Cancel: the next visit starts from what is saved
    void Paint(const Rect& content);
    bool HandleKey(UINT key);  // Enter / Escape / Tab; true = handled
    void OnTested(int number, const sqc::TestResult& result);
    // Picks an instance for the connection on the form, and takes its engine (issue #116).
    void UseInstance(const std::wstring& id);

private:
    void Select(int index);
    void NewProfile(sqc::EngineKind engine);
    sqc::ConnectionProfile FormProfile() const;
    std::wstring Validate() const;
    void Save();
    void Connect();
    void Test();
    void DeleteSelected();
    void PaintList(const Rect& r);
    void PaintForm(const Rect& r);
    float PaintFields(float x, float y, float w);  // the scrolling part of the form; returns its bottom
    void PaintFooter(float x, const Rect& r);  // Test connection, Cancel, Save, Connect
    void PickInstance(const Rect& anchor);  // the instance dropdown's menu
    const sqc::InstanceProfile* FormInstance() const;  // the picked one, or null

    App& app_;
    bool started_ = false;
    int selected_ = -1;  // index into app_.profiles; -1 = a new, unsaved profile
    float listScroll_ = 0;
    float formScroll_ = 0, formContentH_ = 0;  // the form scrolls when the window is short
    sqc::ConnectionProfile form_;
    TextBoxState nameState_, userState_, passwordState_, schemaState_;
    // Where the connection logs in is its instance (issue #23), picked from the dropdown; the
    // server's host, port, service or file, and the engine, are the instance's alone (issue
    // #116). A server not listed is added on the Instances tab, which comes back here.
    std::wstring error_;
    int testNumber_ = 0;
    bool testing_ = false;
    bool testOk_ = false;
    std::wstring testMessage_;
};

// A terminal tab of the editor's bottom dock (issue #36): a console program and its screen.
// They belong to the app, not to an editor tab or a connection, so they stay put as tabs and
// connections change.
struct Terminal {
    uint64_t id = 0;
    std::wstring name;  // what was started: PowerShell, Command Prompt
    bool database = false;  // a database client: the tab shows the database icon
    // Logged in to a connection (issue #38): the tab is named for it and drawn in its colour.
    sqc::Environment environment = sqc::Environment::None;
    // The password still to be typed at the client's "Enter password:" prompt, and until when:
    // given up after that, so a prompt the user meets later (a CONNECT of their own) is not
    // answered with it. Cleared once typed.
    std::wstring pendingPassword;
    ULONGLONG passwordUntil = 0;
    // A command to type once the client is at its prompt (issue #40: @script), and until when.
    std::wstring pendingCommand;
    ULONGLONG commandUntil = 0;
    // What was started, so Restart can start it again in the same tab (issue #39). A connected
    // client's connection, to type its password again: looked up then, not kept here.
    std::wstring command, folder, connectionId;
    bool typePassword = false;
    // sqlcmd (issue #109): the program is sqlcmd; whether it has reached its "1>" prompt; and the
    // server it was given, remembered for the next sqlcmd once it does.
    bool sqlcmd = false, reachedPrompt = false;
    bool ssh = false;  // the built-in SSH (issue #113): its secret goes only to ssh's own prompts
    std::wstring sqlcmdServer;
    // The mouse selection (issue #39), by line number so it stays on its text as output scrolls.
    bool selecting = false, hasSelection = false;
    sqc::term::TextPos selAnchor, selCaret;
    // Find (Ctrl+Shift+F): the bar over the terminal, its matches and the current one.
    bool findOpen = false;
    std::wstring findText;
    TextBoxState findState;
    std::vector<sqc::term::Match> matches;
    int match = -1;
    std::wstring matchedText;   // what matches were found for, and on which version of the screen
    uint64_t matchedVersion = 0;
    // Renaming the tab, in place (double-click or the menu); renamed = keep the name on Restart.
    bool renaming = false, renamed = false;
    std::wstring renameText;
    TextBoxState renameState;
    std::unique_ptr<TerminalSession> session;
    sqc::term::Screen screen{80, 24};
    bool exited = false;
    int scroll = 0;  // lines scrolled back from the bottom
};

class App {
public:
    App();
    ~App();
    int Run(HINSTANCE instance, int show);

    // --- services the pages use ---
    void Navigate(Page page);
    void Invalidate() const { InvalidateRect(hwnd_, nullptr, FALSE); }
    void Defer(std::function<void()> action) { deferred_.push_back(std::move(action)); }
    void ShowMessage(std::wstring title, std::wstring message);
    // Back to the connection being edited, with this instance picked (issue #116).
    void ReturnToConnectionWithInstance(const std::wstring& instanceId);
    void Confirm(std::wstring title, std::wstring message, std::wstring primary, bool destructive,
                 std::function<void()> onPrimary, std::wstring secondary = L"Cancel",
                 std::function<void()> onSecondary = nullptr);
    void ShowValue(std::wstring title, std::wstring value);  // cell / DDL viewer with Copy
    // Asks for one line of text (issue #77), initial in the box and selected.
    void Prompt(std::wstring title, std::wstring message, std::wstring initial, std::wstring placeholder,
                std::wstring primary, std::function<void(std::wstring)> onInput);
    void SubmitDialog();  // the dialog's first button, or Enter
    void ApplyTheme();
    void SaveSettings() { settings.Save(); }
    double Now() const;
    HWND Hwnd() const { return hwnd_; }

    // Updates (SelfUpdate.cpp): latest.json on the release share is read at startup; a newer
    // version is offered, and on yes installed with an elevated msiexec and relaunched.
    void CheckForUpdate();
    void OfferUpdate(const sqc::update::Manifest& manifest);
    void InstallUpdate(const sqc::update::Manifest& manifest);
    // The per-user install finding the old per-machine one and offering to remove it (issue #31).
    // True if it asked: the update check then waits for the next start (one dialog at a time).
    bool OfferRemoveMachineInstall();

    // Terminals (TerminalPanel.cpp, issue #36): tabs of the editor's bottom dock, after Messages.
    std::vector<std::unique_ptr<Terminal>> terminals;
    int shownTerminal = -1;          // the one shown in place of the tab's results, or -1
    bool terminalMaximized = false;  // the terminal over the whole editor: "full page"
    // The character of a key the find or rename box has already acted on (issue #39). Enter or
    // Escape there hands the keyboard back to the terminal on WM_KEYDOWN, and the WM_CHAR that
    // follows would then reach the program: an Enter that ran the shell's line, found
    // screen-testing the rename. Dropped once, by TerminalChar.
    wchar_t terminalSwallowChar = 0;
    // A profile whose program was found, with the path it was found at (issue #37).
    struct TerminalChoice {
        sqc::term::Profile profile;
        std::wstring path;  // empty: not found (a custom profile is listed anyway, disabled)
    };
    std::vector<TerminalChoice> TerminalChoices() const;
    void NewTerminal();  // the first profile found: PowerShell 7, else Windows PowerShell
    void NewTerminal(const TerminalChoice& choice);
    // The built-in sqlcmd (issue #109): on the remembered server, or asks for one first.
    void NewSqlcmd(const TerminalChoice& choice, bool askServer);
    // The built-in SSH (issue #113): to `target`, typing `secret` (a password or a key's
    // passphrase) at ssh's prompt if there is one; or, with askHost, asks for a host first.
    void NewSsh(const TerminalChoice& choice, sqc::term::SshTarget target, std::wstring secret, bool askHost);
    void ShowTerminalMenu(const Rect& anchor);  // "New terminal": the profiles
    // Issue #38: the connection's own client (SQL*Plus, mysql, sqlite3) started logged in to it.
    // The menu item for it - "Open in SQL*Plus" - disabled with the reason when the client is
    // not on this machine; and the starting, which asks first on Production.
    MenuItem ConnectedClientItem(const sqc::ConnectionProfile& profile);
    // thenRun: a command to type at the client's first prompt (issue #40); confirmed: the
    // Production question has been asked already.
    void OpenConnectedClient(const sqc::ConnectionProfile& profile, std::wstring thenRun = {}, bool confirmed = false);
    // Issue #40: the editor's tab run as a script by the connection's own client (@file in
    // SQL*Plus, source in mysql, .read in sqlite3), in its terminal - opened if there is none;
    // and the editor's selection typed into the terminal shown.
    void RunTabInClient();
    void SendSelectionToTerminal();
    Terminal* ConnectionTerminal(const std::wstring& connectionId);  // its live client, if open
    void SendWhenAtPrompt(Terminal& t, std::wstring command);
    // Right-click on a connection (title-bar pill, connections panel): its terminal, and so on.
    void ShowConnectionMenu(const sqc::ConnectionProfile& profile, const Rect* anchor);
    // Starts term's program and shows it, or says why not. term's name, icon and the rest are set.
    void StartTerminal(std::unique_ptr<Terminal> term, const std::wstring& command, const std::wstring& folder);
    void CloseTerminal(size_t index);  // asks first if its program is still running
    // Issue #39. The terminal's menu (right-click on it or on its tab): copy, paste, find,
    // rename, restart, close.
    void ShowTerminalContextMenu(size_t index, const Rect* anchor);
    void RestartTerminal(size_t index);    // asks first if its program is still running
    void StartRenameTerminal(size_t index);
    void FinishRenameTerminal(Terminal& t, bool keep);  // keep: take the typed name (Enter, or a click away)
    void TerminalPaste(Terminal& t);       // a multi-line paste into a database client asks first
    void TerminalCopy(Terminal& t);
    void OpenTerminalFind(Terminal& t);
    void FindInTerminal(Terminal& t, int step);  // -1 = the older match, +1 = the newer
    bool TerminalOverlayKey(UINT key);     // Enter and Escape in the find and rename boxes
    // Find and replace in the SQL editor (issue #83), EditorFind.cpp.
    EditorFind editorFind;
    void OpenEditorFind(bool replace);   // Ctrl+F, Ctrl+H
    void CloseEditorFind();
    void FindNextInEditor(bool backward);  // F3, Shift+F3, Enter in the find box
    void ReplaceInEditor();                // the selected match, then on to the next
    void ReplaceAllInEditor();             // one edit, so one undo step
    bool EditorFindKey(UINT key);
    void UpdateEditorFind(Document& d);    // before the editor is drawn: the matches, found again when stale
    Rect EditorFindRect(const Rect& editor) const;
    void PaintEditorFind(Document& d, const Rect& bar);
    void OpenTerminalLink(const sqc::term::Link& link);
    Terminal* ShownTerminal();
    bool TerminalFocused();
    bool TerminalKey(UINT key);      // from HandleShortcut while a terminal has the keyboard
    void TerminalChar(wchar_t ch);   // WM_CHAR while a terminal has the keyboard
    void OnTerminalEvents(uint64_t id);
    int RunningTerminals() const;
    wchar_t terminalSurrogate_ = 0;  // the first half of a character from WM_CHAR
    uint64_t nextTerminalId_ = 1;
    bool terminalsConfirmed_ = false;  // closing: "end the running terminals?" was answered

    // Connections
    void ReloadProfiles();  // and the instances (issue #23)
    int FindProfile(const std::wstring& id) const;
    int FindInstance(const std::wstring& id) const;
    void ConnectTo(const sqc::ConnectionProfile& profile);
    void Disconnect();
    // The Connections page, on selectId (or the current / last-used connection), remembering the
    // page to go back to on Connect, Cancel or Escape.
    void OpenConnections(const std::wstring& selectId = {}, bool asNew = false);
    void LeaveConnections();
    bool Connected() const { return session_ && connected; }
    sqc::Dialect CurrentDialect() const {
        return session_ ? session_->SqlDialect() : sqc::Dialect::MySql;
    }

    // Editor
    Document* ActiveDoc() { return docs.empty() ? nullptr : docs[activeDoc].get(); }
    Document& NewDocument(std::wstring text = {}, std::wstring title = {});
    void CloseDocument(size_t index);
    void OpenFile();
    void OpenFilePath(const std::wstring& path);  // as OpenFile, without the dialog
    bool SaveDocument(Document& doc, bool saveAs);
    void ExecuteCurrent();  // F9: selection, or the statement at the caret
    void RunScript();       // F5: selection, or the whole script
    // Issue #96: Shift+F9 the plan; Ctrl+Shift+F9 (actual) the statement run with statistics.
    void Explain(bool actual = false);
    void ExplainText(Document& d, std::wstring text, bool actual);
    sqc::plan::Server PlanServer() const;
    const sqc::plan::Plan* PlanOf(Document& d, ResultSet& rs);
    uint64_t planTag_ = GetTickCount64() * 1000;  // unique to each explain, across runs of the app
    void StopRun();
    void Commit();
    void Rollback();
    void RunInNewTab(std::wstring sql);  // e.g. "Query top rows" from the object tree
    void ExportResult(const ResultSet& result);
    void WriteExport(const ResultSet& result, const std::wstring& path, sqc::ExportFormat format);  // issue #92
    void CopyResult(const ResultSet& result, bool headers);

    // Objects
    void RefreshTree();
    // Issue #117: moves the session (both its connections) into another SQL Server database;
    // the tree reloads when the metadata connection is there.
    void SwitchDatabase(const std::wstring& database);
    void ExpandSchema(SchemaNode& node);
    void EnsureObjects(SchemaNode& node);  // load without expanding it in the tree
    void ToggleMembers(SchemaNode& node, const sqc::ObjectInfo& object);  // a package's or type's parts (issue #22)
    void ShowObject(const sqc::ObjectInfo& object);  // open it in the schema browser
    // member: a package's routine, from the object tree's row for it (Execute / Debug, issue #51).
    void ShowObjectMenu(const sqc::ObjectInfo& object, const std::string& member = {});
    // The schema browser's tabs (issue #34): load one for the browsed object (once), and open the
    // object a row of it names (Used by, Triggers, Referential...). False when the row names none.
    void LoadBrowsedDetail(sqc::DetailTab tab);
    bool OpenDetailRow(const BrowsedDetail& detail, int row);
    // Asks for a Monitor page's grid (issue #48); force reloads one already shown.
    void LoadMonitor(sqc::MonitorView view, bool force);
    // Issue #59: ends the session on a Monitor grid's row (or only its statement), after a
    // confirmation that shows the statement. False when the row names no session.
    // The session a row names, taken when the command is offered: by the time a menu item is
    // clicked, auto-refresh may have reloaded the grid and that row be another session.
    struct KillTarget {
        std::string id, serial;
        std::wstring who;  // "session 85 (ACME)"
    };
    bool KillTargetOf(const BrowsedDetail& d, int row, KillTarget& target) const;
    void KillMonitorSession(sqc::MonitorView view, const KillTarget& target, sqc::KillKind kind);
    std::wstring QualifiedName(const sqc::ObjectInfo& object) const;

    // The Debug panel (DebugPanel.cpp, issue #52).
    void OnDebugInspection(const std::shared_ptr<sqc::OracleDebugger>& engine, DebugInspection in);
    void SelectDebugFrame(int frame);
    void SetDebugValue(const std::string& name, const std::wstring& value);
    void AddWatch(const std::wstring& expression);
    void RemoveWatch(size_t index);
    void ToggleDebugExpand(const std::string& name);  // issue #78
    void ShowDebugLocation(const sqc::debug::Stop& at);
    void AppendDebugOutput(const std::vector<std::string>& lines);
    // Reads the stop again for a frame, after first (a SET_VALUE; its note, if it failed).
    void ReinspectDebug(int frame, std::function<std::wstring(sqc::OracleDebugger&)> first);
    std::vector<std::string> watches_;  // settings.watches, one expression a line

    // Execute / Debug a routine (CallDialog.cpp, issue #51).
    void OpenCallDialog(const sqc::ObjectInfo& object, const std::string& member, bool debug);
    void FormatSql();  // issue #88 (EditorPage.cpp): the selection, or the whole tab
    void OpenResultInTab(const Document& from, int result);  // issue #104: from the script's text output
    // Code completion (issue #84, Completion.cpp in the UI).
    void OpenCompletion(Document& d, bool explicitly);
    void UpdateCompletion(Document& d, std::wstring_view typed);
    bool CompletionKey(UINT key);  // from HandleShortcut: the list's keys while it is open
    void AcceptCompletion();
    void CloseCompletion();
    void RebuildCompletion();
    void PaintCompletion(Document& d, const Rect& editor);
    Rect CompletionOverlay(const Document& d) const;
    // Issue #89 (ResultTools.cpp).
    bool CanFetchMore(const Document& d, const ResultSet& rs) const;
    // Editing rows (issue #85, ResultEdit.cpp).
    void ToggleEditing(Document& d, ResultSet& rs);
    bool CheckEditTarget(ResultSet& rs, bool forEdit);
    void OnEditInfo(const sqc::SessionEvent& e);
    void BeginCellEdit(ResultSet& rs, int row, int col);
    void FinishCellEdit(ResultSet& rs, bool keep, bool setNull = false);
    void SetEditedCell(ResultSet& rs, int row, int col, sqc::Cell value);
    void AddEditRow(ResultSet& rs);
    void DeleteEditRows(ResultSet& rs);
    void SaveEdits(Document& d, ResultSet& rs);
    void RevertEdits(ResultSet& rs);
    void EditTableData(const sqc::ObjectInfo& object);
    // The value viewer (issue #97, ValueViewer.cpp). doc is null for a grid outside the editor
    // (the schema browser, Monitor): then only what the grid has is shown.
    void OpenValueViewer(Document* doc, ResultSet& rs, int row, int col);
    void SetViewerValue(sqc::Cell cell, bool whole, bool raw);  // raw: a binary cell's text is its bytes, not hex
    void ViewerTargetChecked(ResultSet& rs);
    void RequestWholeValue();
    void OnValueLoaded(const sqc::SessionEvent& e);
    void PaintValueViewer(float w, float h);
    bool ValueViewerKey(UINT key);
    void SaveViewerValue();
    void LoadViewerValue();
    bool ViewerSourceValid() const;  // the schema browser's Data tab: rows in an editable tab
    // The import dialog (issue #91, ImportDialog.cpp): table set, into it; else a new table in schema.
    void OpenImport(const std::string& schema, const sqc::ObjectInfo* table);
    bool ImportValid() const;
    void ChooseImportFile();
    void ParseImportFile();
    void MapImportColumns();
    bool OnImportColumns(const sqc::SessionEvent& e);
    std::wstring BuildImportPlan(sqc::import::Plan& plan) const;  // empty: ready; else why not
    void StartImport();
    void OnImportEvent(const sqc::SessionEvent& e);
    bool ImportDialogKey(UINT key);
    void PaintImportDialog(float w, float h);
    // The table designer (issue #90, TableDesigner.cpp). creating: a new table in object.schema.
    void OpenDesigner(const sqc::ObjectInfo& object, bool creating);
    bool DesignerValid() const;
    bool OnDesignerCatalog(const sqc::SessionEvent& e);
    sqc::design::Table DesignerTable() const;
    sqc::design::Script DesignerScript() const;
    void ReviewDesign();
    void OnDesignApplied(bool ok, const std::wstring& failedSql);
    bool DesignerKey(UINT key);
    void PaintDesigner(float w, float h);
    // The ER diagram (issue #99, ErDiagramDialog.cpp). focus empty: the whole schema.
    void OpenDiagram(const std::string& schema, const std::string& focus = {});
    bool OnDiagramDesigns(const sqc::SessionEvent& e);
    bool DiagramKey(UINT key);
    void PaintDiagram(float w, float h);
    void ExportDiagram();
    std::wstring WriteDiagramPng(const std::wstring& path);  // empty, or why not
    // Schema compare (issue #95, SchemaCompareDialog.cpp): schema, the source, on this workspace.
    void OpenCompare(const std::string& schema);
    std::wstring CompareSideLabel(uint64_t workspace, const std::string& schema);
    void StartCompare();
    bool OnCompareDesigns(const sqc::SessionEvent& e);
    void OpenCompareScript();
    bool CompareKey(UINT key);
    void PaintCompare(float w, float h);
    void FetchMore(Document& d, bool all);
    void ApplyResultView(ResultSet& rs);
    void OnCallArguments(const sqc::SessionEvent& e);
    void SelectCallRoutine(int index);
    void PaintCallDialog(float w, float h);
    bool CallDialogKey(UINT key);
    enum class CallAction { Execute, Debug, Editor };
    void FinishCallDialog(CallAction action);
    CallDialog callDialog_;
    sqc::call::SavedValues callValues_;  // loaded from settings.callValues
    uint64_t nextCallRequest_ = 1;

    // The PL/SQL debugger (DebugRun.cpp, issues #49, #50).
    bool CanDebug() const;  // an Oracle connection with nothing else being debugged
    void StartDebug();      // the statement at the caret (or the selection), in a SQL tab
    void DebugStep(sqc::debug::Step step);
    void DebugRunToCursor();
    void StopDebug();       // abort, then Commit / Roll back
    bool DebugKey(UINT key);  // F5, F10, F11, Shift+F11, Shift+F5, Ctrl+F10 while a run is going
    // The breakpoints of a code tab, as its own 0-based lines; and a click in its gutter.
    std::vector<int> TabBreakpoints(const Document& doc) const;
    void ToggleBreakpoint(Document& doc, int tabLine);
    // Issue #77: a breakpoint's condition and hit count. The tab lines whose breakpoint has
    // either (drawn with a mark), the menu for a line (the gutter's right-click, and the editor
    // menu's), and setting them - which adds the breakpoint if the line has none.
    std::vector<int> TabConditionalBreakpoints(const Document& doc) const;
    std::vector<MenuItem> BreakpointMenuItems(Document& doc, int tabLine);
    void SetBreakpointOptions(Document& doc, int tabLine, const sqc::debug::BreakpointOptions& options);
    int TabDebugLine(const Document& doc) const;  // where the run is stopped in it, or -1
    bool DebugBarVisible() const;
    bool HasBreakpointGutter(const Document& doc) const;
    void PaintDebugBar(const Rect& r);
    void BeginDebugRun(const std::string& block, std::vector<sqc::debug::ObjectBreakpoints> compile);
    void RunDebugCommand(sqc::debug::Step step, std::optional<sqc::debug::Location> runTo);
    void OnDebugOutcome(const std::shared_ptr<sqc::OracleDebugger>& engine, const sqc::debug::Stop& stop,
                        const std::map<std::wstring, int>& set, const std::wstring& note, bool failed);
    void EndDebugRun(const std::wstring& failure);
    std::unique_ptr<DebugRun> debug_;
    std::vector<sqc::debug::ObjectBreakpoints> breakpoints_;  // loaded from settings.breakpoints

    // Database code in git (CodeTabs.cpp, issue #17)
    void OpenCode(const sqc::ObjectInfo& object, bool body);  // from the repo if it has the file
    void CompareCode(Document& doc);                          // the diff, in the value viewer
    void SyncCode(Document& doc);                             // make the database match the file
    void UseDatabaseVersion(Document& doc);
    void RequestSource(Document& doc);
    void RefreshGit(bool fetch);
    void GitCommit();
    void GitPull();
    void GitPush();
    void GitSwitch(const std::wstring& branch, bool remote);
    void GitCreateBranch(const std::wstring& name);  // from where HEAD is, and switch to it
    // Source control without a folder yet: make a new repository in a folder the user picks,
    // or point the connection at a folder that already is one. Both save the profile.
    void CreateRepository();
    void UseExistingRepository();
    // The Database export page (ExportPage.cpp, issue #28): export dbExport.schemas into a
    // temporary folder, compare it with the branch, copy the ticked differences into git.folder.
    void StartDatabaseExport();
    void CancelDatabaseExport();
    void CopyExportedFiles();
    void ShowExportDifference(const ExportEntry& entry);
    SQC_WORKSPACE_FIELD(ExportState, dbExport)
    SQC_WORKSPACE_FIELD(AssistantCompares, assistantCompares)
    SQC_WORKSPACE_FIELD(ObjectActionRun, objectAction)
    SQC_WORKSPACE_FIELD(std::deque<AssistantWrite>, assistantWrites)
    SQC_WORKSPACE_FIELD(AssistantRun, assistantRun)
    SQC_WORKSPACE_FIELD(uint64_t, assistantTxnTool)
    SQC_WORKSPACE_FIELD(bool, assistantAsking)
    SQC_WORKSPACE_FIELD(ChangeRequest, changeRequest)
    SQC_WORKSPACE_FIELD(uint64_t, assistantRestoreRun)
    SQC_WORKSPACE_FIELD(std::wstring, objectActionNote)
    SQC_WORKSPACE_FIELD(bool, objectActionNoteOk)
    // Schema browser actions (ObjectActions.cpp, issue #41). AddObjectActions appends the object's
    // actions to a menu; each opens ConfirmObjectAction, which shows the SQL first.
    void AddObjectActions(std::vector<MenuItem>& items, const sqc::ObjectInfo& object);
    // Issue #42: several objects at once (rows selected in a detail tab), the actions they share.
    void AddObjectActions(std::vector<MenuItem>& items, const std::vector<sqc::ObjectInfo>& objects);
    // Issue #45: the open confirmation is waiting for this object's Used by list, to add to its note.
    struct UsedByWait {
        bool waiting = false;
        sqc::ObjectInfo object;
        std::wstring title;  // the dialog it belongs to: another one opened since must not get it
    } usedByWait;
    void OnUsedByForDialog(const sqc::ObjectDetail& detail);
    // Issue #44: a Constraints or Referential row's constraint, and its actions (run against the table).
    bool DetailRowConstraint(const BrowsedDetail& d, sqc::DetailTab tab, int row, sqc::actions::ConstraintInfo& out) const;
    void AddConstraintActions(std::vector<MenuItem>& items, const sqc::actions::ConstraintInfo& constraint);
    void AddActionItems(std::vector<MenuItem>& items, const sqc::ObjectInfo& object, const std::vector<sqc::actions::Action>& list);
    // Issue #46: Grants and Synonyms tab rows, for Revoke and Drop synonym.
    bool DetailRowGrant(const BrowsedDetail& d, sqc::DetailTab tab, int row, sqc::actions::GrantInfo& out) const;
    bool DetailRowSynonym(const BrowsedDetail& d, sqc::DetailTab tab, int row, sqc::actions::SynonymInfo& out) const;
    // Issue #47: a schema's commands - in the schema dropdown, and on the schema's row in the tree.
    void AddSchemaActions(std::vector<MenuItem>& items, const std::string& schema);
    void ShowSchemaMenu(const std::string& schema);
    void GenerateSchemaDdl(const std::string& schema);
    bool OnSchemaDdl(const sqc::SessionEvent& e);  // false: not the DDL's answer
    struct SchemaDdlRequest {
        uint64_t request = 0;  // 0: none waiting
        std::string schema;
        uint64_t workspace = 0;
    } schemaDdl;
    // Apart from the call dialog's numbers (they share Session::Query's QueryResult events).
    uint64_t nextDdlRequest_ = 1ull << 40;
    void ConfirmObjectAction(const sqc::ObjectInfo& object, const sqc::actions::Action& action);
    void RunObjectAction(const sqc::ObjectInfo& object, const sqc::actions::Action& action);
    bool OnObjectActionEvent(const sqc::SessionEvent& e);  // false: not an action's run
    // The object a detail tab's row names (a trigger in Triggers, a table in Used by...).
    bool DetailRowObject(const BrowsedDetail& d, int row, sqc::ObjectInfo& out) const;
    // Every menu (Menus.cpp, issue #30): at the mouse, or with an anchor, under that control at
    // least as wide as it. Safe to call during a frame or from a deferred action.
    void ShowMenu(std::vector<MenuItem> items, const Rect* anchor = nullptr);
    bool MenuIsOpen() const { return menu_.open; }
    // The branch picker (SourceControlPanel.cpp, issue #29), dropping from the button at anchor.
    void ToggleBranchFlyout(const Rect& anchor);
    void CloseBranchFlyout();
    bool BranchFlyoutIsOpen() const { return branchFlyout_.open; }
    BranchFlyout& BranchPicker() { return branchFlyout_; }
    void OpenRepoFile(const std::wstring& relativeToTop);  // from the Source control page
    sqc::code::Extensions CodeExtensions() const { return settings.Extensions(current.engine); }
    SQC_WORKSPACE_FIELD(GitState, git)

    // Assistant (AssistantPanel.cpp)
    // Features stay hidden until the provider can be used: Claude with a key set, GitHub
    // Copilot with its CLI found (issue #105; whether it is signed in shows on first use).
    bool AssistantAvailable() const { return UsingCopilot() ? !copilotPath.empty() : assistantKey; }
    bool UsingCopilot() const { return settings.assistantProvider == 1; }
    const wchar_t* AssistantName() const { return UsingCopilot() ? L"Copilot" : L"Claude"; }
    std::wstring copilotPath;  // FindCopilot(), at startup and when Settings looks again
    void SetAssistantProvider(int provider);
    void CopilotSignIn();      // copilot login, in a terminal tab
    // The VS Code extension, offered in Settings > About (VsCodeOffer.cpp, issue #144).
    void CheckVsCode();             // each time Settings is opened
    void InstallVsCodeExtension();  // on the button only
    VsCodeOffer vsCode;
    sqc::assistant::Access AssistantAccess() const;           // for the open connection
    // The chat's mode on the open connection (issue #69); setting it saves the profile.
    sqc::assistant::Mode AssistantMode() const;
    void SetAssistantMode(sqc::assistant::Mode mode);
    void ToggleAssistant();                                    // Ctrl+Shift+A
    void ShowAssistant(bool focusInput);
    // The dock's other tab (issue #27): source control beside the editor, Ctrl+Shift+G.
    void ToggleSourceControl();
    void ShowSourceControl();
    // Opens the panel on the active tab with `attachment` (SQL, an error) ready to send; with
    // send set, sends `text` straight away.
    void AskAssistant(std::wstring text, std::wstring attachment, bool send);
    void SendChat(Document& doc);
    void StopChat(Document& doc, const std::wstring& why);
    void NewChat(Document& doc);
    void TestAssistantKey(const std::wstring& key);
    bool assistantKey = false;
    bool keyTesting = false;
    std::wstring keyTestMessage;
    bool keyTestOk = false;

    Ui ui;
    Theme theme;
    Settings settings;
    Page page = Page::Editor;

    // Connections
    sqc::ProfileStore profileStore;
    std::vector<sqc::InstanceProfile> instances;  // sorted by name (issue #23)
    std::vector<sqc::ConnectionProfile> profiles;

    // Open connections (the connections panel). workspaces holds every open connection in the
    // order opened, or just the unconnected workspace when none is open; ws_ is the one shown.
    std::vector<std::unique_ptr<Workspace>> workspaces;
    Workspace& ActiveWorkspace() { return *ws_; }
    void SwitchWorkspace(Workspace& w);
    void DisconnectWorkspace(Workspace& w);  // closes it and takes it off the panel
    Workspace* FindWorkspace(const std::wstring& profileId);
    // Makes `w` the active workspace until the scope ends (for its session's events and git
    // answers), without the visible switch SwitchWorkspace does.
    struct WorkspaceScope {
        WorkspaceScope(App& app, Workspace& w) : app_(app), saved_(app.ws_) { app.ws_ = &w; }
        // The saved one may have gone meanwhile (the unconnected workspace, adopted by the
        // connection whose events were being handled): then the scoped one stays active.
        ~WorkspaceScope() {
            for (auto& w : app_.workspaces)
                if (w.get() == saved_) app_.ws_ = saved_;
        }
        App& app_;
        Workspace* saved_;
    };

    // The active workspace's state, under the names the pages have always used.
    SQC_WORKSPACE_FIELD(sqc::ConnectionProfile, current)  // the profile of the open session
    SQC_WORKSPACE_FIELD(bool, connected)
    SQC_WORKSPACE_FIELD(bool, connecting)
    SQC_WORKSPACE_FIELD(std::wstring, serverVersion)
    SQC_WORKSPACE_FIELD(std::wstring, schemaName)
    SQC_WORKSPACE_FIELD(std::wstring, databaseName)
    SQC_WORKSPACE_FIELD(std::vector<std::wstring>, databases)
    SQC_WORKSPACE_FIELD(std::wstring, connectError)
    SQC_WORKSPACE_FIELD(bool, pendingChanges)
    SQC_WORKSPACE_FIELD(bool, pendingLocksOnly)
    SQC_WORKSPACE_FIELD(bool, autocommit)

    // Editor
    using DocList = std::vector<std::unique_ptr<Document>>;
    SQC_WORKSPACE_FIELD(DocList, docs)
    SQC_WORKSPACE_FIELD(size_t, activeDoc)

    // Object tree and schema browser
    SQC_WORKSPACE_FIELD(std::vector<SchemaNode>, schemas)
    SQC_WORKSPACE_FIELD(bool, schemasLoading)
    SQC_WORKSPACE_FIELD(float, treeScroll)
    SQC_WORKSPACE_FIELD(sqc::ObjectInfo, browsed)  // the object the schema browser shows
    SQC_WORKSPACE_FIELD(bool, browsedLoaded)
    SQC_WORKSPACE_FIELD(bool, browsedLoading)
    SQC_WORKSPACE_FIELD(std::vector<sqc::ColumnInfo>, browsedColumns)
    SQC_WORKSPACE_FIELD(std::vector<sqc::IndexInfo>, browsedIndexes)
    SQC_WORKSPACE_FIELD(std::string, browsedDdl)
    SQC_WORKSPACE_FIELD(std::string, browsedDdlError)
    SQC_WORKSPACE_FIELD(BrowsedDetails, browsedDetails)
    SQC_WORKSPACE_FIELD(MonitorGrids, monitor)
    SQC_WORKSPACE_FIELD(std::string, browsedSchema)  // the schema whose objects the browser lists

    // History
    sqc::HistoryStore history;
    uint64_t historyRevision = 1;   // bumps on every add, so the page refreshes

    // Title bar search
    std::wstring searchText;
    TextBoxState searchState;
    std::vector<sqc::ObjectInfo> searchResults;
    std::string searchFor;          // the text the results are for
    bool searchOpen = false;
    int searchHot = 0;

private:
    static LRESULT CALLBACK WindowProc(HWND hwnd, UINT message, WPARAM wParam, LPARAM lParam);
    LRESULT Handle(UINT message, WPARAM wParam, LPARAM lParam);
    bool CreateMainWindow(HINSTANCE instance, int show);
    void Render();
    void FrameNow() { Render(); }
    void PaintFrame(float width, float height);
    void PaintTitleBar(float width);
    void PaintCaptionButtons(float width);
    void PaintNav(float height);
    void PaintDialog(float width, float height);
    void PaintSearchFlyout();
    void PaintBranchFlyout(float width, float height);
    bool BranchFlyoutKey(UINT key);  // true = handled or swallowed
    void PaintMenu(float width, float height);
    bool MenuKey(UINT key);  // true = handled or swallowed
    void CloseMenu();
    void PickMenuItem(int index);
    LRESULT HitTest(POINT screenPoint);
    bool HandleShortcut(UINT key);
    void RunDeferred();
    void UpdateTimers();
    void SetMenuTheme();
    Rect ContentRect(float width, float height) const;

    void OnSessionEvents(uint64_t workspaceId);
    void HandleEvent(sqc::SessionEvent& e);
    Document* DocForRun(uint64_t run);
    using RunBinds = std::vector<std::vector<sqc::BindValue>>;  // per statement (issue #87)
    // script: from Run script, whose results may show as text (issue #104).
    void StartRun(Document& doc, std::vector<std::wstring> statements, bool explain, RunBinds binds = {}, bool script = false);
    void BeginRun(Document& doc, std::vector<std::wstring> statements, bool explain, RunBinds binds = {}, bool script = false);
    void AppendScriptOutput(Document& doc, const sqc::SessionEvent& e, const std::wstring& sql);  // ScriptOutput.cpp
    // Issue #87 (VariablesDialog.cpp): Execute, Run script and Explain come here first; with
    // variables in the statements the dialog asks for them, then the run goes ahead filled in.
    void RunWithVariables(Document& doc, std::vector<std::wstring> statements, bool explain, bool script = false);
    void RunFilledIn(Document& doc, const sqc::vars::Scan& scan, bool explain, bool script);
    void FinishVariablesDialog();
    void PaintVariablesDialog(float w, float h);
    bool VariablesDialogKey(UINT key);
    VariablesDialog varDialog_;
    // Code completion (issue #84). The list belongs to one tab's editor and the word that
    // starts at wordBegin; it closes when the caret leaves that word.
    struct CompletionItem {
        std::wstring name, detail;
        wchar_t glyph = 0;
        bool keyword = false;
    };
    struct Completion {
        bool open = false, explicitly = false;
        const Document* doc = nullptr;
        uint32_t wordBegin = 0;
        std::vector<CompletionItem> items;  // what fits the context
        std::vector<size_t> shown;          // of those, what fits the word so far
        int selected = 0;
        int top = 0;           // the first row shown
        bool waiting = false;  // names still on their way from the server
        uint32_t dismissedAt = ~0u;  // Escape on this word: not again until another word
    } completion_;
    // Names fetched for completion: columns by "schema\x1Fname", package members by MembersKey.
    std::map<std::string, std::vector<sqc::ColumnInfo>> completionColumns_;
    std::set<std::string> completionColumnsLoading_;
    std::map<std::string, std::vector<sqc::ObjectMember>> completionMembers_;
    std::set<std::string> completionMembersLoading_;
    bool swallowSpace_ = false;  // Ctrl+Space's WM_CHAR
    uint64_t lastCompletionRevision_ = ~0ull;
    sqc::TextPos lastCompletionCaret_;
    Rect completionRect_{};
    void RecordHistory(Document& doc, const sqc::SessionEvent& e);
    void RequestClose();
    // Each workspace's tabs are kept in their own folder (the profile id under the tabs
    // folder; the unconnected workspace's directly in it), and come back on the next connect.
    void SaveTabs();                    // every open workspace
    void SaveTabs(Workspace& w);
    void RestoreTabs(Workspace& w);
    static std::wstring TabsFolder(const Workspace& w);
    void SearchChanged();

    // Database code in git (CodeTabs.cpp)
    void OnSourceLoaded(const sqc::SessionEvent& e);
    void EvaluateCode(Document& doc);
    void BindCodeTabs();     // tabs whose file is in the instance root become code tabs
    void ReloadCodeTabs();   // after a branch switch or pull: unmodified code tabs re-read their file
    void SetGitFolder(const std::wstring& folder);
    void SetProfileGitFolder(const std::wstring& folder);  // the connected profile's, saved
    void OnExportEvent(const sqc::SessionEvent& e);
    // The export is in dbExport.tempFolder: compare it with the branch. failed: the objects the
    // export couldn't read ("SCHEMA.NAME: why"), whose files are missing for that reason only.
    void CompareDatabaseExport(size_t written, std::vector<std::string> failed);
    struct GitSnapshot {
        sqc::git::RepoInfo info;
        std::vector<sqc::git::Change> changes;
        sqc::git::Branches branches;
    };
    static GitSnapshot TakeGitSnapshot(const std::wstring& folder);  // on the git thread
    // Back on the UI thread: the new state, and what the operation (if any) said.
    void ApplyGit(uint64_t generation, const GitSnapshot& snapshot, const sqc::git::Result* op, const std::wstring& okText,
                  bool reloadTabs);
    // Runs work on the git thread; the function it returns then runs on the UI thread.
    void RunGit(std::wstring busy, std::function<std::function<void()>()> work);
    struct GitWorker;
    std::shared_ptr<GitWorker> gitWorker_;
    static inline uint64_t nextSourceRequest_ = 1;

    // Assistant (AssistantPanel.cpp)
    void OnAssistantEvents();
    void StartRound(Document& doc);
    void FinishRound(Document& doc, const sqc::ClaudeRequest::Outcome& outcome);
    void OnToolResult(const sqc::SessionEvent& e);
    // A tool's answer, from the session or the git worker: fills its entry and, once every call of
    // the round is answered, sends them all. No pending call with that id (the turn was stopped,
    // the tab closed): dropped. ToolWaiting says whether one still waits.
    void AnswerTool(uint64_t id, const std::string& message, const std::string& summary, bool error);
    bool ToolWaiting(uint64_t id) const;
    // The git tools (AssistantGit.cpp, issue #63). Always answers later, never before it returns.
    void RunAssistantGitTool(uint64_t id, const sqc::assistant::ToolCall& call, sqc::assistant::Access access);
    // git_compare_database (issue #67): exports the schema like the Database export page, then
    // compares on the git worker. OnAssistantCompareEvent takes the export's events; false: not one.
    void StartAssistantCompare(uint64_t id, const sqc::assistant::ToolCall& call, std::function<void(std::string, std::string, bool)> answer);
    bool OnAssistantCompareEvent(const sqc::SessionEvent& e);
    void ConfirmAssistantGitWrite(uint64_t id, const sqc::assistant::ToolCall& call, std::function<void(std::string, std::string, bool)> answer);
    void ContinueAfterTools(Document& doc);
    // run_statement, commit and rollback (AssistantWrites.cpp, issue #69): queued, then each
    // checked against the mode, asked about if it must be, and run on the editor's session.
    // OnAssistantRunEvent takes that run's events and the transaction's end; false: not ours.
    void QueueAssistantWrite(uint64_t id, const sqc::assistant::ToolCall& call);
    void NextAssistantWrite();
    void StartAssistantWrite(const AssistantWrite& w);
    bool OnAssistantRunEvent(const sqc::SessionEvent& e);
    void CancelAssistantWrites();  // the turn stopped: nothing queued runs, a running statement is cancelled
    // Change-request scripts (ChangeScriptTools.cpp, issue #71): an Oracle connection whose
    // instance has a git folder changes only through step files there.
    bool ChangeScriptsReady() const;
    void StartChangeScriptTool(const AssistantWrite& w);
    void FinishAssistantStep(const sqc::SessionEvent& e);
    // Issue #72: make a change request the active one (its folder found in whichever year it
    // was started; true if it already existed), what Claude is told about it, and the menu
    // that opens its files.
    bool ActivateChangeRequest(const std::wstring& id);
    std::string DescribeChangeRequest(bool resumed) const;
    void ShowChangeRequestMenu(const Rect& anchor);
    void FailTurn(Document& doc, std::wstring message, bool error, sqc::assistant::ErrorAction action = {});
    std::unique_ptr<Chat> MakeChat() const;
    sqc::assistant::Context AssistantContext() const;
    // One tool call, sent where its group runs (FinishRound's loop, and Copilot's calls).
    void DispatchToolCall(Document& doc, const sqc::assistant::ToolCall& call, uint64_t bridge);
    // GitHub Copilot (issue #105).
    void StartCopilotTurn(Document& doc, const std::string& content);
    void SendCopilotPrompt(Chat& c, const std::string& text);
    void OnCopilotLine(Document& doc, const std::string& line);
    void EndCopilotReply(Chat& c);  // the reply entry streaming in, finished
    void CopilotThinking(Chat& c);
    void OnChatToolCalls();
    sqc::ChatToolPipe& ChatTools();
    std::unique_ptr<sqc::ChatToolPipe> chatTools_;
    std::shared_ptr<std::atomic<bool>> assistantPending_ = std::make_shared<std::atomic<bool>>(false);
    static inline uint64_t nextToolCall_ = 1;

    HWND hwnd_ = nullptr;
    Graphics gfx_;
    unsigned boundGeneration_ = 0;
    bool backdrop_ = false;
    bool active_ = true;
    bool inFrame_ = false;
    bool closing_ = false;
    bool updating_ = false;  // an update is being staged or installed
    bool removingMachineInstall_ = false;  // msiexec /x of the old per-machine install is running (issue #31)
    void RunInstaller(const std::wstring& version, const std::wstring& msi);
    LARGE_INTEGER clockStart_{}, clockFrequency_{};

    Workspace* ws_ = nullptr;  // never null: App() creates the unconnected workspace
    uint64_t nextWorkspaceId_ = 1;
    static inline uint64_t nextGitGeneration_ = 1;  // unique across workspaces, so a git answer finds its own
    Workspace& AddWorkspace();
    Workspace* FindWorkspaceById(uint64_t id);
    void RemoveWorkspace(Workspace& w);  // saves its tabs; keeps an unconnected one when it was the last
    void AdoptUnconnectedTabs(Workspace& into);
    SQC_WORKSPACE_FIELD(std::unique_ptr<sqc::Session>, session_)
    SQC_WORKSPACE_FIELD(std::shared_ptr<std::atomic<bool>>, notifyPending_)
    bool connectWasOpen_ = false;  // the Connections page was showing last frame (PaintFrame)

    std::vector<std::function<void()>> deferred_;
    DialogState dialog_;
    ValueViewer viewer_;  // issue #97
    ImportDialog importer_;  // issue #91
    DesignerDialog designer_;  // issue #90
    CompareDialog comparer_;   // issue #95
    DiagramDialog diagram_;    // issue #99
    ConnectionEditor connections_;
    Page connectionsReturn_ = Page::Editor;  // where Connect, Cancel and Escape go back to
    BranchFlyout branchFlyout_;
    MenuState menu_;
    float navWidth_ = kNavExpandedWidth;
    double lastFrame_ = 0;
    Rect hamburgerRect_{}, searchRect_{}, pillRect_{}, reportRect_{}, flyoutRect_{};
    int captionHover_ = 0, captionPressed_ = 0;  // HTMINBUTTON / HTMAXBUTTON / HTCLOSE
    bool animationTimer_ = false, caretTimer_ = false, runTimer_ = false, monitorTimer_ = false;
    // The MCP server's pipe (issue #98). Stopped in WM_DESTROY, before anything it reports to goes.
    std::unique_ptr<sqc::McpHost> mcpHost_;
    void StartMcpHost();

    friend class ConnectionEditor;
    friend class EditorPage;
    friend class SchemaPage;
    friend class HistoryPage;
    friend class ConnectionsPage;
    friend class SettingsPage;
    friend void PaintAssistantPanel(App& app, Document& doc, const Rect& r);
    friend void PaintSourceControlPanel(App& app, const Rect& r);
    friend float PaintCodeStatus(App& app, Document& doc, float right, const Rect& row);
    friend float PaintConnectionsPanel(App& app, const Rect& r, float maxWidth);
};

// Page header in the Task Manager shape: title on the left, command bar right-aligned on the
// same row, optional caption underneath. Returns the y where page content should start.
struct Command {
    Id id;
    std::wstring_view label;
    wchar_t glyph;
    bool enabled = true;
    ButtonStyle style = ButtonStyle::Subtle;
    std::wstring_view tooltip = {};
};
// clickedRect, if given, receives the clicked command's button, so a command that opens a menu can
// drop it from that button rather than at the mouse (issue #53).
// The Connections page's two tabs, Connections and Instances, drawn where PageHeader puts the
// title (pass it none). Issue #75: Instances was a page of its own in the menu.
void PaintConnectionTabs(App& app, const Rect& content);
float PageHeader(App& app, const Rect& content, std::wstring_view title, std::wstring_view caption,
                 std::span<const Command> commands, int* clicked, Rect* clickedRect = nullptr);
// Issue #81: a titled group of form fields - the title, what the group is for beside it, and a
// rule under both. Returns the y the group's first field goes at. The Connections and Instances
// forms both use it, so the two tabs read as one design.
float FormGroup(App& app, std::wstring_view title, std::wstring_view hint, float x, float y, float w);
// Issue #112: the form's groups as sub-cards, two to a row when the form is wide enough and
// one otherwise. Immediate mode paints a card's background before its fields, so it is drawn
// at the height its row measured last frame, and a row whose height changes asks for one more
// frame. Both cards in a row take the taller one's height, so the rows line up.
//     CardFlow flow(app, id, x, y, w);
//     flow.Begin(x, y, w);  ...fields at (x, y) in width w, moving y down...  flow.End(y);
//     return flow.Bottom();
class CardFlow {
public:
    CardFlow(App& app, uint64_t id, float x, float y, float w);
    ~CardFlow();
    CardFlow(const CardFlow&) = delete;
    CardFlow& operator=(const CardFlow&) = delete;
    void Begin(float& x, float& y, float& w);  // the next card's content area
    void End(float contentBottom);
    float Bottom() const { return bottom_; }
    int Columns() const { return columns_; }

private:
    void CloseRow();
    App& app_;
    uint64_t id_;
    float x_, w_, colW_;
    int columns_ = 1;
    int index_ = 0;    // cards begun
    int row_ = -1;
    float rowTop_ = 0, rowMeasured_ = 0, bottom_ = 0;
};
static constexpr float kCardPad = 20, kCardGap = 16;

// Centred icon, heading and text; returns the y at which to place any buttons.
float EmptyState(App& app, const Rect& area, wchar_t glyph, std::wstring_view title, std::wstring_view text);
// The app icon in miniature (Build\NewAppIcon.ps1's database cylinder).
void DrawAppMark(Ui& ui, float x, float y, float size);
// Segoe Fluent glyph for an object type.
wchar_t ObjectGlyph(sqc::ObjectType type);

void PaintEditorPage(App& app, const Rect& content);
// A terminal's screen in r, with its input and scrolling (TerminalPanel.cpp, issue #36).
void PaintTerminal(App& app, Terminal& term, const Rect& r);
void PaintScriptOutput(App& app, Document& d, const Rect& r);  // ScriptOutput.cpp, issue #104
void CopyScriptOutput(const Document& d);
// ResultTools.cpp, issue #89.
float ResultStripHeight();
void PaintResultStrip(App& app, Document& d, ResultSet& rs, const Rect& r);
void PaintRecordView(App& app, Document* d, ResultSet& rs, const Rect& r);
std::wstring SelectionFigures(const ResultSet& rs);
void PaintCellEditor(App& app, Document& d, ResultSet& rs);  // ResultEdit.cpp, issue #85
bool BinaryColumn(const ResultSet& rs, int col);              // bytes, not text (issue #97)
void PaintEditStrip(App& app, Document& d, ResultSet& rs, const Rect& r);  // ResultTools.cpp, issue #85
Id TerminalId(const Terminal& term);
void PaintSchemaPage(App& app, const Rect& content);
void PaintHistoryPage(App& app, const Rect& content);
void PaintInstancesPage(App& app, const Rect& content);  // issue #23
// A connection's "New instance...": the Instances tab on a new instance, which comes back to
// the connection with it picked once added (issue #116).
void StartNewInstance(App& app);
void PaintExportPage(App& app, const Rect& content);     // issue #28
void PaintMonitorPage(App& app, const Rect& content, sqc::MonitorView view);  // issue #48
bool PaintPlanView(App& app, Document& d, ResultSet& rs, const Rect& r);  // issue #96: false = not a plan, show the grid
void RemoveExportFolders();                               // this process's temporary exports, at exit
void PaintSettingsPage(App& app, const Rect& content);
// Source control in the dock, right of the editor (issue #27).
void PaintSourceControlPanel(App& app, const Rect& r);
// The debugger's panel in the dock while a run is showing (issue #52).
void PaintDebugPanel(App& app, const Rect& r);
// What the panel shows of a stop, read while the target waits there (DebugPanel.cpp).
// expanded: the records and collections opened in the panel, read with their fields (issue #78).
DebugInspection InspectDebugStop(sqc::OracleDebugger& engine, int frame, const std::vector<std::string>& watches,
                                 bool output, const std::set<std::string>& expanded);
// The dock's header tabs (Assistant | Source control) from r's top left; returns the x after them.
float PaintDockTabs(App& app, const Rect& r);
// The strip above a code tab's editor that says how it compares with the database; returns its height.
// The active code tab's status chip, right-aligned to `right` in the tab row; returns its width (issue #65).
float PaintCodeStatus(App& app, Document& doc, float right, const Rect& row);
// A new, empty folder for one export, under this process's export root (ExportPage.cpp), which
// is cleared at start-up and exit. Empty, with error set, if it couldn't be made.
std::wstring NewExportFolder(std::wstring& error);
Color CodeTabMark(const App& app, const Document& doc, bool& show);
void PaintAssistantPanel(App& app, Document& doc, const Rect& r);
// SQL from the chat into the tab's editor: at the caret on lines of its own, or replacing the text.
void InsertIntoEditor(App& app, Document& doc, const std::wstring& code, bool replace);
// The open connections, left of the object tree: a list, or a strip of buttons when
// collapsed. Paints within r's height, at most maxWidth wide expanded; returns the width it took.
float PaintConnectionsPanel(App& app, const Rect& r, float maxWidth);
