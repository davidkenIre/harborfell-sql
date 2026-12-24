// Find and replace in the SQL editor (issue #83): the bar over the editor's top right, its
// keys, and moving through the matches. The searching itself is sqc::FindAll and friends in
// Core (Find.cpp), where it is unit tested; this file keeps the bar's state in step with the
// tab and turns matches into selections.
//
// The bar is drawn over the editor rather than pushing it down: it opens and closes often, and
// a banner that moved the text was what issue #65 took out of the code tabs. The editor is told
// where the bar is (EditorView::overlay) so a click on the bar isn't a click on the text.

#include "App.h"

#include <algorithm>

#include "Text.h"

namespace {

const Id kFindBox = MakeId("editor.find");
const Id kWithBox = MakeId("editor.find.with");

Id EditorIdOf(const Document* d) { return MakeId("editor", reinterpret_cast<uintptr_t>(d)); }

// Text taken from the selection is searched for as typed, so with Regex on its specials are
// escaped: selecting "v$session" and pressing Ctrl+F must find v$session, not "v" at a line end.
std::wstring EscapeRegex(std::wstring_view s) {
    std::wstring out;
    for (wchar_t c : s) {
        if (std::wstring_view(L"\\^$.|?*+()[]{}").find(c) != std::wstring_view::npos) out += L'\\';
        out += c;
    }
    return out;
}

void SelectMatch(App& app, Document& d, const sqc::TextMatch& m) {
    d.buffer.Select(d.buffer.PosOf(m.offset), d.buffer.PosOf(m.End()));
    d.view.revealCaret = true;
    d.view.lastEdit = app.ui.now;
}

}  // namespace

void App::OpenEditorFind(bool replace) {
    Document* d = ActiveDoc();
    if (!d) return;
    EditorFind& f = editorFind;
    const sqc::TextBuffer& b = d->buffer;
    f.open = true;
    f.replace = replace;
    f.inSelection = false;
    if (b.HasSelection()) {
        if (b.SelStart().line == b.SelEnd().line) {
            // One line selected: that is what to look for, as in every editor.
            const std::wstring sel = b.SelectedText();
            f.text = f.options.regex ? EscapeRegex(sel) : sel;
        } else {
            // Several lines: search inside them. Replace all in a block of a script is the
            // common case, and it is what VS Code does with a multi-line selection.
            f.inSelection = true;
            f.rangeFrom = b.OffsetOf(b.SelStart());
            f.rangeTo = b.OffsetOf(b.SelEnd());
        }
    }
    f.origin = b.OffsetOf(b.SelStart());
    f.searched = L"\x1f";  // not any text: search again now
    // Ctrl+H with something to find already goes to the replacement, ready to type.
    const bool toWith = replace && !f.text.empty();
    TextBoxState& st = toWith ? f.withState : f.textState;
    const std::wstring& boxText = toWith ? f.with : f.text;
    st.anchor = 0;
    st.caret = boxText.size();
    st.lastEdit = Now();
    ui.ClaimFocus(toWith ? kWithBox : kFindBox);
    Invalidate();
    UpdateTimers();
}

void App::CloseEditorFind() {
    editorFind.open = false;
    editorFind.result = {};
    if (Document* d = ActiveDoc()) {
        d->view.findMatches.clear();
        d->view.findCurrent = -1;
        ui.ClaimFocus(EditorIdOf(d));
    }
    Invalidate();
}

void App::UpdateEditorFind(Document& d) {
    EditorFind& f = editorFind;
    if (!f.open) {
        d.view.findMatches.clear();
        d.view.findCurrent = -1;
        d.view.overlay = {};
        return;
    }
    const sqc::TextBuffer& b = d.buffer;
    const bool queryChanged = f.doc != &d || f.searched != f.text || !(f.searchedOptions == f.options) ||
                              f.searchedInSelection != f.inSelection || f.searchedFrom != f.rangeFrom ||
                              f.searchedTo != f.rangeTo;
    if (queryChanged || f.revision != b.Revision()) {
        const std::wstring all = b.GetText();
        f.result = f.inSelection ? sqc::FindAll(all, f.text, f.options, f.rangeFrom, f.rangeTo)
                                 : sqc::FindAll(all, f.text, f.options);
        if (queryChanged && f.doc != &d) f.origin = b.OffsetOf(b.SelStart());  // another tab: from its caret
        f.doc = &d;
        f.revision = b.Revision();
        f.searched = f.text;
        f.searchedOptions = f.options;
        f.searchedInSelection = f.inSelection;
        f.searchedFrom = f.rangeFrom;
        f.searchedTo = f.rangeTo;
        // Typing in the box selects the first match from where the search began, so the text
        // scrolls to it as the word is spelled out (Notepad, VS Code). An edit to the tab only
        // finds again and leaves the selection where the user put it.
        if (queryChanged && !f.result.matches.empty())
            SelectMatch(*this, d, f.result.matches[sqc::NextMatch(f.result.matches, f.origin, f.origin, false)]);
        d.view.findMatches = f.result.matches;
        d.view.findRevision = f.revision;
    }
    // Which match the selection is: the count says "3 of 12", and Replace replaces it.
    const uint32_t s0 = b.OffsetOf(b.SelStart()), s1 = b.OffsetOf(b.SelEnd());
    const auto& m = f.result.matches;
    auto it = std::lower_bound(m.begin(), m.end(), s0, [](const sqc::TextMatch& x, uint32_t off) { return x.offset < off; });
    f.current = it != m.end() && it->offset == s0 && it->End() == s1 ? static_cast<int>(it - m.begin()) : -1;
    // The user moved the caret themselves: typing searches from there next.
    if (f.current < 0) f.origin = s0;
    d.view.findCurrent = f.current;
}

void App::FindNextInEditor(bool backward) {
    Document* d = ActiveDoc();
    if (!d) return;
    EditorFind& f = editorFind;
    if (!f.open) {
        // F3 with the bar shut: search again for what was last looked for, or open the bar.
        if (f.text.empty()) return OpenEditorFind(false);
        f.open = true;
        f.searched = L"\x1f";
    }
    UpdateEditorFind(*d);
    if (f.result.matches.empty()) return;
    const sqc::TextBuffer& b = d->buffer;
    const int i = sqc::NextMatch(f.result.matches, b.OffsetOf(b.SelStart()), b.OffsetOf(b.SelEnd()), backward);
    SelectMatch(*this, *d, f.result.matches[static_cast<size_t>(i)]);
    f.origin = f.result.matches[static_cast<size_t>(i)].offset;
    UpdateEditorFind(*d);
    Invalidate();
}

void App::ReplaceInEditor() {
    Document* d = ActiveDoc();
    if (!d || !editorFind.open) return;
    EditorFind& f = editorFind;
    UpdateEditorFind(*d);
    if (f.current < 0) {
        // Nothing selected yet: the first press goes to the match, the next replaces it, so
        // nothing is replaced unseen.
        FindNextInEditor(false);
        return;
    }
    const sqc::TextMatch m = f.result.matches[static_cast<size_t>(f.current)];
    const std::wstring all = d->buffer.GetText();
    const std::wstring by = sqc::ReplacementFor(all, m, f.text, f.with, f.options);
    d->buffer.Replace(d->buffer.PosOf(m.offset), d->buffer.PosOf(m.End()), by);
    if (f.inSelection) f.rangeTo = static_cast<uint32_t>(f.rangeTo + by.size() - m.length);
    d->view.revealCaret = true;
    // The caret is after the replacement now: the next match from there is selected.
    FindNextInEditor(false);
    Invalidate();
}

void App::ReplaceAllInEditor() {
    Document* d = ActiveDoc();
    if (!d || !editorFind.open) return;
    EditorFind& f = editorFind;
    const std::wstring all = d->buffer.GetText();
    const auto r = f.inSelection ? sqc::ReplaceAll(all, f.text, f.with, f.options, f.rangeFrom, f.rangeTo)
                                 : sqc::ReplaceAll(all, f.text, f.with, f.options);
    if (r.count == 0) {
        f.notice = L"No matches";
    } else {
        d->buffer.Replace(d->buffer.PosOf(r.from), d->buffer.PosOf(r.to), r.text);
        if (f.inSelection) f.rangeTo = static_cast<uint32_t>(f.rangeTo + r.text.size() - (r.to - r.from));
        d->view.revealCaret = true;
        f.notice = L"Replaced " + std::to_wstring(r.count);
    }
    f.noticeAt = Now();
    Invalidate();
    UpdateTimers();
}

bool App::EditorFindKey(UINT key) {
    if (page != Page::Editor || !ActiveDoc()) return false;
    const bool ctrl = ui.in.ctrl, shift = ui.in.shift;
    if (ctrl && !shift && (key == 'F' || key == 'H')) {
        OpenEditorFind(key == 'H');
        return true;
    }
    if (key == VK_F3 && !ctrl) {
        FindNextInEditor(shift);
        return true;
    }
    EditorFind& f = editorFind;
    if (!f.open) return false;
    const bool inFind = ui.IsFocused(kFindBox), inWith = ui.IsFocused(kWithBox);
    if (!inFind && !inWith) {
        // Escape in the editor closes the bar first, as in VS Code; the next one clears the
        // selection as before.
        if (key == VK_ESCAPE && ui.IsFocused(EditorIdOf(ActiveDoc()))) {
            CloseEditorFind();
            return true;
        }
        return false;
    }
    if (key == VK_ESCAPE) {
        CloseEditorFind();
        return true;
    }
    if (key == VK_RETURN && !ctrl) {
        if (inWith)
            ReplaceInEditor();
        else
            FindNextInEditor(shift);
        return true;
    }
    if (key == VK_TAB) {  // between the two boxes, as in a dialog
        const bool toWith = inFind && f.replace;
        TextBoxState& st = toWith ? f.withState : f.textState;
        st.anchor = 0;
        st.caret = (toWith ? f.with : f.text).size();
        ui.ClaimFocus(toWith ? kWithBox : kFindBox);
        Invalidate();
        return true;
    }
    return false;
}

namespace {

// Below this width the options and the count get a row of their own. At the editor's width
// beside an open assistant panel (about 330px) one row of everything left the box no room and
// pushed the regex button off the bar.
constexpr float kNarrowBar = 500;

}  // namespace

Rect App::EditorFindRect(const Rect& editor) const {
    constexpr float kScrollBar = 12;
    const float w = std::max(120.0f, std::min(RectWidth(editor) - kScrollBar - 16, 600.0f));
    const bool narrow = w < kNarrowBar;
    const float rows = 1.0f + (narrow ? 1 : 0) + (editorFind.replace ? 1 : 0);
    return MakeRect(editor.right - kScrollBar - 8 - w, editor.top + 6, w, 4 + rows * 38);
}

void App::PaintEditorFind(Document& d, const Rect& bar) {
    EditorFind& f = editorFind;
    const Theme& t = *ui.theme;
    ui.FillRound(bar, 6, t.flyout);
    ui.StrokeRound(Inflate(bar, -0.5f, -0.5f), 6, t.cardStroke);
    constexpr float bw = 32, gap = 2, rowH = 38;
    const bool narrow = RectWidth(bar) < kNarrowBar;
    const float y1 = bar.top + 5;

    // Row one: the replace chevron, the box, then (wide) the options and count, then move and close.
    const Rect chevron = MakeRect(bar.left + 4, y1, 24, 32);
    if (ui.Button(MakeId("editor.find.chevron"), chevron, L"", f.replace ? L'\uE70D' : L'\uE76C', ButtonStyle::Subtle)) {
        f.replace = !f.replace;
        if (!f.replace && ui.IsFocused(kWithBox)) ui.ClaimFocus(kFindBox);
    }
    if (ui.Hovered(MakeId("editor.find.chevron"), chevron)) ui.Tooltip(f.replace ? L"Hide replace" : L"Replace (Ctrl+H)");

    float right = bar.right - 4;
    auto slot = [&](float width) {
        right -= width;
        const Rect r = MakeRect(right, y1, width, 32);
        right -= gap;
        return r;
    };
    const Rect closeR = slot(bw);
    Rect scope = narrow ? Rect{} : slot(bw);
    const Rect nextR = slot(bw), prevR = slot(bw);
    Rect countR{}, regexR{}, wordR{}, caseR{};
    if (!narrow) {
        countR = slot(84);
        regexR = slot(bw);
        wordR = slot(bw);
        caseR = slot(bw);
    }
    const Rect box = D2D1::RectF(chevron.right + 4, y1, std::max(chevron.right + 64, right), y1 + 32);
    if (narrow) {
        // Row two: the options from the box's left edge, the count after them.
        const float y = y1 + rowH;
        caseR = MakeRect(box.left, y, bw, 32);
        wordR = MakeRect(caseR.right + gap, y, bw, 32);
        regexR = MakeRect(wordR.right + gap, y, bw, 32);
        scope = MakeRect(regexR.right + gap, y, bw, 32);
        countR = D2D1::RectF(scope.right + 8, y, bar.right - 4, y + 32);
    }
    ui.TextBox(kFindBox, box, f.text, f.textState, L"Find", L'\uE721');

    // Options: lit (accent) when on. The faces are the usual editor shorthand (VS Code, Visual
    // Studio); the tooltips say them in words.
    auto option = [&](const char* name, const Rect& r, std::wstring_view face, bool& value, std::wstring_view tip) {
        if (ui.Button(MakeId(name), r, face, 0, value ? ButtonStyle::Accent : ButtonStyle::Subtle)) {
            value = !value;
            ui.ClaimFocus(kFindBox);
        }
        if (ui.Hovered(MakeId(name), r)) ui.Tooltip(tip);
    };
    option("editor.find.case", caseR, L"Aa", f.options.matchCase, L"Match case");
    option("editor.find.word", wordR, L"ab", f.options.wholeWord, L"Whole word");
    // The underline that marks "whole word" on the ab face.
    ui.Line(wordR.left + 9, wordR.bottom - 8, wordR.right - 9, wordR.bottom - 8,
            f.options.wholeWord ? t.accentText : t.textSecondary, 1.2f);
    option("editor.find.regex", regexR, L".*", f.options.regex, L"Regular expression");

    // The count, a regex error, or for a moment what Replace all did.
    std::wstring count;
    Color countColor = t.textSecondary;
    if (Now() - f.noticeAt < 2.5) {
        count = f.notice;
        ui.RequestAnimationFrame();
    } else if (!f.result.error.empty()) {
        count = L"Not valid";
        countColor = t.danger;
    } else if (!f.text.empty()) {
        const size_t n = f.result.matches.size();
        const std::wstring total = std::to_wstring(n) + (f.result.truncated ? L"+" : L"");
        count = n == 0 ? L"No results" : f.current >= 0 ? std::to_wstring(f.current + 1) + L" of " + total : total + L" found";
    }
    ui.Text(count, countR, Font::Caption, countColor, narrow ? DWRITE_TEXT_ALIGNMENT_LEADING : DWRITE_TEXT_ALIGNMENT_CENTER);
    if (!f.result.error.empty() && ui.Hovered(MakeId("editor.find.count"), countR)) ui.Tooltip(sqc::Widen(f.result.error));

    const bool any = !f.result.matches.empty();
    if (ui.Button(MakeId("editor.find.prev"), prevR, L"", L'\uE70E', ButtonStyle::Subtle, any)) FindNextInEditor(true);
    if (ui.Hovered(MakeId("editor.find.prev"), prevR)) ui.Tooltip(L"Previous match (Shift+F3)");
    if (ui.Button(MakeId("editor.find.next"), nextR, L"", L'\uE70D', ButtonStyle::Subtle, any)) FindNextInEditor(false);
    if (ui.Hovered(MakeId("editor.find.next"), nextR)) ui.Tooltip(L"Next match (F3, Enter)");

    // In the selection: on takes the selection as it is now. A selection that is just the
    // current match is not a scope anyone means, so it doesn't count.
    const sqc::TextBuffer& b = d.buffer;
    const bool canScope = f.inSelection || (b.HasSelection() && f.current < 0);
    if (ui.Button(MakeId("editor.find.scope"), scope, L"", L'\uE8B3', f.inSelection ? ButtonStyle::Accent : ButtonStyle::Subtle,
                  canScope)) {
        f.inSelection = !f.inSelection;
        if (f.inSelection) {
            f.rangeFrom = b.OffsetOf(b.SelStart());
            f.rangeTo = b.OffsetOf(b.SelEnd());
            f.origin = f.rangeFrom;
        }
    }
    if (ui.Hovered(MakeId("editor.find.scope"), scope))
        ui.Tooltip(f.inSelection ? L"Searching the selection only: click to search the whole tab"
                                 : L"Find in the selection (select the text first)");
    if (ui.Button(MakeId("editor.find.close"), closeR, L"", L'\uE711', ButtonStyle::Subtle)) CloseEditorFind();
    if (ui.Hovered(MakeId("editor.find.close"), closeR)) ui.Tooltip(L"Close (Escape)");

    if (!f.replace) return;
    // Last row: the replacement under the find box, then Replace and Replace all at the right.
    const float y = y1 + rowH * (narrow ? 2 : 1);
    constexpr float allW = 92, oneW = 72;
    const Rect allR = MakeRect(bar.right - 4 - allW, y, allW, 32), oneR = MakeRect(allR.left - gap - oneW, y, oneW, 32);
    const Rect withBox = D2D1::RectF(box.left, y, std::max(box.left + 60, oneR.left - 4), y + 32);
    ui.TextBox(kWithBox, withBox, f.with, f.withState, f.options.regex ? L"Replace ($1 for a group)" : L"Replace", 0);
    if (ui.Button(MakeId("editor.find.replace"), oneR, L"Replace", 0, ButtonStyle::Standard, any)) ReplaceInEditor();
    if (ui.Hovered(MakeId("editor.find.replace"), oneR)) ui.Tooltip(L"Replace this match and go to the next (Enter)");
    if (ui.Button(MakeId("editor.find.all"), allR, L"Replace all", 0, ButtonStyle::Standard, any)) ReplaceAllInEditor();
    if (ui.Hovered(MakeId("editor.find.all"), allR))
        ui.Tooltip(f.inSelection ? L"Replace every match in the selection (one undo)" : L"Replace every match in the tab (one undo)");
}
