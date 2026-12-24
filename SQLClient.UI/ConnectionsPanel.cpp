// The open-connections panel (issue #19), left of the object tree on the editor page. Each open
// connection owns its editor tabs and object tree (a Workspace); clicking one here switches
// the page to it. Expanded it is a list - environment colour, name, what it points at, and
// whether it is connecting, running or holding an open transaction. Collapsed it is a strip of
// side tabs, one per connection with its name written down the tab (as Visual Studio's
// collapsed tool windows are), so switching still takes one click. The first collapsed version
// showed two-letter initials, which told too little: "Panel test A" and "Panel test B" were
// both PT until the initials changed, and ROOT@BRIDGE and RESULTS@BACKUP would still collide
// (issue #20).
//
// Switching and disconnecting are deferred to the end of the frame: both change which
// workspace the rest of the page is painting from, and the page has already read its tabs.

#include <cmath>

#include "App.h"

namespace {

constexpr float kCollapsedWidth = 48;
constexpr float kRowH = 52;
constexpr float kSideTabMax = 240;  // a longer name is cut short with an ellipsis

bool AnyRunning(const Workspace& w) {
    for (const auto& d : w.docs)
        if (d->running) return true;
    return false;
}

std::wstring Detail(const Workspace& w) {
    const sqc::ConnectionProfile& p = w.current;
    if (w.connecting) return L"Connecting\u2026";
    std::wstring s = std::wstring(sqc::EngineName(p.engine)) + L"  \u00B7  ";
    if (p.engine == sqc::EngineKind::Sqlite) {
        const size_t slash = p.file.find_last_of(L"\\/");
        s += slash == std::wstring::npos ? p.file : p.file.substr(slash + 1);
    } else {
        s += p.Describe();
    }
    if (!w.databaseName.empty()) s += L"  \u00B7  " + w.databaseName;  // issue #117: which SQL Server database
    return s;
}

std::wstring Status(const Workspace& w) {
    std::wstring s = w.current.name + L"  \u00B7  " + Detail(w);
    if (AnyRunning(w)) s += L"  \u00B7  running";
    if (w.pendingChanges) s += L"  \u00B7  " + TransactionWords(true, w.pendingLocksOnly);
    return s;
}

}  // namespace

float PaintConnectionsPanel(App& app, const Rect& area, float maxWidth) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    const bool expanded = app.settings.connectionsExpanded;
    // Expanded, as wide as the user dragged it (the editor page owns the splitter), but no
    // wider than the page can spare. Clamped here, not in the setting, so a narrow window does
    // not cost the width chosen in a wide one.
    const float width = expanded ? std::round(std::clamp(app.settings.connectionsWidth, 160.0f, std::max(160.0f, maxWidth))) : kCollapsedWidth;
    const Rect r = D2D1::RectF(area.left, area.top, area.left + width, area.bottom);

    std::vector<Workspace*> open;
    for (auto& w : app.workspaces)
        if (!w->Unconnected()) open.push_back(w.get());

    ui.FillRound(r, 6, t.card);
    ui.StrokeRound(Inflate(r, -0.5f, -0.5f), 6, t.cardStroke);

    auto toggle = [&](const Rect& b) {
        if (ui.Button(MakeId("conns.toggle"), b, L"", expanded ? L'\uE76B' : L'\uE76C', ButtonStyle::Subtle)) {
            app.settings.connectionsExpanded = !expanded;
            app.SaveSettings();
        }
        if (ui.Hovered(MakeId("conns.toggle"), b)) ui.Tooltip(expanded ? L"Collapse the connections" : L"Expand the connections");
    };
    auto add = [&](const Rect& b) {
        if (ui.Button(MakeId("conns.add"), b, L"", L'\uE710', ButtonStyle::Subtle)) app.OpenConnections();
        if (ui.Hovered(MakeId("conns.add"), b)) ui.Tooltip(L"Open a connection");
    };

    if (!expanded) {
        // The strip: expand at the top, then a side tab per connection, then +.
        toggle(MakeRect(r.left + 8, r.top + 4, 32, 32));
        float y = r.top + 44;
        // Issue #128: with nothing open the strip was only its two buttons, which did not say
        // what it was. Where the side tabs would be, it says so, down the strip as they are.
        if (open.empty()) {
            constexpr std::wstring_view kNone = L"No Connection";
            const float len = std::ceil(ui.Measure(kNone, Font::Body)) + 2;
            if (y + 14 + len + 46 <= r.bottom - 4) {
                ui.TextVertical(kNone, D2D1::RectF(r.left + 14, y + 8, r.right - 10, y + 8 + len), Font::Body, t.textSecondary);
                y += 8 + len + 12;
            }
        }
        for (Workspace* w : open) {
            // As tall as its name, the way a horizontal tab is as wide as its title; a ring
            // above the name while it connects, and room below for the status dots.
            // Measured bold, as the active tab draws it: sized for regular weight, the active
            // one came out a few pixels short and lost its last letter to an ellipsis.
            const float nameLen = std::min(ui.Measure(w->current.name, Font::BodyStrong), kSideTabMax);
            const float top = w->connecting ? 30.0f : 14.0f;
            const float h = std::ceil(top + nameLen + 26);
            if (y + h > r.bottom - 4) break;
            const Rect b = MakeRect(r.left + 6, y, 36, h);
            const bool active = w == &app.ActiveWorkspace();
            bool hov = false, pr = false;
            if (ui.Behavior(MakeId("conns.strip", w->id), b, &hov, &pr) && !active)
                app.Defer([&app, w] { app.SwitchWorkspace(*w); });
            ui.FillRound(b, 6, active ? t.navSelected : pr ? t.subtlePressed : hov ? t.subtleHover : t.control);
            ui.StrokeRound(Inflate(b, -0.5f, -0.5f), 6, active ? t.accent : t.controlStroke, active ? 1.5f : 1.0f);
            // The environment colour along the left edge, as on the connection cards.
            ui.FillRound(D2D1::RectF(b.left + 3, b.top + 8, b.left + 6, b.bottom - 8), 1.5f, t.EnvironmentColor(w->current.environment));
            if (w->connecting) ui.ProgressRing((b.left + b.right) / 2 + 1, b.top + 16, 6, t.accent);
            ui.TextVertical(w->current.name, D2D1::RectF(b.left + 8, b.top + top, b.right - 4, b.top + top + nameLen + 2),
                            active ? Font::BodyStrong : Font::Body, active ? t.accentText : t.text);
            // Running and uncommitted, side by side under the name.
            const float dy = b.bottom - 10;
            if (AnyRunning(*w)) ui.FillCircle(b.left + 15, dy, 3, t.accent);
            if (w->pendingChanges) ui.FillCircle(b.left + 27, dy, 3, t.warning);
            if (hov) ui.Tooltip(Status(*w));
            if (ui.in.rightReleased && Contains(b, ui.in.mouseX, ui.in.mouseY)) {  // as the expanded row (issue #38)
                const std::wstring id = w->current.id;
                app.Defer([&app, id] {
                    if (Workspace* x = app.FindWorkspace(id)) app.ShowConnectionMenu(x->current, nullptr);
                });
            }
            y += h + 6;
        }
        if (y + 32 <= r.bottom - 4) add(MakeRect(r.left + 8, y, 32, 32));
        return width;
    }

    ui.Text(L"Connections", D2D1::RectF(r.left + 14, r.top, r.right - 80, r.top + 40), Font::BodyStrong, t.text);
    add(MakeRect(r.right - 76, r.top + 4, 32, 32));
    toggle(MakeRect(r.right - 40, r.top + 4, 32, 32));

    const Rect body = D2D1::RectF(r.left + 4, r.top + 40, r.right - 4, r.bottom - 4);
    if (open.empty()) {
        ui.Text(L"No open connections", D2D1::RectF(body.left + 12, body.top, body.right, body.top + 28), Font::Body, t.textSecondary);
        const float bw = ui.ButtonWidth(L"Connect\u2026", 0) + 8;
        if (ui.Button(MakeId("conns.connect"), MakeRect(body.left + 12, body.top + 34, bw, 32), L"Connect\u2026", 0, ButtonStyle::Accent))
            app.OpenConnections();
        return width;
    }

    static float scroll = 0;
    const float contentH = open.size() * kRowH;
    if (ui.Hovered(MakeId("conns.body"), body)) scroll -= ui.in.wheel * kRowH;
    scroll = std::clamp(scroll, 0.0f, std::max(0.0f, contentH - RectHeight(body)));
    ui.PushClip(body);
    float y = body.top - scroll;
    for (Workspace* w : open) {
        const Rect row = D2D1::RectF(body.left, y, body.right - 4, y + kRowH - 4);
        y += kRowH;
        if (row.bottom < body.top || row.top > body.bottom) continue;
        const bool active = w == &app.ActiveWorkspace();
        const Rect closeR = MakeRect(row.right - 30, row.top + (RectHeight(row) - 24) / 2, 24, 24);
        const bool overClose = Contains(closeR, ui.in.mouseX, ui.in.mouseY);
        const Id rid = MakeId("conns.row", w->id);
        bool hov = false, pr = false;
        // Over the disconnect button the row stands aside, or it would claim the press first
        // and the button would never see its click (the editor tabs' close button, 0.1.2).
        if (!overClose || ui.active == rid) {
            if (ui.Behavior(rid, row, &hov, &pr) && !overClose && !active) app.Defer([&app, w] { app.SwitchWorkspace(*w); });
        } else {
            hov = ui.active == 0 && ui.Hovered(rid, row);
        }
        if (active)
            ui.FillRound(row, 4, t.navSelected);
        else if (hov)
            ui.FillRound(row, 4, pr ? t.subtlePressed : t.subtleHover);
        if (active) ui.FillRound(D2D1::RectF(row.left, row.top + 12, row.left + 3, row.bottom - 12), 1.5f, t.accent);

        // Environment dot, or a ring while connecting.
        const float cy = row.top + 17;
        if (w->connecting)
            ui.ProgressRing(row.left + 16, cy, 5, t.accent);
        else
            ui.FillCircle(row.left + 16, cy, 4, t.EnvironmentColor(w->current.environment));
        const float textRight = row.right - (hov || active ? 34.0f : 8.0f);
        ui.Text(w->current.name, D2D1::RectF(row.left + 28, row.top + 4, textRight, row.top + 28),
                active ? Font::BodyStrong : Font::Body, t.text);
        std::wstring detail = Detail(*w);
        if (AnyRunning(*w)) detail = L"Running  \u00B7  " + detail;
        if (w->pendingChanges) detail = (w->pendingLocksOnly ? L"Locks held  \u00B7  " : L"Uncommitted  \u00B7  ") + detail;
        ui.Text(detail, D2D1::RectF(row.left + 28, row.top + 26, textRight, row.bottom - 4), Font::Caption,
                w->pendingChanges ? t.warning : t.textSecondary);

        if (hov || active) {
            const Id cid = MakeId("conns.close", w->id);
            if (ui.Button(cid, closeR, L"", L'\uE8BB', ButtonStyle::Subtle)) {
                const std::wstring id = w->current.id;
                app.Defer([&app, id] {
                    if (Workspace* x = app.FindWorkspace(id)) app.DisconnectWorkspace(*x);
                });
            }
            if (ui.Hovered(cid, closeR)) ui.Tooltip(L"Disconnect");
        }
        if (hov && !overClose) ui.Tooltip(Status(*w));
        // Right-click: the connection's menu - its own client, logged in (issue #38).
        if (ui.in.rightReleased && Contains(row, ui.in.mouseX, ui.in.mouseY) && !overClose) {
            const std::wstring id = w->current.id;
            app.Defer([&app, id] {
                if (Workspace* x = app.FindWorkspace(id)) app.ShowConnectionMenu(x->current, nullptr);
            });
        }
    }
    ui.PopClip();
    return width;
}
