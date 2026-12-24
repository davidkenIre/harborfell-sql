#include "TextBuffer.h"

#include <algorithm>

namespace sqc {

namespace {

enum class CharClass { Space, Word, Other };

CharClass ClassOf(wchar_t c) {
    if (c == L' ' || c == L'\t') return CharClass::Space;
    if ((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'_' || c == L'$' ||
        c >= 0x80)
        return CharClass::Word;
    return CharClass::Other;
}

// The position just after `text` once it is inserted at `at`.
TextPos EndOf(TextPos at, std::wstring_view text) {
    TextPos p = at;
    for (wchar_t c : text) {
        if (c == L'\n') {
            ++p.line;
            p.col = 0;
        } else {
            ++p.col;
        }
    }
    return p;
}

std::wstring Normalize(std::wstring_view text) {
    std::wstring out;
    out.reserve(text.size());
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'\r') {
            out += L'\n';
            if (i + 1 < text.size() && text[i + 1] == L'\n') ++i;
        } else {
            out += text[i];
        }
    }
    return out;
}

constexpr size_t kMaxUndo = 2000;

}  // namespace

void TextBuffer::SetText(std::wstring_view text) {
    lines_.clear();
    std::wstring cur;
    const std::wstring norm = Normalize(text);
    for (wchar_t c : norm) {
        if (c == L'\n') {
            lines_.push_back(std::move(cur));
            cur.clear();
        } else {
            cur += c;
        }
    }
    lines_.push_back(std::move(cur));
    caret = anchor = {};
    undo_.clear();
    redo_.clear();
    preferredCol_ = -1;
    Changed();
    savedRevision_ = revision_;
}

std::wstring TextBuffer::GetText() const {
    std::wstring out;
    size_t total = 0;
    for (const auto& l : lines_) total += l.size() + 1;
    out.reserve(total);
    for (size_t i = 0; i < lines_.size(); ++i) {
        if (i) out += L'\n';
        out += lines_[i];
    }
    return out;
}

std::wstring TextBuffer::GetRange(TextPos a, TextPos b) const {
    a = Clamp(a);
    b = Clamp(b);
    if (b < a) std::swap(a, b);
    if (a.line == b.line) return lines_[a.line].substr(a.col, b.col - a.col);
    std::wstring out = lines_[a.line].substr(a.col);
    for (int l = a.line + 1; l < b.line; ++l) {
        out += L'\n';
        out += lines_[l];
    }
    out += L'\n';
    out += lines_[b.line].substr(0, b.col);
    return out;
}

uint32_t TextBuffer::OffsetOf(TextPos p) const {
    p = Clamp(p);
    uint32_t off = 0;
    for (int l = 0; l < p.line; ++l) off += static_cast<uint32_t>(lines_[l].size()) + 1;
    return off + static_cast<uint32_t>(p.col);
}

TextPos TextBuffer::PosOf(uint32_t offset) const {
    for (int l = 0; l < LineCount(); ++l) {
        const auto len = static_cast<uint32_t>(lines_[l].size());
        if (offset <= len) return {l, static_cast<int>(offset)};
        offset -= len + 1;
    }
    return {LineCount() - 1, static_cast<int>(lines_.back().size())};
}

TextPos TextBuffer::Clamp(TextPos p) const {
    p.line = std::clamp(p.line, 0, LineCount() - 1);
    p.col = std::clamp(p.col, 0, static_cast<int>(lines_[p.line].size()));
    return p;
}

void TextBuffer::Select(TextPos from, TextPos to) {
    anchor = Clamp(from);
    caret = Clamp(to);
    preferredCol_ = -1;
}

void TextBuffer::SelectAll() { Select({0, 0}, {LineCount() - 1, static_cast<int>(lines_.back().size())}); }

void TextBuffer::MoveTo(TextPos p, bool extend) {
    caret = Clamp(p);
    if (!extend) anchor = caret;
    preferredCol_ = -1;
}

void TextBuffer::MoveLeft(bool word, bool extend) {
    if (HasSelection() && !extend && !word) {
        MoveTo(SelStart(), false);
        return;
    }
    TextPos p = caret;
    if (p.col == 0) {
        if (p.line > 0) p = {p.line - 1, static_cast<int>(lines_[p.line - 1].size())};
    } else if (!word) {
        --p.col;
    } else {
        const std::wstring& s = lines_[p.line];
        while (p.col > 0 && ClassOf(s[p.col - 1]) == CharClass::Space) --p.col;
        if (p.col > 0) {
            const CharClass k = ClassOf(s[p.col - 1]);
            while (p.col > 0 && ClassOf(s[p.col - 1]) == k) --p.col;
        }
    }
    MoveTo(p, extend);
}

void TextBuffer::MoveRight(bool word, bool extend) {
    if (HasSelection() && !extend && !word) {
        MoveTo(SelEnd(), false);
        return;
    }
    TextPos p = caret;
    const std::wstring& s = lines_[p.line];
    if (p.col >= static_cast<int>(s.size())) {
        if (p.line + 1 < LineCount()) p = {p.line + 1, 0};
    } else if (!word) {
        ++p.col;
    } else {
        const CharClass k = ClassOf(s[p.col]);
        while (p.col < static_cast<int>(s.size()) && ClassOf(s[p.col]) == k) ++p.col;
        while (p.col < static_cast<int>(s.size()) && ClassOf(s[p.col]) == CharClass::Space) ++p.col;
    }
    MoveTo(p, extend);
}

void TextBuffer::MoveVertical(int delta, bool extend) {
    if (preferredCol_ < 0) preferredCol_ = caret.col;
    const int keep = preferredCol_;
    TextPos p = caret;
    p.line = std::clamp(p.line + delta, 0, LineCount() - 1);
    // Moving up from the first line goes to its start, down from the last to its end - the
    // Windows edit-control convention.
    if (caret.line + delta < 0)
        p.col = 0;
    else if (caret.line + delta >= LineCount())
        p.col = static_cast<int>(lines_[p.line].size());
    else
        p.col = std::min(keep, static_cast<int>(lines_[p.line].size()));
    caret = p;
    if (!extend) anchor = caret;
    preferredCol_ = keep;
}

void TextBuffer::MoveHome(bool extend) {
    const int indent = IndentOf(caret.line);
    MoveTo({caret.line, caret.col == indent ? 0 : indent}, extend);
}

void TextBuffer::MoveEnd(bool extend) { MoveTo({caret.line, static_cast<int>(lines_[caret.line].size())}, extend); }
void TextBuffer::MoveDocStart(bool extend) { MoveTo({0, 0}, extend); }
void TextBuffer::MoveDocEnd(bool extend) {
    MoveTo({LineCount() - 1, static_cast<int>(lines_.back().size())}, extend);
}

TextPos TextBuffer::WordStart(TextPos p) const {
    p = Clamp(p);
    const std::wstring& s = lines_[p.line];
    if (s.empty()) return p;
    const int at = std::min(p.col, static_cast<int>(s.size()) - 1);
    const CharClass k = ClassOf(s[at]);
    int c = at;
    while (c > 0 && ClassOf(s[c - 1]) == k) --c;
    return {p.line, c};
}

TextPos TextBuffer::WordEnd(TextPos p) const {
    p = Clamp(p);
    const std::wstring& s = lines_[p.line];
    if (s.empty()) return p;
    const int at = std::min(p.col, static_cast<int>(s.size()) - 1);
    const CharClass k = ClassOf(s[at]);
    int c = at;
    while (c < static_cast<int>(s.size()) && ClassOf(s[c]) == k) ++c;
    return {p.line, c};
}

int TextBuffer::IndentOf(int line) const {
    const std::wstring& s = lines_[line];
    int i = 0;
    while (i < static_cast<int>(s.size()) && (s[i] == L' ' || s[i] == L'\t')) ++i;
    return i;
}

void TextBuffer::Changed() { ++revision_; }

TextPos TextBuffer::ApplyRaw(TextPos a, TextPos b, std::wstring_view text) {
    a = Clamp(a);
    b = Clamp(b);
    if (b < a) std::swap(a, b);
    const std::wstring tail = lines_[b.line].substr(b.col);
    std::wstring head = lines_[a.line].substr(0, a.col);
    lines_.erase(lines_.begin() + a.line + 1, lines_.begin() + b.line + 1);

    std::vector<std::wstring> pieces(1);
    for (wchar_t c : text) {
        if (c == L'\n')
            pieces.emplace_back();
        else
            pieces.back() += c;
    }
    TextPos end;
    if (pieces.size() == 1) {
        lines_[a.line] = head + pieces[0] + tail;
        end = {a.line, a.col + static_cast<int>(pieces[0].size())};
    } else {
        lines_[a.line] = head + pieces[0];
        for (size_t i = 1; i + 1 < pieces.size(); ++i)
            lines_.insert(lines_.begin() + a.line + static_cast<long long>(i), pieces[i]);
        const int lastLine = a.line + static_cast<int>(pieces.size()) - 1;
        lines_.insert(lines_.begin() + lastLine, pieces.back() + tail);
        end = {lastLine, static_cast<int>(pieces.back().size())};
    }
    Changed();
    return end;
}

void TextBuffer::Record(Edit edit) {
    undo_.push_back(std::move(edit));
    if (undo_.size() > kMaxUndo) undo_.erase(undo_.begin());
    redo_.clear();
}

void TextBuffer::Replace(TextPos a, TextPos b, std::wstring_view text) {
    a = Clamp(a);
    b = Clamp(b);
    if (b < a) std::swap(a, b);
    const std::wstring norm = Normalize(text);
    Edit e;
    e.at = a;
    e.removed = GetRange(a, b);
    e.inserted = norm;
    e.caretBefore = caret;
    e.anchorBefore = anchor;
    const TextPos end = ApplyRaw(a, b, norm);
    caret = anchor = end;
    e.caretAfter = e.anchorAfter = end;
    preferredCol_ = -1;
    Record(std::move(e));
}

void TextBuffer::Insert(std::wstring_view text) { Replace(SelStart(), SelEnd(), text); }

void TextBuffer::InsertChar(wchar_t c) {
    if (HasSelection() || undo_.empty() || !undo_.back().typing || undo_.back().caretAfter != caret ||
        (ClassOf(c) == CharClass::Space && !undo_.back().inserted.empty() &&
         ClassOf(undo_.back().inserted.back()) != CharClass::Space)) {
        Insert(std::wstring_view(&c, 1));
        undo_.back().typing = true;
        return;
    }
    // Coalesce: one undo step per word typed, not per keystroke.
    ApplyRaw(caret, caret, std::wstring_view(&c, 1));
    ++caret.col;
    anchor = caret;
    preferredCol_ = -1;
    Edit& last = undo_.back();
    last.inserted += c;
    last.caretAfter = last.anchorAfter = caret;
    redo_.clear();
}

void TextBuffer::NewLine() {
    const std::wstring& s = lines_[SelStart().line];
    const int indent = std::min(IndentOf(SelStart().line), SelStart().col);
    Insert(L"\n" + s.substr(0, indent));
}

void TextBuffer::Backspace(bool word) {
    if (HasSelection()) {
        Insert(L"");
        return;
    }
    TextPos from = caret;
    if (word) {
        // Ctrl+Backspace: to the start of the word (or the end of the previous line).
        from = caret;
        const std::wstring& s = lines_[from.line];
        if (from.col == 0) {
            if (from.line == 0) return;
            from = {from.line - 1, static_cast<int>(lines_[from.line - 1].size())};
        } else {
            while (from.col > 0 && ClassOf(s[from.col - 1]) == CharClass::Space) --from.col;
            if (from.col > 0) {
                const CharClass k = ClassOf(s[from.col - 1]);
                while (from.col > 0 && ClassOf(s[from.col - 1]) == k) --from.col;
            }
        }
    } else if (caret.col > 0) {
        // In leading whitespace, step back to the previous tab stop so a 4-space indent
        // comes out with one keypress, as it went in.
        const std::wstring& s = lines_[caret.line];
        if (caret.col <= IndentOf(caret.line) && s[caret.col - 1] == L' ') {
            int target = ((caret.col - 1) / kTabWidth) * kTabWidth;
            from = {caret.line, target};
        } else {
            from = {caret.line, caret.col - 1};
        }
    } else if (caret.line > 0) {
        from = {caret.line - 1, static_cast<int>(lines_[caret.line - 1].size())};
    } else {
        return;
    }
    Replace(from, caret, L"");
}

void TextBuffer::Delete(bool word) {
    if (HasSelection()) {
        Insert(L"");
        return;
    }
    TextPos to = caret;
    const std::wstring& s = lines_[caret.line];
    if (caret.col < static_cast<int>(s.size())) {
        if (word) {
            to = caret;
            const CharClass k = ClassOf(s[to.col]);
            while (to.col < static_cast<int>(s.size()) && ClassOf(s[to.col]) == k) ++to.col;
            while (to.col < static_cast<int>(s.size()) && ClassOf(s[to.col]) == CharClass::Space) ++to.col;
        } else {
            to.col = caret.col + 1;
        }
    } else if (caret.line + 1 < LineCount()) {
        to = {caret.line + 1, 0};
    } else {
        return;
    }
    Replace(caret, to, L"");
}

namespace {

// The lines a block operation (indent, comment) covers: a selection ending at column 0 of a
// line does not include that line, as in every code editor.
void BlockLines(const TextBuffer& b, int& first, int& last) {
    first = b.SelStart().line;
    last = b.SelEnd().line;
    if (last > first && b.SelEnd().col == 0) --last;
}

}  // namespace

void TextBuffer::Indent() {
    if (!HasSelection() || SelStart().line == SelEnd().line) {
        const int spaces = kTabWidth - (SelStart().col % kTabWidth);
        Insert(std::wstring(static_cast<size_t>(spaces), L' '));
        return;
    }
    int first = 0, last = 0;
    BlockLines(*this, first, last);
    std::wstring block;
    for (int l = first; l <= last; ++l) {
        if (l > first) block += L'\n';
        if (!lines_[l].empty()) block += std::wstring(kTabWidth, L' ');
        block += lines_[l];
    }
    Replace({first, 0}, {last, static_cast<int>(lines_[last].size())}, block);
    Select({first, 0}, {last, static_cast<int>(lines_[last].size())});
}

void TextBuffer::Unindent() {
    int first = 0, last = 0;
    BlockLines(*this, first, last);
    std::wstring block;
    bool any = false;
    for (int l = first; l <= last; ++l) {
        if (l > first) block += L'\n';
        const std::wstring& s = lines_[l];
        int strip = 0;
        if (!s.empty() && s[0] == L'\t')
            strip = 1;
        else
            while (strip < kTabWidth && strip < static_cast<int>(s.size()) && s[strip] == L' ') ++strip;
        any = any || strip > 0;
        block += s.substr(strip);
    }
    if (!any) return;
    const bool wasBlock = HasSelection();
    Replace({first, 0}, {last, static_cast<int>(lines_[last].size())}, block);
    if (wasBlock) Select({first, 0}, {last, static_cast<int>(lines_[last].size())});
}

void TextBuffer::ToggleComment(std::wstring_view prefix) {
    int first = 0, last = 0;
    BlockLines(*this, first, last);
    std::wstring_view bare = prefix;
    while (!bare.empty() && bare.back() == L' ') bare.remove_suffix(1);

    bool allCommented = true;
    int minIndent = 1 << 30;
    for (int l = first; l <= last; ++l) {
        const std::wstring& s = lines_[l];
        const int ind = IndentOf(l);
        if (ind == static_cast<int>(s.size())) continue;  // blank lines don't vote
        minIndent = std::min(minIndent, ind);
        if (std::wstring_view(s).substr(ind, bare.size()) != bare) allCommented = false;
    }
    if (minIndent == (1 << 30)) return;

    std::wstring block;
    for (int l = first; l <= last; ++l) {
        if (l > first) block += L'\n';
        std::wstring s = lines_[l];
        const int ind = IndentOf(l);
        if (ind < static_cast<int>(s.size())) {
            if (allCommented) {
                const size_t len = std::wstring_view(s).substr(ind, prefix.size()) == prefix ? prefix.size() : bare.size();
                s.erase(static_cast<size_t>(ind), len);
            } else {
                s.insert(static_cast<size_t>(minIndent), prefix);
            }
        }
        block += s;
    }
    const bool wasBlock = HasSelection();
    const TextPos keepCaret = caret;
    Replace({first, 0}, {last, static_cast<int>(lines_[last].size())}, block);
    if (wasBlock)
        Select({first, 0}, {last, static_cast<int>(lines_[last].size())});
    else
        MoveTo({keepCaret.line, keepCaret.col + (allCommented ? -static_cast<int>(bare.size()) : static_cast<int>(prefix.size()))},
               false);
}

bool TextBuffer::Undo() {
    if (undo_.empty()) return false;
    Edit e = std::move(undo_.back());
    undo_.pop_back();
    ApplyRaw(e.at, EndOf(e.at, e.inserted), e.removed);
    caret = e.caretBefore;
    anchor = e.anchorBefore;
    e.typing = false;
    preferredCol_ = -1;
    redo_.push_back(std::move(e));
    return true;
}

bool TextBuffer::Redo() {
    if (redo_.empty()) return false;
    Edit e = std::move(redo_.back());
    redo_.pop_back();
    ApplyRaw(e.at, EndOf(e.at, e.removed), e.inserted);
    caret = e.caretAfter;
    anchor = e.anchorAfter;
    preferredCol_ = -1;
    undo_.push_back(std::move(e));
    return true;
}

}  // namespace sqc
