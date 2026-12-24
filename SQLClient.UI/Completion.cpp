// Code completion in the SQL editor (issue #84): a list under the word being typed, of the
// names and keywords that fit where the caret is - tables after FROM, an alias's columns after
// "e.", a package's procedures after "pkg." - filtered as the word grows. Ctrl+Space opens it
// anywhere; with "Complete as you type" on it also opens by itself after a "." and after two
// letters of a table or column name. Up/Down choose, Tab or Enter insert, Escape closes.
//
// What fits is worked out by sqc::complete (Core, tested); the names come from what the object
// tree already loads (SchemaNode::objects, the schema's list) and, for columns and package
// members, from small requests on the metadata connection made the first time a table or
// package is completed and then kept for the session. The list shows what is in hand at once
// and fills in when the rest arrives, rather than waiting on the server between keystrokes.

#include <algorithm>
#include <cwctype>

#include "App.h"
#include "Completion.h"
#include "Text.h"

using sqc::Narrow;
using sqc::Widen;
namespace complete = sqc::complete;

namespace {

constexpr float kRowH = 24;
constexpr int kRows = 9;
constexpr float kListW = 380;
constexpr size_t kMaxShown = 300;

bool SameName(std::string_view a, std::wstring_view b) {
    const std::wstring wa = Widen(std::string(a));
    if (wa.size() != b.size()) return false;
    for (size_t i = 0; i < wa.size(); ++i)
        if (std::towupper(wa[i]) != std::towupper(b[i])) return false;
    return true;
}

wchar_t GlyphFor(sqc::ObjectType t) {
    switch (t) {
        case sqc::ObjectType::Table: return L'\uE80A';
        case sqc::ObjectType::View: return L'\uE890';
        case sqc::ObjectType::Procedure:
        case sqc::ObjectType::Function: return L'\uE945';
        case sqc::ObjectType::Package: return L'\uE7B8';
        default: return L'\uE8A5';
    }
}

}  // namespace

// The statement around the caret and where the caret is in it: the tables of another
// statement in the tab are not this one's.
static complete::Context ContextAt(App& app, const Document& d, uint32_t& base) {
    const std::wstring text = d.buffer.GetText();
    const uint32_t caret = d.buffer.OffsetOf(d.buffer.caret);
    uint32_t b = 0, e = static_cast<uint32_t>(text.size());
    if (!sqc::StatementAtCaret(text, app.CurrentDialect(), caret, b, e) || caret < b || caret > e) {
        b = 0;
        e = static_cast<uint32_t>(text.size());
    }
    base = b;
    return complete::Analyze(std::wstring_view(text).substr(b, e - b), caret - b, app.CurrentDialect());
}

void App::OpenCompletion(Document& d, bool explicitly) {
    if (!Connected() && !explicitly) return;
    completion_.doc = &d;
    completion_.explicitly = explicitly;
    completion_.open = true;
    completion_.selected = 0;
    completion_.top = 0;
    RebuildCompletion();
    // Nothing to offer, as you type: no list at all rather than an empty one.
    if (!explicitly && completion_.shown.empty() && !completion_.waiting) completion_.open = false;
}

void App::CloseCompletion() {
    completion_.open = false;
    completion_.items.clear();
    completion_.shown.clear();
}

void App::RebuildCompletion() {
    Document* d = nullptr;
    for (auto& doc : docs)
        if (doc.get() == completion_.doc) d = doc.get();
    if (!d) {
        CloseCompletion();
        return;
    }
    uint32_t base = 0;
    const complete::Context ctx = ContextAt(*this, *d, base);
    if (ctx.kind == complete::Kind::None) {
        CloseCompletion();
        return;
    }
    completion_.wordBegin = base + static_cast<uint32_t>(ctx.wordBegin);
    completion_.waiting = false;
    std::vector<CompletionItem> items;

    // A schema's objects, from the tree's own lists (loaded here if the tree has not yet).
    auto objectsOf = [&](std::wstring_view schema) -> const std::vector<sqc::ObjectInfo>* {
        for (auto& n : schemas) {
            if (!SameName(n.name, schema)) continue;
            if (!n.loaded) {
                if (!n.loading && Connected()) {
                    n.loading = true;
                    session_->LoadObjects(n.name);
                }
                completion_.waiting = true;
                return nullptr;
            }
            return &n.objects;
        }
        return nullptr;
    };
    auto findObject = [&](std::wstring_view schema, std::wstring_view name, sqc::ObjectInfo& out) {
        const auto* objects = objectsOf(schema);
        if (!objects) return false;
        // A table or view first: a package can share a table's name on Oracle.
        for (int pass = 0; pass < 2; ++pass)
            for (const auto& o : *objects) {
                const bool tabular = o.type == sqc::ObjectType::Table || o.type == sqc::ObjectType::View;
                if ((pass == 0) == tabular && SameName(o.name, name)) {
                    out = o;
                    return true;
                }
            }
        return false;
    };
    auto addColumns = [&](const sqc::ObjectInfo& o, const std::wstring& from) {
        const std::string key = Narrow(current.id) + "\x1F" + o.schema + "\x1F" + o.name;
        auto it = completionColumns_.find(key);
        if (it == completionColumns_.end()) {
            if (!completionColumnsLoading_.count(key) && Connected()) {
                completionColumnsLoading_.insert(key);
                session_->LoadColumns(o);
            }
            completion_.waiting = true;
            return;
        }
        for (const auto& c : it->second)
            items.push_back({Widen(c.name), Widen(c.type) + (from.empty() ? L"" : L"  \u00B7  " + from), L'\uE8EC', false});
    };
    auto addMembers = [&](const sqc::ObjectInfo& o) {
        const std::string key = Narrow(current.id) + "\x1F" + o.schema + "\x1F" + MembersKey(o);
        auto it = completionMembers_.find(key);
        if (it == completionMembers_.end()) {
            if (!completionMembersLoading_.count(key) && Connected()) {
                completionMembersLoading_.insert(key);
                session_->LoadMembers(o);
            }
            completion_.waiting = true;
            return;
        }
        for (const auto& m : it->second)
            if (!m.name.empty()) items.push_back({Widen(m.name), Widen(m.detail), L'\uE945', false});
    };
    auto addObjects = [&](std::wstring_view schema) {
        if (const auto* objects = objectsOf(schema))
            for (const auto& o : *objects)
                if (o.type != sqc::ObjectType::Trigger && o.type != sqc::ObjectType::Index)
                    items.push_back({Widen(o.name), sqc::ObjectTypeName(o.type), GlyphFor(o.type), false});
    };
    auto addKeywords = [&] {
        for (auto k : sqc::KeywordList()) items.push_back({std::wstring(k), L"keyword", L'\uE943', true});
        for (auto f : sqc::FunctionList()) items.push_back({std::wstring(f), L"function", L'\uE8EF', true});
    };
    auto tableObject = [&](const complete::TableRef& t, sqc::ObjectInfo& o) {
        return findObject(t.schema.empty() ? schemaName : t.schema, t.name, o);
    };

    switch (ctx.kind) {
        case complete::Kind::Object:
            addObjects(schemaName);
            for (const auto& n : schemas) items.push_back({Widen(n.name), L"schema", L'\uE8B7', false});
            break;
        case complete::Kind::Member: {
            sqc::ObjectInfo o;
            if (!ctx.outer.empty()) {  // schema.object.<word>
                if (findObject(ctx.outer, ctx.qualifier, o)) {
                    if (o.type == sqc::ObjectType::Package || o.type == sqc::ObjectType::Type)
                        addMembers(o);
                    else
                        addColumns(o, {});
                }
            } else if (const complete::TableRef* t = complete::Resolve(ctx.tables, ctx.qualifier); t && tableObject(*t, o)) {
                addColumns(o, {});  // an alias or a table of this statement
            } else if (std::any_of(schemas.begin(), schemas.end(), [&](const SchemaNode& n) { return SameName(n.name, ctx.qualifier); })) {
                addObjects(ctx.qualifier);  // schema.<word>
            } else if (findObject(schemaName, ctx.qualifier, o)) {
                if (o.type == sqc::ObjectType::Package || o.type == sqc::ObjectType::Type)
                    addMembers(o);
                else
                    addColumns(o, {});
            }
            break;
        }
        case complete::Kind::Column: {
            // The statement's tables' columns first (in the list's order they sort among the
            // keywords by name), labelled with the alias they would be reached by.
            for (const auto& t : ctx.tables) {
                sqc::ObjectInfo o;
                if (tableObject(t, o)) addColumns(o, t.alias.empty() ? t.name : t.alias);
            }
            addKeywords();
            break;
        }
        case complete::Kind::Keyword: addKeywords(); break;
        case complete::Kind::None: break;
    }
    completion_.items = std::move(items);
    std::vector<std::wstring> names;
    names.reserve(completion_.items.size());
    for (const auto& it : completion_.items) names.push_back(it.name);
    // Two letters typed are enough to mean something; one would list half the dictionary.
    completion_.shown = complete::Match(names, ctx.prefix, kMaxShown);
    completion_.selected = std::clamp(completion_.selected, 0, std::max(0, static_cast<int>(completion_.shown.size()) - 1));
    Invalidate();
}

void App::UpdateCompletion(Document& d, std::wstring_view typed) {
    const Id editorId = MakeId("editor", reinterpret_cast<uintptr_t>(&d));
    if (completion_.open && (completion_.doc != &d || ui.focus != editorId)) CloseCompletion();
    uint32_t base = 0;
    if (completion_.open) {
        if (typed.empty() && d.buffer.Revision() == lastCompletionRevision_ && d.buffer.caret == lastCompletionCaret_) return;
        lastCompletionRevision_ = d.buffer.Revision();
        lastCompletionCaret_ = d.buffer.caret;
        const complete::Context ctx = ContextAt(*this, d, base);
        const uint32_t caret = d.buffer.OffsetOf(d.buffer.caret);
        // Still the same word: filter. Typing "." moves on to the next part ("e." then the
        // column): the list opens again for that.
        if (ctx.kind != complete::Kind::None && base + ctx.wordBegin == completion_.wordBegin && caret >= completion_.wordBegin &&
            !d.buffer.HasSelection()) {
            RebuildCompletion();
            return;
        }
        CloseCompletion();
        if (typed.empty() || typed.back() != L'.') return;
    }
    if (typed.empty() || !settings.completeAsYouType || !Connected() || d.buffer.HasSelection()) return;
    const wchar_t last = typed.back();
    const complete::Context ctx = ContextAt(*this, d, base);
    if (base + ctx.wordBegin == completion_.dismissedAt) return;
    completion_.dismissedAt = ~0u;
    const bool dot = last == L'.' && ctx.kind == complete::Kind::Member;
    const bool word = (std::iswalnum(last) || last == L'_') && ctx.prefix.size() >= 2 &&
                      (ctx.kind == complete::Kind::Object || ctx.kind == complete::Kind::Column || ctx.kind == complete::Kind::Member);
    if (dot || word) {
        lastCompletionRevision_ = d.buffer.Revision();
        lastCompletionCaret_ = d.buffer.caret;
        OpenCompletion(d, false);
    }
}

bool App::CompletionKey(UINT key) {
    if (!completion_.open || page != Page::Editor) return false;
    Document* d = ActiveDoc();
    if (!d || d != completion_.doc || ui.focus != MakeId("editor", reinterpret_cast<uintptr_t>(d))) return false;
    const int n = static_cast<int>(completion_.shown.size());
    switch (key) {
        case VK_UP: completion_.selected = n ? (completion_.selected + n - 1) % n : 0; break;
        case VK_DOWN: completion_.selected = n ? (completion_.selected + 1) % n : 0; break;
        case VK_PRIOR: completion_.selected = std::max(0, completion_.selected - (kRows - 1)); break;
        case VK_NEXT: completion_.selected = std::min(std::max(0, n - 1), completion_.selected + (kRows - 1)); break;
        case VK_RETURN:
        case VK_TAB:
            if (n == 0 || ui.in.shift) {
                CloseCompletion();
                return false;  // the editor's own Enter or Tab
            }
            AcceptCompletion();
            break;
        case VK_ESCAPE:
            completion_.dismissedAt = completion_.wordBegin;
            CloseCompletion();
            break;
        default: return false;
    }
    Invalidate();
    return true;
}

void App::AcceptCompletion() {
    Document* d = ActiveDoc();
    if (!d || d != completion_.doc || completion_.shown.empty()) return;
    const CompletionItem& item = completion_.items[completion_.shown[std::clamp(completion_.selected, 0,
                                                                                static_cast<int>(completion_.shown.size()) - 1)]];
    sqc::TextBuffer& b = d->buffer;
    const sqc::TextPos from = b.PosOf(completion_.wordBegin);
    const sqc::TextPos to = b.caret;
    const std::wstring typed = b.GetRange(from, to);
    const std::wstring text = complete::InsertText(item.name, typed, CurrentDialect(), item.keyword);
    b.Replace(from, to, text);
    CloseCompletion();
    lastCompletionRevision_ = b.Revision();
    lastCompletionCaret_ = b.caret;
    d->view.revealCaret = true;
    Invalidate();
}

Rect App::CompletionOverlay(const Document& d) const {
    if (!completion_.open || completion_.doc != &d) return Rect{};
    return completionRect_;
}

void App::PaintCompletion(Document& d, const Rect& editor) {
    if (!completion_.open || completion_.doc != &d) {
        completionRect_ = Rect{};
        return;
    }
    const Theme& t = theme;
    const int n = static_cast<int>(completion_.shown.size());
    const int rows = std::max(1, std::min(kRows, n));
    const float h = rows * kRowH + 8;
    // Under the start of the word, or over it when there is no room below.
    const uint32_t caret = d.buffer.OffsetOf(d.buffer.caret);
    const float wordX = d.view.caretX - (caret - std::min(caret, completion_.wordBegin)) * d.view.charWidth;
    float x = std::clamp(wordX - 30, editor.left + 4, std::max(editor.left + 4, editor.right - kListW - 16));
    float y = d.view.caretY + d.view.lineHeight + 2;
    if (y + h > editor.bottom - 4 && d.view.caretY - h - 2 > editor.top) y = d.view.caretY - h - 2;
    const Rect box = MakeRect(x, y, std::min(kListW, RectWidth(editor) - 8), h);
    completionRect_ = box;

    ui.FillRound(Inflate(box, 1, 1), 7, WithAlpha(Rgb(0x000000), 0.25f));
    ui.FillRound(box, 6, t.flyout);
    ui.StrokeRound(box, 6, t.cardStroke);
    if (n == 0) {
        ui.Text(completion_.waiting ? L"Loading names\u2026" : L"Nothing matches", D2D1::RectF(box.left + 12, box.top, box.right, box.bottom),
                Font::Body, t.textSecondary);
        return;
    }
    // Keep the selected row in view.
    if (completion_.selected < completion_.top) completion_.top = completion_.selected;
    if (completion_.selected >= completion_.top + rows) completion_.top = completion_.selected - rows + 1;
    const bool over = Contains(box, ui.in.mouseX, ui.in.mouseY);
    if (over && ui.in.wheel != 0) completion_.top -= static_cast<int>(ui.in.wheel * 3);
    completion_.top = std::clamp(completion_.top, 0, std::max(0, n - rows));
    ui.PushClip(box);
    for (int i = completion_.top; i < std::min(n, completion_.top + rows); ++i) {
        const CompletionItem& item = completion_.items[completion_.shown[i]];
        const float ry = box.top + 4 + (i - completion_.top) * kRowH;
        const Rect row = D2D1::RectF(box.left + 4, ry, box.right - 4, ry + kRowH);
        const bool hov = Contains(row, ui.in.mouseX, ui.in.mouseY);
        if (i == completion_.selected)
            ui.FillRound(row, 4, t.accentSelection);
        else if (hov)
            ui.FillRound(row, 4, t.subtleHover);
        ui.Glyph(item.glyph, MakeRect(row.left + 4, ry, 20, kRowH), item.keyword ? t.textTertiary : t.accent, Font::IconSmall);
        const float nameW = std::min(ui.Measure(item.name, Font::Mono) + 8, RectWidth(row) * 0.62f);
        ui.Text(item.name, D2D1::RectF(row.left + 30, ry, row.left + 30 + nameW, ry + kRowH), Font::Mono, t.text);
        ui.Text(item.detail, D2D1::RectF(row.left + 38 + nameW, ry, row.right - 8, ry + kRowH), Font::Caption, t.textSecondary,
                DWRITE_TEXT_ALIGNMENT_TRAILING);
        if (hov && ui.in.leftPressed) {
            completion_.selected = i;
            Defer([this] { AcceptCompletion(); });
        }
    }
    ui.PopClip();
    if (completion_.waiting)
        ui.ProgressRing(box.right - 14, box.top + 14, 5, t.accent);
}
