// The plan tree (issue #96): an explain's rows, read by sqc::plan, drawn as the steps they
// are - each under the step it feeds, with its cost and rows, and when the statement was run
// with statistics what really happened beside what was expected. The steps that took most of
// the time (or, unrun, most of the cost) carry the longest bars, so the eye goes there first.
//
// The rows themselves are still the result set: Copy and Export take them, and "Show as grid"
// shows them as the grid did before issue #96. A plan this cannot read is shown as a grid.

#include <algorithm>
#include <cmath>

#include "App.h"
#include "Text.h"

using sqc::Widen;
namespace plan = sqc::plan;

namespace {

constexpr float kRowH = 26;
constexpr float kHeadH = 28;

std::wstring Figure(double v) {
    if (v < 0) return L"";
    if (v >= 1e15) return Widen(std::to_string(static_cast<long long>(v)));
    if (std::floor(v) == v) return sqc::FormatCount(static_cast<uint64_t>(v));
    wchar_t b[32];
    swprintf_s(b, v >= 100 ? L"%.0f" : v >= 1 ? L"%.2f" : L"%.3f", v);
    return b;
}

}  // namespace

// The plan's rows read as a tree, once all of them are in.
const plan::Plan* App::PlanOf(Document& d, ResultSet& rs) {
    if (!rs.explain || d.running) return nullptr;
    if (!rs.plan || rs.planRows != rs.data.rows.size()) {
        rs.plan = std::make_shared<plan::Plan>(plan::Parse(rs.data, CurrentDialect()));
        rs.planShares = plan::Shares(*rs.plan);
        rs.planRows = rs.data.rows.size();
    }
    return rs.plan->nodes.empty() ? nullptr : rs.plan.get();
}

bool PaintPlanView(App& app, Document& d, ResultSet& rs, const Rect& r) {
    Ui& ui = app.ui;
    const Theme& t = app.theme;
    if (rs.planGrid) return false;
    const plan::Plan* p = app.PlanOf(d, rs);
    if (!p) return false;
    const auto& nodes = p->nodes;
    const uintptr_t key = reinterpret_cast<uintptr_t>(&rs);
    ui.Fill(r, t.grid);

    // The strip: which plan this is, and the other ways to see it.
    const Rect strip = D2D1::RectF(r.left, r.top, r.right, r.top + 40);
    ui.Line(strip.left, strip.bottom - 0.5f, strip.right, strip.bottom - 0.5f, t.divider);
    std::wstring what = p->actual ? L"As run, with statistics" : L"Estimated plan";
    what += L"  \u00B7  " + sqc::FormatCount(nodes.size()) + (nodes.size() == 1 ? L" step" : L" steps");
    if (p->actual)
        what += L"  \u00B7  the bars are each step's own share of the time";
    else if (p->costs)
        what += L"  \u00B7  the bars are each step's own share of the cost";
    ui.Text(what, D2D1::RectF(strip.left + 14, strip.top, strip.right - 400, strip.bottom), Font::Body, t.textSecondary);
    float bx = strip.right - 8;
    {
        const float w = ui.ButtonWidth(L"Show as grid", L'\uE80A');
        bx -= w;
        if (ui.Button(MakeId("plan.grid", key), MakeRect(bx, strip.top + 5, w, 30), L"Show as grid", L'\uE80A', ButtonStyle::Subtle))
            rs.planGrid = true;
    }
    if (!p->actual && !d.explainedText.empty() && sqc::plan::CanRunWithStatistics(app.PlanServer())) {
        const std::wstring label = L"Run with statistics";
        const float w = ui.ButtonWidth(label, L'\uE768');
        bx -= w + 6;
        const Id id = MakeId("plan.run", key);
        const Rect br = MakeRect(bx, strip.top + 5, w, 30);
        if (ui.Button(id, br, label, L'\uE768', ButtonStyle::Subtle, !d.running && app.Connected())) {
            Document* doc = &d;
            const std::wstring text = d.explainedText;
            app.Defer([&app, doc, text] { app.ExplainText(*doc, text, true); });
        }
        if (ui.Hovered(id, br)) ui.Tooltip(L"Run the query to its last row and show what each step really did (Ctrl+Shift+F9)");
    }

    // The columns.
    const bool actual = p->actual;
    struct Col {
        const wchar_t* title;
        float width;
        bool number;
    };
    // Only the columns this engine fills: SQLite's plan is its operations alone.
    bool objects = false, estimates = false, predicates = false;
    for (const auto& n : nodes) {
        objects = objects || !n.object.empty();
        estimates = estimates || n.rows >= 0;
        predicates = predicates || !n.predicates.empty();
    }
    std::vector<Col> cols = {{L"Operation", 0, false}};
    if (objects) cols.push_back({L"Object", 0, false});
    if (p->costs) cols.push_back({L"Cost", 72, true});
    if (estimates) cols.push_back({L"Rows", 84, true});
    if (actual) {
        cols.push_back({L"Actual rows", 96, true});
        cols.push_back({L"Time (ms)", 84, true});
        cols.push_back({L"Starts", 64, true});
        if (app.CurrentDialect() == sqc::Dialect::Oracle) cols.push_back({L"Buffers", 76, true});
    }
    const bool bars = p->actual || p->costs;
    if (bars) cols.push_back({L"Share", 120, false});
    if (predicates) cols.push_back({L"Predicates", 0, false});
    const float detailH = 64;
    const Rect area = D2D1::RectF(r.left, strip.bottom, r.right, r.bottom - detailH);
    float fixed = 0;
    for (const auto& c : cols) fixed += c.width;
    const float rest = std::max(300.0f, RectWidth(area) - 24 - fixed);
    // What is left goes to the text columns: the operation most.
    const float textShare = 0.42f + (objects ? 0.2f : 0) + (predicates ? 0.38f : 0);
    cols[0].width = rest * 0.42f / textShare;
    if (objects) cols[1].width = rest * 0.2f / textShare;
    if (predicates) cols.back().width = rest * 0.38f / textShare;
    const float x0 = area.left + 12;
    float hx = x0;
    for (const auto& c : cols) {
        ui.Text(c.title, D2D1::RectF(hx + 6, area.top, hx + c.width - 8, area.top + kHeadH), Font::GridStrong, t.textSecondary,
                c.number ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
        hx += c.width;
    }
    ui.Line(area.left, area.top + kHeadH, area.right, area.top + kHeadH, t.divider);

    // The visible steps: a closed step hides everything under it.
    std::vector<size_t> shown;
    int hideBelow = -1;
    for (size_t i = 0; i < nodes.size(); ++i) {
        if (hideBelow >= 0 && nodes[i].depth > hideBelow) continue;
        hideBelow = -1;
        shown.push_back(i);
        if (rs.planCollapsed.count(nodes[i].id)) hideBelow = nodes[i].depth;
    }
    auto hasChildren = [&](size_t i) { return i + 1 < nodes.size() && nodes[i + 1].depth > nodes[i].depth; };
    const Rect body = D2D1::RectF(area.left, area.top + kHeadH + 1, area.right - 12, area.bottom);
    const float contentH = shown.size() * kRowH + 6;
    if (ui.Hovered(MakeId("plan.body", key), body)) rs.planScroll -= ui.in.wheel * kRowH * 3;
    rs.planScroll = std::clamp(rs.planScroll, 0.0f, std::max(0.0f, contentH - RectHeight(body)));
    if (rs.planSelected < 0 || static_cast<size_t>(rs.planSelected) >= nodes.size()) rs.planSelected = 0;
    ui.PushClip(body);
    const float topShare = rs.planShares.empty() ? 0 : *std::max_element(rs.planShares.begin(), rs.planShares.end());
    for (size_t k = 0; k < shown.size(); ++k) {
        const size_t i = shown[k];
        const plan::Node& n = nodes[i];
        const float y = body.top + 3 + k * kRowH - rs.planScroll;
        if (y + kRowH < body.top || y > body.bottom) continue;
        const Rect row = D2D1::RectF(body.left + 4, y, body.right, y + kRowH);
        bool hovered = false;
        const Id rowId = MakeId("plan.row", key * 131 + i);
        if (ui.Behavior(rowId, row, &hovered)) rs.planSelected = static_cast<int>(i);
        if (static_cast<int>(i) == rs.planSelected)
            ui.FillRound(row, 3, t.navSelected);
        else if (hovered)
            ui.FillRound(row, 3, t.subtleHover);
        float x = x0;
        // Operation, indented, with its chevron.
        const float indent = 18.0f * n.depth;
        if (hasChildren(i)) {
            const Rect cr = MakeRect(x + indent, y + 3, 20, 20);
            const bool closed = rs.planCollapsed.count(n.id) > 0;
            if (ui.Behavior(MakeId("plan.fold", key * 131 + i), cr)) {
                if (closed)
                    rs.planCollapsed.erase(n.id);
                else
                    rs.planCollapsed.insert(n.id);
            }
            ui.Glyph(closed ? L'\uE76C' : L'\uE70D', cr, t.textSecondary, Font::IconSmall);
        }
        const Rect opR = D2D1::RectF(x + indent + 22, y, x + cols[0].width - 6, y + kRowH);
        ui.PushClip(opR);
        ui.Text(Widen(n.operation), D2D1::RectF(opR.left, y, opR.left + 2000, y + kRowH), Font::Grid, t.text);
        ui.PopClip();
        x += cols[0].width;
        auto cell = [&](const std::wstring& text, float width, bool number, Color c) {
            const Rect cr = D2D1::RectF(x + 6, y, x + width - 8, y + kRowH);
            ui.PushClip(cr);
            ui.Text(text, cr, Font::Grid, c, number ? DWRITE_TEXT_ALIGNMENT_TRAILING : DWRITE_TEXT_ALIGNMENT_LEADING);
            ui.PopClip();
            x += width;
        };
        size_t c = 1;
        if (objects) cell(Widen(n.object), cols[c++].width, false, t.textSecondary);
        if (p->costs) cell(Figure(n.cost), cols[c++].width, true, t.text);
        if (estimates) cell(Figure(n.rows), cols[c++].width, true, t.text);
        if (actual) {
            // Ten times off either way: the estimate that most often explains a bad plan.
            const bool off = n.rows >= 0 && n.actualRows >= 0 &&
                             (std::max(n.rows, 1.0) / std::max(n.actualRows, 1.0) >= 10 || std::max(n.actualRows, 1.0) / std::max(n.rows, 1.0) >= 10);
            cell(Figure(n.actualRows), cols[c++].width, true, off ? t.warning : t.text);
            cell(Figure(n.timeMs), cols[c++].width, true, t.text);
            cell(Figure(n.starts), cols[c++].width, true, t.textSecondary);
            if (app.CurrentDialect() == sqc::Dialect::Oracle) cell(Figure(n.buffers), cols[c++].width, true, t.textSecondary);
        }
        if (bars) {
            const double share = i < rs.planShares.size() ? rs.planShares[i] : 0;
            const float bw = cols[c].width - 52;
            const Rect track = MakeRect(x + 6, y + 9, bw, 8);
            ui.FillRound(track, 3, t.subtleHover);
            if (share > 0) {
                const bool top = share >= 0.2 || (topShare > 0 && share == topShare);
                ui.FillRound(MakeRect(track.left, track.top, std::max(3.0f, bw * static_cast<float>(share)), 8), 3,
                             top ? t.warning : t.accent);
            }
            wchar_t pct[16];
            swprintf_s(pct, L"%.0f%%", share * 100);
            ui.Text(pct, D2D1::RectF(track.right + 4, y, x + cols[c].width - 4, y + kRowH), Font::Caption, t.textSecondary,
                    DWRITE_TEXT_ALIGNMENT_TRAILING);
            x += cols[c++].width;
        }
        if (predicates) {
            cell(Widen(n.predicates), cols[c].width, false, t.textSecondary);
            if (hovered && !n.predicates.empty() && ui.in.mouseX >= x - cols[c].width) ui.Tooltip(Widen(n.predicates));
        }
    }
    ui.PopClip();
    ui.ScrollBar(MakeId("plan.scroll", key), D2D1::RectF(area.right - 12, body.top, area.right, body.bottom), rs.planScroll, contentH,
                 RectHeight(body));

    // The selected step in full: its predicates are often longer than their column.
    const Rect box = D2D1::RectF(r.left + 8, area.bottom + 6, r.right - 8, r.bottom - 6);
    ui.FillRound(box, 4, t.editor);
    ui.StrokeRound(Inflate(box, -0.5f, -0.5f), 4, t.controlStroke);
    const plan::Node& s = nodes[static_cast<size_t>(rs.planSelected)];
    std::wstring detail = Widen(s.operation);
    if (!s.object.empty()) detail += L"  \u2014  " + Widen(s.object);
    detail += L"\n" + (s.predicates.empty() ? std::wstring(L"No predicates on this step.") : Widen(s.predicates));
    const Rect inner = Inflate(box, -10, -6);
    IDWriteTextFormat* f = ui.Format(Font::Mono);
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    ui.PushClip(inner);
    ui.Text(detail, inner, Font::Mono, t.text, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    ui.PopClip();
    f->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    return true;
}
