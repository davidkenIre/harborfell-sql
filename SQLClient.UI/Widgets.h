#pragma once

// The two big widgets: the SQL code editor and the results grid. Immediate mode like the
// rest of Ui - each frame they are drawn and handle input in one call - but each keeps a
// small state struct the caller owns (scroll positions, caches, selection).

#include <functional>
#include <string>
#include <vector>

#include "Find.h"
#include "ResultData.h"
#include "Sql.h"
#include "TextBuffer.h"
#include "Ui.h"

// --- Code editor -------------------------------------------------------------------------

struct EditorView {
    float scrollX = 0, scrollY = 0;
    double lastEdit = 0;         // caret blink restarts on every edit or move
    bool revealCaret = false;    // scroll the caret into view on the next frame

    // Brief tint over the statement F9 just ran, so it is obvious which one it picked.
    sqc::TextPos flashBegin, flashEnd;
    double flashAt = -10;

    // Lexer cache, rebuilt when the buffer's revision or the dialect changes.
    uint64_t lexedRevision = ~0ull;
    sqc::Dialect lexedDialect = sqc::Dialect::MySql;
    std::vector<sqc::Token> tokens;
    std::vector<uint32_t> lineStarts;
    float widestLine = 0;  // in characters (tabs expanded)

    // The debugger (issue #50), set by the page before each frame: a strip left of the line
    // numbers for breakpoints (code tabs on Oracle only), the lines that have one, and the line
    // the run is stopped on (-1: none). 0-based tab lines.
    bool breakpointGutter = false;
    std::vector<int> breakpoints;
    std::vector<int> conditional;  // of those, the ones with a condition or hit count (issue #77)
    int debugLine = -1;
    int revealedDebugLine = -1;  // scrolled into view once per stop, then left to the user

    // Find and replace (issue #83), set by the page before each frame: the matches to tint, the
    // one the selection is (-1: none), and the buffer revision they were found in - after a
    // keystroke they are a frame old, and stale offsets would tint the wrong text, so they are
    // not drawn until found again. overlay is the find bar's place over the editor: the mouse
    // there belongs to the bar, so a click on its buttons doesn't also move the caret.
    std::vector<sqc::TextMatch> findMatches;
    int findCurrent = -1;
    uint64_t findRevision = ~0ull;
    Rect overlay{};
    // While the bar is open the text starts below it (VS Code does the same), so the first lines
    // - and a match on them - are not hidden under it at the top of the tab.
    float topInset = 0;
    // Where the caret is drawn (screen DIPs), and the grid's cell size: code completion's list
    // opens under the word being typed (issue #84). Written by CodeEditor each frame.
    float caretX = 0, caretY = 0, lineHeight = 20, charWidth = 8;
};

struct EditorEvents {
    bool changed = false;      // the text changed
    bool contextMenu = false;  // right-click: the caller shows its menu
    int breakpointClicked = -1;  // a click in the breakpoint strip, on this 0-based line
    int breakpointMenu = -1;     // a right-click there (issue #77): the caller shows its menu
};

EditorEvents CodeEditor(Ui& ui, Id id, const Rect& r, sqc::TextBuffer& buffer, EditorView& view, sqc::Dialect dialect);

// --- Results grid --------------------------------------------------------------------------

struct GridState {
    float scrollX = 0, scrollY = 0;
    std::vector<float> widths;
    size_t measuredRows = 0;
    bool userSized = false;
    int curRow = 0, curCol = 0, ancRow = 0, ancCol = 0;  // the selection is the rectangle between
    bool wholeRows = false;                              // selection was made from row numbers
    int resizing = -1;
    float resizeGrab = 0;
    // The widest a column is sized to its content. The Monitor grids set less (issue #57):
    // Program and Module filled the width there and pushed the useful columns off the edge.
    float maxAutoWidth = 380;
    // Issue #89: a sort button at the right of each header (the rest of the header still
    // selects the column, as it always has). The grid only reports the click; the owner sorts.
    bool sortable = false;
    int sortColumn = -1;
    bool sortDescending = false;
    // Issue #85: editing. mark(row, col) tints a cell: 1 edited, 2 an added row, 3 a row to be
    // deleted (0: as usual). The grid writes cursorCell, where the current cell is drawn (empty
    // when scrolled out of view), so the owner can put its edit box there.
    std::function<int(int, int)> mark;
    Rect cursorCell{};
};

struct GridEvents {
    bool contextMenu = false;
    int openRow = -1, openCol = -1;  // double-click or Enter on a cell: show it in full
    bool copied = false;
    int sortClicked = -1;  // a header's sort button (issue #89)
    bool deletePressed = false;  // Delete with the grid focused (issue #85: delete the rows)
};

GridEvents DataGrid(Ui& ui, Id id, const Rect& r, const sqc::ResultData& data, GridState& state);
sqc::CellRange GridSelection(const GridState& state, const sqc::ResultData& data);
// A cell as one line of display text: NULL becomes empty (the grid draws it styled), line
// breaks and tabs become spaces, very long values are cut short.
std::wstring CellDisplayText(const sqc::Cell& cell, size_t maxChars = 400);
