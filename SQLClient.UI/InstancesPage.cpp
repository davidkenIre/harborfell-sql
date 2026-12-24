// The Instances page (issue #23): the database servers (and SQLite files) that connections log
// in to, and where each one's code is kept in git. The git folder lives here, not on each
// connection, because it belongs to the server: two logins to the same database share one
// folder of code, and setting it once covers both.
//
// A list on the left, the selected instance's form on the right. The engine can only be
// chosen for a new instance - its connections were set up for that engine - and an instance
// still used by a connection cannot be deleted.
//
// Oracle (issue #140): the service field takes a tnsnames.ora alias when the host is empty.
// TNS alias... lists the aliases the client's tnsnames.ora has, and the line under the field
// says what the alias resolves to; Import from tnsnames.ora adds an instance for each alias not
// already here. The file is read when the picker opens or an Oracle instance is opened, not each
// frame, and only ever read: the app never writes it.

#include <algorithm>
#include <cmath>

#include "App.h"
#include "FileLog.h"
#include "Instances.h"
#include "ShellOps.h"
#include "Text.h"
#include "TnsNames.h"

namespace {

const Id kName = MakeId("inst.name"), kHost = MakeId("inst.host"), kPort = MakeId("inst.port"),
         kService = MakeId("inst.service"), kFile = MakeId("inst.file"), kGit = MakeId("inst.git"),
         kSshHost = MakeId("inst.ssh.host"), kSshPort = MakeId("inst.ssh.port"), kSshUser = MakeId("inst.ssh.user"),
         kSshKey = MakeId("inst.ssh.key"), kSshSecret = MakeId("inst.ssh.secret");

// The form, kept between frames. selectedId empty with editing = a new, unsaved instance.
struct InstanceForm {
    bool editing = false;
    std::wstring selectedId;
    sqc::InstanceProfile form;
    std::wstring port;
    std::wstring error, saved;  // the last Save's problem, or what it did
    TextBoxState name, host, portState, service, file, git;
    float listScroll = 0;
    // Issue #94: the SSH tunnel, and the form's scroll now that it can outgrow the window.
    bool sshOn = false;
    std::wstring sshPort;
    TextBoxState sshHost, sshPortState, sshUser, sshKey, sshSecret;
    float formScroll = 0;
    // Issue #116: opened by a connection's "New instance...": saving or cancelling goes back to
    // that connection, with the new instance picked.
    bool forConnection = false;
    // Issue #140: tnsnames.ora as last read, for the alias line under the service field.
    bool tnsRead = false;
    sqc::TnsNames tns;
};
InstanceForm g;

void ReadTns() {
    g.tns = sqc::LoadTnsNames();
    g.tnsRead = true;
}

// An instance for each alias the client's tnsnames.ora has and no instance here already
// connects to (issue #140). Named after the alias, which is what people call the database.
void ImportTns(App& app) {
    ReadTns();
    if (g.tns.file.empty()) {
        std::wstring where;
        for (const auto& l : g.tns.looked) where += L"\n  " + l;
        app.ShowMessage(L"No tnsnames.ora found",
                        L"The Oracle client's tnsnames.ora wasn't in any of the places the client looks" +
                            (where.empty() ? std::wstring(L": no TNS_ADMIN, Oracle home or Oracle Client was found.") : L":" + where) +
                            L"\n\nSet TNS_ADMIN to the folder that has it, then restart Harborfell SQL.");
        return;
    }
    std::vector<sqc::InstanceProfile> adding;
    std::wstring names;
    for (const auto& e : g.tns.entries) {
        bool have = false;
        for (const auto& i : app.instances)
            if (i.engine == sqc::EngineKind::Oracle && sqc::TrimView(i.host).empty() && sqc::EqualsNoCase(sqc::TrimView(i.service), e.alias))
                have = true;
        for (const auto& i : adding)
            if (sqc::EqualsNoCase(i.service, e.alias)) have = true;
        if (have) continue;
        sqc::InstanceProfile p;
        p.engine = sqc::EngineKind::Oracle;
        p.port = sqc::DefaultPort(p.engine);
        p.service = e.alias;
        // The store makes a name up when this one is taken by an instance of another kind.
        p.name = sqc::InstanceNameTaken(e.alias, app.instances, L"") ? L"" : e.alias;
        adding.push_back(std::move(p));
        if (adding.size() <= 12) names += L"\n  " + e.alias + L"  \u00B7  " + sqc::tns::Summary(e);
    }
    if (adding.size() > 12) names += L"\n  \u2026 and " + std::to_wstring(adding.size() - 12) + L" more";
    if (adding.empty()) {
        app.ShowMessage(L"Nothing to import", L"Every alias in " + g.tns.file + L" already has an instance.");
        return;
    }
    const size_t n = adding.size();
    app.Confirm(L"Import from tnsnames.ora?",
                L"Adds " + std::to_wstring(n) + (n == 1 ? L" instance" : L" instances") + L" from " + g.tns.file + L":" + names +
                    L"\n\nEach connects through its alias, so the client keeps resolving it: a change to tnsnames.ora applies "
                    L"without editing the instance. Aliases that already have an instance are left out.",
                L"Import", false, [&app, adding] {
                    for (auto p : adding) app.profileStore.SaveInstance(p);
                    app.ReloadProfiles();
                    FileLog::Write(L"Imported %zu instance(s) from tnsnames.ora", adding.size());
                });
}

void Edit(const sqc::InstanceProfile& p) {
    g.editing = true;
    g.selectedId = p.id;
    g.form = p;
    g.port = std::to_wstring(p.port);
    g.error.clear();
    g.saved.clear();
    g.name = g.host = g.portState = g.service = g.file = g.git = {};
    g.sshOn = p.ssh.On();
    g.sshPort = std::to_wstring(p.ssh.port);
    g.sshHost = g.sshPortState = g.sshUser = g.sshKey = g.sshSecret = {};
    g.formScroll = 0;
    g.tnsRead = false;  // read again for this instance, so an edited file shows
}

void EditNew(App& app) {
    sqc::InstanceProfile p;
    p.engine = sqc::EngineKind::Oracle;
    p.port = sqc::DefaultPort(p.engine);
    Edit(p);
    app.ui.ClaimFocus(kName);
}

std::wstring Unquoted(std::wstring s) {
    s = std::wstring(sqc::TrimView(s));
    if (s.size() >= 2 && s.front() == L'"' && s.back() == L'"') s = s.substr(1, s.size() - 2);
    return s;
}

int UsedBy(const App& app, const std::wstring& id, std::wstring* names = nullptr) {
    int n = 0;
    for (const auto& p : app.profiles)
        if (!id.empty() && p.instanceId == id) {
            if (names) *names += (n ? L", " : L"") + p.name;
            ++n;
        }
    return n;
}

void Save(App& app) {
    sqc::InstanceProfile p = g.form;
    p.name = std::wstring(sqc::TrimView(p.name));
    p.host = std::wstring(sqc::TrimView(p.host));
    p.service = std::wstring(sqc::TrimView(p.service));
    p.file = Unquoted(p.file);
    p.gitFolder = Unquoted(p.gitFolder);
    while (p.gitFolder.size() > 3 && (p.gitFolder.back() == L'\\' || p.gitFolder.back() == L'/')) p.gitFolder.pop_back();
    p.port = _wtoi(g.port.c_str());
    if (p.engine == sqc::EngineKind::Sqlite) {
        if (p.file.empty()) return void(g.error = L"Choose the database file.");
    } else {
        if (p.engine == sqc::EngineKind::Oracle && p.host.empty() && p.service.empty())
            return void(g.error = L"Enter the host and service name, or a TNS alias as the service.");
        if ((p.engine == sqc::EngineKind::MySql || p.engine == sqc::EngineKind::SqlServer) && p.host.empty())
            return void(g.error = L"Enter the server's host name or address.");
        if (!p.host.empty() && (p.port < 1 || p.port > 65535)) return void(g.error = L"The port must be a number from 1 to 65535.");
    }
    // Issue #94: the tunnel, checked here so a mistake shows now rather than at the next connect.
    if (p.engine != sqc::EngineKind::Sqlite && g.sshOn) {
        p.ssh.host = std::wstring(sqc::TrimView(p.ssh.host));
        p.ssh.user = std::wstring(sqc::TrimView(p.ssh.user));
        p.ssh.keyFile = Unquoted(p.ssh.keyFile);
        p.ssh.port = _wtoi(g.sshPort.c_str());
        if (p.ssh.host.empty()) return void(g.error = L"Enter the SSH server, or turn the tunnel off.");
        if (p.ssh.port < 1 || p.ssh.port > 65535) return void(g.error = L"The SSH port must be a number from 1 to 65535.");
        if (p.ssh.user.empty()) return void(g.error = L"Enter the SSH user name.");
        if (p.ssh.auth == sqc::SshAuth::Key && p.ssh.keyFile.empty()) return void(g.error = L"Choose the SSH key file.");
        // A TNS alias can go through: its host and port are looked up at connect (issue #140).
        const bool alias = p.engine == sqc::EngineKind::Oracle && !p.service.empty() && p.service.find(L'(') == std::wstring::npos;
        if (p.host.empty() && !alias)
            return void(g.error = L"Through SSH, enter the database's host as the SSH server sees it (127.0.0.1 if it runs there).");
        if (p.ssh.auth == sqc::SshAuth::Agent) p.ssh.secret.clear();
        if (p.ssh.auth != sqc::SshAuth::Key) p.ssh.keyFile.clear();
    } else {
        p.ssh = {};
    }
    // Issue #116: names are unique, so the connection's dropdown never shows two the same. An
    // empty one is made by the store: host | engine | port, made unique there.
    if (!p.name.empty() && sqc::InstanceNameTaken(p.name, app.instances, p.id))
        return void(g.error = L"Another instance is already called \u201C" + p.name + L"\u201D. Give this one another name.");
    // One instance per server: a second would split its connections across two git folders.
    for (const auto& other : app.instances)
        if (other.id != p.id && sqc::InstanceKey(other) == sqc::InstanceKey(p))
            return void(g.error = L"\u201C" + other.name + L"\u201D is already this server. Edit that one instead.");
    const bool isNew = p.id.empty();
    app.profileStore.SaveInstance(p);  // also rewrites its connections' copies
    app.ReloadProfiles();              // so open connections pick up a new git folder at once
    FileLog::Write(L"%s instance %s (%s), git folder %s", isNew ? L"Added" : L"Saved", p.name.c_str(), p.Describe().c_str(),
                   p.gitFolder.empty() ? L"(none)" : p.gitFolder.c_str());
    Edit(p);
    g.saved = isNew ? L"Added." : L"Saved. Open connections use a new host or port the next time they connect.";
    if (isNew && g.forConnection) {
        g.forConnection = false;
        app.ReturnToConnectionWithInstance(p.id);
    }
}

void Delete(App& app) {
    const std::wstring id = g.form.id, name = g.form.name;
    app.Confirm(L"Delete this instance?",
                L"\u201C" + name + L"\u201D is removed from the instances. The database and its git folder are not touched.",
                L"Delete", true, [&app, id] {
                    app.profileStore.RemoveInstance(id);
                    app.ReloadProfiles();
                    g.editing = false;
                    g.selectedId.clear();
                });
}

void Label(Ui& ui, const Theme& t, std::wstring_view text, float x, float y, float w) {
    ui.Text(text, D2D1::RectF(x, y, x + w, y + 20), Font::Caption, t.textSecondary);
}

void PaintList(App& app, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    const float itemH = 72;
    const float contentH = (app.instances.size() + (g.editing && g.selectedId.empty() ? 1 : 0)) * itemH;
    if (ui.Hovered(MakeId("inst.list"), r)) g.listScroll -= ui.in.wheel * itemH;
    g.listScroll = std::clamp(g.listScroll, 0.0f, std::max(0.0f, contentH - RectHeight(r)));
    ui.PushClip(r);
    float y = r.top - g.listScroll;
    auto item = [&](const sqc::InstanceProfile* p, size_t index) {
        const Rect ir = D2D1::RectF(r.left, y, r.right, y + itemH - 6);
        bool hov = false, pr = false;
        const bool on = g.editing && (p ? p->id == g.selectedId : g.selectedId.empty());
        if (ui.Behavior(MakeId("inst.item", index + 1), ir, &hov, &pr) && p) Edit(*p);
        ui.FillRound(ir, 6, on ? t.navSelected : hov ? (pr ? t.subtlePressed : t.subtleHover) : t.card);
        ui.StrokeRound(Inflate(ir, -0.5f, -0.5f), 6, on ? t.accent : t.cardStroke, on ? 1.5f : 1.0f);
        const sqc::InstanceProfile& shown = p ? *p : g.form;
        ui.Glyph(shown.engine == sqc::EngineKind::Sqlite ? L'\uE8B7' : L'\uE839', MakeRect(ir.left + 12, ir.top, 24, itemH - 6), t.text);
        ui.Text(p ? p->name : (g.form.name.empty() ? std::wstring(L"New instance") : g.form.name),
                D2D1::RectF(ir.left + 46, ir.top + 8, ir.right - 10, ir.top + 28), Font::BodyStrong, t.text);
        const std::wstring where = p ? std::wstring(sqc::EngineName(p->engine)) + L"  \u00B7  " + p->Describe() : L"Not saved yet";
        ui.Text(where, D2D1::RectF(ir.left + 46, ir.top + 28, ir.right - 10, ir.top + 46), Font::Caption, t.textSecondary);
        if (p) {
            const int n = UsedBy(app, p->id);
            const std::wstring git = p->gitFolder.empty() ? L"no git folder" : L"git: " + p->gitFolder;
            ui.Text(std::to_wstring(n) + (n == 1 ? L" connection  \u00B7  " : L" connections  \u00B7  ") + git,
                    D2D1::RectF(ir.left + 46, ir.top + 45, ir.right - 10, ir.top + 62), Font::Caption,
                    p->gitFolder.empty() ? t.textTertiary : t.textSecondary);
        }
        y += itemH;
    };
    for (size_t i = 0; i < app.instances.size(); ++i) item(&app.instances[i], i);
    if (g.editing && g.selectedId.empty()) item(nullptr, app.instances.size());
    ui.PopClip();
}

void PaintForm(App& app, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    ui.FillRound(r, 6, t.card);
    ui.StrokeRound(Inflate(r, -0.5f, -0.5f), 6, t.cardStroke);
    // Issue #81: laid out as the Connections tab is - the same margins, titled groups, Delete in
    // the title row away from the primary button, and a fixed footer with Cancel and Save (or
    // Add instance) on the right - so the two tabs read as one design.
    constexpr float kFooterH = 72;
    // x and w move into each sub-card (issue #112) and are put back for the footer.
    const float formX = r.left + 28, formW = RectWidth(r) - 56;
    float x = formX, w = formW;
    sqc::InstanceProfile& f = g.form;
    const bool isNew = f.id.empty();
    std::wstring users;
    const int used = UsedBy(app, f.id, &users);

    const float ty = r.top + 18;
    float titleRight = r.right - 20;
    if (!isNew) {
        const float dw = ui.ButtonWidth(L"Delete", L'\uE74D');
        const Rect dr = MakeRect(r.right - 20 - dw, ty, dw, 32);
        titleRight = dr.left - 12;
        if (ui.Button(MakeId("inst.delete"), dr, L"Delete", L'\uE74D', ButtonStyle::Subtle, used == 0)) Delete(app);
        if (used > 0 && ui.Hovered(MakeId("inst.delete.tip"), dr))
            ui.Tooltip(L"Used by " + std::to_wstring(used) + (used == 1 ? L" connection" : L" connections") +
                       L". Point them at another instance, or delete them, first.");
    }
    ui.Text(isNew ? L"New instance" : f.name, D2D1::RectF(x, ty, titleRight, ty + 32), Font::Subtitle, t.text);
    // The body scrolls between the title and the footer (issue #94: the SSH group outgrew it).
    const Rect bodyR = D2D1::RectF(r.left + 1, r.top + 60, r.right - 1, r.bottom - kFooterH);
    if (ui.Hovered(MakeId("inst.form.scroll"), bodyR)) g.formScroll -= ui.in.wheel * 60;
    ui.PushClip(bodyR);
    // The clip is drawing only: hit tests ignore it, so fields scrolled under the footer took
    // the press and Cancel/Add instance never saw it (found testing issue #116). Out of the
    // body, the fields see no mouse at all - as the Connections form does.
    const float mouseX = ui.in.mouseX, mouseY = ui.in.mouseY;
    if (!Contains(bodyR, mouseX, mouseY)) ui.in.mouseX = ui.in.mouseY = -10000;
    const float bodyTop = r.top + 64 + 4;
    float y = bodyTop - g.formScroll;
    // Issue #112: each group a sub-card, two to a row when the form is wide enough.
    CardFlow flow(app, MakeId("inst.cards"), x, y, w);
    float half = 0;
    auto card = [&] {
        flow.Begin(x, y, w);
        half = std::floor((w - 16) / 2);
    };

    card();
    y = FormGroup(app, L"Identity", L"what this server or file is called", x, y, w);
    Label(ui, t, L"Name  \u00B7  optional: made from the host, engine and port", x, y, w);
    y += 22;
    {
        // The name it will get if none is typed (issue #116), as the placeholder.
        sqc::InstanceProfile preview = f;
        preview.port = _wtoi(g.port.c_str());
        const std::wstring automatic =
            f.engine == sqc::EngineKind::Sqlite ? (f.file.empty() ? std::wstring(L"e.g. accounts.db | SQLite") : sqc::DefaultInstanceName(preview))
            : sqc::IsBlank(f.host) && sqc::IsBlank(f.service) ? L"e.g. dbserver | " + std::wstring(sqc::EngineName(f.engine)) + L" | " + g.port
                                                               : sqc::DefaultInstanceName(preview);
        ui.TextBox(kName, MakeRect(x, y, std::min(w, 460.0f), 32), f.name, g.name, automatic);
    }
    y += 44;
    // The engine is fixed once saved: the connections to it were set up for that engine.
    Label(ui, t, isNew ? L"Database engine" : L"Database engine  \u00B7  fixed once saved", x, y, w);
    y += 22;
    {
        // In EngineKind order, so a choice's index is its engine (SQL Server: issue #115).
        // Only engines that work (issue #125): PostgreSQL joins when #93 implements it, not before
        // - the old connection form's greyed-out "PostgreSQL" chip read as a broken option.
        const std::wstring_view engines[] = {L"MySQL", L"SQLite", L"Oracle", L"SQL Server"};
        const int was = static_cast<int>(f.engine);
        if (isNew) {
            const int now = ui.Segmented(MakeId("inst.engine"), MakeRect(x, y, std::min(w, 480.0f), 32), engines, was);
            if (now != was) {
                if (_wtoi(g.port.c_str()) == sqc::DefaultPort(f.engine) || sqc::IsBlank(g.port))
                    g.port = std::to_wstring(sqc::DefaultPort(static_cast<sqc::EngineKind>(now)));
                f.engine = static_cast<sqc::EngineKind>(now);
            }
        } else {
            ui.Text(engines[was], D2D1::RectF(x, y, x + w, y + 32), Font::Body, t.text);
        }
    }
    y += 44;
    flow.End(y);

    card();
    y = FormGroup(app, L"Location", f.engine == sqc::EngineKind::Sqlite ? L"the database file" : L"where the server is", x, y, w);
    if (f.engine == sqc::EngineKind::Sqlite) {
        Label(ui, t, L"Database file", x, y, w);
        y += 22;
        const float bw = ui.ButtonWidth(L"Browse\u2026", 0);
        ui.TextBox(kFile, MakeRect(x, y, w - bw - 8, 32), f.file, g.file, L"C:\\data\\app.db");
        if (ui.Button(MakeId("inst.browse"), MakeRect(x + w - bw, y, bw, 32), L"Browse\u2026"))
            app.Defer([&app] {
                if (auto p = shell::PickOpenFile(app.Hwnd(), shell::FileKind::Sqlite, L"Choose a SQLite database")) g.form.file = *p;
            });
        y += 44;
    } else {
        Label(ui, t, L"Host", x, y, w);
        Label(ui, t, L"Port", x + w - 110, y, 110);
        y += 22;
        ui.TextBox(kHost, MakeRect(x, y, w - 122, 32), f.host, g.host,
                   f.engine == sqc::EngineKind::Oracle      ? L"server name, or empty for a TNS alias"
                   : f.engine == sqc::EngineKind::SqlServer ? L"server name or address, or server\\instance"
                                                            : L"server name or address");
        ui.TextBox(kPort, MakeRect(x + w - 110, y, 110, 32), g.port, g.portState,
                   std::to_wstring(sqc::DefaultPort(f.engine)).c_str());
        y += 44;
        if (f.engine == sqc::EngineKind::Oracle) {
            Label(ui, t, L"Service name", x, y, half);
            y += 22;
            ui.TextBox(kService, MakeRect(x, y, half, 32), f.service, g.service, L"e.g. ORCLPDB1");
            if (ui.Hovered(MakeId("inst.service.tip"), MakeRect(x, y, half, 32)))
                ui.Tooltip(L"The database's service name. With no host, a tnsnames.ora alias or a full connect descriptor.");
            // Issue #140: the aliases tnsnames.ora has. Picking one empties the host, which is
            // what makes the service field an alias.
            if (!g.tnsRead) ReadTns();
            const float aw = ui.ButtonWidth(L"TNS alias", L'\uE70D');
            const Rect ar = MakeRect(x + half + 12, y, aw, 32);
            if (ui.Button(MakeId("inst.tns"), ar, L"TNS alias", L'\uE70D')) {
                ReadTns();
                std::vector<MenuItem> items;
                for (const auto& e : g.tns.entries) {
                    const std::wstring alias = e.alias;
                    items.push_back({alias + L"   " + sqc::tns::Summary(e), {}, sqc::EqualsNoCase(alias, f.service) && sqc::IsBlank(f.host),
                                     true, [alias] {
                                         g.form.host.clear();
                                         g.form.service = alias;
                                         g.port = std::to_wstring(sqc::DefaultPort(sqc::EngineKind::Oracle));
                                     }});
                }
                if (items.empty())
                    items.push_back({g.tns.file.empty() ? L"No tnsnames.ora found: set TNS_ADMIN to its folder"
                                                        : L"No aliases in " + g.tns.file,
                                     {}, false, false, [] {}});
                app.ShowMenu(std::move(items), &ar);
            }
            if (ui.Hovered(MakeId("inst.tns.tip"), ar))
                ui.Tooltip(g.tns.file.empty() ? std::wstring(L"No tnsnames.ora found where the Oracle client looks")
                                              : L"The aliases in " + g.tns.file);
            y += 38;
            // What the alias resolves to, so a typo or a stale file shows before connecting.
            if (sqc::IsBlank(f.host) && !sqc::IsBlank(f.service) && f.service.find(L'(') == std::wstring::npos) {
                const sqc::tns::Entry* e = sqc::tns::Find(g.tns.entries, f.service);
                const std::wstring line = e                   ? L"TNS alias  \u00B7  " + sqc::tns::Summary(*e)
                                          : g.tns.file.empty() ? std::wstring(L"No tnsnames.ora found: the Oracle client resolves the alias, if it can")
                                                               : L"Not in " + g.tns.file + L": the client may still resolve it (LDAP, another file)";
                ui.Text(line, D2D1::RectF(x, y, x + w, y + 20), Font::Caption, e ? t.textSecondary : t.warning);
                y += 24;
            }
            y += 6;
        }
    }
    flow.End(y);

    // Issue #94: through SSH. The host above becomes the database as the SSH server sees it.
    if (f.engine != sqc::EngineKind::Sqlite) {
        card();
        y = FormGroup(app, L"SSH tunnel", L"reach a server that only its own network can see, through an SSH server", x, y, w);
        Label(ui, t, g.sshOn ? L"Through SSH  \u00B7  the host above is the database as the SSH server sees it: 127.0.0.1 if it runs there"
                             : L"Off: connect to the host above directly",
              x, y, w - 150);
        ui.Toggle(MakeId("inst.ssh.on"), MakeRect(x + w - 140, y - 6, 140, 32), g.sshOn);
        y += 34;
        if (g.sshOn) {
            const float pw = 90, uw = std::floor((w - pw - 32) * 0.4f), hw = w - pw - uw - 32;
            Label(ui, t, L"SSH server", x, y, hw);
            Label(ui, t, L"Port", x + hw + 16, y, pw);
            Label(ui, t, L"User", x + hw + pw + 32, y, uw);
            y += 22;
            ui.TextBox(kSshHost, MakeRect(x, y, hw, 32), f.ssh.host, g.sshHost, L"e.g. bastion.example.com");
            ui.TextBox(kSshPort, MakeRect(x + hw + 16, y, pw, 32), g.sshPort, g.sshPortState, L"22");
            ui.TextBox(kSshUser, MakeRect(x + hw + pw + 32, y, uw, 32), f.ssh.user, g.sshUser, L"");
            y += 44;
            Label(ui, t, L"Sign in with", x, y, w);
            y += 22;
            const std::wstring_view ways[] = {L"SSH agent", L"Key file", L"Password"};
            const Rect sr = MakeRect(x, y, std::min(w, 360.0f), 32);
            f.ssh.auth = static_cast<sqc::SshAuth>(ui.Segmented(MakeId("inst.ssh.auth"), sr, ways, static_cast<int>(f.ssh.auth)));
            if (ui.Hovered(MakeId("inst.ssh.auth.tip"), sr))
                ui.Tooltip(L"SSH agent: the keys in Windows\u2019 OpenSSH agent, or ssh\u2019s own defaults in %USERPROFILE%\\.ssh. "
                           L"Passwords and passphrases are kept encrypted for your Windows account (DPAPI).");
            y += 44;
            if (f.ssh.auth == sqc::SshAuth::Key) {
                const float bw = ui.ButtonWidth(L"Browse\u2026", 0);
                const float kw = std::floor((w - 16) * 0.62f);
                Label(ui, t, L"Private key file", x, y, kw);
                Label(ui, t, L"Passphrase  \u00B7  if it has one", x + kw + 16, y, w - kw - 16);
                y += 22;
                ui.TextBox(kSshKey, MakeRect(x, y, kw - bw - 8, 32), f.ssh.keyFile, g.sshKey, L"e.g. %USERPROFILE%\\.ssh\\id_ed25519");
                if (ui.Button(MakeId("inst.ssh.browse"), MakeRect(x + kw - bw, y, bw, 32), L"Browse\u2026"))
                    app.Defer([&app] {
                        if (auto p = shell::PickOpenFile(app.Hwnd(), shell::FileKind::Value, L"Choose the SSH private key")) g.form.ssh.keyFile = *p;
                    });
                ui.TextBox(kSshSecret, MakeRect(x + kw + 16, y, w - kw - 16, 32), f.ssh.secret, g.sshSecret, L"", 0, true);
                y += 44;
            } else if (f.ssh.auth == sqc::SshAuth::Password) {
                Label(ui, t, L"SSH password", x, y, half);
                y += 22;
                ui.TextBox(kSshSecret, MakeRect(x, y, half, 32), f.ssh.secret, g.sshSecret, L"", 0, true);
                y += 44;
            }
            ui.Text(L"Uses Windows\u2019 OpenSSH client. A new server\u2019s host key is trusted the first time and refused if it changes.",
                    D2D1::RectF(x, y, x + w, y + 20), Font::Caption, t.textSecondary);
            y += 28;
        }
        flow.End(y);
    }

    // The point of the page.
    card();
    y = FormGroup(app, L"Source control", L"this instance's code in git: a folder per schema, then view, procedure, package\\spec\u2026",
                  x, y, w);
    Label(ui, t, L"Git folder  \u00B7  optional", x, y, w);
    y += 22;
    {
        const float bw = ui.ButtonWidth(L"Browse\u2026", 0);
        ui.TextBox(kGit, MakeRect(x, y, w - bw - 8, 32), f.gitFolder, g.git, L"e.g. C:\\repos\\databases\\accounts-prod");
        if (ui.Button(MakeId("inst.git.browse"), MakeRect(x + w - bw, y, bw, 32), L"Browse\u2026"))
            app.Defer([&app] {
                if (auto p = shell::PickFolder(app.Hwnd(), L"Choose this instance's folder in a git working copy", g.form.gitFolder))
                    g.form.gitFolder = *p;
            });
    }
    y += 40;
    ui.Text(used == 0 ? std::wstring(L"Shared by every connection to this instance. No connection uses it yet.")
                      : L"Shared by every connection to this instance: " + users + L".",
            D2D1::RectF(x, y, x + w, y + 20), Font::Caption, t.textSecondary);
    y += 28;
    flow.End(y);
    y = flow.Bottom() + 12;
    x = formX;
    w = formW;
    ui.in.mouseX = mouseX;
    ui.in.mouseY = mouseY;
    ui.PopClip();
    g.formScroll = std::clamp(g.formScroll, 0.0f, std::max(0.0f, y + g.formScroll - bodyTop - (bodyR.bottom - bodyTop)));

    // Footer: the message, then Cancel and the primary button on the right, as on Connections.
    ui.Line(r.left + 1, r.bottom - kFooterH, r.right - 1, r.bottom - kFooterH, t.divider);
    const float fy = r.bottom - kFooterH + 20;
    const std::wstring primary = isNew ? L"Add instance" : L"Save";
    const float sw = std::max(96.0f, ui.ButtonWidth(primary, 0) + 16), cw = 96;
    const float right = r.right - 24;
    if (!g.error.empty())
        ui.Text(g.error, D2D1::RectF(x, fy, right - sw - cw - 24, fy + 32), Font::Body, t.danger);
    else if (!g.saved.empty())
        ui.Text(g.saved, D2D1::RectF(x, fy, right - sw - cw - 24, fy + 32), Font::Body, t.textSecondary);
    if (ui.Button(MakeId("inst.cancel"), MakeRect(right - sw - 8 - cw, fy, cw, 32), L"Cancel")) {
        g.editing = false;
        g.selectedId.clear();
        if (g.forConnection) {  // back to the connection that asked for it, none picked
            g.forConnection = false;
            app.Defer([&app] { app.Navigate(Page::Connections); });
        }
    }
    if (ui.Button(MakeId("inst.save"), MakeRect(right - sw, fy, sw, 32), primary, 0, ButtonStyle::Accent)) {
        g.error.clear();
        app.Defer([&app] { Save(app); });
    }
}

}  // namespace

void StartNewInstance(App& app) {
    EditNew(app);
    g.forConnection = true;
    app.Navigate(Page::Instances);
}

void PaintInstancesPage(App& app, const Rect& c) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    const Command commands[] = {{MakeId("inst.new"), L"New instance", L'\uE710', true, ButtonStyle::Accent},
                                {MakeId("inst.import"), L"Import from tnsnames.ora", L'\uE8B5', true, ButtonStyle::Standard}};
    int clicked = -1;
    const size_t n = app.instances.size();
    const std::wstring caption = std::to_wstring(n) + (n == 1 ? L" instance" : L" instances") +
                                 L"  \u00B7  a server's git folder is shared by every connection to it";
    const float top = PageHeader(app, c, {}, caption, commands, &clicked);
    PaintConnectionTabs(app, c);
    if (clicked == 0) {
        EditNew(app);
        g.forConnection = false;
    }
    if (clicked == 1) app.Defer([&app] { ImportTns(app); });

    // A selected instance that has gone (deleted, or a profile reload) closes the form.
    if (g.editing && !g.selectedId.empty() && app.FindInstance(g.selectedId) < 0) {
        g.editing = false;
        g.selectedId.clear();
    }
    if (!g.editing && n > 0) Edit(app.instances[0]);

    const Rect body = D2D1::RectF(c.left + 28, top, c.right - 28, c.bottom - 20);
    if (n == 0 && !g.editing) {
        const float by = EmptyState(app, body, L'\uE839', L"No instances yet",
                                    L"An instance is a database server, or a SQLite file, with the git folder its code is kept in. "
                                    L"Every connection to it shares that folder. Saving a connection adds its instance here.");
        const float bw = ui.ButtonWidth(L"New instance", L'\uE710') + 16;
        if (ui.Button(MakeId("inst.empty.new"), MakeRect((body.left + body.right - bw) / 2, by, bw, 32), L"New instance", L'\uE710',
                      ButtonStyle::Accent))
            EditNew(app);
        return;
    }
    const float listW = std::min(360.0f, std::max(240.0f, RectWidth(body) * 0.32f));
    PaintList(app, D2D1::RectF(body.left, body.top, body.left + listW, body.bottom));
    if (g.editing) PaintForm(app, D2D1::RectF(body.left + listW + 20, body.top, body.right, body.bottom));
    (void)t;
}
