// The variables dialog (issue #87): a run whose statements have bind variables (:name, ?) or
// SQL*Plus substitution variables (&name) asks for their values first, all in one dialog, as
// Toad, PL/SQL Developer and DataGrip do. Variables.h finds them; this asks and fills in.
//
// Only Execute (F9), Run script (F5) and Explain come through here. The other runs - a code
// file synced to the database, the Execute dialog's block, the assistant's statements - are
// whole programs written to run as they are: a "&" in a package body's string is text there,
// and asking for it would be wrong.
//
// A bind's value goes to the server as a value of the type chosen (Connection::Execute with
// binds); a substitution is put into the text before it is sent, which Messages and History
// then show, so what ran is what is recorded. The values are kept for the tab (Document::
// variables), never saved: see there.

#include "App.h"
#include "Text.h"

using sqc::Narrow;
using sqc::Widen;
namespace vars = sqc::vars;
using Type = sqc::BindValue::Type;

namespace {

constexpr float kRowH = 62;

}  // namespace

void App::RunWithVariables(Document& doc, std::vector<std::wstring> statements, bool explain, bool script) {
    // Not connected, or already running: StartRun says so straight away. Asking for values only
    // to be told afterwards would waste the typing. (It returns before running anything, so an
    // explain's statement not yet wrapped is never sent.)
    if (!Connected() || doc.running || session_->Busy()) {
        StartRun(doc, std::move(statements), explain, {}, script);
        return;
    }
    vars::Scan scan = vars::Find(statements, CurrentDialect(), !explain);
    if (scan.definesOnly) {
        doc.runSummary = L"Nothing to run: SET DEFINE applies to the statements after it in a script";
        Invalidate();
        return;
    }
    if (scan.variables.empty()) {
        RunFilledIn(doc, scan, explain, script);
        return;
    }
    VariablesDialog& v = varDialog_;
    v = {};
    v.open = true;
    v.doc = &doc;
    v.explain = explain;
    v.script = script;
    for (const vars::Variable& var : scan.variables) {
        VariablesDialog::Field f;
        f.var = var;
        if (const auto m = doc.variables.find(var.key); m != doc.variables.end()) {
            f.type = var.bind ? m->second.type : Type::Text;
            f.text = m->second.text;
        }
        // All of it selected, so typing replaces last time's value and Enter keeps it.
        f.state.anchor = 0;
        f.state.caret = f.text.size();
        v.fields.push_back(std::move(f));
    }
    v.scan = std::move(scan);
    ui.focus = 0;
    for (auto& f : v.fields)
        if (f.type != Type::Null) {
            ui.ClaimFocus(MakeId("vars.value", reinterpret_cast<uint64_t>(&f)));
            break;
        }
    Invalidate();
}

void App::RunFilledIn(Document& doc, const vars::Scan& scan, bool explain, bool script) {
    const sqc::Dialect dialect = CurrentDialect();
    std::map<std::wstring, std::wstring> text;
    for (const auto& [key, value] : doc.variables)
        if (!key.empty() && key[0] == L'&') text[key] = value.text;
    std::vector<std::wstring> statements;
    RunBinds binds;
    for (const vars::Statement& s : scan.statements) {
        statements.push_back(vars::Substitute(s, dialect, text));
        std::vector<sqc::BindValue> b;
        for (const vars::Bind& x : s.binds) {
            const Document::VariableValue& value = doc.variables[x.key];
            // A number or date as checked: without the blanks around it, which the drivers refuse.
            const std::wstring given = value.type == Type::Text ? value.text : std::wstring(sqc::TrimView(value.text));
            b.push_back({Narrow(x.driverName), value.type, Narrow(given)});
        }
        binds.push_back(std::move(b));
    }
    if (statements.empty()) return;
    if (explain) {
        const sqc::plan::Request plan = sqc::plan::Statements(statements.front(), PlanServer(), doc.explainActual, planTag_++);
        if (!plan.error.empty()) {
            ShowMessage(L"Explain with statistics", plan.error);
            return;
        }
        StartRun(doc, plan.statements, true);
        return;
    }
    StartRun(doc, std::move(statements), false, std::move(binds), script);
}

void App::FinishVariablesDialog() {
    VariablesDialog& v = varDialog_;
    VariablesDialog::Field* bad = nullptr;
    for (auto& f : v.fields) {
        f.error = f.var.bind && f.type != Type::Null ? vars::CheckValue(f.type, f.text) : std::wstring();
        if (!f.error.empty() && !bad) bad = &f;
    }
    if (bad) {
        ui.ClaimFocus(MakeId("vars.value", reinterpret_cast<uint64_t>(bad)));
        Invalidate();
        return;
    }
    Document* doc = nullptr;
    for (auto& d : docs)
        if (d.get() == v.doc) doc = d.get();
    v.open = false;
    ui.focus = 0;
    if (!doc) return;  // the tab closed while the dialog was open
    for (const auto& f : v.fields) doc->variables[f.var.key] = {f.type, f.text};
    const vars::Scan scan = std::move(v.scan);
    RunFilledIn(*doc, scan, v.explain, v.script);
    Invalidate();
}

bool App::VariablesDialogKey(UINT key) {
    VariablesDialog& v = varDialog_;
    if (key == VK_ESCAPE) {
        v.open = false;
        ui.focus = 0;
    } else if (key == VK_RETURN) {
        FinishVariablesDialog();
    } else if (key == VK_TAB) {
        // To the next box (Shift: the one before), past a NULL, which has none.
        std::vector<size_t> boxes;
        for (size_t i = 0; i < v.fields.size(); ++i)
            if (v.fields[i].type != Type::Null) boxes.push_back(i);
        if (!boxes.empty()) {
            size_t at = boxes.size() - 1;  // nothing focused: Tab goes to the first
            for (size_t k = 0; k < boxes.size(); ++k)
                if (ui.IsFocused(MakeId("vars.value", reinterpret_cast<uint64_t>(&v.fields[boxes[k]])))) at = k;
            const size_t next = ui.in.shift ? (at + boxes.size() - 1) % boxes.size() : (at + 1) % boxes.size();
            auto& f = v.fields[boxes[next]];
            f.state.anchor = 0;
            f.state.caret = f.text.size();
            ui.ClaimFocus(MakeId("vars.value", reinterpret_cast<uint64_t>(&f)));
            // Into view: the rows scroll when there are many.
            v.scroll = std::min(v.scroll, kRowH * boxes[next]);
            v.scroll = std::max(v.scroll, kRowH * (boxes[next] + 1) - 300);
        }
    } else {
        // Typing goes to the focused box; F5, F9 and the rest must not reach the editor under it.
        return ui.focus == 0 || key == VK_F5 || key == VK_F9;
    }
    Invalidate();
    return true;
}

void App::PaintVariablesDialog(float w, float h) {
    const Theme& t = theme;
    VariablesDialog& v = varDialog_;
    ui.Fill(D2D1::RectF(0, 0, w, h), t.overlay);

    const float footerH = 80, headH = 100;
    const float dw = std::min(640.0f, w - 48);
    const float dh = std::min(headH + kRowH * v.fields.size() + 16 + footerH, h - 64);
    const Rect d = MakeRect(std::round((w - dw) / 2), std::round((h - dh) / 2), dw, dh);
    for (int i = 1; i <= 6; ++i)
        ui.FillRound(Inflate(D2D1::RectF(d.left, d.top + 4, d.right, d.bottom + 4), i * 2.5f, i * 2.5f), 8 + i * 2.5f,
                     Rgb(0x000000, 0.035f));
    ui.FillRound(d, 8, t.dialog);
    ui.PushClip(D2D1::RectF(d.left, d.bottom - footerH, d.right, d.bottom));
    ui.FillRound(d, 8, t.dialogFooter);
    ui.PopClip();
    ui.Line(d.left, d.bottom - footerH, d.right, d.bottom - footerH, t.divider);
    ui.StrokeRound(Inflate(d, 0.5f, 0.5f), 8.5f, t.cardStroke);

    bool anyBind = false, anyText = false;
    for (const auto& f : v.fields) (f.var.bind ? anyBind : anyText) = true;
    ui.Text(v.fields.size() == 1 ? L"Variable" : L"Variables", D2D1::RectF(d.left + 24, d.top + 24, d.right - 24, d.top + 52),
            Font::Subtitle, t.text);
    const wchar_t* about = anyBind && anyText ? L"Binds go to the server as values of the type chosen. An & variable is put "
                                                L"into the text first, as SQL*Plus does."
                           : anyBind ? L"Each goes to the server as a value of the type chosen, never into the text, so "
                                       L"quotes in it are just characters."
                                     : L"Each is put into the text before it runs, as SQL*Plus does: a name, a number, a "
                                       L"whole clause. SET DEFINE OFF turns this off.";
    ui.Text(about, D2D1::RectF(d.left + 24, d.top + 56, d.right - 24, d.top + 92), Font::BodyWrap, t.textSecondary,
            DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);

    const Rect rows = D2D1::RectF(d.left + 24, d.top + headH, d.right - 24, d.bottom - footerH - 16);
    const float content = kRowH * v.fields.size();
    if (ui.Hovered(MakeId("vars.rows"), rows)) v.scroll -= ui.in.wheel * 54;
    v.scroll = std::clamp(v.scroll, 0.0f, std::max(0.0f, content - RectHeight(rows)));
    ui.PushClip(rows);
    const float right = rows.right - (content > RectHeight(rows) ? 14 : 0);
    for (size_t i = 0; i < v.fields.size(); ++i) {
        VariablesDialog::Field& f = v.fields[i];
        const float top = rows.top + kRowH * i - v.scroll;
        if (top + kRowH < rows.top || top > rows.bottom) continue;
        ui.Text(f.var.name, D2D1::RectF(rows.left, top, right - 300, top + 20), Font::CaptionStrong, t.text);
        if (!f.error.empty())
            ui.Text(f.error, D2D1::RectF(right - 380, top, right, top + 20), Font::Caption, t.danger, DWRITE_TEXT_ALIGNMENT_TRAILING);
        else
            ui.Text(f.var.bind ? L"bind variable" : L"substitution: replaced as text", D2D1::RectF(right - 300, top, right, top + 20),
                    Font::Caption, t.textSecondary, DWRITE_TEXT_ALIGNMENT_TRAILING);
        const Rect row = D2D1::RectF(rows.left, top + 22, right, top + 22 + 32);
        Rect box = row;
        if (f.var.bind) {
            static const std::wstring_view types[] = {L"Text", L"Number", L"Date", L"NULL"};
            const Rect sr = D2D1::RectF(row.right - 4 * 72.0f, row.top, row.right, row.bottom);
            const int sel = static_cast<int>(f.type);
            const int now = ui.Segmented(MakeId("vars.type", reinterpret_cast<uint64_t>(&f)), sr, types, sel);
            if (now != sel) {
                f.type = static_cast<Type>(now);
                f.error.clear();
                if (f.type != Type::Null) ui.ClaimFocus(MakeId("vars.value", reinterpret_cast<uint64_t>(&f)));
            }
            box.right = sr.left - 8;
        }
        if (f.type == Type::Null) {
            ui.FillRound(box, 4, WithAlpha(t.text, 0.03f));
            ui.Text(L"NULL", Inflate(box, -10, 0), Font::Body, t.textSecondary);
        } else {
            const wchar_t* hint = !f.var.bind            ? L"the text to put in its place"
                                  : f.type == Type::Number ? L"a number: 42, -1.5, 2e3"
                                  : f.type == Type::Date   ? L"YYYY-MM-DD, or YYYY-MM-DD HH:MI[:SS]"
                                                           : L"text, as it is: no quotes needed";
            const std::wstring before = f.text;
            ui.TextBox(MakeId("vars.value", reinterpret_cast<uint64_t>(&f)), box, f.text, f.state, hint);
            if (f.text != before) f.error.clear();
        }
    }
    ui.PopClip();
    if (content > RectHeight(rows))
        ui.ScrollBar(MakeId("vars.scroll"), D2D1::RectF(rows.right - 12, rows.top, rows.right, rows.bottom), v.scroll, content,
                     RectHeight(rows));

    const float by = d.bottom - footerH + 24;
    const std::wstring_view go = v.explain ? L"Explain" : L"Run";
    if (ui.Button(MakeId("vars.run"), MakeRect(d.left + 24, by, 110, 32), go, 0, ButtonStyle::Accent))
        Defer([this] { FinishVariablesDialog(); });
    if (ui.Button(MakeId("vars.cancel"), MakeRect(d.right - 24 - 110, by, 110, 32), L"Cancel")) {
        v.open = false;
        ui.focus = 0;
    }
}
