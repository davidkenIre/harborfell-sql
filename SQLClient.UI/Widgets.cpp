#include "Widgets.h"

#include <algorithm>
#include <cmath>

#include "Text.h"

using sqc::TextBuffer;
using sqc::TextPos;

namespace {

constexpr float kLineHeight = 20;
constexpr float kScrollBar = 12;

// Character cell width of the editor font. The editor lays text out on a fixed grid (a
// column is cw wide), which keeps hit-testing and selection arithmetic trivial; the cost is
// that a double-width character (CJK, emoji) overlaps its neighbour. SQL is overwhelmingly
// ASCII, and the text is still stored and executed correctly, so that is accepted.
float CharWidth(Ui& ui) {
    static float width = 0;
    if (width == 0) width = ui.Measure(L"0123456789ABCDEFGHIJ", Font::Mono) / 20.0f;
    return width;
}

int VisualCol(const std::wstring& line, int col) {
    int v = 0;
    for (int i = 0; i < col && i < static_cast<int>(line.size()); ++i)
        v = line[i] == L'\t' ? (v / TextBuffer::kTabWidth + 1) * TextBuffer::kTabWidth : v + 1;
    return v + std::max(0, col - static_cast<int>(line.size()));
}

int ColFromVisual(const std::wstring& line, float vcol) {
    int v = 0;
    for (int i = 0; i < static_cast<int>(line.size()); ++i) {
        const int next = line[i] == L'\t' ? (v / TextBuffer::kTabWidth + 1) * TextBuffer::kTabWidth : v + 1;
        if (vcol < (v + next) / 2.0f) return i;
        v = next;
    }
    return static_cast<int>(line.size());
}

void Relex(EditorView& v, const TextBuffer& b, sqc::Dialect dialect) {
    if (v.lexedRevision == b.Revision() && v.lexedDialect == dialect) return;
    v.lexedRevision = b.Revision();
    v.lexedDialect = dialect;
    v.tokens = sqc::Lex(b.GetText(), dialect);
    v.lineStarts.resize(b.LineCount());
    uint32_t offset = 0;
    int widest = 0;
    for (int i = 0; i < b.LineCount(); ++i) {
        v.lineStarts[i] = offset;
        offset += static_cast<uint32_t>(b.Line(i).size()) + 1;
        widest = std::max(widest, VisualCol(b.Line(i), static_cast<int>(b.Line(i).size())));
    }
    v.widestLine = static_cast<float>(widest);
}

Font FontFor(sqc::TokenKind k) {
    switch (k) {
        case sqc::TokenKind::Keyword: return Font::MonoStrong;
        case sqc::TokenKind::Comment: return Font::MonoItalic;
        default: return Font::Mono;
    }
}

}  // namespace

EditorEvents CodeEditor(Ui& ui, Id id, const Rect& r, TextBuffer& b, EditorView& v, sqc::Dialect dialect) {
    EditorEvents ev;
    const Theme& t = *ui.theme;
    const float cw = CharWidth(ui);
    const int digits = std::max(3, static_cast<int>(std::to_string(b.LineCount()).size()));
    constexpr float kBreakpointStrip = 18;
    const float strip = v.breakpointGutter ? kBreakpointStrip : 0;
    const float gutterW = std::round(digits * cw + 24 + strip);
    const Rect area = D2D1::RectF(r.left, r.top, r.right - kScrollBar, r.bottom - kScrollBar);
    const Rect text = D2D1::RectF(area.left + gutterW, area.top, area.right, area.bottom);
    const float textLeft = text.left + 6;
    const float viewH = RectHeight(text), viewW = RectWidth(text) - 6;
    const bool hovered = ui.Hovered(id, area) && !Contains(v.overlay, ui.in.mouseX, ui.in.mouseY);
    const bool focused = ui.IsFocused(id) && ui.layer == ui.inputLayer;  // not while a dialog is over it
    ui.TextInput(id, hovered && ui.in.mouseX >= text.left);

    auto posAt = [&](float x, float y) {
        const int line = std::clamp(static_cast<int>(std::floor((y - text.top - v.topInset + v.scrollY) / kLineHeight)), 0,
                                    b.LineCount() - 1);
        const float vcol = std::max(0.0f, (x - textLeft + v.scrollX) / cw);
        return TextPos{line, ColFromVisual(b.Line(line), vcol)};
    };
    const uint64_t revisionBefore = b.Revision();
    const TextPos caretBefore = b.caret, anchorBefore = b.anchor;

    // --- mouse ---
    if (hovered && ui.in.leftPressed) {
        ui.ClaimFocus(id);
        ui.active = id;
        const bool inGutter = ui.in.mouseX < text.left;
        const TextPos p = posAt(ui.in.mouseX, ui.in.mouseY);
        if (ui.in.mouseX < area.left + strip) {
            // The breakpoint strip toggles; the line numbers still select, as before.
            ev.breakpointClicked = p.line;
        } else if (inGutter) {
            // Gutter click selects the line, as in every code editor.
            const TextPos next = p.line + 1 < b.LineCount() ? TextPos{p.line + 1, 0}
                                                             : TextPos{p.line, static_cast<int>(b.Line(p.line).size())};
            b.Select(ui.in.shift ? b.anchor : TextPos{p.line, 0}, next);
        } else if (ui.in.doubleClick) {
            b.Select(b.WordStart(p), b.WordEnd(p));
        } else {
            b.MoveTo(p, ui.in.shift);
        }
    } else if (ui.active == id && ui.in.leftDown && !ui.in.doubleClick) {
        b.MoveTo(posAt(ui.in.mouseX, ui.in.mouseY), true);
        // Drag beyond the edge: keep scrolling while the button is held.
        if (ui.in.mouseY < text.top || ui.in.mouseY > text.bottom || ui.in.mouseX > text.right) {
            v.revealCaret = true;
            ui.RequestAnimationFrame();
        }
    }
    if (ui.active == id && ui.in.leftReleased) ui.active = 0;
    if (hovered && ui.in.rightReleased && ui.in.mouseX < area.left + strip) {
        ev.breakpointMenu = posAt(ui.in.mouseX, ui.in.mouseY).line;  // issue #77
    } else if (hovered && ui.in.rightReleased) {
        ui.ClaimFocus(id);
        const TextPos p = posAt(ui.in.mouseX, ui.in.mouseY);
        if (!b.HasSelection() || p < b.SelStart() || b.SelEnd() < p) b.MoveTo(p, false);
        ev.contextMenu = true;
    }
    if (hovered) {
        if (ui.in.shift && ui.in.wheel != 0)
            v.scrollX -= ui.in.wheel * cw * 12;
        else
            v.scrollY -= ui.in.wheel * kLineHeight * 3;
        v.scrollX += ui.in.hwheel * cw * 12;
    }

    // --- keyboard ---
    if (focused) {
        const bool ctrl = ui.in.ctrl, shift = ui.in.shift;
        const int page = std::max(1, static_cast<int>(viewH / kLineHeight) - 1);
        for (UINT key : ui.in.keys) {
            switch (key) {
                case VK_LEFT: b.MoveLeft(ctrl, shift); break;
                case VK_RIGHT: b.MoveRight(ctrl, shift); break;
                case VK_UP:
                    if (ctrl && !shift)
                        v.scrollY -= kLineHeight;
                    else
                        b.MoveVertical(-1, shift);
                    break;
                case VK_DOWN:
                    if (ctrl && !shift)
                        v.scrollY += kLineHeight;
                    else
                        b.MoveVertical(1, shift);
                    break;
                case VK_PRIOR:
                    b.MoveVertical(-page, shift);
                    v.scrollY -= page * kLineHeight;
                    break;
                case VK_NEXT:
                    b.MoveVertical(page, shift);
                    v.scrollY += page * kLineHeight;
                    break;
                case VK_HOME: ctrl ? b.MoveDocStart(shift) : b.MoveHome(shift); break;
                case VK_END: ctrl ? b.MoveDocEnd(shift) : b.MoveEnd(shift); break;
                case VK_BACK: b.Backspace(ctrl); break;
                case VK_DELETE:
                    if (shift && !ctrl) {  // Shift+Delete = cut, the old CUA binding
                        if (b.HasSelection()) {
                            SetClipboardText(b.SelectedText());
                            b.Insert(L"");
                        }
                    } else {
                        b.Delete(ctrl);
                    }
                    break;
                case VK_INSERT:
                    if (ctrl && b.HasSelection()) SetClipboardText(b.SelectedText());
                    if (shift && !ctrl) b.Insert(GetClipboardText(false));
                    break;
                case VK_RETURN: b.NewLine(); break;
                case VK_TAB: shift ? b.Unindent() : b.Indent(); break;
                case VK_ESCAPE:
                    if (b.HasSelection()) b.MoveTo(b.caret, false);
                    break;
                case VK_OEM_2:  // '/'
                    if (ctrl) b.ToggleComment(L"-- ");
                    break;
                case 'A':
                    if (ctrl) b.SelectAll();
                    break;
                case 'C':
                case 'X':
                    if (ctrl) {
                        // No selection: copy/cut the whole line, as Visual Studio and VS Code do.
                        if (!b.HasSelection()) {
                            const int line = b.caret.line;
                            const TextPos end = line + 1 < b.LineCount()
                                                    ? TextPos{line + 1, 0}
                                                    : TextPos{line, static_cast<int>(b.Line(line).size())};
                            std::wstring s = b.GetRange({line, 0}, end);
                            if (line + 1 >= b.LineCount()) s += L"\n";
                            SetClipboardText(s);
                            if (key == 'X') b.Replace({line, 0}, end, L"");
                        } else {
                            SetClipboardText(b.SelectedText());
                            if (key == 'X') b.Insert(L"");
                        }
                    }
                    break;
                case 'V':
                    if (ctrl) b.Insert(GetClipboardText(false));
                    break;
                case 'Z':
                    if (ctrl) shift ? b.Redo() : b.Undo();
                    break;
                case 'Y':
                    if (ctrl) b.Redo();
                    break;
                case 'U':  // Toad: Ctrl+Shift+U upper-cases, Ctrl+U lower-cases the selection
                    if (ctrl && b.HasSelection()) {
                        std::wstring s = b.SelectedText();
                        for (auto& c : s) c = shift ? static_cast<wchar_t>(towupper(c)) : static_cast<wchar_t>(towlower(c));
                        const TextPos a = b.SelStart();
                        b.Insert(s);
                        b.Select(a, b.caret);
                    }
                    break;
            }
        }
        for (wchar_t c : ui.in.chars)
            if (c >= 32 && c != 127) b.InsertChar(c);
    }

    if (b.Revision() != revisionBefore) ev.changed = true;
    if (ev.changed || !(b.caret == caretBefore) || !(b.anchor == anchorBefore)) {
        v.lastEdit = ui.now;
        v.revealCaret = true;
    }

    Relex(v, b, dialect);
    // A new stop scrolls its line into view, once; the user may scroll away while stopped.
    if (v.debugLine >= 0 && v.debugLine != v.revealedDebugLine) {
        v.revealedDebugLine = v.debugLine;
        const float dy = v.debugLine * kLineHeight;
        if (dy < v.scrollY || dy + kLineHeight + v.topInset > v.scrollY + viewH) v.scrollY = dy - viewH / 3;
    }
    if (v.debugLine < 0) v.revealedDebugLine = -1;

    // --- scrolling ---
    const float contentH = b.LineCount() * kLineHeight + viewH * 0.5f + v.topInset;
    const float contentW = (v.widestLine + 4) * cw;
    if (v.revealCaret) {
        v.revealCaret = false;
        const float cy = b.caret.line * kLineHeight;
        if (cy < v.scrollY) v.scrollY = cy;
        if (cy + kLineHeight + v.topInset > v.scrollY + viewH) v.scrollY = cy + kLineHeight + v.topInset - viewH;
        const float cx = VisualCol(b.Line(b.caret.line), b.caret.col) * cw;
        if (cx < v.scrollX) v.scrollX = std::max(0.0f, cx - cw * 8);
        if (cx > v.scrollX + viewW - cw * 2) v.scrollX = cx - viewW + cw * 8;
    }
    v.scrollY = std::clamp(v.scrollY, 0.0f, std::max(0.0f, contentH - viewH));
    v.scrollX = std::clamp(v.scrollX, 0.0f, std::max(0.0f, contentW - viewW));

    // --- draw ---
    ui.Fill(r, t.editor);
    ui.Fill(D2D1::RectF(area.left, area.top, text.left, r.bottom), t.editorGutter);
    ui.Line(text.left - 0.5f, area.top, text.left - 0.5f, r.bottom, t.divider);

    const int first = std::max(0, static_cast<int>((v.scrollY - v.topInset) / kLineHeight));
    const int last = std::min(b.LineCount() - 1, static_cast<int>((v.scrollY + viewH - v.topInset) / kLineHeight));
    const TextPos s0 = b.SelStart(), s1 = b.SelEnd();
    const double flashAge = ui.now - v.flashAt;
    const float flashAlpha = flashAge < 0.7 ? static_cast<float>(1 - flashAge / 0.7) : 0.0f;
    if (flashAlpha > 0) ui.RequestAnimationFrame();

    // Gutter: line numbers, the caret's line emphasised.
    ui.PushClip(D2D1::RectF(area.left, area.top, text.left, area.bottom));
    for (int line = first; line <= last; ++line) {
        const float y = std::round(text.top + v.topInset + line * kLineHeight - v.scrollY);
        ui.Text(std::to_wstring(line + 1), D2D1::RectF(area.left + strip, y, text.left - 10, y + kLineHeight), Font::Mono,
                line == b.caret.line ? t.text : t.editorLineNumber, DWRITE_TEXT_ALIGNMENT_TRAILING);
        if (!v.breakpointGutter) continue;
        const float cx = area.left + strip / 2 + 2, cy = y + kLineHeight / 2;
        if (std::find(v.breakpoints.begin(), v.breakpoints.end(), line) != v.breakpoints.end()) {
            ui.FillRound(D2D1::RectF(cx - 5.5f, cy - 5.5f, cx + 5.5f, cy + 5.5f), 5.5f, t.danger);
            // A condition or hit count: a white plus on the dot, as Visual Studio marks one.
            if (std::find(v.conditional.begin(), v.conditional.end(), line) != v.conditional.end()) {
                ui.Fill(D2D1::RectF(cx - 3.5f, cy - 0.9f, cx + 3.5f, cy + 0.9f), Rgb(0xFFFFFF));
                ui.Fill(D2D1::RectF(cx - 0.9f, cy - 3.5f, cx + 0.9f, cy + 3.5f), Rgb(0xFFFFFF));
            }
        } else if (hovered && ui.in.mouseX < area.left + strip && ui.in.mouseY >= y && ui.in.mouseY < y + kLineHeight)
            ui.FillRound(D2D1::RectF(cx - 5.5f, cy - 5.5f, cx + 5.5f, cy + 5.5f), 5.5f, WithAlpha(t.danger, 0.35f));
        if (line == v.debugLine) {
            // The stopped line's arrow, over the dot as in Visual Studio.
            ui.FillRound(D2D1::RectF(cx - 6, cy - 3, cx + 2, cy + 3), 1, t.warning);
            ui.FillRound(D2D1::RectF(cx + 1, cy - 6, cx + 7, cy + 6), 2, t.warning);
        }
    }
    ui.PopClip();

    ui.PushClip(text);
    std::wstring display;
    for (int line = first; line <= last; ++line) {
        const float y = std::round(text.top + v.topInset + line * kLineHeight - v.scrollY);
        const std::wstring& src = b.Line(line);
        const float x0 = textLeft - v.scrollX;
        if (line == b.caret.line && !b.HasSelection())
            ui.Fill(D2D1::RectF(text.left, y, text.right, y + kLineHeight), t.editorCurrentLine);
        if (line == v.debugLine) ui.Fill(D2D1::RectF(text.left, y, text.right, y + kLineHeight), WithAlpha(t.warning, 0.28f));
        else if (v.breakpointGutter && std::find(v.breakpoints.begin(), v.breakpoints.end(), line) != v.breakpoints.end())
            ui.Fill(D2D1::RectF(text.left, y, text.right, y + kLineHeight), WithAlpha(t.danger, 0.10f));
        // Find matches (issue #83), under the selection: the selected match is the stronger tint.
        // A regex match can run over a line end; each line draws its part.
        if (v.findRevision == b.Revision() && !v.findMatches.empty()) {
            const uint32_t ls = v.lineStarts[line], le = ls + static_cast<uint32_t>(src.size());
            auto m = std::lower_bound(v.findMatches.begin(), v.findMatches.end(), ls,
                                      [](const sqc::TextMatch& x, uint32_t off) { return x.End() <= off; });
            for (; m != v.findMatches.end() && m->offset <= le; ++m) {
                const int c0 = static_cast<int>(std::max(m->offset, ls) - ls);
                const int c1 = static_cast<int>(std::min(m->End(), le) - ls);
                const float a = VisualCol(src, c0) * cw;
                float e = VisualCol(src, c1) * cw;
                if (m->End() > le) e += cw * 0.6f;  // the line break is part of it
                const bool current = static_cast<int>(m - v.findMatches.begin()) == v.findCurrent;
                ui.Fill(D2D1::RectF(x0 + a, y, x0 + e, y + kLineHeight), WithAlpha(t.warning, current ? 0.6f : 0.28f));
            }
        }
        if (flashAlpha > 0 && line >= v.flashBegin.line && line <= v.flashEnd.line) {
            const float a = line == v.flashBegin.line ? VisualCol(src, v.flashBegin.col) * cw : 0;
            const float e = line == v.flashEnd.line ? VisualCol(src, v.flashEnd.col) * cw : (v.widestLine + 1) * cw;
            ui.Fill(D2D1::RectF(x0 + a, y, x0 + e, y + kLineHeight), WithAlpha(t.accentSelection, 0.5f * flashAlpha));
        }
        if (b.HasSelection() && line >= s0.line && line <= s1.line) {
            const int c0 = line == s0.line ? s0.col : 0;
            const int c1 = line == s1.line ? s1.col : static_cast<int>(src.size());
            const float a = VisualCol(src, c0) * cw;
            float e = VisualCol(src, c1) * cw;
            if (line != s1.line) e += cw * 0.6f;  // the line break is selected too
            ui.Fill(D2D1::RectF(x0 + a, y, x0 + e, y + kLineHeight), WithAlpha(t.editorSelection, focused ? 1.0f : 0.6f));
        }

        // Tabs expanded to spaces for drawing; columns map through VisualCol.
        display.clear();
        for (wchar_t c : src) {
            if (c == L'\t')
                display.append(TextBuffer::kTabWidth - display.size() % TextBuffer::kTabWidth, L' ');
            else
                display += c;
        }
        // Only the visible span of a very long line is drawn.
        const int visFirst = std::max(0, static_cast<int>(v.scrollX / cw) - 1);
        const int visLast = static_cast<int>((v.scrollX + viewW) / cw) + 2;

        const uint32_t ls = v.lineStarts[line], le = ls + static_cast<uint32_t>(src.size());
        auto it = std::lower_bound(v.tokens.begin(), v.tokens.end(), ls,
                                   [](const sqc::Token& tok, uint32_t off) { return tok.end <= off; });
        for (; it != v.tokens.end() && it->begin < le; ++it) {
            const sqc::TokenKind kind = it->kind;
            if (kind == sqc::TokenKind::Whitespace || kind == sqc::TokenKind::Newline) continue;
            const int a = VisualCol(src, static_cast<int>(std::max(it->begin, ls) - ls));
            const int e = VisualCol(src, static_cast<int>(std::min(it->end, le) - ls));
            const int da = std::max(a, visFirst), de = std::min(e, visLast);
            if (de <= da) continue;
            ui.Text(std::wstring_view(display).substr(da, de - da),
                    D2D1::RectF(x0 + da * cw, y, x0 + de * cw + cw * 2, y + kLineHeight - 1), FontFor(kind),
                    t.syntax[static_cast<int>(kind)]);
        }
    }
    v.caretY = std::round(text.top + v.topInset + b.caret.line * kLineHeight - v.scrollY);
    v.caretX = std::round(textLeft - v.scrollX + VisualCol(b.Line(b.caret.line), b.caret.col) * cw);
    v.lineHeight = kLineHeight;
    v.charWidth = cw;
    if (focused && std::fmod(ui.now - v.lastEdit, 1.06) < 0.53) {
        const float y = std::round(text.top + v.topInset + b.caret.line * kLineHeight - v.scrollY);
        const float x = std::round(textLeft - v.scrollX + VisualCol(b.Line(b.caret.line), b.caret.col) * cw) + 0.5f;
        ui.Line(x, y + 2, x, y + kLineHeight - 2, t.text, 1.5f);
    }
    ui.PopClip();

    ui.ScrollBar(id ^ 0x5C011, D2D1::RectF(r.right - kScrollBar, r.top, r.right, r.bottom - kScrollBar), v.scrollY,
                 contentH, viewH);
    ui.HScrollBar(id ^ 0x5C012, D2D1::RectF(text.left, r.bottom - kScrollBar, r.right - kScrollBar, r.bottom),
                  v.scrollX, contentW, viewW);
    return ev;
}

// =============================================================================================
// Results grid

namespace {

constexpr float kRowH = 26, kHeaderH = 30;
constexpr float kSortW = 24;  // a header's sort button (issue #89)

float GridCharWidth(Ui& ui) {
    static float width = 0;
    if (width == 0) width = ui.Measure(L"abcdefghijklmnopqrstuvwxyz0123456789", Font::Grid) / 36.0f;
    return width;
}

// Column widths from the header and the first rows: an estimate from character counts
// rather than a DirectWrite measurement per cell - a hundred rows of twenty columns would be
// two thousand text layouts for a number that only has to be roughly right.
void MeasureColumns(Ui& ui, const sqc::ResultData& d, GridState& g) {
    const size_t sample = std::min<size_t>(d.rows.size(), 100);
    if (g.userSized && g.widths.size() == d.columns.size()) return;
    if (g.widths.size() == d.columns.size() && g.measuredRows >= sample) return;
    const float cw = GridCharWidth(ui);
    g.widths.resize(d.columns.size());
    for (size_t c = 0; c < d.columns.size(); ++c) {
        float w = ui.Measure(sqc::Widen(d.columns[c].name), Font::GridStrong) + 28 + (g.sortable ? kSortW - 8 : 0);
        // The longest value is measured for real, once per column: the per-character estimate
        // is an average, and upper-case text (every Oracle dictionary value - "ENABLED",
        // "NOT DEFERRABLE") is wider than average, so such columns came out cut short (seen in
        // the schema browser's tabs, issue #34).
        // Every value within two characters of the longest is measured (at most eight): of
        // "LINE_TOTALS" and "PLACE_ORDER", the same length, the second is the wider.
        size_t longest = 0;
        for (size_t r = 0; r < sample; ++r) {
            const sqc::Cell& cell = d.rows[r][c];
            const size_t chars = cell.null ? 4 : std::min<size_t>(cell.text.size(), 60);
            w = std::max(w, chars * cw + 20);
            if (!cell.null) longest = std::max(longest, chars);
        }
        int measured = 0;
        for (size_t r = 0; r < sample && measured < 8 && longest > 0; ++r) {
            const sqc::Cell& cell = d.rows[r][c];
            if (cell.null || std::min<size_t>(cell.text.size(), 60) + 2 < longest) continue;
            w = std::max(w, ui.Measure(CellDisplayText(cell, 60), Font::Grid) + 20);
            ++measured;
        }
        g.widths[c] = std::clamp(std::round(w), 56.0f, std::max(56.0f, g.maxAutoWidth));
    }
    g.measuredRows = sample;
}

}  // namespace

std::wstring CellDisplayText(const sqc::Cell& cell, size_t maxChars) {
    if (cell.null) return {};
    std::wstring s = sqc::Widen(std::string_view(cell.text).substr(0, maxChars * 4));
    if (s.size() > maxChars) {
        s.resize(maxChars);
        s += L"\u2026";
    }
    for (auto& c : s)
        if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
    return s;
}

sqc::CellRange GridSelection(const GridState& g, const sqc::ResultData& d) {
    sqc::CellRange r;
    if (d.rows.empty() || d.columns.empty()) return r;
    r.row0 = std::min(g.curRow, g.ancRow);
    r.row1 = std::max(g.curRow, g.ancRow);
    r.col0 = std::min(g.curCol, g.ancCol);
    r.col1 = std::max(g.curCol, g.ancCol);
    r.row1 = std::min(r.row1, static_cast<int>(d.rows.size()) - 1);
    r.col1 = std::min(r.col1, static_cast<int>(d.columns.size()) - 1);
    return r;
}

GridEvents DataGrid(Ui& ui, Id id, const Rect& r, const sqc::ResultData& d, GridState& g) {
    GridEvents ev;
    const Theme& t = *ui.theme;
    MeasureColumns(ui, d, g);
    const int rows = static_cast<int>(d.rows.size()), cols = static_cast<int>(d.columns.size());
    const float digits = std::max(3.0f, std::floor(std::log10(static_cast<float>(std::max(1, rows)))) + 1.0f);
    const float numW = std::round(digits * 8 + 20);
    const Rect body = D2D1::RectF(r.left + numW, r.top + kHeaderH, r.right - kScrollBar, r.bottom - kScrollBar);
    const float viewW = RectWidth(body), viewH = RectHeight(body);
    std::vector<float> xs(cols + 1, 0);
    for (int c = 0; c < cols; ++c) xs[c + 1] = xs[c] + g.widths[c];
    const float contentW = xs[cols], contentH = rows * kRowH;
    const bool hovered = ui.Hovered(id, r);
    const bool focused = ui.IsFocused(id) && ui.layer == ui.inputLayer;  // not while a dialog is over it
    ui.TextInput(id, false, false);  // keys while focused; arrow cursor

    auto clampCursor = [&] {
        g.curRow = std::clamp(g.curRow, 0, std::max(0, rows - 1));
        g.ancRow = std::clamp(g.ancRow, 0, std::max(0, rows - 1));
        g.curCol = std::clamp(g.curCol, 0, std::max(0, cols - 1));
        g.ancCol = std::clamp(g.ancCol, 0, std::max(0, cols - 1));
    };
    auto reveal = [&] {
        const float top = g.curRow * kRowH;
        if (top < g.scrollY) g.scrollY = top;
        if (top + kRowH > g.scrollY + viewH) g.scrollY = top + kRowH - viewH;
        if (cols > 0) {
            if (xs[g.curCol] < g.scrollX) g.scrollX = xs[g.curCol];
            if (xs[g.curCol + 1] > g.scrollX + viewW) g.scrollX = std::min(xs[g.curCol], xs[g.curCol + 1] - viewW);
        }
    };
    auto colAt = [&](float x) {
        const float cx = x - body.left + g.scrollX;
        for (int c = 0; c < cols; ++c)
            if (cx < xs[c + 1]) return c;
        return cols - 1;
    };
    auto rowAt = [&](float y) { return std::clamp(static_cast<int>((y - body.top + g.scrollY) / kRowH), 0, rows - 1); };

    // --- mouse ---
    const float mx = ui.in.mouseX, my = ui.in.mouseY;
    int borderHover = -1;
    if (hovered && my >= r.top && my < r.top + kHeaderH)
        for (int c = 0; c < cols; ++c) {
            const float bx = body.left + xs[c + 1] - g.scrollX;
            if (std::abs(mx - bx) <= 4 && bx > body.left && bx < body.right + 4) borderHover = c;
        }
    if (borderHover >= 0 || g.resizing >= 0) ui.SetCursorShape(IDC_SIZEWE);

    if (hovered && ui.in.leftPressed && rows >= 0 && cols > 0) {
        ui.ClaimFocus(id);
        if (borderHover >= 0) {
            g.resizing = borderHover;
            g.resizeGrab = mx - g.widths[borderHover];
            ui.active = id;
        } else if (my < r.top + kHeaderH) {
            if (mx < body.left) {  // corner: everything
                g.ancRow = g.ancCol = 0;
                g.curRow = rows - 1;
                g.curCol = cols - 1;
            } else if (g.sortable && cols > 0 && body.left + xs[colAt(mx) + 1] - g.scrollX - mx < kSortW) {
                ev.sortClicked = colAt(mx);  // its sort button (issue #89)
            } else {  // a header: the whole column
                const int c = colAt(mx);
                if (!ui.in.shift) g.ancCol = c;
                g.curCol = c;
                g.ancRow = 0;
                g.curRow = rows - 1;
            }
            g.wholeRows = false;
        } else if (rows > 0 && my < body.bottom) {
            const int row = rowAt(my);
            if (mx < body.left) {  // row numbers: whole rows
                if (!ui.in.shift) g.ancRow = row;
                g.curRow = row;
                g.ancCol = 0;
                g.curCol = cols - 1;
                g.wholeRows = true;
            } else {
                g.curRow = row;
                g.curCol = colAt(mx);
                if (!ui.in.shift) {
                    g.ancRow = g.curRow;
                    g.ancCol = g.curCol;
                }
                g.wholeRows = false;
                if (ui.in.doubleClick) {
                    ev.openRow = g.curRow;
                    ev.openCol = g.curCol;
                }
            }
            ui.active = id;
        }
    } else if (ui.active == id && ui.in.leftDown) {
        if (g.resizing >= 0) {
            g.widths[g.resizing] = std::clamp(mx - g.resizeGrab, 32.0f, 2000.0f);
            g.userSized = true;
        } else if (rows > 0) {
            g.curRow = rowAt(my);
            if (!g.wholeRows) g.curCol = colAt(mx);
            if (my < body.top || my > body.bottom || mx > body.right || mx < body.left) {
                reveal();
                ui.RequestAnimationFrame();
            }
        }
    }
    if (ui.active == id && ui.in.leftReleased) {
        ui.active = 0;
        g.resizing = -1;
    }
    if (hovered && ui.in.rightReleased && rows > 0 && my >= body.top && my < body.bottom) {
        ui.ClaimFocus(id);
        const int row = rowAt(my), col = mx < body.left ? g.curCol : colAt(mx);
        const sqc::CellRange sel = GridSelection(g, d);
        if (row < sel.row0 || row > sel.row1 || col < sel.col0 || col > sel.col1) {
            g.curRow = g.ancRow = row;
            g.curCol = g.ancCol = col;
        }
        ev.contextMenu = true;
    }
    if (hovered) {
        if (ui.in.shift && ui.in.wheel != 0)
            g.scrollX -= ui.in.wheel * 120;
        else
            g.scrollY -= ui.in.wheel * kRowH * 3;
        g.scrollX += ui.in.hwheel * 120;
    }

    // --- keyboard ---
    if (focused && rows > 0 && cols > 0) {
        const int page = std::max(1, static_cast<int>(viewH / kRowH) - 1);
        for (UINT key : ui.in.keys) {
            bool moved = true;
            switch (key) {
                case VK_UP: --g.curRow; break;
                case VK_DOWN: ++g.curRow; break;
                case VK_LEFT: --g.curCol; break;
                case VK_RIGHT: ++g.curCol; break;
                case VK_PRIOR: g.curRow -= page; break;
                case VK_NEXT: g.curRow += page; break;
                case VK_HOME:
                    g.curCol = 0;
                    if (ui.in.ctrl) g.curRow = 0;
                    break;
                case VK_END:
                    g.curCol = cols - 1;
                    if (ui.in.ctrl) g.curRow = rows - 1;
                    break;
                case VK_RETURN:
                case VK_F2:  // the edit key, where the grid can be edited (issue #85)
                    ev.openRow = g.curRow;
                    ev.openCol = g.curCol;
                    moved = false;
                    break;
                case VK_DELETE:
                    ev.deletePressed = true;
                    moved = false;
                    break;
                case 'A':
                    if (ui.in.ctrl) {
                        g.ancRow = g.ancCol = 0;
                        g.curRow = rows - 1;
                        g.curCol = cols - 1;
                    }
                    moved = false;
                    break;
                case 'C':
                case VK_INSERT:
                    if (ui.in.ctrl) {
                        SetClipboardText(sqc::ToTsv(d, GridSelection(g, d), ui.in.shift));
                        ev.copied = true;
                    }
                    moved = false;
                    break;
                default: moved = false;
            }
            if (moved) {
                clampCursor();
                if (!ui.in.shift) {
                    g.ancRow = g.curRow;
                    g.ancCol = g.curCol;
                }
                g.wholeRows = false;
                reveal();
            }
        }
    }
    clampCursor();
    g.scrollY = std::clamp(g.scrollY, 0.0f, std::max(0.0f, contentH - viewH));
    g.scrollX = std::clamp(g.scrollX, 0.0f, std::max(0.0f, contentW - viewW));

    // --- draw ---
    ui.Fill(r, t.grid);
    ui.Fill(D2D1::RectF(r.left, r.top, r.right, r.top + kHeaderH), t.gridHeader);
    ui.Fill(D2D1::RectF(r.left, body.top, body.left, r.bottom), t.gridRowNumber);

    const sqc::CellRange sel = GridSelection(g, d);
    g.cursorCell = Rect{};
    const int firstRow = std::max(0, static_cast<int>(g.scrollY / kRowH));
    const int lastRow = std::min(rows - 1, static_cast<int>((g.scrollY + viewH) / kRowH));
    int firstCol = 0, lastCol = cols - 1;
    while (firstCol < cols && xs[firstCol + 1] <= g.scrollX) ++firstCol;
    while (lastCol > firstCol && xs[lastCol] >= g.scrollX + viewW) --lastCol;

    // Headers
    ui.PushClip(D2D1::RectF(body.left, r.top, body.right, body.top));
    for (int c = firstCol; c <= lastCol; ++c) {
        const float x = body.left + xs[c] - g.scrollX;
        const Rect hr = D2D1::RectF(x, r.top, x + g.widths[c], body.top);
        const bool inSel = !sel.Empty() && c >= sel.col0 && c <= sel.col1;
        if (inSel && focused) ui.Fill(hr, WithAlpha(t.gridCurrent, 0.08f));
        const bool sorted = g.sortable && g.sortColumn == c;
        const bool overHeader = hovered && Contains(hr, mx, my) && borderHover < 0;
        ui.Text(sqc::Widen(d.columns[c].name), D2D1::RectF(hr.left + 10, hr.top, hr.right - (g.sortable ? kSortW : 8), hr.bottom),
                Font::GridStrong, t.text, d.columns[c].numeric ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
        // The sort button: shown on the sorted column, and on the one under the mouse.
        if (g.sortable && (sorted || overHeader)) {
            const Rect sr = D2D1::RectF(hr.right - kSortW, hr.top, hr.right - 2, hr.bottom);
            const bool overSort = overHeader && Contains(sr, mx, my);
            if (overSort) ui.FillRound(D2D1::RectF(sr.left + 1, sr.top + 5, sr.right - 1, sr.bottom - 5), 3, t.subtleHover);
            ui.Glyph(sorted ? (g.sortDescending ? L'\uE74B' : L'\uE74A') : L'\uE8CB', sr, sorted ? t.accent : t.textTertiary,
                     Font::IconSmall);
            if (overSort)
                ui.Tooltip(!sorted ? L"Sort ascending" : g.sortDescending ? L"Back to the order fetched" : L"Sort descending");
        }
        ui.Line(hr.right - 0.5f, hr.top + 6, hr.right - 0.5f, hr.bottom - 6, borderHover == c ? t.accent : t.gridLine);
        if (hovered && Contains(hr, mx, my) && !(g.sortable && mx >= hr.right - kSortW) && !d.columns[c].type.empty())
            ui.Tooltip(sqc::Widen(d.columns[c].name + "  \xC2\xB7  " + d.columns[c].type));
    }
    ui.PopClip();
    ui.Line(r.left, body.top - 0.5f, r.right, body.top - 0.5f, t.divider);

    // Row numbers
    ui.PushClip(D2D1::RectF(r.left, body.top, body.left, body.bottom));
    for (int row = firstRow; row <= lastRow; ++row) {
        const float y = body.top + row * kRowH - g.scrollY;
        const bool inSel = !sel.Empty() && row >= sel.row0 && row <= sel.row1;
        if (inSel) ui.Fill(D2D1::RectF(r.left, y, body.left, y + kRowH), WithAlpha(t.gridCurrent, 0.10f));
        ui.Text(std::to_wstring(row + 1), D2D1::RectF(r.left, y, body.left - 8, y + kRowH), Font::Grid,
                inSel ? t.text : t.textTertiary, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }
    ui.PopClip();
    ui.Line(body.left - 0.5f, r.top, body.left - 0.5f, body.bottom, t.divider);

    // Cells
    ui.PushClip(body);
    for (int row = firstRow; row <= lastRow; ++row) {
        const float y = body.top + row * kRowH - g.scrollY;
        const sqc::Row& data = d.rows[row];
        const bool rowSel = !sel.Empty() && row >= sel.row0 && row <= sel.row1;
        for (int c = firstCol; c <= lastCol; ++c) {
            const float x = body.left + xs[c] - g.scrollX;
            const Rect cell = D2D1::RectF(x, y, x + g.widths[c], y + kRowH);
            if (rowSel && c >= sel.col0 && c <= sel.col1) ui.Fill(cell, t.gridSelection);
            if (g.mark) {
                // Issue #85: edited cells amber, added rows green, rows to delete red.
                const int m = g.mark(row, c);
                if (m == 1) ui.Fill(cell, WithAlpha(t.warning, 0.30f));
                if (m == 2) ui.Fill(cell, WithAlpha(t.success, 0.18f));
                if (m == 3) ui.Fill(cell, WithAlpha(t.danger, 0.22f));
            }
            if (row == g.curRow && c == g.curCol) g.cursorCell = cell;
            const sqc::Cell& value = data[c];
            const Rect tr = D2D1::RectF(cell.left + 8, cell.top, cell.right - 8, cell.bottom);
            if (value.null)
                ui.Text(L"NULL", tr, Font::GridItalic, t.gridNull,
                        d.columns[c].numeric ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
            else
                ui.Text(CellDisplayText(value, 200), tr, Font::Grid, t.text,
                        d.columns[c].numeric ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
        }
        ui.Line(body.left, y + kRowH - 0.5f, body.left + contentW - g.scrollX, y + kRowH - 0.5f, t.gridLine);
    }
    for (int c = firstCol; c <= lastCol; ++c) {
        const float x = body.left + xs[c + 1] - g.scrollX - 0.5f;
        ui.Line(x, body.top, x, std::min(body.bottom, body.top + contentH - g.scrollY), t.gridLine);
    }
    if (rows > 0 && cols > 0) {  // the current cell
        const float x = body.left + xs[g.curCol] - g.scrollX, y = body.top + g.curRow * kRowH - g.scrollY;
        ui.StrokeRound(D2D1::RectF(x + 1, y + 1, x + g.widths[g.curCol] - 1, y + kRowH - 1), 1,
                       focused ? t.gridCurrent : WithAlpha(t.gridCurrent, 0.4f), 1.5f);
    }
    ui.PopClip();

    ui.ScrollBar(id ^ 0x6A1D1, D2D1::RectF(r.right - kScrollBar, body.top, r.right, body.bottom), g.scrollY, contentH,
                 viewH);
    ui.HScrollBar(id ^ 0x6A1D2, D2D1::RectF(body.left, r.bottom - kScrollBar, body.right, r.bottom), g.scrollX, contentW,
                  viewW);
    return ev;
}
