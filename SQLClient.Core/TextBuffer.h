#pragma once

// The SQL editor's model: lines of text, a caret and a selection anchor, and undo/redo. It
// lives in Core (no drawing, no Win32) so editing behaviour - the part users notice when it
// is wrong - is unit tested; the UI's CodeEditor only draws it and turns keys into calls.
//
// Lines never contain '\n'. "\r\n" on the way in becomes a line break, and GetText returns
// "\n"-joined text; the file save path writes CRLF.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sqc {

struct TextPos {
    int line = 0, col = 0;
    bool operator==(const TextPos&) const = default;
    auto operator<=>(const TextPos&) const = default;
};

class TextBuffer {
public:
    TextBuffer() : lines_(1) {}

    // --- content ---
    void SetText(std::wstring_view text);  // resets caret, selection and undo history
    std::wstring GetText() const;
    std::wstring GetRange(TextPos a, TextPos b) const;
    int LineCount() const { return static_cast<int>(lines_.size()); }
    const std::wstring& Line(int i) const { return lines_[i]; }
    uint64_t Revision() const { return revision_; }  // bumps on every change, for caches
    bool Modified() const { return revision_ != savedRevision_; }
    void MarkSaved() { savedRevision_ = revision_; }

    uint32_t OffsetOf(TextPos p) const;  // into GetText()
    TextPos PosOf(uint32_t offset) const;

    // --- caret and selection ---
    TextPos caret, anchor;
    bool HasSelection() const { return caret != anchor; }
    TextPos SelStart() const { return caret < anchor ? caret : anchor; }
    TextPos SelEnd() const { return caret < anchor ? anchor : caret; }
    std::wstring SelectedText() const { return GetRange(SelStart(), SelEnd()); }
    void Select(TextPos from, TextPos to);
    void SelectAll();
    TextPos Clamp(TextPos p) const;

    // Caret movement; extend keeps the anchor (Shift held).
    void MoveTo(TextPos p, bool extend);
    void MoveLeft(bool word, bool extend);
    void MoveRight(bool word, bool extend);
    void MoveVertical(int lines, bool extend);  // keeps the remembered column, like every editor
    void MoveHome(bool extend);                 // smart: first non-blank, then column 0
    void MoveEnd(bool extend);
    void MoveDocStart(bool extend);
    void MoveDocEnd(bool extend);
    TextPos WordStart(TextPos p) const;
    TextPos WordEnd(TextPos p) const;

    // --- editing (all undoable) ---
    void Insert(std::wstring_view text);  // replaces the selection
    void InsertChar(wchar_t c);           // typing: coalesces into one undo step per word
    void NewLine();                       // keeps the current line's indentation
    void Backspace(bool word);
    void Delete(bool word);
    void Indent();    // Tab: indent the selected lines, or insert spaces at the caret
    void Unindent();  // Shift+Tab
    void ToggleComment(std::wstring_view prefix);  // Ctrl+/ with "-- "
    void Replace(TextPos a, TextPos b, std::wstring_view text);

    bool Undo();
    bool Redo();
    bool CanUndo() const { return !undo_.empty(); }
    bool CanRedo() const { return !redo_.empty(); }

    static constexpr int kTabWidth = 4;

private:
    struct Edit {
        TextPos at;            // where the change starts
        std::wstring removed;  // text that was there
        std::wstring inserted; // text that replaced it
        TextPos caretBefore, anchorBefore, caretAfter, anchorAfter;
        bool typing = false;   // can absorb the next typed character
    };

    TextPos ApplyRaw(TextPos a, TextPos b, std::wstring_view text);  // returns the end of the inserted text
    void Record(Edit edit);
    void Changed();
    int IndentOf(int line) const;

    std::vector<std::wstring> lines_;
    std::vector<Edit> undo_, redo_;
    uint64_t revision_ = 0, savedRevision_ = 0;
    int preferredCol_ = -1;
};

}  // namespace sqc
