#include "Terminal.h"

#include <algorithm>
#include <cstdlib>
#include <cwctype>

namespace sqc::term {

uint32_t PaletteRgb(int index) {
    // Campbell, Windows Terminal's default: what PowerShell and cmd users are used to seeing.
    static constexpr uint32_t kBase[16] = {0x0C0C0C, 0xC50F1F, 0x13A10E, 0xC19C00, 0x0037DA, 0x881798, 0x3A96DD, 0xCCCCCC,
                                           0x767676, 0xE74856, 0x16C60C, 0xF9F1A5, 0x3B78FF, 0xB4009E, 0x61D6D6, 0xF2F2F2};
    index &= 0xFF;
    if (index < 16) return kBase[index];
    if (index < 232) {  // the 6x6x6 cube
        const int i = index - 16;
        auto level = [](int v) { return v == 0 ? 0 : 55 + v * 40; };
        return (level(i / 36) << 16) | (level((i / 6) % 6) << 8) | level(i % 6);
    }
    const int g = 8 + (index - 232) * 10;  // the grey ramp
    return (g << 16) | (g << 8) | g;
}

Screen::Screen(int cols, int rows, size_t scrollbackLimit)
    : cols_(std::max(1, cols)), rows_(std::max(1, rows)), scrollbackLimit_(scrollbackLimit) {
    lines_.assign(rows_, BlankRow());
    altLines_.assign(rows_, BlankRow());
    bottom_ = rows_ - 1;
}

void Screen::PushHistory(Row&& row) {
    scrollback_.push_back(std::move(row));
    ++pushed_;
    while (scrollback_.size() > scrollbackLimit_) scrollback_.pop_front();
}

void Screen::SetScrollbackLimit(size_t limit) {
    scrollbackLimit_ = limit;
    while (scrollback_.size() > scrollbackLimit_) scrollback_.pop_front();
    ++version_;
}

const Row* Screen::LineByNumber(uint64_t n) const {
    if (n < TopLineNumber()) return nullptr;  // dropped off the top of the history
    uint64_t i = n - TopLineNumber();
    if (i < History()) return &scrollback_[static_cast<size_t>(i)];
    i -= History();
    return i < static_cast<uint64_t>(rows_) ? &Line(static_cast<int>(i)) : nullptr;
}

Row Screen::BlankRow() const {
    Cell blank;
    blank.attr.bg = attr_.bg;  // erased cells take the current background (as xterm's BCE)
    return Row(cols_, blank);
}

std::string Screen::TakeReplies() {
    std::string r;
    r.swap(replies_);
    return r;
}

std::wstring Screen::RowText(const Row& row) {
    std::wstring s;
    for (const Cell& c : row) {
        const char32_t ch = c.ch ? c.ch : U' ';
        if (ch >= 0x10000) {
            const char32_t v = ch - 0x10000;
            s += static_cast<wchar_t>(0xD800 + (v >> 10));
            s += static_cast<wchar_t>(0xDC00 + (v & 0x3FF));
        } else {
            s += static_cast<wchar_t>(ch);
        }
    }
    while (!s.empty() && s.back() == L' ') s.pop_back();
    return s;
}

void Screen::Feed(std::string_view bytes) {
    if (bytes.empty()) return;
    ++version_;
    for (const char byte : bytes) {
        const auto b = static_cast<unsigned char>(byte);
        // UTF-8 first: escape sequences are all ASCII, so a multi-byte character is only ever
        // text (or an OSC's title), and assembling it before the state machine keeps that simple.
        char32_t ch;
        if (utf8Left_ > 0) {
            if ((b & 0xC0) == 0x80) {
                utf8_ = (utf8_ << 6) | (b & 0x3F);
                if (--utf8Left_ > 0) continue;
                ch = utf8_;
            } else {
                utf8Left_ = 0;  // a broken sequence: drop it, and read this byte afresh
                ch = U'\uFFFD';
                Put(ch);
                ch = b;
            }
        } else if (b >= 0xF0 && b < 0xF8) {
            utf8_ = b & 0x07;
            utf8Left_ = 3;
            continue;
        } else if (b >= 0xE0) {
            utf8_ = b & 0x0F;
            utf8Left_ = 2;
            continue;
        } else if (b >= 0xC0) {
            utf8_ = b & 0x1F;
            utf8Left_ = 1;
            continue;
        } else if (b >= 0x80) {
            ch = U'\uFFFD';  // a stray continuation byte
        } else {
            ch = b;
        }

        switch (state_) {
            case State::Ground:
                if (ch == 0x1B)
                    state_ = State::Escape;
                else if (ch < 0x20 || ch == 0x7F)
                    Control(ch);
                else
                    Put(ch);
                break;
            case State::Escape:
                if (ch == '[') {
                    state_ = State::Csi;
                    params_.clear();
                } else if (ch == ']') {
                    state_ = State::Osc;
                    osc_.clear();
                } else if (ch == '(' || ch == ')' || ch == '*' || ch == '+' || ch == '#' || ch == '%') {
                    state_ = State::EscapeSkip;  // a charset designation: one more byte, ignored
                } else if (ch < 0x20) {
                    Control(ch);  // a control inside an escape is executed, as VT100 does
                } else {
                    state_ = State::Ground;
                    EscapeFinal(static_cast<char>(ch));
                }
                break;
            case State::EscapeSkip:
                state_ = State::Ground;
                break;
            case State::Csi:
                if (ch >= 0x40 && ch <= 0x7E) {
                    state_ = State::Ground;
                    CsiDispatch(static_cast<char>(ch));
                } else if (ch == 0x1B) {
                    state_ = State::Escape;  // abandoned
                } else if (ch < 0x20) {
                    Control(ch);
                } else if (params_.size() < 64) {
                    params_ += static_cast<char>(ch);
                }
                break;
            case State::Osc:
                if (ch == 0x07) {
                    state_ = State::Ground;
                    OscDispatch();
                } else if (ch == 0x1B) {
                    state_ = State::OscEscape;  // ESC \ (ST) ends it
                } else if (osc_.size() < 4096) {
                    // Kept as UTF-8, for the title.
                    if (ch < 0x80) {
                        osc_ += static_cast<char>(ch);
                    } else if (ch < 0x800) {
                        osc_ += static_cast<char>(0xC0 | (ch >> 6));
                        osc_ += static_cast<char>(0x80 | (ch & 0x3F));
                    } else if (ch < 0x10000) {
                        osc_ += static_cast<char>(0xE0 | (ch >> 12));
                        osc_ += static_cast<char>(0x80 | ((ch >> 6) & 0x3F));
                        osc_ += static_cast<char>(0x80 | (ch & 0x3F));
                    } else {
                        osc_ += static_cast<char>(0xF0 | (ch >> 18));
                        osc_ += static_cast<char>(0x80 | ((ch >> 12) & 0x3F));
                        osc_ += static_cast<char>(0x80 | ((ch >> 6) & 0x3F));
                        osc_ += static_cast<char>(0x80 | (ch & 0x3F));
                    }
                }
                break;
            case State::OscEscape:
                state_ = State::Ground;
                OscDispatch();
                if (ch != '\\') {  // not ST after all: treat as a new escape
                    state_ = State::Escape;
                    if (ch != 0x1B) {
                        state_ = State::Ground;
                        EscapeFinal(static_cast<char>(ch));
                    }
                }
                break;
        }
    }
}

void Screen::Put(char32_t ch) {
    if (col_ >= cols_) {
        if (autowrap_) {
            col_ = 0;
            LineFeed();
        } else {
            col_ = cols_ - 1;
        }
    }
    Cell& c = Lines()[row_][col_];
    c.ch = ch;
    c.attr = attr_;
    ++col_;  // may reach cols_: the wrap waits for the next character, as VT100's does
}

void Screen::Control(char32_t ch) {
    switch (ch) {
        case '\r': col_ = 0; break;
        case '\n':
        case 0x0B:
        case 0x0C: LineFeed(); break;
        case 0x08:
            if (col_ >= cols_) col_ = cols_ - 1;
            if (col_ > 0) --col_;
            break;
        case '\t': col_ = std::min(cols_ - 1, (std::min(col_, cols_ - 1) / 8 + 1) * 8); break;
        default: break;  // BEL, NUL, SO/SI and the rest: nothing to draw
    }
}

void Screen::LineFeed() {
    if (row_ == bottom_)
        ScrollUp(top_, bottom_, 1);
    else if (row_ < rows_ - 1)
        ++row_;
}

void Screen::ReverseIndex() {
    if (row_ == top_)
        ScrollDown(top_, bottom_, 1);
    else if (row_ > 0)
        --row_;
}

void Screen::ScrollUp(int top, int bottom, int n) {
    auto& lines = Lines();
    n = std::clamp(n, 0, bottom - top + 1);
    for (int i = 0; i < n; ++i) {
        // Only what leaves the top of the whole main screen is history; a scrolling region
        // inside a full-screen program (or the alternate screen) is not.
        if (!alt_ && top == 0) PushHistory(std::move(lines[top]));
        lines.erase(lines.begin() + top);
        lines.insert(lines.begin() + bottom, BlankRow());
    }
}

void Screen::ScrollDown(int top, int bottom, int n) {
    auto& lines = Lines();
    n = std::clamp(n, 0, bottom - top + 1);
    for (int i = 0; i < n; ++i) {
        lines.erase(lines.begin() + bottom);
        lines.insert(lines.begin() + top, BlankRow());
    }
}

void Screen::EraseCells(int row, int from, int to) {
    Row& r = Lines()[row];
    from = std::clamp(from, 0, cols_);
    to = std::clamp(to, 0, cols_);
    Cell blank;
    blank.attr.bg = attr_.bg;
    for (int c = from; c < to; ++c) r[c] = blank;
}

int Screen::Param(size_t i, int fallback) const {
    return i < args_.size() && args_[i] > 0 ? args_[i] : fallback;
}

void Screen::EscapeFinal(char ch) {
    switch (ch) {
        case '7':
            savedRow_ = row_;
            savedCol_ = col_;
            savedAttr_ = attr_;
            break;
        case '8':
            row_ = std::clamp(savedRow_, 0, rows_ - 1);
            col_ = std::clamp(savedCol_, 0, cols_);
            attr_ = savedAttr_;
            break;
        case 'D': LineFeed(); break;
        case 'E':
            col_ = 0;
            LineFeed();
            break;
        case 'M': ReverseIndex(); break;
        case 'c': FullReset(); break;
        default: break;  // '=' / '>' (keypad modes) and others: nothing visible
    }
}

void Screen::FullReset() {
    attr_ = {};
    alt_ = false;
    lines_.assign(rows_, BlankRow());
    altLines_.assign(rows_, BlankRow());
    row_ = col_ = 0;
    top_ = 0;
    bottom_ = rows_ - 1;
    cursorVisible_ = autowrap_ = true;
    appCursor_ = bracketedPaste_ = false;
}

void Screen::CsiDispatch(char final) {
    // Parameters: "?" or ">" marks a private sequence; numbers separated by ';' (or ':' inside
    // SGR colours, treated the same).
    char marker = 0;
    std::string_view p = params_;
    if (!p.empty() && (p[0] == '?' || p[0] == '>' || p[0] == '=' || p[0] == '<')) {
        marker = p[0];
        p.remove_prefix(1);
    }
    bool intermediate = false;  // e.g. "CSI ! p" (soft reset) or "CSI SP q" (cursor style)
    args_.clear();
    int value = -1;
    for (const char c : p) {
        if (c >= '0' && c <= '9') {
            value = (value < 0 ? 0 : value) * 10 + (c - '0');
            if (value > 100000) value = 100000;
        } else if (c == ';' || c == ':') {
            args_.push_back(value < 0 ? 0 : value);
            value = -1;
        } else {
            intermediate = true;
        }
    }
    if (value >= 0 || !args_.empty()) args_.push_back(value < 0 ? 0 : value);
    if (intermediate) {
        if (final == 'p' && p.find('!') != std::string_view::npos) {  // DECSTR soft reset
            attr_ = {};
            top_ = 0;
            bottom_ = rows_ - 1;
            cursorVisible_ = autowrap_ = true;
        }
        return;
    }

    auto clampCursor = [this] {
        row_ = std::clamp(row_, 0, rows_ - 1);
        col_ = std::clamp(col_, 0, cols_ - 1);
    };
    if (marker == '?') {
        if (final == 'h' || final == 'l') SetMode(final == 'h');
        return;
    }
    if (marker) {
        if (final == 'c' && marker == '>') replies_ += "\x1b[>0;10;1c";  // secondary DA
        return;
    }
    switch (final) {
        case 'A': {  // up, stopping at the scroll region's top when inside it
            const bool inRegion = row_ >= top_ && row_ <= bottom_;
            row_ = std::max(inRegion ? top_ : 0, row_ - Param(0, 1));
            col_ = std::min(col_, cols_ - 1);
            break;
        }
        case 'B': {
            const bool inRegion = row_ >= top_ && row_ <= bottom_;
            row_ = std::min(inRegion ? bottom_ : rows_ - 1, row_ + Param(0, 1));
            col_ = std::min(col_, cols_ - 1);
            break;
        }
        case 'C': col_ = std::min(cols_ - 1, std::min(col_, cols_ - 1) + Param(0, 1)); break;
        case 'D': col_ = std::max(0, std::min(col_, cols_ - 1) - Param(0, 1)); break;
        case 'E': row_ = std::min(rows_ - 1, row_ + Param(0, 1)); col_ = 0; break;
        case 'F': row_ = std::max(0, row_ - Param(0, 1)); col_ = 0; break;
        case 'G':
        case '`': col_ = Param(0, 1) - 1; clampCursor(); break;
        case 'd': row_ = Param(0, 1) - 1; clampCursor(); break;
        case 'H':
        case 'f':
            row_ = Param(0, 1) - 1;
            col_ = Param(1, 1) - 1;
            clampCursor();
            break;
        case 'J': {
            const int mode = args_.empty() ? 0 : args_[0];
            const int c = std::min(col_, cols_ - 1);
            if (mode == 0) {
                EraseCells(row_, c, cols_);
                for (int r = row_ + 1; r < rows_; ++r) EraseCells(r, 0, cols_);
            } else if (mode == 1) {
                for (int r = 0; r < row_; ++r) EraseCells(r, 0, cols_);
                EraseCells(row_, 0, c + 1);
            } else if (mode == 2) {
                for (int r = 0; r < rows_; ++r) EraseCells(r, 0, cols_);
            } else if (mode == 3 && !alt_) {
                scrollback_.clear();  // "clear" in PowerShell / cls sends this to drop history too
            }
            break;
        }
        case 'K': {
            const int mode = args_.empty() ? 0 : args_[0];
            const int c = std::min(col_, cols_ - 1);
            if (mode == 0)
                EraseCells(row_, c, cols_);
            else if (mode == 1)
                EraseCells(row_, 0, c + 1);
            else if (mode == 2)
                EraseCells(row_, 0, cols_);
            break;
        }
        case 'X': {
            const int c = std::min(col_, cols_ - 1);
            EraseCells(row_, c, c + Param(0, 1));
            break;
        }
        case 'P': {  // delete characters, the rest of the line moving left
            Row& r = Lines()[row_];
            const int c = std::min(col_, cols_ - 1), n = std::min(Param(0, 1), cols_ - c);
            r.erase(r.begin() + c, r.begin() + c + n);
            Cell blank;
            blank.attr.bg = attr_.bg;
            r.insert(r.end(), n, blank);
            break;
        }
        case '@': {  // insert blanks, the rest of the line moving right
            Row& r = Lines()[row_];
            const int c = std::min(col_, cols_ - 1), n = std::min(Param(0, 1), cols_ - c);
            Cell blank;
            blank.attr.bg = attr_.bg;
            r.insert(r.begin() + c, n, blank);
            r.resize(cols_);
            break;
        }
        case 'L':
            if (row_ >= top_ && row_ <= bottom_) ScrollDown(row_, bottom_, Param(0, 1));
            col_ = 0;
            break;
        case 'M':
            if (row_ >= top_ && row_ <= bottom_) {
                // Deleting lines is not scrolling off the top: keep it out of the history.
                auto& lines = Lines();
                const int n = std::clamp(Param(0, 1), 0, bottom_ - row_ + 1);
                for (int i = 0; i < n; ++i) {
                    lines.erase(lines.begin() + row_);
                    lines.insert(lines.begin() + bottom_, BlankRow());
                }
            }
            col_ = 0;
            break;
        case 'S': ScrollUp(top_, bottom_, Param(0, 1)); break;
        case 'T': ScrollDown(top_, bottom_, Param(0, 1)); break;
        case 'm': Sgr(); break;
        case 'r': {
            const int t = Param(0, 1) - 1, b = Param(1, rows_) - 1;
            if (t < b && b < rows_) {
                top_ = t;
                bottom_ = b;
            } else {
                top_ = 0;
                bottom_ = rows_ - 1;
            }
            row_ = col_ = 0;
            break;
        }
        case 's':
            savedRow_ = row_;
            savedCol_ = col_;
            break;
        case 'u':
            row_ = std::clamp(savedRow_, 0, rows_ - 1);
            col_ = std::clamp(savedCol_, 0, cols_);
            break;
        case 'n':
            if (Param(0, 0) == 5) replies_ += "\x1b[0n";
            if (Param(0, 0) == 6)
                replies_ += "\x1b[" + std::to_string(row_ + 1) + ";" + std::to_string(std::min(col_, cols_ - 1) + 1) + "R";
            break;
        case 'c': replies_ += "\x1b[?1;0c"; break;  // primary DA: "a VT100 with no options"
        default: break;  // 't' (window ops), 'h'/'l' (ANSI modes), 'q' and others
    }
}

void Screen::SetMode(bool on) {
    for (const int mode : args_) {
        switch (mode) {
            case 1: appCursor_ = on; break;
            case 7: autowrap_ = on; break;
            case 25: cursorVisible_ = on; break;
            case 2004: bracketedPaste_ = on; break;
            case 47:
            case 1047:
            case 1049:
                if (on == alt_) break;
                if (on) {
                    if (mode == 1049) {
                        savedRow_ = row_;
                        savedCol_ = col_;
                        savedAttr_ = attr_;
                    }
                    alt_ = true;
                    altLines_.assign(rows_, BlankRow());
                } else {
                    alt_ = false;
                    if (mode == 1049) {
                        row_ = std::clamp(savedRow_, 0, rows_ - 1);
                        col_ = std::clamp(savedCol_, 0, cols_);
                        attr_ = savedAttr_;
                    }
                }
                break;
            default: break;
        }
    }
}

void Screen::Sgr() {
    if (args_.empty()) {
        attr_ = {};
        return;
    }
    for (size_t i = 0; i < args_.size(); ++i) {
        const int a = args_[i];
        // 38/48: extended colour, ;5;n (palette) or ;2;r;g;b.
        auto extended = [&](Color& target) {
            if (i + 1 < args_.size() && args_[i + 1] == 5 && i + 2 < args_.size()) {
                target = Color::Palette(args_[i + 2]);
                i += 2;
            } else if (i + 1 < args_.size() && args_[i + 1] == 2 && i + 4 < args_.size()) {
                target = Color::Rgb((std::clamp(args_[i + 2], 0, 255) << 16) | (std::clamp(args_[i + 3], 0, 255) << 8) |
                                    std::clamp(args_[i + 4], 0, 255));
                i += 4;
            } else {
                i = args_.size();  // malformed: stop here
            }
        };
        if (a == 0) attr_ = {};
        else if (a == 1) attr_.bold = true;
        else if (a == 3) attr_.italic = true;
        else if (a == 4) attr_.underline = true;
        else if (a == 7) attr_.inverse = true;
        else if (a == 22) attr_.bold = false;
        else if (a == 23) attr_.italic = false;
        else if (a == 24) attr_.underline = false;
        else if (a == 27) attr_.inverse = false;
        else if (a >= 30 && a <= 37) attr_.fg = Color::Palette(a - 30);
        else if (a == 38) extended(attr_.fg);
        else if (a == 39) attr_.fg = Color::Default();
        else if (a >= 40 && a <= 47) attr_.bg = Color::Palette(a - 40);
        else if (a == 48) extended(attr_.bg);
        else if (a == 49) attr_.bg = Color::Default();
        else if (a >= 90 && a <= 97) attr_.fg = Color::Palette(a - 90 + 8);
        else if (a >= 100 && a <= 107) attr_.bg = Color::Palette(a - 100 + 8);
    }
}

void Screen::OscDispatch() {
    // "0;title" or "2;title": the window title. Others (colours, hyperlinks, cwd) are ignored.
    const size_t semi = osc_.find(';');
    if (semi == std::string::npos) return;
    const std::string kind = osc_.substr(0, semi);
    if (kind != "0" && kind != "2") return;
    std::wstring t;
    const std::string& s = osc_;
    for (size_t i = semi + 1; i < s.size();) {
        const auto b = static_cast<unsigned char>(s[i]);
        char32_t ch = b;
        int extra = 0;
        if (b >= 0xF0) ch = b & 0x07, extra = 3;
        else if (b >= 0xE0) ch = b & 0x0F, extra = 2;
        else if (b >= 0xC0) ch = b & 0x1F, extra = 1;
        ++i;
        for (; extra > 0 && i < s.size(); --extra, ++i) ch = (ch << 6) | (static_cast<unsigned char>(s[i]) & 0x3F);
        if (ch >= 0x10000) {
            t += static_cast<wchar_t>(0xD800 + ((ch - 0x10000) >> 10));
            t += static_cast<wchar_t>(0xDC00 + ((ch - 0x10000) & 0x3FF));
        } else {
            t += static_cast<wchar_t>(ch);
        }
    }
    title_ = t;
}

void Screen::Resize(int cols, int rows) {
    cols = std::max(1, cols);
    rows = std::max(1, rows);
    if (cols == cols_ && rows == rows_) return;
    ++version_;
    for (auto* lines : {&lines_, &altLines_}) {
        // Shrinking: rows above the cursor go first (into the history, on the main screen), so
        // the line being typed on stays in view; then from the bottom.
        const bool main = lines == &lines_;
        const int cursorRow = main == !alt_ ? row_ : 0;
        const int fromTop = std::min(std::max(0, rows_ - rows), cursorRow);
        for (int i = 0; i < fromTop; ++i) {
            if (main) PushHistory(std::move(lines->front()));
            lines->erase(lines->begin());
        }
        if (main == !alt_) row_ -= fromTop;
        lines->resize(rows, Row(cols));
        for (Row& r : *lines) r.resize(cols);
    }
    for (Row& r : scrollback_) r.resize(cols);
    cols_ = cols;
    rows_ = rows;
    row_ = std::clamp(row_, 0, rows_ - 1);
    col_ = std::clamp(col_, 0, cols_ - 1);
    top_ = 0;
    bottom_ = rows_ - 1;
}

}  // namespace sqc::term

// --- Selection, find and links (issue #39) ---

namespace sqc::term {

namespace {

void AppendUtf16(std::wstring& out, char32_t ch) {
    if (ch >= 0x10000) {
        out += static_cast<wchar_t>(0xD800 + ((ch - 0x10000) >> 10));
        out += static_cast<wchar_t>(0xDC00 + ((ch - 0x10000) & 0x3FF));
    } else {
        out += static_cast<wchar_t>(ch);
    }
}

char32_t Fold(char32_t ch) { return ch < 0x10000 ? static_cast<char32_t>(std::towlower(static_cast<wint_t>(ch))) : ch; }

bool IsBlank(char32_t ch) { return ch == U' ' || ch == 0 || ch == U'\t'; }

// What a double-click takes as one word: enough for a path (C:\dir\file.sql), a URL, an
// e-mail address or a qualified name (schema.table), without the brackets and quotes around it.
bool IsWordChar(char32_t ch) {
    if (ch >= 0x80) return !IsBlank(ch);
    if ((ch >= U'a' && ch <= U'z') || (ch >= U'A' && ch <= U'Z') || (ch >= U'0' && ch <= U'9')) return true;
    return std::u32string_view(U"_-.:/\\@%#$~+=?&").find(ch) != std::u32string_view::npos;
}

// Where a link may run to: not past a blank, a quote or the brackets text puts around one.
bool EndsLink(char32_t ch) { return IsBlank(ch) || std::u32string_view(U"\"'<>|`").find(ch) != std::u32string_view::npos; }

}  // namespace

std::wstring SelectedText(const Screen& s, TextPos a, TextPos b) {
    if (b < a) std::swap(a, b);
    std::wstring out;
    for (uint64_t n = a.line; n <= b.line; ++n) {
        const Row* row = s.LineByNumber(n);
        if (!row) continue;
        const int from = n == a.line ? std::max(0, a.col) : 0;
        const int to = n == b.line ? std::min(b.col, static_cast<int>(row->size()) - 1) : static_cast<int>(row->size()) - 1;
        std::wstring line;
        for (int c = from; c <= to; ++c) AppendUtf16(line, (*row)[c].ch ? (*row)[c].ch : U' ');
        while (!line.empty() && line.back() == L' ') line.pop_back();
        if (n != a.line) out += L"\r\n";
        out += line;
    }
    return out;
}

std::pair<int, int> WordAt(const Row& row, int col) {
    const int n = static_cast<int>(row.size());
    if (col < 0 || col >= n || !IsWordChar(row[col].ch)) return {col, col};
    int from = col, to = col;
    while (from > 0 && IsWordChar(row[from - 1].ch)) --from;
    while (to + 1 < n && IsWordChar(row[to + 1].ch)) ++to;
    // A sentence's full stop or a trailing colon is not part of the word.
    while (to > from && (row[to].ch == U'.' || row[to].ch == U':' || row[to].ch == U',')) --to;
    return {from, to};
}

std::vector<Match> FindAll(const Screen& s, std::wstring_view needle) {
    std::vector<Match> out;
    std::u32string want;
    for (size_t i = 0; i < needle.size(); ++i) {
        char32_t ch = needle[i];
        if (ch >= 0xD800 && ch <= 0xDBFF && i + 1 < needle.size()) {
            ch = 0x10000 + ((ch - 0xD800) << 10) + (needle[i + 1] - 0xDC00);
            ++i;
        }
        want += Fold(ch);
    }
    if (want.empty()) return out;
    const int len = static_cast<int>(want.size());
    for (uint64_t n = s.TopLineNumber(); n < s.EndLineNumber(); ++n) {
        const Row* row = s.LineByNumber(n);
        if (!row) continue;
        const int cols = static_cast<int>(row->size());
        for (int c = 0; c + len <= cols; ++c) {
            int k = 0;
            while (k < len && Fold((*row)[c + k].ch ? (*row)[c + k].ch : U' ') == want[k]) ++k;
            if (k == len) {
                out.push_back({n, c, len});
                c += len - 1;  // matches do not overlap
            }
        }
    }
    return out;
}

Link LinkAt(const Row& row, int col) {
    const int n = static_cast<int>(row.size());
    if (col < 0 || col >= n || EndsLink(row[col].ch)) return {};
    int from = col, to = col;
    while (from > 0 && !EndsLink(row[from - 1].ch)) --from;
    while (to + 1 < n && !EndsLink(row[to + 1].ch)) ++to;
    auto at = [&](int c, std::u32string_view text) {
        if (c + static_cast<int>(text.size()) > n) return false;
        for (size_t k = 0; k < text.size(); ++k)
            if (Fold(row[c + k].ch) != text[k]) return false;
        return true;
    };
    // The link starts at the last place before the mouse where one can start: a scheme, a
    // drive letter, or a UNC path's two backslashes.
    int start = -1;
    bool url = false;
    for (int c = from; c <= col; ++c) {
        if (at(c, U"https://") || at(c, U"http://")) {
            start = c, url = true;
        } else if (c + 2 <= to && ((row[c].ch >= U'A' && row[c].ch <= U'Z') || (row[c].ch >= U'a' && row[c].ch <= U'z')) &&
                   row[c + 1].ch == U':' && (row[c + 2].ch == U'\\' || row[c + 2].ch == U'/') &&
                   (c == from || !IsWordChar(row[c - 1].ch) || row[c - 1].ch == U':')) {
            start = c, url = false;
        } else if (c + 2 <= to && row[c].ch == U'\\' && row[c + 1].ch == U'\\' && (c == from || row[c - 1].ch != U'\\') &&
                   IsWordChar(row[c + 2].ch)) {
            start = c, url = false;
        }
    }
    if (start < 0) return {};
    // A sentence's punctuation after a link is not part of it; nor is a closing bracket with no
    // opening one inside (a link in parentheses).
    int end = to;
    while (end > start) {
        const char32_t ch = row[end].ch;
        if (std::u32string_view(U".,;:!?").find(ch) != std::u32string_view::npos) {
            --end;
            continue;
        }
        if (ch == U')' || ch == U']' || ch == U'}') {
            const char32_t open = ch == U')' ? U'(' : ch == U']' ? U'[' : U'{';
            bool opened = false;
            for (int k = start; k < end; ++k)
                if (row[k].ch == open) opened = true;
            if (!opened) {
                --end;
                continue;
            }
        }
        break;
    }
    const int minimum = url ? 8 : 3;  // "http://x", "C:\"
    if (col > end || end - start + 1 < minimum) return {};
    Link l;
    l.from = start;
    l.to = end;
    l.url = url;
    for (int c = start; c <= end; ++c) AppendUtf16(l.text, row[c].ch);
    return l;
}

}  // namespace sqc::term
