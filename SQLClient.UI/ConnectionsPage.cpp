// The Connections page (issue #74): the saved connections on the left and the chosen one's form
// on the right. It was the connect dialog (issue #5) beside a page of connection cards; the form
// outgrew a dialog, and the two became one page. Everything that used to open the dialog - the
// title bar's pill, the panel's +, a page's Connect button, the app's start - opens this page.
//
// Since issue #23 a connection logs in to an instance - a server or SQLite file kept on the
// Instances page with its git folder - picked here from a dropdown. Since issue #116 that is
// the only way: the form has no host, port, service, file or engine of its own (they were typed
// in place for a new instance, which put server details on two forms), and New instance...
// opens the Instances tab, which comes back here with the new one picked.

#include <algorithm>
#include <cmath>
#include <thread>

#include "App.h"
#include "FileLog.h"
#include "Instances.h"
#include "Mcp.h"
#include "ShellOps.h"
#include "Text.h"

namespace {

const Id kName = MakeId("cd.name"), kUser = MakeId("cd.user"), kPassword = MakeId("cd.password"), kSchema = MakeId("cd.schema");

constexpr float kFooterH = 72, kTitleH = 64;

void Label(Ui& ui, const Theme& t, std::wstring_view text, float x, float y, float w) {
    ui.Text(text, D2D1::RectF(x, y, x + w, y + 20), Font::Caption, t.textSecondary);
}

// A chip: a pill with an optional colour dot, selectable, optionally disabled.
bool Chip(Ui& ui, const Theme& t, Id id, const Rect& r, std::wstring_view label, bool selected, bool enabled,
          const Color* dot = nullptr) {
    bool hov = false, pr = false;
    const bool clicked = enabled && ui.Behavior(id, r, &hov, &pr);
    const Color fill = selected ? WithAlpha(t.accent, t.dark ? 0.22f : 0.12f) : pr ? t.controlPressed : hov ? t.controlHover : t.control;
    ui.FillRound(r, 15, fill);
    ui.StrokeRound(Inflate(r, -0.5f, -0.5f), 14.5f, selected ? t.accent : t.controlStroke, selected ? 1.5f : 1.0f);
    float x = r.left + 14;
    if (dot) {
        ui.FillCircle(x + 4, (r.top + r.bottom) / 2, 4.5f, *dot);
        x += 16;
    }
    ui.Text(label, D2D1::RectF(x, r.top, r.right - 10, r.bottom), selected ? Font::BodyStrong : Font::Body,
            enabled ? t.text : t.textDisabled);
    return clicked;
}

// A field that opens a list when clicked: the instance picker.
bool DropdownField(Ui& ui, const Theme& t, Id id, const Rect& r, std::wstring_view label, bool placeholder) {
    bool hov = false, pr = false;
    const bool clicked = ui.Behavior(id, r, &hov, &pr);
    ui.FillRound(r, 4, pr ? t.controlPressed : hov ? t.controlHover : t.control);
    ui.StrokeRound(Inflate(r, -0.5f, -0.5f), 3.5f, t.controlStroke);
    ui.Text(label, D2D1::RectF(r.left + 12, r.top, r.right - 32, r.bottom), Font::Body, placeholder ? t.textSecondary : t.text);
    ui.Glyph(L'\uE70D', MakeRect(r.right - 28, r.top, 20, RectHeight(r)), t.textSecondary, Font::IconSmall);
    return clicked;
}

float ChipWidth(Ui& ui, std::wstring_view label, bool dot) {
    return std::ceil(ui.Measure(label, Font::BodyStrong) + 28 + (dot ? 16 : 0));
}

}  // namespace

// -------------------------------------------------------------------------------------------
// The connection editor

void ConnectionEditor::Open(const std::wstring& selectId, bool asNew) {
    app_.ReloadProfiles();
    started_ = true;
    formScroll_ = 0;
    error_.clear();
    testMessage_.clear();
    testing_ = false;
    const int index = app_.FindProfile(selectId);
    // "New connection" used to land on the last-used saved connection, so what you typed
    // edited that one instead of making another. It now starts on a blank form.
    if (asNew)
        NewProfile(sqc::EngineKind::MySql);
    else if (index >= 0)
        Select(index);
    else if (!app_.profiles.empty())
        Select(0);
    else
        NewProfile(sqc::EngineKind::MySql);
}

void ConnectionEditor::Select(int index) {
    selected_ = index;
    form_ = app_.profiles[index];
    error_.clear();
    testMessage_.clear();
    nameState_ = userState_ = passwordState_ = schemaState_ = {};
}

void ConnectionEditor::NewProfile(sqc::EngineKind engine) {
    selected_ = -1;
    form_ = {};
    form_.engine = engine;
    form_.environment = sqc::Environment::Development;
    form_.createIfMissing = true;
    // The only instance there is needs no choosing.
    if (app_.instances.size() == 1) UseInstance(app_.instances[0].id);
    error_.clear();
    testMessage_.clear();
    nameState_ = userState_ = passwordState_ = schemaState_ = {};
    app_.ui.ClaimFocus(kName);
}

void ConnectionEditor::UseInstance(const std::wstring& id) {
    const int i = app_.FindInstance(id);
    if (i < 0) return;
    form_.instanceId = id;
    form_.engine = app_.instances[i].engine;
    error_.clear();
    testMessage_.clear();
}

void App::ReturnToConnectionWithInstance(const std::wstring& instanceId) {
    Navigate(Page::Connections);
    connections_.UseInstance(instanceId);
}

const sqc::InstanceProfile* ConnectionEditor::FormInstance() const {
    const int i = app_.FindInstance(form_.instanceId);
    return i >= 0 ? &app_.instances[i] : nullptr;
}

sqc::ConnectionProfile ConnectionEditor::FormProfile() const {
    sqc::ConnectionProfile p = form_;
    if (const sqc::InstanceProfile* inst = FormInstance()) sqc::ApplyInstance(p, *inst);
    if (sqc::IsBlank(p.name)) {
        // A name is optional: default to what identifies the server, as Workbench does.
        p.name = p.engine == sqc::EngineKind::Sqlite ? shell::FileName(p.file) : (p.user.empty() ? p.host : p.user + L"@" + p.host);
    }
    p.name = std::wstring(sqc::TrimView(p.name));
    p.host = std::wstring(sqc::TrimView(p.host));
    p.schema = std::wstring(sqc::TrimView(p.schema));
    p.service = std::wstring(sqc::TrimView(p.service));
    p.file = std::wstring(sqc::TrimView(p.file));
    if (p.file.size() >= 2 && p.file.front() == L'"' && p.file.back() == L'"') p.file = p.file.substr(1, p.file.size() - 2);
    return p;
}

std::wstring ConnectionEditor::Validate() const {
    const sqc::ConnectionProfile p = FormProfile();
    if (!FormInstance()) return L"Choose the instance it logs in to, or New instance\u2026 to add one.";
    if (p.engine == sqc::EngineKind::Oracle && p.user.empty()) return L"Enter the user name.";
    return {};
}

void ConnectionEditor::Save() {
    error_ = Validate();
    if (!error_.empty()) return;
    sqc::ConnectionProfile p = FormProfile();
    app_.profileStore.Save(p);
    form_ = p;
    app_.ReloadProfiles();
    selected_ = app_.FindProfile(p.id);
    FileLog::Write(L"Saved connection %s", p.name.c_str());
}

void ConnectionEditor::Connect() {
    // Connecting saves too: a profile you connected with is one you will want again (Toad's
    // login history works the same way).
    Save();
    if (!error_.empty()) return;
    // form_ now carries the saved id; its password is what was typed (or, for the built-in
    // profile, what HKLM holds), whether or not it was remembered.
    app_.ConnectTo(FormProfile());
    app_.LeaveConnections();
}

void ConnectionEditor::Test() {
    error_ = Validate();
    if (!error_.empty()) return;
    testing_ = true;
    testOk_ = false;
    testMessage_ = L"Connecting\u2026";
    const int number = ++testNumber_;
    const HWND hwnd = app_.Hwnd();
    // Off the UI thread: a wrong host can take the full connect timeout to fail.
    std::thread([hwnd, number, profile = FormProfile()] {
        auto* result = new sqc::TestResult(sqc::TestConnection(profile));
        if (!PostMessageW(hwnd, WM_APP_TESTED, static_cast<WPARAM>(number), reinterpret_cast<LPARAM>(result))) delete result;
    }).detach();
}

void ConnectionEditor::OnTested(int number, const sqc::TestResult& result) {
    if (number != testNumber_) return;  // an older test, superseded
    testing_ = false;
    testOk_ = result.ok;
    testMessage_ = result.message;
}

void ConnectionEditor::DeleteSelected() {
    if (selected_ < 0) return;
    const std::wstring id = app_.profiles[selected_].id, name = app_.profiles[selected_].name;
    app_.Confirm(L"Delete this connection?", L"\u201C" + name + L"\u201D is removed from the saved connections. "
                                             L"The database itself is not touched.",
                 L"Delete", true, [this, id] {
                     app_.profileStore.Remove(id);
                     app_.ReloadProfiles();
                     if (!app_.profiles.empty())
                         Select(0);
                     else
                         NewProfile(sqc::EngineKind::MySql);
                 });
}

// The instance dropdown: every instance, its engine and address beside its name - picking one
// picks the engine too (issue #116) - then New instance... and Manage instances... (the
// Instances tab, where the server and its git folder are set).
void ConnectionEditor::PickInstance(const Rect& anchor) {
    // Under the field at its width, over the dialog (issue #30: was a native menu at the mouse).
    auto changed = [this] {
        error_.clear();
        testMessage_.clear();
    };
    std::vector<MenuItem> items;
    (void)changed;
    for (const auto& inst : app_.instances) {
        const std::wstring id = inst.id;
        items.push_back({inst.name, std::wstring(sqc::EngineName(inst.engine)) + L"  \u00B7  " + inst.Describe(),
                         inst.id == form_.instanceId, true, [this, id] { UseInstance(id); }});
    }
    if (!items.empty()) items.push_back(MenuItem::Separator());
    // Deferred: run from the menu, its ClaimFocus lands while the menu's input layer is still
    // up, and the Instances form then ignored the next click (Cancel did nothing).
    items.push_back({L"New instance\u2026", {}, false, true, [this] { app_.Defer([this] { StartNewInstance(app_); }); }});
    items.push_back({L"Manage instances\u2026", {}, false, true, [this] {
                         app_.Navigate(Page::Instances);
                     }});
    app_.ShowMenu(std::move(items), &anchor);
}

bool ConnectionEditor::HandleKey(UINT key) {
    Ui& ui = app_.ui;
    switch (key) {
        case VK_ESCAPE:
            // Cancel: back where it was opened from, the edits dropped (as the dialog did).
            Forget();
            app_.LeaveConnections();
            return true;
        case VK_RETURN:
            Connect();
            return true;
        case VK_TAB: {
            // The order the form lays them out in (PaintForm).
            std::vector<std::pair<Id, TextBoxState*>> order = {{kName, &nameState_}};
            if (form_.engine != sqc::EngineKind::Sqlite)
                order.insert(order.end(), {{kUser, &userState_}, {kPassword, &passwordState_}, {kSchema, &schemaState_}});
            int at = -1;
            for (size_t i = 0; i < order.size(); ++i)
                if (ui.focus == order[i].first) at = static_cast<int>(i);
            const int n = static_cast<int>(order.size());
            const int next = at < 0 ? 0 : (at + (ui.in.shift ? n - 1 : 1)) % n;
            ui.ClaimFocus(order[next].first);
            // Select the whole field, as Windows does when tabbing into a text box.
            order[next].second->anchor = 0;
            order[next].second->caret = 100000;
            order[next].second->lastEdit = app_.Now();
            return true;
        }
    }
    return false;
}

void ConnectionEditor::Paint(const Rect& c) {
    Ui& ui = app_.ui;
    const Command commands[] = {{MakeId("conn.new"), L"New connection", L'\uE710', true, ButtonStyle::Accent}};
    int clicked = -1;
    const size_t n = app_.profiles.size();
    const std::wstring caption = std::to_wstring(n) + (n == 1 ? L" saved connection" : L" saved connections") +
                                 L"  \u00B7  saved for your Windows account; passwords encrypted with DPAPI";
    const float top = PageHeader(app_, c, {}, caption, commands, &clicked);
    PaintConnectionTabs(app_, c);
    if (clicked == 0) NewProfile(sqc::EngineKind::MySql);

    // The list is read by index, and profiles reload under it (a delete, a connect saving the
    // last-used one): find the one on the form again by id, every frame.
    if (!form_.id.empty()) {
        selected_ = app_.FindProfile(form_.id);
        if (selected_ < 0) {
            if (!app_.profiles.empty())
                Select(0);
            else
                NewProfile(sqc::EngineKind::MySql);
        }
    }

    const Rect body = D2D1::RectF(c.left + 28, top, c.right - 28, c.bottom - 20);
    // As the Instances page lays it out: the list a third of the width, the form beside it.
    const float listW = std::min(360.0f, std::max(240.0f, RectWidth(body) * 0.32f));
    PaintList(D2D1::RectF(body.left, body.top, body.left + listW, body.bottom));
    // Issue #112: the form takes the rest of the page; its groups flow in two columns when wide.
    PaintForm(D2D1::RectF(body.left + listW + 20, body.top, body.right, body.bottom));
    (void)ui;
}

void ConnectionEditor::PaintList(const Rect& r) {
    Ui& ui = app_.ui;
    const Theme& t = app_.theme;
    const float itemH = 64;
    const float contentH = (app_.profiles.size() + (selected_ < 0 ? 1 : 0)) * itemH;
    if (ui.Hovered(MakeId("cd.list"), r)) listScroll_ -= ui.in.wheel * itemH;
    listScroll_ = std::clamp(listScroll_, 0.0f, std::max(0.0f, contentH - RectHeight(r)));
    ui.PushClip(r);
    // Rows scrolled out of the list must not take a click meant for what is drawn there.
    const float mx = ui.in.mouseX, my = ui.in.mouseY;
    if (!Contains(r, mx, my)) ui.in.mouseX = ui.in.mouseY = -10000;
    float y = r.top - listScroll_;
    auto item = [&](int index, const std::wstring& name, const std::wstring& detail, sqc::Environment env, const std::wstring& id) {
        const Rect ir = D2D1::RectF(r.left, y, r.right, y + itemH - 6);
        bool hov = false, pr = false;
        if (ui.Behavior(MakeId("cd.item", static_cast<uint64_t>(index + 1)), ir, &hov, &pr) && index >= 0) Select(index);
        // A double-click connects, as it does in Toad's login list. Selecting has already put
        // the profile on the form, so Connect saves and connects exactly what is shown.
        if (hov && index >= 0 && ui.in.doubleClick) app_.Defer([this] { Connect(); });
        const bool on = index == selected_;
        ui.FillRound(ir, 6, on ? t.navSelected : hov ? (pr ? t.subtlePressed : t.subtleHover) : t.card);
        ui.StrokeRound(Inflate(ir, -0.5f, -0.5f), 6, on ? t.accent : t.cardStroke, on ? 1.5f : 1.0f);
        ui.FillRound(D2D1::RectF(ir.left, ir.top + 12, ir.left + 4, ir.bottom - 12), 2, t.EnvironmentColor(env));
        // The page used to show what is open on its cards; the list keeps that.
        const Workspace* open = id.empty() ? nullptr : app_.FindWorkspace(id);
        const std::wstring state = !open ? L"" : open->connecting ? L"  \u00B7  connecting\u2026" : open->connected ? L"  \u00B7  connected" : L"";
        ui.Text(name + state, D2D1::RectF(ir.left + 16, ir.top + 9, ir.right - 10, ir.top + 31), Font::BodyStrong, t.text);
        ui.Text(detail, D2D1::RectF(ir.left + 16, ir.top + 31, ir.right - 10, ir.top + 50), Font::Caption, t.textSecondary);
        y += itemH;
    };
    for (size_t i = 0; i < app_.profiles.size(); ++i) {
        const auto& p = app_.profiles[i];
        item(static_cast<int>(i), p.name, std::wstring(sqc::EngineName(p.engine)) + L"  \u00B7  " + p.Describe(), p.environment, p.id);
    }
    if (selected_ < 0) item(-1, form_.name.empty() ? L"New connection" : form_.name, L"Not saved yet", form_.environment, {});
    ui.in.mouseX = mx;
    ui.in.mouseY = my;
    ui.PopClip();
}

void ConnectionEditor::PaintForm(const Rect& r) {
    Ui& ui = app_.ui;
    const Theme& t = app_.theme;
    ui.FillRound(r, 6, t.card);
    ui.StrokeRound(Inflate(r, -0.5f, -0.5f), 6, t.cardStroke);
    const float x = r.left + 28, w = RectWidth(r) - 56;

    // Title row: what is on the form, and the actions on that saved connection - Delete here
    // rather than in the footer, away from Connect, and Disconnect when it is open.
    const float ty = r.top + 18;
    float bx = r.right - 20;
    if (selected_ >= 0) {
        const float dw = ui.ButtonWidth(L"Delete", L'\uE74D');
        bx -= dw;
        if (ui.Button(MakeId("cd.delete"), MakeRect(bx, ty, dw, 32), L"Delete", L'\uE74D', ButtonStyle::Subtle)) DeleteSelected();
        bx -= 8;
        if (Workspace* open = app_.FindWorkspace(form_.id); open && (open->connected || open->connecting)) {
            const float cw = ui.ButtonWidth(L"Disconnect", L'\uE8CD');
            bx -= cw;
            if (ui.Button(MakeId("cd.disconnect"), MakeRect(bx, ty, cw, 32), L"Disconnect", L'\uE8CD'))
                // Deferred, not mid-frame: it removes the workspace the page may still be reading.
                app_.Defer([this, id = form_.id] {
                    if (Workspace* w = app_.FindWorkspace(id)) app_.DisconnectWorkspace(*w);
                });
            bx -= 8;
        }
    }
    ui.Text(selected_ < 0 ? L"New connection" : app_.profiles[selected_].name, D2D1::RectF(x, ty, bx - 12, ty + 32), Font::Subtitle, t.text);

    // The fields scroll between the title and the footer when the window is too short for them
    // (a new Oracle instance with the assistant row is about 640 high).
    const float errorH = error_.empty() ? 0.0f : 30.0f;
    const Rect fields = D2D1::RectF(r.left + 1, r.top + kTitleH, r.right - 1, r.bottom - kFooterH - errorH);
    if (ui.Hovered(MakeId("cd.form"), fields)) formScroll_ -= ui.in.wheel * 48;
    // Clamped before drawing too, with the height the last frame measured (issue #66).
    formScroll_ = std::clamp(formScroll_, 0.0f, std::max(0.0f, formContentH_ - RectHeight(fields)));
    ui.PushClip(fields);
    const float mx = ui.in.mouseX, my = ui.in.mouseY;
    if (!Contains(fields, mx, my)) ui.in.mouseX = ui.in.mouseY = -10000;
    const float end = PaintFields(x, fields.top + 4 - formScroll_, w);
    ui.in.mouseX = mx;
    ui.in.mouseY = my;
    ui.PopClip();
    formContentH_ = end + formScroll_ - fields.top + 12;
    formScroll_ = std::clamp(formScroll_, 0.0f, std::max(0.0f, formContentH_ - RectHeight(fields)));
    if (formContentH_ > RectHeight(fields) + 1) {  // a thin bar says there is more
        const float track = RectHeight(fields) - 8, thumb = std::max(24.0f, track * RectHeight(fields) / formContentH_);
        const float at = (track - thumb) * formScroll_ / std::max(1.0f, formContentH_ - RectHeight(fields));
        ui.FillRound(MakeRect(r.right - 8, fields.top + 4 + at, 3, thumb), 1.5f, t.textTertiary);
    }

    ui.Line(r.left + 1, r.bottom - kFooterH, r.right - 1, r.bottom - kFooterH, t.divider);
    if (!error_.empty())
        ui.Text(error_, D2D1::RectF(x, r.bottom - kFooterH - 30, x + w, r.bottom - kFooterH - 6), Font::Body, t.danger);
    PaintFooter(x, r);
}

float ConnectionEditor::PaintFields(float x, float y, float w) {
    Ui& ui = app_.ui;
    const Theme& t = app_.theme;
    const bool oracle = form_.engine == sqc::EngineKind::Oracle, sqlite = form_.engine == sqc::EngineKind::Sqlite,
               mssql = form_.engine == sqc::EngineKind::SqlServer;
    // Issue #112: each group is a sub-card, two to a row when the form is wide enough. card()
    // moves x, y and w into the next card; flow.End(y) closes it.
    CardFlow flow(app_, MakeId("cd.cards"), x, y, w);
    float half = 0;
    auto card = [&] {
        flow.Begin(x, y, w);
        half = std::floor((w - 16) / 2);
    };
    // Issue #81: the fields in titled groups - what the connection is, where the server is, who
    // signs in, how the line is secured, what the assistant may do - instead of one long run.
    // Each label is short; what a group is for is said once, beside its title. A group whose
    // fields don't apply to the engine is left out rather than shown empty.

    // Identity: the name, the engine, and how careful to be with it.
    card();
    y = FormGroup(app_, L"Identity", L"what it is called, and how careful to be", x, y, w);
    Label(ui, t, L"Connection name", x, y, w);
    y += 22;
    ui.TextBox(kName, MakeRect(x, y, std::min(w, 460.0f), 32), form_.name, nameState_, L"e.g. Accounts \u2014 production");
    y += 44;

    Label(ui, t, L"Environment  \u00B7  colours the connection everywhere; Production asks before changes", x, y, w);
    y += 22;
    {
        float cx = x;
        for (int e = 0; e < 4; ++e) {
            const auto env = static_cast<sqc::Environment>(e);
            const Color dot = t.EnvironmentColor(env);
            const float cw = ChipWidth(ui, EnvironmentName(env), true);
            if (cx > x && cx + cw > x + w) {
                cx = x;
                y += 38;
            }
            if (Chip(ui, t, MakeId("cd.env", e), MakeRect(cx, y, cw, 30), EnvironmentName(env), form_.environment == env, true, &dot))
                form_.environment = env;
            cx += cw + 8;
        }
    }
    y += 44;
    flow.End(y);

    // Server: the instance (issue #23), and with it the engine (issue #116). Its address and git
    // folder are the instance's, set on the Instances tab, so a second login to the same server
    // does not need them again; the line beside the picker says what they are.
    card();
    y = FormGroup(app_, L"Server", L"the instance it logs in to; shared by every connection to it", x, y, w);
    Label(ui, t, L"Instance", x, y, w);
    y += 22;
    {
        const sqc::InstanceProfile* inst = FormInstance();
        const float dw = std::min(w, 340.0f);
        const Rect dr = MakeRect(x, y, dw, 32);
        if (DropdownField(ui, t, MakeId("cd.instance"), dr, inst ? inst->name : std::wstring(L"Choose an instance"), !inst))
            app_.Defer([this, dr] { PickInstance(dr); });
        const Rect wr = D2D1::RectF(x + dw + 12, y, x + w, y + 32);
        const std::wstring where =
            inst ? std::wstring(sqc::EngineName(inst->engine)) + L"  \u00B7  " + inst->Describe() + L"  \u00B7  " +
                       (inst->gitFolder.empty() ? std::wstring(L"no git folder") : L"git: " + inst->gitFolder)
                 : std::wstring(L"New instance\u2026 in the list adds a server or SQLite file");
        ui.Text(where, wr, Font::Caption, t.textSecondary);
        if (inst && ui.Hovered(MakeId("cd.instance.tip"), wr)) ui.Tooltip(where);
    }
    y += 44;    if (sqlite) {
        Label(ui, t, L"Create the file if it doesn't exist", x, y, w - 150);
        ui.Toggle(MakeId("cd.create"), MakeRect(x + w - 140, y - 6, 140, 32), form_.createIfMissing);
        y += 30;
    }
    flow.End(y);

    if (!sqlite) {
        // Sign-in: who, the password and whether it is kept, and where queries start.
        card();
        y = FormGroup(app_, L"Sign-in", L"who to log in as", x, y, w);
        Label(ui, t,
              oracle  ? L"User name  \u00B7  \u201Csys as sysdba\u201D for an admin login, \u201C/\u201D for a wallet or OS login"
              : mssql ? L"User name  \u00B7  empty for Windows sign-in"
                      : L"User name",
              x, y, half);
        Label(ui, t, L"Password", x + half + 16, y, half);
        y += 22;
        ui.TextBox(kUser, MakeRect(x, y, half, 32), form_.user, userState_, L"");
        ui.TextBox(kPassword, MakeRect(x + half + 16, y, half, 32), form_.password, passwordState_,
                   form_.savePassword ? L"" : L"asked for each time", 0, true);
        y += 44;
        Label(ui, t, L"Remember password  \u00B7  encrypted for your Windows account (DPAPI)", x, y, w - 150);
        ui.Toggle(MakeId("cd.remember"), MakeRect(x + w - 140, y - 6, 140, 32), form_.savePassword);
        y += 34;
        // SQL Server (issue #115): the field picks the database; its schemas are browsed within it.
        Label(ui, t, mssql ? L"Database  \u00B7  optional" : L"Default schema  \u00B7  optional", x, y, half);
        y += 22;
        ui.TextBox(kSchema, MakeRect(x, y, half, 32), form_.schema, schemaState_,
                   oracle ? L"the user's own" : mssql ? L"the login's default" : L"none");
        y += 44;
        flow.End(y);

        // Security: MySQL's TLS. Oracle's comes from its client configuration (sqlnet.ora), so
        // there is nothing to set here and the group isn't shown.
        if (!oracle) {
            card();
            y = FormGroup(app_, L"Security", L"encryption between this computer and the server", x, y, w);
            Label(ui, t, L"Encryption (TLS)", x, y, w);
            y += 22;
            const std::wstring_view ssl[] = {L"Off", L"Preferred", L"Required"};
            const Rect sr = MakeRect(x, y, std::min(w, 360.0f), 32);
            form_.ssl = static_cast<sqc::SslMode>(ui.Segmented(MakeId("cd.ssl"), sr, ssl, static_cast<int>(form_.ssl)));
            if (ui.Hovered(MakeId("cd.ssl.tip"), sr))
                ui.Tooltip(mssql ? L"Preferred encrypts without checking the server's certificate; Required checks it too"
                                 : L"Preferred encrypts when the server supports it; Required refuses to connect otherwise");
            y += 44;
            flow.End(y);
        }
    }

    // What the Claude assistant may read here (issue #15). Until it is chosen, it follows the
    // environment: Off for Production and the built-in profile, Schema only otherwise.
    if (app_.AssistantAvailable()) {
        card();
        y = FormGroup(app_, L"Claude assistant", L"what it may read or change on this connection; nothing is sent when Off",
                      x, y, w);
        // Issue #70: no Full access on Production. The fourth choice isn't offered there, and
        // EffectiveAccess reads a stored one as Schema and data.
        const bool production = form_.environment == sqc::Environment::Production;
        const std::wstring_view levels[] = {L"Off", L"Schema only", L"Schema and data", L"Full access"};
        const int current = static_cast<int>(sqc::assistant::EffectiveAccess(form_));
        const Rect sr = MakeRect(x, y, std::min(w, production ? 380.0f : 540.0f), 32);
        const int chosen = ui.Segmented(MakeId("cd.assistant"), sr, std::span(levels, production ? 3 : 4), current);
        if (chosen != current) form_.assistantAccess = chosen;
        if (production)
            ui.Text(L"Never changes Production", D2D1::RectF(sr.right + 12, sr.top, x + w, sr.bottom), Font::Caption, t.textSecondary);
        if (ui.Hovered(MakeId("cd.assistant.tip"), sr))
            ui.Tooltip(L"Schema only: names, columns, DDL and plans. Schema and data: also read-only queries, up to 50 rows. "
                       L"Full access: it may also change data and structure, as far as the chat's mode allows; "
                       L"never on Production.");
        y += 38;
        flow.End(y);
    }

    // Issue #98: other AI agents (Claude Code and the like) through the MCP server. Not tied to
    // the Claude key above - an agent brings its own model - but bounded by the same access
    // level, capped at Schema and data.
    card();
    y = FormGroup(app_, L"Other AI agents (MCP)", L"let an AI agent on this computer read this connection", x, y, w);
    {
        const sqc::assistant::Access level = sqc::mcp::Cap(sqc::assistant::EffectiveAccess(form_));
        const wchar_t* what = level == sqc::assistant::Access::Off ? L"nothing while the Claude assistant access is Off"
                              : level == sqc::assistant::Access::SchemaOnly
                                  ? L"read only: schema, DDL and plans, as the assistant access allows"
                                  : L"read only: schema and up to 50 rows a query; never changes anything";
        Label(ui, t, form_.mcp ? what : L"Off: no agent can see this connection", x, y, w - 150);
        const Rect tr = MakeRect(x + w - 140, y - 6, 140, 32);
        ui.Toggle(MakeId("cd.mcp"), tr, form_.mcp);
        if (ui.Hovered(MakeId("cd.mcp.tip"), tr))
            ui.Tooltip(L"An agent started on this computer as you runs \u201CSQLClient.UI.exe --mcp\u201D and asks this app, "
                       L"while it is open. Every call is listed in History.");
        y += 34;
    }
    flow.End(y);
    return flow.Bottom();
}

void ConnectionEditor::PaintFooter(float x, const Rect& r) {
    Ui& ui = app_.ui;
    const Theme& t = app_.theme;
    // Test connection + its result on the left; Cancel, Save, Connect on the right.
    const float fy = r.bottom - kFooterH + 20;
    const float cw = 96, sw = 96, kw = 112;
    const float right = r.right - 24;
    // Issue #81: in a narrow window the test button gives up its words, not its place under Cancel.
    const bool roomy = x + ui.ButtonWidth(L"Test connection", L'\uE9D9') + 12 <= right - kw - sw - cw - 16;
    const float tw = roomy ? ui.ButtonWidth(L"Test connection", L'\uE9D9') : 40.0f;
    const Rect testRect = MakeRect(x, fy, tw, 32);
    if (ui.Button(MakeId("cd.test"), testRect, roomy ? L"Test connection" : L"", L'\uE9D9', ButtonStyle::Standard, !testing_)) Test();
    if (!roomy && ui.Hovered(MakeId("cd.test.tip"), testRect)) ui.Tooltip(L"Test connection");
    if (!testMessage_.empty()) {
        float mx = x + tw + 14;
        if (testing_) {
            ui.ProgressRing(mx + 7, fy + 16, 6, t.accent);
            mx += 22;
        } else {
            ui.Glyph(testOk_ ? L'\uE930' : L'\uEA39', MakeRect(mx, fy + 6, 20, 20), testOk_ ? t.success : t.danger);
            mx += 26;
        }
        const Rect tr = D2D1::RectF(mx, fy, right - cw - sw - kw - 24, fy + 32);
        ui.Text(testMessage_, tr, Font::Caption, testOk_ || testing_ ? t.textSecondary : t.danger);
        if (ui.Hovered(MakeId("cd.testmsg"), tr)) ui.Tooltip(testMessage_);
    }
    if (ui.Button(MakeId("cd.cancel"), MakeRect(right - kw - sw - cw - 16, fy, cw, 32), L"Cancel"))
        app_.Defer([this] {
            Forget();
            app_.LeaveConnections();
        });
    if (ui.Button(MakeId("cd.save"), MakeRect(right - kw - sw - 8, fy, sw, 32), L"Save")) Save();
    if (ui.Button(MakeId("cd.connect"), MakeRect(right - kw, fy, kw, 32), L"Connect", 0, ButtonStyle::Accent)) Connect();
}
