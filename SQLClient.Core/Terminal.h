#pragma once

// The terminal's screen (issue #36): what a console program has drawn, kept as a grid of cells,
// and the VT/ANSI parser that turns the program's output into it.
//
// The program runs under the Windows pseudo-console (ConPTY). ConPTY does not pass a program's
// own escape sequences through: conhost keeps the console buffer and re-renders it to us as VT,
// so what arrives is a small, regular subset (cursor positioning, erase, SGR colours, scroll
// regions, the alternate screen, the window title). This parser covers that subset and the rest
// of what xterm-style programs commonly send, and quietly ignores what it does not know rather
// than printing it: a stray sequence drawn as text is worse than one left out.
//
// Pure logic, no Win32 and no drawing, so the tests feed it byte streams and read the cells back.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace sqc::term {

// A colour: the default (the theme's), one of the 256 xterm palette entries, or 24-bit RGB.
// Kept as one integer so a cell stays small: the kind in the top byte.
struct Color {
    uint32_t value = 0;
    static constexpr uint32_t kDefault = 0, kPalette = 1u << 24, kRgb = 2u << 24;
    static Color Default() { return {}; }
    static Color Palette(int index) { return {kPalette | static_cast<uint32_t>(index & 0xFF)}; }
    static Color Rgb(uint32_t rgb) { return {kRgb | (rgb & 0xFFFFFF)}; }
    bool IsDefault() const { return value == kDefault; }
    bool IsPalette() const { return (value & 0xFF000000u) == kPalette; }
    int Index() const { return static_cast<int>(value & 0xFF); }
    uint32_t RgbValue() const { return value & 0xFFFFFF; }
    bool operator==(const Color&) const = default;
};

// The xterm palette's RGB for index 0-255 (0-15: the Campbell scheme Windows Terminal uses).
uint32_t PaletteRgb(int index);

struct Attr {
    Color fg, bg;
    bool bold = false, italic = false, underline = false, inverse = false;
    bool operator==(const Attr&) const = default;
};

struct Cell {
    char32_t ch = U' ';
    Attr attr;
};

using Row = std::vector<Cell>;

class Screen {
public:
    explicit Screen(int cols = 80, int rows = 24, size_t scrollbackLimit = 10000);

    // Output from the program, UTF-8 with escape sequences, in any size of piece: a sequence or
    // a character split between two calls is carried over.
    void Feed(std::string_view bytes);
    void Resize(int cols, int rows);

    int Cols() const { return cols_; }
    int Rows() const { return rows_; }
    const Row& Line(int row) const { return (alt_ ? altLines_ : lines_)[row]; }
    // Lines that scrolled off the top of the main screen, oldest first.
    size_t ScrollbackSize() const { return scrollback_.size(); }
    const Row& ScrollbackLine(size_t i) const { return scrollback_[i]; }

    int CursorRow() const { return row_; }
    int CursorCol() const { return std::min(col_, cols_ - 1); }
    bool CursorVisible() const { return cursorVisible_; }
    bool AlternateScreen() const { return alt_; }
    bool AppCursorKeys() const { return appCursor_; }
    bool BracketedPaste() const { return bracketedPaste_; }
    const std::wstring& Title() const { return title_; }
    // Incremented by every change, so a view can tell it has something new to draw.
    uint64_t Version() const { return version_; }

    // What the program asked to be told (cursor position, device attributes): bytes to write
    // back to its input. Taken, so each reply goes once.
    std::string TakeReplies();

    // A row's text, trailing blanks dropped (tests, and later copy).
    static std::wstring RowText(const Row& row);

    // Line numbers that stay with a line as output scrolls it up into the history (issue #39),
    // so a selection or a find match keeps pointing at the same text while the program writes.
    // The first line still kept is TopLineNumber(); after it come History() lines of history,
    // then the screen's rows. The alternate screen has no history.
    uint64_t TopLineNumber() const { return alt_ ? pushed_ : pushed_ - scrollback_.size(); }
    size_t History() const { return alt_ ? 0 : scrollback_.size(); }
    uint64_t EndLineNumber() const { return TopLineNumber() + History() + rows_; }  // one past the last
    const Row* LineByNumber(uint64_t n) const;  // null once it has dropped off the history
    void SetScrollbackLimit(size_t limit);      // the Settings value; trims at once

private:
    enum class State { Ground, Escape, EscapeSkip, Csi, Osc, OscEscape };

    void Put(char32_t ch);
    void Control(char32_t ch);
    void EscapeFinal(char ch);
    void CsiDispatch(char final);
    void OscDispatch();
    void SetMode(bool on);
    void Sgr();
    void LineFeed();
    void ReverseIndex();
    void ScrollUp(int top, int bottom, int n);    // rows [top, bottom], inclusive
    void ScrollDown(int top, int bottom, int n);
    void EraseCells(int row, int from, int to);    // [from, to)
    Row BlankRow() const;
    void PushHistory(Row&& row);
    std::vector<Row>& Lines() { return alt_ ? altLines_ : lines_; }
    int Param(size_t i, int fallback) const;
    void FullReset();

    int cols_, rows_;
    size_t scrollbackLimit_;
    std::vector<Row> lines_, altLines_;
    std::deque<Row> scrollback_;
    uint64_t pushed_ = 0;            // lines ever pushed into the history: the line numbers' base
    int row_ = 0, col_ = 0;          // col_ == cols_ means a wrap is pending (DECAWM)
    int savedRow_ = 0, savedCol_ = 0;
    Attr savedAttr_;
    int top_ = 0, bottom_ = 0;       // the scroll region, inclusive
    Attr attr_;
    bool cursorVisible_ = true, alt_ = false, appCursor_ = false, bracketedPaste_ = false, autowrap_ = true;
    std::wstring title_;
    std::string replies_;
    uint64_t version_ = 0;

    // Parser state
    State state_ = State::Ground;
    std::string params_;   // a CSI's parameter bytes, e.g. "?1049" or "38;5;12"
    std::string osc_;
    std::vector<int> args_;
    char32_t utf8_ = 0;    // a UTF-8 character being assembled
    int utf8Left_ = 0;
};

// A place in the terminal's text: a line number (as Screen::LineByNumber) and a column.
struct TextPos {
    uint64_t line = 0;
    int col = 0;
    auto operator<=>(const TextPos&) const = default;
};

// The text from a to b, both cells included, in either order (issue #39: copy). Each line's
// trailing blanks are dropped - the screen pads every row to its width, and a copy with the
// padding pastes as ragged spaces - and lines are joined with CRLF, as the clipboard expects.
// A line gone from the history is left out.
std::wstring SelectedText(const Screen& s, TextPos a, TextPos b);

// The word around a cell, for a double-click: letters, digits and the characters a path, a
// URL or a qualified SQL name is made of. {from, to} columns, to included; {col, col} on a blank.
std::pair<int, int> WordAt(const Row& row, int col);

// Every place needle occurs, oldest first, matched without regard to case (issue #39: find).
// Within a line only: a match is never split across two.
struct Match {
    uint64_t line;
    int col, length;
};
std::vector<Match> FindAll(const Screen& s, std::wstring_view needle);

// A URL (http, https) or a Windows path (C:\... or \server\...) under col, for Ctrl+click
// (issue #39). Trailing punctuation that ends a sentence is not part of it. Empty text = none.
struct Link {
    int from = 0, to = 0;  // columns, to included
    std::wstring text;
    bool url = false;
};
Link LinkAt(const Row& row, int col);

}  // namespace sqc::term
