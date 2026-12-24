// The Claude assistant panel beside the SQL editor (issues #13, #14, #15): the chat, and the
// conversation loop behind it - send a question, stream the reply, run the tools Claude asks
// for on the metadata connection, send their results back, until Claude answers.
//
// The loop lives on the UI thread, driven by window messages, like the query session: a
// ClaudeRequest streams one reply on its own thread (WM_APP_ASSISTANT), and the session
// answers tool calls with ToolResult events (WM_APP_SESSION). Nothing here blocks, so a slow
// reply never freezes the window, and Stop is always one click away (the lesson of #12).

#include <algorithm>
#include <cmath>
#include <thread>

#include "App.h"
#include "Copilot.h"
#include "FileLog.h"
#include "ShellOps.h"
#include "Text.h"

using sqc::Narrow;
using sqc::Widen;
namespace json = sqc::json;
namespace assistant = sqc::assistant;

namespace {

// Tool calls one question may make before the app stops answering them: enough for a real
// investigation (list, describe a few tables, try a query), few enough that a confused loop
// cannot run up the bill.
constexpr int kMaxToolCalls = 16;
constexpr float kPad = 12;
constexpr float kGap = 12;      // between entries
constexpr float kBlockGap = 8;  // between blocks of one entry
constexpr float kActionGap = 10;    // an error's message to its button (issue #62)
constexpr float kActionHeight = 30;
constexpr float kCodeHeader = 30;
// An error entry's action that runs "copilot login" rather than opening a URL (issue #105).
constexpr wchar_t kCopilotSignIn[] = L"harborfell:copilot-login";

Id InputId(const Document& doc) { return MakeId("chat.input", reinterpret_cast<uintptr_t>(&doc)); }

json::Value TextMessage(const char* role, const std::string& text) {
    json::Value block = json::Value::MakeObject();
    block["type"] = "text";
    block["text"] = text;
    json::Value content = json::Value::MakeArray();
    content.Push(std::move(block));
    json::Value m = json::Value::MakeObject();
    m["role"] = role;
    m["content"] = std::move(content);
    return m;
}

json::Value ToolResultBlock(const std::string& toolUseId, const std::string& content, bool error) {
    json::Value r = json::Value::MakeObject();
    r["type"] = "tool_result";
    r["tool_use_id"] = toolUseId;
    r["content"] = content.empty() ? std::string("(empty)") : content;
    if (error) r["is_error"] = true;
    return r;
}

std::wstring Trimmed(const std::wstring& s) { return std::wstring(sqc::TrimView(s)); }

std::wstring TokenCount(uint64_t n) {
    if (n >= 1000000) {
        wchar_t buf[32];
        swprintf_s(buf, L"%.1fM", n / 1e6);
        return buf;
    }
    if (n >= 10000) return std::to_wstring(n / 1000) + L"k";
    return sqc::FormatCount(n);
}

}  // namespace

// --- Layout ----------------------------------------------------------------------------------

namespace {

struct Block {
    enum class Kind { Rich, Code, Mono } kind = Kind::Rich;
    ComPtr<IDWriteTextLayout> layout;      // Rich
    std::vector<DWRITE_TEXT_RANGE> codes;  // Rich: inline `code`, coloured when drawn
    std::wstring text, lang;               // Code, Mono
    std::vector<sqc::Token> tokens;        // Code: for highlighting
    std::wstring marker;                   // a list item's bullet or number
    bool attached = false;                 // Code: the SQL a question carried (no Insert)
    float indent = 0, height = 0, y = 0;
};

}  // namespace

struct EntryLayout {
    float width = -1;
    size_t textSize = SIZE_MAX, detailSize = SIZE_MAX;
    bool expanded = false, streaming = false;
    std::vector<Block> blocks;
    float height = 0;
};

namespace {

std::wstring MonoFamily(Ui& ui) {
    wchar_t name[64]{};
    ui.Format(Font::Mono)->GetFontFamilyName(name, 64);
    return name;
}

float MonoLineHeight(Ui& ui) {
    static float h = 0;
    if (h == 0) h = std::ceil(ui.MeasureHeight(L"Mg", Font::Mono, 1000)) + 1;
    return h;
}

float MonoCharWidth(Ui& ui) {
    static float w = 0;
    if (w == 0) w = ui.Measure(L"MMMMMMMMMM", Font::Mono) / 10;
    return w;
}

Block RichBlock(Ui& ui, std::wstring_view markdown, float width, bool heading) {
    Block b;
    std::wstring plain;
    struct Range {
        UINT32 start, length;
        bool code, bold;
    };
    std::vector<Range> ranges;
    for (const auto& s : assistant::ParseInline(markdown)) {
        ranges.push_back({static_cast<UINT32>(plain.size()), static_cast<UINT32>(s.text.size()), s.code, s.bold});
        plain += s.text;
    }
    if (plain.empty()) plain = L" ";
    IDWriteTextFormat* f = ui.Format(Font::BodyWrap);
    f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    if (FAILED(ui.dwrite->CreateTextLayout(plain.c_str(), static_cast<UINT32>(plain.size()), f, std::max(40.0f, width), 100000,
                                           &b.layout)))
        return b;
    static const std::wstring mono = MonoFamily(ui);
    for (const auto& r : ranges) {
        const DWRITE_TEXT_RANGE range{r.start, r.length};
        if (r.bold) b.layout->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD, range);
        if (r.code) {
            b.layout->SetFontFamilyName(mono.c_str(), range);
            b.layout->SetFontSize(13, range);
            b.codes.push_back(range);
        }
    }
    if (heading) {
        const DWRITE_TEXT_RANGE all{0, static_cast<UINT32>(plain.size())};
        b.layout->SetFontWeight(DWRITE_FONT_WEIGHT_SEMI_BOLD, all);
        b.layout->SetFontSize(15, all);
    }
    DWRITE_TEXT_METRICS m{};
    b.layout->GetMetrics(&m);
    b.height = std::ceil(m.height);
    return b;
}

Block CodeBlock(Ui& ui, std::wstring text, std::wstring lang, sqc::Dialect dialect, bool attached) {
    Block b;
    b.kind = Block::Kind::Code;
    // Tabs become spaces: the block is drawn on a fixed character grid.
    std::wstring expanded;
    for (wchar_t c : text) {
        if (c == L'\t') expanded += L"    ";
        else if (c != L'\r') expanded += c;
    }
    b.text = std::move(expanded);
    b.lang = std::move(lang);
    b.attached = attached;
    const bool sql = b.lang.empty() || sqc::EqualsNoCase(b.lang, L"sql") || sqc::EqualsNoCase(b.lang, L"mysql") ||
                     sqc::EqualsNoCase(b.lang, L"plsql") || sqc::EqualsNoCase(b.lang, L"sqlite");
    if (sql) b.tokens = sqc::Lex(b.text, dialect);
    const int lines = 1 + static_cast<int>(std::count(b.text.begin(), b.text.end(), L'\n'));
    b.height = kCodeHeader + lines * MonoLineHeight(ui) + 10;
    return b;
}

Block MonoBlock(Ui& ui, std::wstring text) {
    Block b;
    b.kind = Block::Kind::Mono;
    b.text = std::move(text);
    const int lines = 1 + static_cast<int>(std::count(b.text.begin(), b.text.end(), L'\n'));
    b.height = lines * MonoLineHeight(ui) + 12;
    return b;
}

void Layout(App& app, ChatEntry& e, float width) {
    if (!e.layout) e.layout = std::make_shared<EntryLayout>();
    EntryLayout& l = *e.layout;
    if (l.width == width && l.textSize == e.text.size() && l.detailSize == e.detail.size() && l.expanded == e.expanded &&
        l.streaming == e.streaming)
        return;
    l.width = width;
    l.textSize = e.text.size();
    l.detailSize = e.detail.size();
    l.expanded = e.expanded;
    l.streaming = e.streaming;
    l.blocks.clear();
    Ui& ui = app.ui;
    const sqc::Dialect dialect = app.CurrentDialect();

    switch (e.kind) {
        case ChatEntry::Kind::User: {
            const float inner = width - 2 * kPad;
            l.blocks.push_back(RichBlock(ui, e.text, inner, false));
            if (!e.detail.empty()) l.blocks.push_back(CodeBlock(ui, e.detail, L"sql", dialect, true));
            for (auto& b : l.blocks) b.indent = kPad;
            break;
        }
        case ChatEntry::Kind::Assistant: {
            for (const auto& md : assistant::ParseMarkdown(e.text)) {
                using K = assistant::MdBlock::Kind;
                Block b;
                switch (md.kind) {
                    case K::Code: b = CodeBlock(ui, md.text, md.lang, dialect, false); break;
                    case K::Table: b = MonoBlock(ui, md.text); break;
                    case K::Bullet:
                    case K::Numbered: {
                        const float indent = 20.0f + md.indent * 16.0f;
                        b = RichBlock(ui, md.text, width - indent, false);
                        b.indent = indent;
                        b.marker = md.kind == K::Bullet ? std::wstring(md.indent ? L"\u25E6" : L"\u2022") : std::to_wstring(md.number) + L".";
                        break;
                    }
                    case K::Quote:
                        b = RichBlock(ui, md.text, width - 14, false);
                        b.indent = 14;
                        break;
                    case K::Heading: b = RichBlock(ui, md.text, width, true); break;
                    case K::Paragraph: b = RichBlock(ui, md.text, width, false); break;
                }
                b.marker = b.marker.empty() && md.kind == K::Quote ? L"|" : b.marker;
                l.blocks.push_back(std::move(b));
            }
            break;
        }
        case ChatEntry::Kind::Tool:
            if (e.expanded && !e.detail.empty()) {
                // What was sent to Claude, in full up to a screenful: the point of showing it
                // is that the user can see exactly what left the machine.
                std::wstring shown = e.detail;
                int lines = 0;
                for (size_t i = 0; i < shown.size(); ++i)
                    if (shown[i] == L'\n' && ++lines == 80) {
                        shown = shown.substr(0, i) + L"\n\u2026";
                        break;
                    }
                Block b = MonoBlock(ui, std::move(shown));
                b.indent = 24;
                l.blocks.push_back(std::move(b));
            }
            break;
        case ChatEntry::Kind::Notice:
        case ChatEntry::Kind::Error: {
            Block b = RichBlock(ui, e.text, width - 26, false);
            b.indent = 26;
            l.blocks.push_back(std::move(b));
            break;
        }
    }

    float y = e.kind == ChatEntry::Kind::User ? 10.0f : e.kind == ChatEntry::Kind::Tool ? 30.0f : 0.0f;
    for (size_t i = 0; i < l.blocks.size(); ++i) {
        if (i) y += kBlockGap;
        l.blocks[i].y = y;
        y += l.blocks[i].height;
    }
    if (e.kind == ChatEntry::Kind::User) y += 10;
    if (e.kind == ChatEntry::Kind::Assistant && l.blocks.empty()) y = 24;  // "Thinking..." line
    if (e.kind == ChatEntry::Kind::Tool && l.blocks.empty()) y = 28;
    if (!e.actionLabel.empty()) y += kActionGap + kActionHeight;
    l.height = y;
}

// --- Drawing ---------------------------------------------------------------------------------

Font TokenFont(sqc::TokenKind k) {
    return k == sqc::TokenKind::Keyword ? Font::MonoStrong : k == sqc::TokenKind::Comment ? Font::MonoItalic : Font::Mono;
}

void DrawMonoText(Ui& ui, const Block& b, float x, float y, Color color) {
    const float lh = MonoLineHeight(ui);
    size_t start = 0;
    for (int line = 0;; ++line) {
        const size_t nl = b.text.find(L'\n', start);
        const std::wstring_view s = std::wstring_view(b.text).substr(start, nl == std::wstring::npos ? std::wstring::npos : nl - start);
        ui.Text(s, D2D1::RectF(x, y + line * lh, x + 4000, y + (line + 1) * lh), Font::Mono, color);
        if (nl == std::wstring::npos) break;
        start = nl + 1;
    }
}

void DrawCode(Ui& ui, const Theme& t, const Block& b, float x, float y) {
    const float lh = MonoLineHeight(ui), cw = MonoCharWidth(ui);
    if (b.tokens.empty()) {
        DrawMonoText(ui, b, x, y, t.syntax[static_cast<int>(sqc::TokenKind::Identifier)]);
        return;
    }
    // Token by token on the character grid, as the editor draws (Widgets.cpp): the same
    // lexer, the same colours, so SQL in a reply reads exactly as it will in the editor.
    int line = 0, col = 0;
    for (const auto& tok : b.tokens) {
        std::wstring_view s = std::wstring_view(b.text).substr(tok.begin, tok.end - tok.begin);
        const Color c = t.syntax[static_cast<int>(tok.kind)];
        for (;;) {
            const size_t nl = s.find(L'\n');
            const std::wstring_view piece = s.substr(0, nl);
            if (!piece.empty() && tok.kind != sqc::TokenKind::Whitespace)
                ui.Text(piece, D2D1::RectF(x + col * cw, y + line * lh, x + (col + piece.size()) * cw + 40, y + (line + 1) * lh),
                        TokenFont(tok.kind), c);
            col += static_cast<int>(piece.size());
            if (nl == std::wstring_view::npos) break;
            ++line;
            col = 0;
            s.remove_prefix(nl + 1);
        }
    }
}

}  // namespace

void InsertIntoEditor(App& app, Document& doc, const std::wstring& code, bool replace) {
    sqc::TextBuffer& b = doc.buffer;
    std::wstring text = code;
    if (!replace) {
        // At the caret, on a line of its own: SQL glued onto the end of another statement is
        // never what was meant.
        b.Select(b.caret, b.caret);
        if (b.caret.col > 0) text = L"\n" + text;
        text += L"\n";
    }
    b.Insert(text);  // one undoable edit
    doc.view.revealCaret = true;
    app.ui.focus = 0;  // the editor takes the keyboard back
    app.Invalidate();
}

void PaintAssistantPanel(App& app, Document& doc, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    if (!doc.chat) doc.chat = app.MakeChat();
    Chat& c = *doc.chat;
    const std::wstring who = app.AssistantName();  // Claude or Copilot (issue #105)

    ui.FillRound(r, 6, t.card);
    ui.StrokeRound(Inflate(r, -0.5f, -0.5f), 6, t.cardStroke);

    // Header: the dock's tabs (issue #27), New chat, hide. What this connection lets Claude
    // read or change, and the model, are in the footer under the chat box (issue #73).
    PaintDockTabs(app, D2D1::RectF(r.left, r.top, r.right - 84, r.top + 40));
    const bool connected = app.Connected();
    const assistant::Access access = app.AssistantAccess();
    const Rect newR = MakeRect(r.right - 76, r.top + 4, 32, 32), hideR = MakeRect(r.right - 40, r.top + 4, 32, 32);
    // Deferred: NewChat replaces doc.chat, and the rest of this frame still paints through c
    // (found screen-testing issue #69, where it crashed the app).
    if (ui.Button(MakeId("chat.new"), newR, L"", L'\uE710', ButtonStyle::Subtle, !c.entries.empty() || c.busy))
        app.Defer([&app, &doc] { app.NewChat(doc); });
    if (ui.Hovered(MakeId("chat.new"), newR)) ui.Tooltip(L"New chat");
    if (ui.Button(MakeId("chat.hide"), hideR, L"", L'\uE76C', ButtonStyle::Subtle)) {
        app.settings.dockVisible = false;
        app.SaveSettings();
    }
    if (ui.Hovered(MakeId("chat.hide"), hideR)) ui.Tooltip(L"Hide the panel (Ctrl+Shift+A)");

    // Footer under the chat box (issue #73): what this connection lets Claude read or change, the
    // model and the chat's tokens, and the change request. They were in the header; under the box
    // they sit where the user is typing, as the mode they're about to send in.
    const Rect footer = D2D1::RectF(r.left + 10, r.bottom - 8 - 20, r.right - 10, r.bottom - 8);
    float footerX = footer.left;
    {
        // At Full access the chip is the mode picker (issue #69): "Full access - Ask", a click
        // opens the modes above it, and Shift+Tab in the chat box steps through them.
        const bool full = connected && access == assistant::Access::Full;
        const assistant::Mode mode = app.AssistantMode();
        const std::wstring level = !connected ? std::wstring(L"Not connected")
                                   : full     ? std::wstring(L"Full access  \u00B7  ") + assistant::ModeName(mode)
                                              : std::wstring(assistant::AccessName(access));
        const float lw = ui.Measure(level, Font::Caption) + 16;
        const Rect chip = MakeRect(r.left + 10, footer.top, std::min(lw, RectWidth(footer)), 20);
        footerX = chip.right + 10;
        {
            const bool hot = full && mode >= assistant::Mode::AutoData;
            ui.FillRound(chip, 10, hot ? WithAlpha(t.danger, 0.30f)
                                   : access >= assistant::Access::SchemaAndData && connected ? WithAlpha(t.warning, 0.25f)
                                                                                             : t.control);
            ui.Text(level, chip, Font::Caption, t.textSecondary, DWRITE_TEXT_ALIGNMENT_CENTER);
            const Id chipId = MakeId("chat.level");
            if (ui.Hovered(chipId, chip))
                ui.Tooltip(!connected ? who + L" can't see any schema until you connect"
                           : full ? std::wstring(assistant::ModeDescription(mode)) + L". Click to change, or Shift+Tab in the chat box."
                           : access == assistant::Access::SchemaOnly ? who + L" can read names, columns, DDL and plans - no row data"
                           : access == assistant::Access::SchemaAndData ? who + L" can also run read-only queries (up to 50 rows)"
                                                                         : std::wstring(L"The assistant is off for this connection"));
            if (full && ui.Hovered(chipId, chip) && ui.in.leftReleased) {
                std::vector<MenuItem> items;
                for (int m = 0; m <= 3; ++m) {
                    const auto mm = static_cast<assistant::Mode>(m);
                    items.push_back({assistant::ModeName(mm), assistant::ModeDescription(mm), mm == mode, true,
                                     [&app, mm] { app.SetAssistantMode(mm); }});
                }
                app.ShowMenu(std::move(items), &chip);
            }
        }
    }
    // Copilot picks its model by the account's settings (Auto by default), so the footer names
    // the provider rather than a model the app didn't choose.
    std::wstring sub = c.copilot ? std::wstring(L"GitHub Copilot") : std::wstring(assistant::ModelName(app.settings.assistantModel));
    if (c.usage.Total() > 0) sub += L"  \u00B7  " + TokenCount(c.usage.Total()) + L" tokens in this chat";
    const float subW = std::min(ui.Measure(sub, Font::Caption) + 2, std::max(0.0f, footer.right - footerX));
    ui.Text(sub, D2D1::RectF(footerX, footer.top + 1, footerX + subW, footer.bottom + 1), Font::Caption, t.textSecondary);
    // Issue #71: on a connection that changes only through change-request scripts, which one
    // Claude is writing into, so a step never lands in a folder the user didn't expect. A click
    // opens its files, or picks another change request (issue #72).
    if (connected && app.ChangeScriptsReady()) {
        const bool changes = access == assistant::Access::Full && app.AssistantMode() != assistant::Mode::ReadOnly;
        const std::wstring cr = !app.changeRequest.id.empty() ? L"change request " + app.changeRequest.id
                                : changes                     ? std::wstring(L"changes go through change-request scripts")
                                                              : std::wstring(L"change requests");
        const float x = footerX + ui.Measure(sub + L"  \u00B7  ", Font::Caption);
        const Rect crR = D2D1::RectF(x, footer.top + 1, std::max(x, std::min(footer.right, x + ui.Measure(cr, Font::Caption) + 2)),
                                     footer.bottom + 1);
        const Id crId = MakeId("chat.cr");
        const bool hover = ui.Hovered(crId, crR);
        ui.Text(L"\u00B7", D2D1::RectF(x - ui.Measure(L"\u00B7  ", Font::Caption), footer.top + 1, x, footer.bottom + 1), Font::Caption,
                t.textSecondary);
        ui.Text(cr, crR, Font::Caption, hover ? t.accent : t.textSecondary);
        if (hover) {
            ui.Tooltip(L"Open a change request's steps and code files, or pick another");
            if (ui.in.leftReleased) app.ShowChangeRequestMenu(crR);
        }
    }


    if (connected && access == assistant::Access::Off) {
        const Rect area = D2D1::RectF(r.left + 20, r.top + 70, r.right - 20, r.bottom - 20);
        ui.Glyph(L'\uE8D8', MakeRect(area.left, area.top, RectWidth(area), 48), t.textSecondary, Font::IconLarge);
        ui.Text(L"The assistant is off for this connection", D2D1::RectF(area.left, area.top + 60, area.right, area.top + 84),
                Font::BodyStrong, t.text, DWRITE_TEXT_ALIGNMENT_CENTER);
        const std::wstring why = app.current.environment == sqc::Environment::Production
                                     ? std::wstring(L"Production connections start with it off, so nothing about them is sent to ") +
                                           (c.copilot ? L"GitHub" : L"Anthropic") +
                                           L" until you choose to. You can allow schema only, or schema and data, in the connection's settings."
                                     : std::wstring(L"You can allow schema only, or schema and data, in the connection's settings.");
        const float h = ui.MeasureHeight(why, Font::CaptionWrap, RectWidth(area));
        ui.Text(why, D2D1::RectF(area.left, area.top + 90, area.right, area.top + 90 + h), Font::CaptionWrap, t.textSecondary,
                DWRITE_TEXT_ALIGNMENT_CENTER, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        const float bw = ui.ButtonWidth(L"Connection settings", L'\uE713');
        if (ui.Button(MakeId("chat.connsettings"), MakeRect((area.left + area.right - bw) / 2, area.top + 100 + h, bw, 32),
                      L"Connection settings", L'\uE713'))
            app.OpenConnections(app.current.id);
        return;
    }

    // Input above the footer: the attachment (if any), the box, Send or Stop. Two lines of text
    // (issue #73), wrapping and scrolling past that.
    const float inputH = 54;
    float bottom = footer.top - 6;
    const Rect inputR = D2D1::RectF(r.left + 10, bottom - inputH, r.right - 10 - 44, bottom);
    const Rect sendR = D2D1::RectF(r.right - 10 - 38, bottom - 34, r.right - 10, bottom - 2);
    bottom -= inputH + 6;
    if (!c.attachment.empty()) {
        const Rect att = D2D1::RectF(r.left + 10, bottom - 28, r.right - 10, bottom);
        ui.FillRound(att, 4, t.control);
        ui.Glyph(L'\uE943', MakeRect(att.left + 4, att.top, 24, 28), t.textSecondary, Font::IconSmall);
        std::wstring first = c.attachment.substr(0, c.attachment.find(L'\n'));
        const int lines = 1 + static_cast<int>(std::count(c.attachment.begin(), c.attachment.end(), L'\n'));
        if (lines > 1) first += L"  (" + std::to_wstring(lines) + L" lines)";
        ui.Text(first, D2D1::RectF(att.left + 30, att.top, att.right - 32, att.bottom), Font::Mono, t.textSecondary);
        const Rect x = MakeRect(att.right - 28, att.top + 2, 24, 24);
        if (ui.Button(MakeId("chat.detach"), x, L"", L'\uE711', ButtonStyle::Subtle)) c.attachment.clear();
        if (ui.Hovered(MakeId("chat.detach"), x)) ui.Tooltip(L"Don't send this SQL");
        bottom -= 34;
    }
    const Id inputId = InputId(doc);
    if (ui.IsFocused(inputId) && ui.in.shift && connected && access == assistant::Access::Full) {
        auto& keys = ui.in.keys;
        const auto tab = std::find(keys.begin(), keys.end(), static_cast<UINT>(VK_TAB));
        if (tab != keys.end()) {
            keys.erase(tab);  // the box would otherwise take it
            app.SetAssistantMode(static_cast<assistant::Mode>((static_cast<int>(app.AssistantMode()) + 1) % 4));
        }
    }
    const std::wstring placeholder = c.busy                  ? who + L" is answering\u2026"
                                     : !c.attachment.empty() ? std::wstring(L"Ask about this SQL (Enter to send)")
                                                             : std::wstring(L"Ask about your schema or SQL (Enter)");
    ui.TextBox(inputId, inputR, c.input, c.inputState, placeholder, 0, false, true);
    if (ui.IsFocused(inputId) && !c.busy &&
        std::find(ui.in.keys.begin(), ui.in.keys.end(), static_cast<UINT>(VK_RETURN)) != ui.in.keys.end())
        app.Defer([&app, &doc] { app.SendChat(doc); });
    if (c.busy) {
        if (ui.Button(MakeId("chat.stop"), sendR, L"", L'\uE71A', ButtonStyle::Standard))
            app.StopChat(doc, c.copilot ? L"Stopped." : L"Stopped. Your question is back in the box.");
        if (ui.Hovered(MakeId("chat.stop"), sendR)) ui.Tooltip(L"Stop");
    } else {
        const bool can = !Trimmed(c.input).empty() || !c.attachment.empty();
        if (ui.Button(MakeId("chat.send"), sendR, L"", L'\uE724', ButtonStyle::Accent, can)) app.Defer([&app, &doc] { app.SendChat(doc); });
        if (ui.Hovered(MakeId("chat.send"), sendR)) ui.Tooltip(L"Send (Enter)");
    }

    // The conversation.
    const Rect body = D2D1::RectF(r.left + 4, r.top + 44, r.right - 4, bottom - 4);
    const float x0 = body.left + 10, width = RectWidth(body) - 10 - 16;
    if (c.entries.empty()) {
        const std::wstring hint = !connected
            ? L"Ask " + who + L" about SQL. Connect to a database and it can look at your schema too."
            : access == assistant::Access::Full && app.AssistantMode() != assistant::Mode::ReadOnly
                ? L"Ask " + who + L" to query, change data or create objects. What it may run without asking depends on the mode below; everything it runs is listed here and in History."
            : access >= assistant::Access::SchemaAndData
                ? L"Ask about your schema, a query or an error. " + who + L" can read the schema and run read-only queries; every look it takes is listed here."
                : L"Ask about your schema, a query or an error. " + who + L" can read the schema (not row data); every look it takes is listed here.";
        const float h = ui.MeasureHeight(hint, Font::CaptionWrap, width);
        ui.Text(hint, D2D1::RectF(x0, body.top + 12, x0 + width, body.top + 12 + h), Font::CaptionWrap, t.textSecondary,
                DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        return;
    }

    float total = 0;
    for (auto& e : c.entries) {
        Layout(app, e, width);
        total += e.layout->height + kGap;
    }
    const float view = RectHeight(body);
    const float maxScroll = std::max(0.0f, total - view + 8);
    if (ui.Hovered(MakeId("chat.body"), body) && ui.in.wheel != 0) {
        c.scroll -= ui.in.wheel * 60;
        c.follow = c.scroll >= maxScroll - 2;
    }
    if (c.follow) c.scroll = maxScroll;
    c.scroll = std::clamp(c.scroll, 0.0f, maxScroll);

    ComPtr<ID2D1SolidColorBrush> codeBrush;
    ui.dc->CreateSolidColorBrush(t.accentText, &codeBrush);

    ui.PushClip(body);
    float y = body.top + 8 - c.scroll;
    for (size_t i = 0; i < c.entries.size(); ++i) {
        ChatEntry& e = c.entries[i];
        EntryLayout& l = *e.layout;
        const float top = y;
        y += l.height + kGap;
        if (y < body.top || top > body.bottom) continue;
        const Rect er = D2D1::RectF(x0, top, x0 + width, top + l.height);
        Color textColor = t.text;

        switch (e.kind) {
            case ChatEntry::Kind::User:
                ui.FillRound(er, 8, WithAlpha(t.accent, t.dark ? 0.18f : 0.10f));
                break;
            case ChatEntry::Kind::Assistant:
                if (e.streaming && l.blocks.empty()) {
                    ui.ProgressRing(er.left + 8, top + 12, 6, t.accent);
                    ui.Text(L"Thinking\u2026", D2D1::RectF(er.left + 22, top, er.right, top + 24), Font::Caption, t.textSecondary);
                } else if (!e.streaming && ui.in.rightReleased && ui.Hovered(MakeId("chat.entry", i), er)) {
                    // Hover, not Behavior: taking the press would block the code blocks' buttons.
                    SetClipboardText(e.text);
                }
                break;
            case ChatEntry::Kind::Tool: {
                const Rect line = D2D1::RectF(er.left, top, er.right, top + 28);
                bool hov = false;
                const bool clicked = ui.Behavior(MakeId("chat.tool", i), line, &hov);
                if (hov) ui.FillRound(line, 4, t.subtleHover);
                if (e.streaming)
                    ui.ProgressRing(line.left + 12, top + 14, 5, t.accent);
                else
                    ui.Glyph(e.expanded ? L'\uE70D' : L'\uE76C', MakeRect(line.left + 4, top, 16, 28), t.textSecondary, Font::IconSmall);
                ui.Text(e.text, D2D1::RectF(line.left + 24, top, line.right - 4, line.bottom), Font::Caption,
                        e.detail.rfind(L"The app could not", 0) == 0 ? t.danger : t.textSecondary);
                if (hov && !e.streaming) ui.Tooltip((e.expanded ? L"Hide what was sent to " : L"Show exactly what was sent to ") + who);
                if (clicked && !e.streaming) e.expanded = !e.expanded;
                textColor = t.textSecondary;
                break;
            }
            case ChatEntry::Kind::Notice:
                ui.Glyph(L'\uE946', MakeRect(er.left, top, 20, 20), t.textSecondary, Font::IconSmall);
                textColor = t.textSecondary;
                break;
            case ChatEntry::Kind::Error:
                ui.Glyph(L'\uEA39', MakeRect(er.left, top, 20, 20), t.danger, Font::IconSmall);
                textColor = t.danger;
                if (!e.actionLabel.empty()) {
                    const float bw = ui.ButtonWidth(e.actionLabel, L'\uE8A7');
                    const Rect br = MakeRect(er.left + 26, er.bottom - kActionHeight, bw, kActionHeight);
                    // Issue #105: Copilot's sign-in is a command, not a web page: it opens in a terminal tab.
                    const bool signIn = e.actionUrl == kCopilotSignIn;
                    if (ui.Button(MakeId("chat.erroraction", i), br, e.actionLabel, signIn ? L'\uE756' : L'\uE8A7', ButtonStyle::Standard)) {
                        if (signIn) app.Defer([&app] { app.CopilotSignIn(); });
                        else shell::Open(app.Hwnd(), e.actionUrl);
                    }
                    if (ui.Hovered(MakeId("chat.erroraction", i), br))
                        ui.Tooltip(signIn ? std::wstring(L"Runs copilot login in a terminal tab") : e.actionUrl);
                }
                break;
        }

        for (size_t bi = 0; bi < l.blocks.size(); ++bi) {
            const Block& b = l.blocks[bi];
            const float bx = er.left + b.indent, by = top + b.y;
            if (by > body.bottom || by + b.height < body.top) continue;
            switch (b.kind) {
                case Block::Kind::Rich: {
                    if (!b.layout) break;
                    if (!b.marker.empty()) {
                        if (b.marker == L"|")
                            ui.Fill(D2D1::RectF(er.left + 2, by, er.left + 5, by + b.height), t.divider);
                        else
                            ui.Text(b.marker, D2D1::RectF(bx - 20, by, bx - 4, by + 20), Font::Body, t.textSecondary,
                                    DWRITE_TEXT_ALIGNMENT_TRAILING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
                    }
                    for (const auto& range : b.codes) b.layout->SetDrawingEffect(codeBrush.Get(), range);
                    ui.dc->DrawTextLayout(D2D1::Point2F(bx, by), b.layout.Get(), ui.Brush(textColor));
                    break;
                }
                case Block::Kind::Mono: {
                    const Rect box = D2D1::RectF(bx, by, er.right, by + b.height);
                    ui.FillRound(box, 4, t.control);
                    ui.PushClip(Inflate(box, -4, 0));
                    DrawMonoText(ui, b, box.left + 8, box.top + 6, textColor);
                    ui.PopClip();
                    break;
                }
                case Block::Kind::Code: {
                    const Rect box = D2D1::RectF(bx, by, e.kind == ChatEntry::Kind::User ? er.right - kPad : er.right, by + b.height);
                    ui.FillRound(box, 6, t.editor);
                    ui.StrokeRound(Inflate(box, -0.5f, -0.5f), 6, t.cardStroke);
                    ui.Text(b.attached ? L"From the editor" : b.lang.empty() ? L"SQL" : sqc::ToUpperAscii(b.lang),
                            D2D1::RectF(box.left + 10, box.top, box.right, box.top + kCodeHeader), Font::Caption, t.textSecondary);
                    // Insert, Replace selection, Copy - right-aligned in the block's header.
                    const uint64_t key = (static_cast<uint64_t>(i) << 16) | bi;
                    float bxr = box.right - 4;
                    auto action = [&](const char* id, const wchar_t* label, wchar_t glyph, bool enabled, const wchar_t* tip) {
                        const float w = ui.ButtonWidth(label, glyph) - 8;
                        bxr -= w;
                        const Rect br = MakeRect(bxr, box.top + 3, w, 24);
                        bxr -= 2;
                        const bool clicked = ui.Button(MakeId(id, key), br, label, glyph, ButtonStyle::Subtle, enabled);
                        if (ui.Hovered(MakeId(id, key), br)) ui.Tooltip(tip);
                        return clicked;
                    };
                    if (action("chat.copy", L"", L'\uE8C8', true, L"Copy")) SetClipboardText(b.text);
                    if (!b.attached) {
                        if (action("chat.replace", L"", L'\uE8AC', doc.buffer.HasSelection(), L"Replace the editor's selection with this"))
                            InsertIntoEditor(app, doc, b.text, true);
                        if (action("chat.insert", L"Insert", L'\uE710', true, L"Insert into the editor at the caret (undo with Ctrl+Z)"))
                            InsertIntoEditor(app, doc, b.text, false);
                    }
                    ui.PushClip(D2D1::RectF(box.left + 1, box.top + kCodeHeader, box.right - 1, box.bottom - 1));
                    DrawCode(ui, t, b, box.left + 10, box.top + kCodeHeader);
                    ui.PopClip();
                    break;
                }
            }
        }
    }
    ui.PopClip();
    if (maxScroll > 0) {
        const float before = c.scroll;
        ui.ScrollBar(MakeId("chat.scroll"), D2D1::RectF(body.right - 12, body.top, body.right - 2, body.bottom), c.scroll, total + 8, view);
        if (c.scroll != before) c.follow = c.scroll >= maxScroll - 2;
    }
}

// --- The conversation ------------------------------------------------------------------------

sqc::assistant::Access App::AssistantAccess() const {
    if (!Connected()) return assistant::Access::Off;
    // The saved profile, not the copy taken at connect: changing the level in the connect
    // dialog applies to the open connection at once.
    const int i = FindProfile(current.id);
    return assistant::EffectiveAccess(i >= 0 ? profiles[i] : current);
}

void App::ToggleAssistant() {
    if (!AssistantAvailable()) {
        Navigate(Page::Settings);
        if (UsingCopilot())
            ShowMessage(L"Install the GitHub Copilot CLI",
                        L"The assistant is set to use GitHub Copilot, and its command-line tool isn't installed. Install it "
                        L"(winget install GitHub.Copilot), sign in, then press Look again under Assistant in Settings.");
        else
            ShowMessage(L"Set up the assistant", L"Paste an Anthropic API key under Assistant in Settings to use Claude in the SQL editor.");
        return;
    }
    if (settings.dockVisible && settings.dockTab == Settings::DockTab::Assistant && page == Page::Editor) {
        settings.dockVisible = false;
        SaveSettings();
        ui.focus = 0;
        Invalidate();
        return;
    }
    ShowAssistant(true);
}

void App::ShowAssistant(bool focusInput) {
    if (!AssistantAvailable()) return;
    const bool copilot = UsingCopilot();
    if (!(copilot ? settings.copilotNoticeShown : settings.assistantNoticeShown)) {
        // Once, before anything is sent (issue #15): what leaves the machine, and who decides.
        // Once per provider (issue #105): Copilot sends to a different company, under a
        // different account, and keeps its own record of the chat.
        const std::wstring who = AssistantName();
        const std::wstring where =
            copilot ? L"The assistant sends your questions, any SQL you attach, and what its tools read, to GitHub Copilot, "
                      L"using the GitHub account you signed in with in the Copilot CLI. Each question uses requests from that "
                      L"account's Copilot plan. Copilot keeps its own record of each chat on this computer, in the .copilot "
                      L"folder in your user folder.\n\n"
                    : L"The assistant sends your questions, and any SQL you attach, to Anthropic's Claude API using your API key.\n\n";
        Confirm(L"Before you use the assistant",
                where +
                L"What " + who + L" may read from a database is set for each connection:\n"
                L"\u2022  Off: nothing; the panel is disabled.\n"
                L"\u2022  Schema only: names, columns, indexes, DDL and query plans. No row data.\n"
                L"\u2022  Schema and data: also the results of read-only queries it runs, up to 50 rows each.\n"
                L"\u2022  Full access: it may also change the database, as far as the chat's mode allows. Risky "
                L"statements and every commit always ask you first.\n\n"
                L"New Development and Test connections start at Schema only; Production connections start at Off."
                L" Change it in each connection's settings. Every look " + who + L" takes is listed in the "
                L"chat, with exactly what was sent.\n\nBelow Full access, nothing " + who + L" writes runs until you press Execute.",
                L"Continue", false, [this, focusInput, copilot] {
                    (copilot ? settings.copilotNoticeShown : settings.assistantNoticeShown) = true;
                    SaveSettings();
                    ShowAssistant(focusInput);
                });
        return;
    }
    settings.dockVisible = true;
    settings.dockTab = Settings::DockTab::Assistant;
    SaveSettings();
    Navigate(Page::Editor);
    if (Document* d = ActiveDoc()) {
        if (!d->chat) d->chat = MakeChat();
        if (focusInput) ui.ClaimFocus(InputId(*d));
    }
    Invalidate();
}

void App::AskAssistant(std::wstring text, std::wstring attachment, bool send) {
    Document* d = ActiveDoc();
    if (!d || !AssistantAvailable()) return;
    if (!d->chat) d->chat = MakeChat();
    Chat& c = *d->chat;
    if (c.busy) {
        ShowMessage(std::wstring(AssistantName()) + L" is still answering", L"Wait for the answer, or press Stop in the assistant panel, then ask again.");
        return;
    }
    c.input = std::move(text);
    c.inputState.caret = c.inputState.anchor = c.input.size();
    c.attachment = std::move(attachment);
    ShowAssistant(true);
    if (send && (UsingCopilot() ? settings.copilotNoticeShown : settings.assistantNoticeShown) && !(Connected() && AssistantAccess() == assistant::Access::Off)) SendChat(*d);
}

void App::SendChat(Document& doc) {
    if (!doc.chat) return;
    Chat& c = *doc.chat;
    if (c.busy) return;
    std::wstring text = Trimmed(c.input);
    if (text.empty() && c.attachment.empty()) return;
    if (Connected() && AssistantAccess() == assistant::Access::Off) return;
    if (c.copilot) {
        if (copilotPath.empty()) copilotPath = sqc::FindCopilot();
        if (copilotPath.empty()) {
            ShowMessage(L"The GitHub Copilot CLI isn't installed", L"Install it (winget install GitHub.Copilot) and sign in, or choose Claude under Assistant in Settings.");
            return;
        }
    } else if (!sqc::HasApiKey()) {
        assistantKey = false;
        ShowMessage(L"No API key", L"The assistant's API key has been removed. Add one in Settings \u2192 Assistant.");
        return;
    }
    if (text.empty()) text = L"Explain this SQL.";

    std::wstring content = text;
    if (!c.attachment.empty()) content += L"\n\nSQL from the editor:\n```sql\n" + c.attachment + L"\n```";
    c.turnStart = c.messages.Size();
    c.turnEntries = c.entries.size();
    c.turnText = c.input;
    c.turnAttachment = c.attachment;
    ChatEntry user;
    user.kind = ChatEntry::Kind::User;
    user.text = text;
    user.detail = c.attachment;
    c.entries.push_back(std::move(user));
    if (!c.copilot) c.messages.Push(TextMessage("user", Narrow(content)));
    c.input.clear();
    c.inputState = {};
    c.attachment.clear();
    c.toolCalls = 0;
    c.follow = true;
    c.busy = true;
    if (c.copilot) StartCopilotTurn(doc, Narrow(content));
    else StartRound(doc);
}

assistant::Context App::AssistantContext() const {
    assistant::Context ctx;
    ctx.connected = Connected();
    if (ctx.connected) {
        const int i = FindProfile(current.id);
        const sqc::ConnectionProfile& p = i >= 0 ? profiles[i] : current;
        ctx.engine = current.engine;
        ctx.serverVersion = Narrow(serverVersion);
        ctx.defaultSchema = Narrow(schemaName);
        ctx.connectionName = Narrow(p.name);
        ctx.environment = p.environment;
        ctx.access = AssistantAccess();
        ctx.git = git.Ready() && ctx.access != assistant::Access::Off;
        ctx.gitApproval = settings.assistantGitApproval;
        ctx.mode = AssistantMode();
        ctx.autocommit = autocommit;
        ctx.scripts = ChangeScriptsReady();
        ctx.changeRequest = Narrow(changeRequest.id);
    }
    return ctx;
}

void App::StartRound(Document& doc) {
    Chat& c = *doc.chat;
    const assistant::Context ctx = AssistantContext();
    assistant::RequestSettings rs;
    rs.model = assistant::ModelId(settings.assistantModel);
    rs.effort = assistant::EffortId(settings.assistantEffort);
    const json::Value tools = ctx.connected ? assistant::ToolDefinitions(ctx.access, ctx.git, ctx.mode, ctx.scripts) : json::Value::MakeArray();
    std::string body = assistant::BuildRequestBody(rs, assistant::SystemPrompt(ctx), tools, c.messages);

    ChatEntry e;
    e.kind = ChatEntry::Kind::Assistant;
    e.streaming = true;
    c.entries.push_back(std::move(e));
    c.replyEntry = static_cast<int>(c.entries.size()) - 1;
    c.reply = {};
    const HWND hwnd = hwnd_;
    auto pending = assistantPending_;
    c.request = std::make_unique<sqc::ClaudeRequest>(sqc::LoadApiKey(), std::move(body), [hwnd, pending] {
        if (!pending->exchange(true)) PostMessageW(hwnd, WM_APP_ASSISTANT, 0, 0);
    });
    c.requestStarted = Now();
    UpdateTimers();
    Invalidate();
}

void App::OnAssistantEvents() {
    assistantPending_->store(false);
    OnChatToolCalls();  // issue #105: Copilot's tool calls, from its helper
    for (size_t i = 0; i < docs.size(); ++i) {
        Document& d = *docs[i];
        if (d.chat && d.chat->agent) {
            // Copilot (issue #105): its lines, in order; then, if it has exited, the end of it.
            std::vector<std::string> lines;
            std::wstring exit;
            const bool ended = d.chat->agent->Take(lines, exit);
            for (const auto& line : lines) {
                if (!d.chat || !d.chat->agent) break;  // a line ended the session
                OnCopilotLine(d, line);
            }
            if (ended && d.chat && d.chat->agent) {
                FileLog::Write(L"Copilot: exited, %s", exit.c_str());
                Chat& c = *d.chat;
                c.agent.reset();
                c.session.clear();
                c.lastContext.clear();
                c.initId = c.newId = 0;
                if (c.busy) FailTurn(d, L"GitHub Copilot stopped unexpectedly (" + exit + L"). Ask again to start a new session.", true);
            }
            continue;
        }
        if (!d.chat || !d.chat->request) continue;
        Chat& c = *d.chat;
        std::vector<sqc::ClaudeRequest::Event> events;
        sqc::ClaudeRequest::Outcome outcome;
        const bool done = c.request->Take(events, outcome);
        for (const auto& ev : events) c.reply.OnEvent(ev.name, ev.data);
        if (c.reply.Changed() && c.replyEntry >= 0 && c.replyEntry < static_cast<int>(c.entries.size()))
            c.entries[c.replyEntry].text = Widen(c.reply.Text());
        if (done) {
            c.request.reset();
            FinishRound(d, outcome);
        }
    }
    UpdateTimers();
    Invalidate();
}

void App::FinishRound(Document& doc, const sqc::ClaudeRequest::Outcome& o) {
    Chat& c = *doc.chat;
    const assistant::Usage& u = c.reply.usage;
    // Model, tokens and time only (issue #13): never the key, and never prompt or reply text.
    FileLog::Write(L"Assistant request: %s, HTTP %d, stop %s, %llu input + %llu cache read + %llu cache write / %llu output "
                   L"tokens, %.1f s, request-id %s",
                   Widen(c.reply.model.empty() ? assistant::ModelId(settings.assistantModel) : c.reply.model).c_str(), o.status,
                   Widen(o.cancelled ? std::string("cancelled") : c.reply.stopReason.empty() ? std::string("none") : c.reply.stopReason).c_str(),
                   static_cast<unsigned long long>(u.input), static_cast<unsigned long long>(u.cacheRead),
                   static_cast<unsigned long long>(u.cacheWrite), static_cast<unsigned long long>(u.output), Now() - c.requestStarted,
                   Widen(o.requestId).c_str());
    c.usage += u;
    settings.AddUsage(u.input + u.cacheRead + u.cacheWrite, u.output);
    SaveSettings();

    if (o.cancelled) return;  // StopChat has already rolled the turn back
    if (o.status != 200) {
        FailTurn(doc, o.status == 0 ? (o.networkError.empty() ? L"The Claude API could not be reached." : o.networkError)
                                    : assistant::DescribeHttpError(o.status, o.errorBody),
                 true, o.status == 0 ? assistant::ErrorAction{} : assistant::HttpErrorAction(o.status, o.errorBody));
        return;
    }
    if (!c.reply.errorType.empty()) {
        FailTurn(doc, c.reply.errorType == "overloaded_error" ? L"Claude is overloaded right now. Try again shortly."
                                                                : L"The reply failed: " + Widen(c.reply.errorMessage),
                 true);
        return;
    }
    if (!c.reply.finished) {
        FailTurn(doc, L"The reply was cut off before it finished. Try again.", true);
        return;
    }
    const std::string& stop = c.reply.stopReason;
    if (stop == "refusal") {
        // A partial reply is discarded, not kept: the API bills it, but it is not an answer.
        std::wstring m = L"Claude declined to answer this";
        if (!c.reply.refusalCategory.empty()) m += L" (" + Widen(c.reply.refusalCategory) + L")";
        FailTurn(doc, m + L". Rephrase the question, or start a new chat.", true);
        return;
    }

    if (c.replyEntry >= 0 && c.replyEntry < static_cast<int>(c.entries.size())) {
        ChatEntry& e = c.entries[c.replyEntry];
        e.streaming = false;
        e.text = Widen(c.reply.Text());
        if (Trimmed(e.text).empty()) c.entries.erase(c.entries.begin() + c.replyEntry);  // only tool calls this round
    }
    c.replyEntry = -1;
    json::Value echo = assistant::EchoContent(c.reply.content);
    if (echo.Size() > 0) {
        json::Value m = json::Value::MakeObject();
        m["role"] = "assistant";
        m["content"] = std::move(echo);
        c.messages.Push(std::move(m));
    }

    const auto calls = stop == "tool_use" ? assistant::ToolCalls(c.reply.content) : std::vector<assistant::ToolCall>{};
    if (!calls.empty()) {
        for (const auto& call : calls) DispatchToolCall(doc, call, 0);
        ContinueAfterTools(doc);
        return;
    }
    if (stop == "max_tokens") {
        ChatEntry n;
        n.kind = ChatEntry::Kind::Notice;
        n.text = L"The reply reached its length limit. Ask Claude to continue.";
        c.entries.push_back(std::move(n));
    }
    c.busy = false;
}

void App::DispatchToolCall(Document& doc, const assistant::ToolCall& call, uint64_t bridge) {
    Chat& c = *doc.chat;
    const assistant::Access access = AssistantAccess();
    ChatEntry te;
    te.kind = ChatEntry::Kind::Tool;
    te.text = L"Running " + Widen(call.name) + L"\u2026";
    te.streaming = true;
    c.entries.push_back(std::move(te));
    Chat::PendingTool p{nextToolCall_++, call.id, static_cast<int>(c.entries.size()) - 1, false, {}, bridge};
    auto answerNow = [&](const std::string& why, const std::wstring& summary) {
        p.done = true;
        p.result = ToolResultBlock(call.id, why, true);
        c.entries.back().streaming = false;
        c.entries.back().text = summary;
        c.entries.back().detail = Widen(why);
        if (bridge) ChatTools().Answer(bridge, why, true);
    };
    std::string why;
    if (++c.toolCalls > kMaxToolCalls)
        answerNow("The app's limit of " + std::to_string(kMaxToolCalls) +
                      " tool calls for one question is reached. Answer with what you have, and say what you could not check.",
                  L"Skipped " + Widen(call.name) + L": the tool-call limit for one question");
    else if (bridge && !sqc::copilot::Offered(call.name, AssistantContext(), why))
        // Copilot was given every tool when its session opened (Copilot.h); Claude is offered
        // only these, per request, so this is the same rule applied at the call.
        answerNow(why, L"Skipped " + Widen(call.name) + L": not available here");
    else if (assistant::GroupOf(call.name) == assistant::ToolGroup::DatabaseWrite ||
             assistant::GroupOf(call.name) == assistant::ToolGroup::ChangeScripts)
        QueueAssistantWrite(p.id, call);  // issue #69: one at a time, maybe after a dialog
    else if (assistant::GroupOf(call.name) != assistant::ToolGroup::Database)
        RunAssistantGitTool(p.id, call, access);  // answers later, through AnswerTool
    else if (!Connected() || !session_)
        answerNow("Not connected to a database.", L"Skipped " + Widen(call.name) + L": not connected");
    else
        session_->AssistantTool(p.id, call, access);
    if (!(bridge && p.done)) c.pending.push_back(std::move(p));  // a Copilot call answered at once waits for nothing
}

void App::OnToolResult(const sqc::SessionEvent& e) { AnswerTool(e.run, e.message, e.summary, e.error); }

bool App::ToolWaiting(uint64_t id) const {
    for (const auto& d : docs)
        if (d->chat)
            for (const auto& p : d->chat->pending)
                if (p.id == id && !p.done) return true;
    return false;
}

void App::AnswerTool(uint64_t id, const std::string& message, const std::string& summary, bool error) {
    for (auto& d : docs) {
        if (!d->chat) continue;
        Chat& c = *d->chat;
        for (size_t k = 0; k < c.pending.size(); ++k) {
            auto& p = c.pending[k];
            if (p.id != id || p.done) continue;
            p.done = true;
            p.result = ToolResultBlock(p.toolUseId, message, error);
            if (p.entry >= 0 && p.entry < static_cast<int>(c.entries.size())) {
                ChatEntry& entry = c.entries[p.entry];
                entry.streaming = false;
                entry.text = Widen(summary.empty() ? std::string("Done") : summary);
                entry.detail = Widen(message);
            }
            Invalidate();
            if (p.bridge) {
                // Copilot (issue #105): each call is answered on its own, through its helper;
                // Copilot carries on by itself.
                ChatTools().Answer(p.bridge, message.empty() ? std::string("(empty)") : message, error);
                c.pending.erase(c.pending.begin() + static_cast<std::ptrdiff_t>(k));
                if (c.pending.empty() && c.busy) CopilotThinking(c);
                return;
            }
            ContinueAfterTools(*d);
            return;
        }
    }
    // A result for a turn that was stopped, or a tab that was closed: nothing waits for it.
}

void App::ContinueAfterTools(Document& doc) {
    Chat& c = *doc.chat;
    if (c.pending.empty()) return;
    for (const auto& p : c.pending)
        if (!p.done) return;
    // Every tool_use is answered in one user message, in the order Claude asked.
    json::Value results = json::Value::MakeArray();
    for (auto& p : c.pending) results.Push(std::move(p.result));
    c.pending.clear();
    json::Value m = json::Value::MakeObject();
    m["role"] = "user";
    m["content"] = std::move(results);
    c.messages.Push(std::move(m));
    StartRound(doc);
}

void App::FailTurn(Document& doc, std::wstring message, bool error, assistant::ErrorAction action) {
    Chat& c = *doc.chat;
    if (c.copilot) {
        // Copilot remembers the turn whatever happened to it, so nothing is taken back: the
        // panel keeps showing what Copilot will remember. Calls still waiting are told why.
        for (const auto& p : c.pending)
            if (p.bridge && !p.done) ChatTools().Answer(p.bridge, "The user stopped this question, so the tool didn't run.", true);
        for (const auto& p : c.pending)
            if (p.entry >= 0 && p.entry < static_cast<int>(c.entries.size()) && c.entries[p.entry].streaming) {
                c.entries[p.entry].streaming = false;
                c.entries[p.entry].text = L"Stopped";
            }
        c.pending.clear();
        EndCopilotReply(c);
        c.busy = false;
        c.promptId = 0;  // its answer, when it comes, belongs to nothing
        ChatEntry n;
        n.kind = error ? ChatEntry::Kind::Error : ChatEntry::Kind::Notice;
        n.text = std::move(message);
        n.actionLabel = std::move(action.label);
        n.actionUrl = std::move(action.url);
        c.entries.push_back(std::move(n));
        c.follow = true;
        UpdateTimers();
        Invalidate();
        return;
    }
    c.request.reset();  // cancels a reply still streaming
    c.pending.clear();  // late tool results find nothing waiting
    c.busy = false;
    c.replyEntry = -1;
    json::Value kept = json::Value::MakeArray();
    for (size_t i = 0; i < c.turnStart && i < c.messages.Size(); ++i) kept.Push(c.messages.At(i));
    c.messages = std::move(kept);
    if (c.entries.size() > c.turnEntries) c.entries.resize(c.turnEntries);
    ChatEntry n;
    n.kind = error ? ChatEntry::Kind::Error : ChatEntry::Kind::Notice;
    n.text = std::move(message);
    n.actionLabel = std::move(action.label);
    n.actionUrl = std::move(action.url);
    c.entries.push_back(std::move(n));
    c.input = c.turnText;
    c.inputState.caret = c.inputState.anchor = c.input.size();
    c.attachment = c.turnAttachment;
    c.follow = true;
    UpdateTimers();
    Invalidate();
}

void App::StopChat(Document& doc, const std::wstring& why) {
    if (!doc.chat || !doc.chat->busy) return;
    CancelAssistantWrites();  // issue #69: a statement Claude started stops with the turn
    Chat& c = *doc.chat;
    if (c.copilot && c.agent && !c.session.empty()) c.agent->Send(sqc::copilot::Cancel(c.session));
    FailTurn(doc, why, false);
}

void App::NewChat(Document& doc) {
    if (doc.chat && doc.chat->busy) {
        doc.chat->request.reset();
        CancelAssistantWrites();  // issue #69: nothing queued for the old chat runs
    }
    doc.chat = MakeChat();  // a Copilot chat's process ends with the old one
    ui.ClaimFocus(InputId(doc));
    Invalidate();
}

void App::TestAssistantKey(const std::wstring& key) {
    keyTesting = true;
    keyTestOk = false;
    keyTestMessage = L"Testing the key\u2026";
    const HWND hwnd = hwnd_;
    std::thread([hwnd, key] {
        auto* r = new KeyTestResult;
        r->status = sqc::TestApiKey(key, r->message);
        if (!PostMessageW(hwnd, WM_APP_KEYTEST, 0, reinterpret_cast<LPARAM>(r))) delete r;
    }).detach();
    Invalidate();
}
