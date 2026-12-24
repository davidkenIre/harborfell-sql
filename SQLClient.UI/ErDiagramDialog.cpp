// The ER diagram (issue #99): a schema's tables, or one table and its neighbours, drawn as
// boxes of columns joined by their foreign keys. The model and layout are sqc::er's (Core,
// tested); this is the window onto it - pan by dragging the background, zoom with the wheel
// about the mouse, drag a table to move it, double-click one to open it in the schema browser,
// and save the whole diagram as PNG or SVG.
//
// The tables are read the way schema compare reads them (Session::LoadDesigns, issue #95): one
// pass over the schema on the metadata connection, columns, keys and foreign keys together.
//
// The drawing is done once, in diagram units, under a Direct2D transform: on screen the
// transform is the pan and zoom; for a PNG it is the same drawing into an off-screen bitmap at
// twice the size, in a light palette, so a saved diagram reads on paper and in documents
// whatever the app's theme. The SVG is Core's, written from the same positions.

#include <algorithm>
#include <cmath>
#include <wincodec.h>

#include "App.h"
#include "FileLog.h"
#include "ShellOps.h"
#include "Text.h"

using Microsoft::WRL::ComPtr;
using sqc::Narrow;
using sqc::Widen;
namespace er = sqc::er;

namespace {

uint64_t g_diagramRequest = 980000;  // above schema compare's

struct Palette {
    Color background, box, header, stroke, text, muted, key, foreign, line;
};

Palette Screen(const Theme& t) {
    return {t.grid, t.card, WithAlpha(t.accent, 0.16f), t.cardStroke, t.text, t.textTertiary, t.warning, t.accent, t.textSecondary};
}

Palette Paper() {
    return {Rgb(0xffffff), Rgb(0xffffff), Rgb(0xe8eef7), Rgb(0x9ca3af), Rgb(0x111827), Rgb(0x6b7280), Rgb(0xb45309), Rgb(0x2563eb),
            Rgb(0x6b7280)};
}

er::Point Bezier(const std::vector<er::Point>& p, float u) {
    const float v = 1 - u;
    return {v * v * v * p[0].x + 3 * v * v * u * p[1].x + 3 * v * u * u * p[2].x + u * u * u * p[3].x,
            v * v * v * p[0].y + 3 * v * v * u * p[1].y + 3 * v * u * u * p[2].y + u * u * u * p[3].y};
}

// In diagram units; the caller's transform does the rest. selected: a table drawn in the
// accent colour, with its links.
void Draw(Ui& ui, const er::Diagram& d, const Palette& c, int selected) {
    for (const auto& link : d.links) {
        const auto route = er::Route(d, link);
        const bool lit = selected >= 0 && (link.from == static_cast<size_t>(selected) || link.to == static_cast<size_t>(selected));
        const Color col = lit ? c.foreign : c.line;
        const float width = lit ? 2.0f : 1.3f;
        // Its pieces, one cubic each (issue #126: a link through other columns has several).
        auto piece = [&](size_t k) { return std::vector<er::Point>(route.begin() + 3 * k, route.begin() + 3 * k + 4); };
        const size_t pieces = (route.size() - 1) / 3;
        for (size_t k = 0; k < pieces; ++k) {
            const auto p = piece(k);
            er::Point a = p[0];
            for (int i = 1; i <= 24; ++i) {
                const er::Point b = Bezier(p, i / 24.0f);
                ui.Line(a.x, a.y, b.x, b.y, col, width);
                a = b;
            }
        }
        // The arrowhead at the referenced table.
        const auto last = piece(pieces - 1), p = piece(0);
        const er::Point tip = last[3], back = Bezier(last, 0.96f);
        float dx = tip.x - back.x, dy = tip.y - back.y;
        const float len = std::max(0.001f, std::sqrt(dx * dx + dy * dy));
        dx /= len;
        dy /= len;
        ui.Line(tip.x, tip.y, tip.x - dx * 9 - dy * 4.5f, tip.y - dy * 9 + dx * 4.5f, col, width);
        ui.Line(tip.x, tip.y, tip.x - dx * 9 + dy * 4.5f, tip.y - dy * 9 - dx * 4.5f, col, width);
        // The crow's foot at the referencing side: a short bar.
        const er::Point s = p[0], s2 = Bezier(p, 0.04f);
        float ex = s2.x - s.x, ey = s2.y - s.y;
        const float el = std::max(0.001f, std::sqrt(ex * ex + ey * ey));
        ex /= el;
        ey /= el;
        ui.Line(s.x + ex * 6 - ey * 5, s.y + ey * 6 + ex * 5, s.x + ex * 6 + ey * 5, s.y + ey * 6 - ex * 5, col, width);
    }
    for (size_t i = 0; i < d.tables.size(); ++i) {
        const er::Table& t = d.tables[i];
        const Rect box = MakeRect(t.x, t.y, t.w, t.h);
        ui.FillRound(box, 6, c.box);
        ui.PushClip(D2D1::RectF(box.left, box.top, box.right, box.top + er::kHeaderH));
        ui.FillRound(box, 6, c.header);
        ui.PopClip();
        ui.Line(box.left, box.top + er::kHeaderH, box.right, box.top + er::kHeaderH, c.stroke);
        ui.StrokeRound(box, 6, static_cast<int>(i) == selected ? c.foreign : c.stroke, static_cast<int>(i) == selected ? 2.0f : 1.0f);
        ui.Text(Widen(t.name), D2D1::RectF(box.left + 10, box.top, box.right - 8, box.top + er::kHeaderH), Font::BodyStrong, c.text);
        const float marks = er::MarkWidth(t);
        for (size_t k = 0; k < t.columns.size(); ++k) {
            const er::Column& col = t.columns[k];
            const float y = box.top + er::kHeaderH + k * er::kRowH;
            // A column in the primary key and a foreign key shows both (issue #126).
            if (col.key) ui.Text(L"PK", D2D1::RectF(box.left + 8, y, box.left + 30, y + er::kRowH), Font::CaptionStrong, c.key);
            if (col.foreign) {
                const float fx = box.left + (col.key ? 28 : 8);
                ui.Text(L"FK", D2D1::RectF(fx, y, fx + 22, y + er::kRowH), Font::CaptionStrong, c.foreign);
            }
            ui.Text(Widen(col.name), D2D1::RectF(box.left + marks, y, box.right - 8, y + er::kRowH), col.key ? Font::CaptionStrong : Font::Caption,
                    c.text);
            ui.Text(Widen(col.type), D2D1::RectF(box.left + marks, y, box.right - 8, y + er::kRowH), Font::Caption, c.muted,
                    DWRITE_TEXT_ALIGNMENT_TRAILING);
        }
    }
}

}  // namespace

void App::OpenDiagram(const std::string& schema, const std::string& focus) {
    if (!Connected()) return;  // SQL Server too since issue #118
    DiagramDialog& g = diagram_;
    g = DiagramDialog{};
    g.open = true;
    g.openedAt = ui.now;
    g.workspace = ws_->id;
    g.schema = schema;
    g.focus = focus;
    g.request = g_diagramRequest++;
    g.loading = true;
    session_->LoadDesigns(g.request, schema);
    Invalidate();
}

bool App::OnDiagramDesigns(const sqc::SessionEvent& e) {
    DiagramDialog& g = diagram_;
    if (!g.open || !g.loading || e.run != g.request) return false;
    g.loading = false;
    if (e.error) {
        g.error = L"The tables of " + Widen(g.schema) + L" could not be read: " + Widen(e.message);
    } else {
        g.diagram = er::Build(e.designs, g.focus);
        g.laidOut = false;
        if (g.diagram.tables.empty())
            g.error = g.focus.empty() ? L"This schema has no tables." : L"The table could not be found.";
    }
    Invalidate();
    return true;
}

bool App::DiagramKey(UINT key) {
    if (key == VK_ESCAPE) {
        diagram_.open = false;
        ui.focus = 0;
        return true;
    }
    return false;
}

void App::ExportDiagram() {
    DiagramDialog& g = diagram_;
    if (g.diagram.tables.empty()) return;
    const std::wstring name = Widen(g.focus.empty() ? g.schema : g.focus) + L".png";
    auto path = shell::PickSaveFile(hwnd_, shell::FileKind::Diagram, name);
    if (!path) return;
    std::wstring ext = path->size() > 4 ? path->substr(path->size() - 4) : L"";
    for (auto& ch : ext) ch = static_cast<wchar_t>(towlower(ch));
    std::wstring error;
    if (ext == L".svg") {
        const std::string svg = er::ToSvg(g.diagram, g.focus.empty() ? g.schema : g.schema + "." + g.focus);
        HANDLE f = CreateFileW(path->c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
        DWORD written = 0;
        if (f == INVALID_HANDLE_VALUE || !WriteFile(f, svg.data(), static_cast<DWORD>(svg.size()), &written, nullptr))
            error = L"The file could not be written.";
        if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
    } else {
        error = WriteDiagramPng(*path);
    }
    if (!error.empty()) {
        ShowMessage(L"Couldn't save the diagram", error);
        return;
    }
    FileLog::Write(L"Saved the diagram of %s to %s", Widen(g.schema).c_str(), path->c_str());
    g.note = L"Saved " + *path;
    g.noteAt = ui.now;
}

// Draws the diagram again into an off-screen bitmap, twice the size (smaller only when that
// would pass Direct2D's largest bitmap), and has WIC write it as PNG.
std::wstring App::WriteDiagramPng(const std::wstring& path) {
    const er::Diagram& d = diagram_.diagram;
    ID2D1DeviceContext* dc = ui.dc;
    IWICImagingFactory* wic = gfx_.Wic();
    if (!dc || !wic) return L"Drawing is not available.";
    float l, t, r, b;
    er::Bounds(d, l, t, r, b);
    const float margin = 24, w = r - l + 2 * margin, h = b - t + 2 * margin;
    const float limit = static_cast<float>(std::min<UINT32>(dc->GetMaximumBitmapSize(), 16384));
    const float scale = std::min(2.0f, limit / std::max(w, h));
    const UINT pw = static_cast<UINT>(std::ceil(w * scale)), ph = static_cast<UINT>(std::ceil(h * scale));
    const D2D1_PIXEL_FORMAT format = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
    ComPtr<ID2D1Bitmap1> target, readable;
    if (FAILED(dc->CreateBitmap(D2D1::SizeU(pw, ph), nullptr, 0, D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, format, 96 * scale, 96 * scale),
                                &target)))
        return L"The diagram is too large to draw as a picture. Save it as SVG instead.";
    ComPtr<ID2D1Image> old;
    dc->GetTarget(&old);
    float dpiX = 96, dpiY = 96;
    dc->GetDpi(&dpiX, &dpiY);
    D2D1_MATRIX_3X2_F oldTransform;
    dc->GetTransform(&oldTransform);
    dc->SetTarget(target.Get());
    dc->SetDpi(96 * scale, 96 * scale);
    dc->BeginDraw();
    dc->SetTransform(D2D1::Matrix3x2F::Translation(margin - l, margin - t));
    dc->Clear(Paper().background);
    Draw(ui, d, Paper(), -1);
    const HRESULT drawn = dc->EndDraw();
    dc->SetTransform(oldTransform);
    dc->SetTarget(old.Get());
    dc->SetDpi(dpiX, dpiY);
    if (FAILED(drawn)) return L"The diagram could not be drawn.";
    if (FAILED(dc->CreateBitmap(D2D1::SizeU(pw, ph), nullptr, 0,
                                D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, format), &readable)) ||
        FAILED(readable->CopyFromBitmap(nullptr, target.Get(), nullptr)))
        return L"The picture could not be read back.";
    D2D1_MAPPED_RECT mapped{};
    if (FAILED(readable->Map(D2D1_MAP_OPTIONS_READ, &mapped))) return L"The picture could not be read back.";
    std::wstring error;
    ComPtr<IWICBitmap> bitmap;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    ComPtr<IWICBitmapFrameEncode> frame;
    WICPixelFormatGUID pixel = GUID_WICPixelFormat32bppPBGRA;
    if (FAILED(wic->CreateBitmapFromMemory(pw, ph, GUID_WICPixelFormat32bppPBGRA, mapped.pitch, mapped.pitch * ph, mapped.bits, &bitmap)) ||
        FAILED(wic->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) ||
        FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &encoder)) ||
        FAILED(encoder->Initialize(stream.Get(), WICBitmapEncoderNoCache)) || FAILED(encoder->CreateNewFrame(&frame, nullptr)) ||
        FAILED(frame->Initialize(nullptr)) || FAILED(frame->SetSize(pw, ph)) || FAILED(frame->SetPixelFormat(&pixel)) ||
        FAILED(frame->WriteSource(bitmap.Get(), nullptr)) || FAILED(frame->Commit()) || FAILED(encoder->Commit()))
        error = L"The PNG could not be written to " + path + L".";
    readable->Unmap();
    return error;
}

void App::PaintDiagram(float w, float h) {
    DiagramDialog& g = diagram_;
    if (!FindWorkspaceById(g.workspace)) {
        g.open = false;
        return;
    }
    const Theme& t = theme;
    const float age = static_cast<float>(ui.now - g.openedAt);
    const float a = std::clamp(age / 0.15f, 0.0f, 1.0f);
    if (a < 1) ui.RequestAnimationFrame();
    ui.Fill(D2D1::RectF(0, 0, w, h), WithAlpha(t.overlay, t.overlay.a * a));
    const Rect d = MakeRect(24, std::round(24 + (1 - a) * 12), w - 48, h - 48);
    ui.FillRound(d, 8, WithAlpha(t.dialog, a));
    ui.StrokeRound(Inflate(d, 0.5f, 0.5f), 8.5f, t.cardStroke);
    const float L = d.left + 20, R = d.right - 20;
    const std::wstring title = L"ER diagram  \u00B7  " + Widen(g.schema) + (g.focus.empty() ? L"" : L"." + Widen(g.focus) + L" and its neighbours");
    ui.Text(title, D2D1::RectF(L, d.top + 14, R - 520, d.top + 46), Font::Subtitle, t.text);
    // The buttons, right to left.
    float bx = R;
    auto button = [&](const char* key, std::wstring_view label, wchar_t glyph, ButtonStyle style, bool enabled) {
        const float bw = ui.ButtonWidth(label, glyph);
        bx -= bw;
        const bool clicked = ui.Button(MakeId(key), MakeRect(bx, d.top + 14, bw, 32), label, glyph, style, enabled);
        bx -= 8;
        return clicked;
    };
    const bool ready = !g.loading && g.error.empty();
    if (button("diagram.close", L"Close", 0, ButtonStyle::Standard, true)) {
        g.open = false;
        ui.focus = 0;
        return;
    }
    if (button("diagram.save", L"Save as PNG or SVG\u2026", L'\uE74E', ButtonStyle::Accent, ready)) Defer([this] { ExportDiagram(); });
    if (button("diagram.fit", L"Fit", L'\uE9A6', ButtonStyle::Subtle, ready)) g.fitPending = true;
    if (button("diagram.layout", L"Lay out again", L'\uE8CB', ButtonStyle::Subtle, ready)) g.laidOut = false;

    const Rect canvas = D2D1::RectF(d.left + 12, d.top + 60, d.right - 12, d.bottom - 40);
    ui.FillRound(canvas, 4, t.grid);
    ui.StrokeRound(Inflate(canvas, -0.5f, -0.5f), 4, t.cardStroke);
    const float footY = canvas.bottom + 8;
    if (g.loading || !g.error.empty()) {
        ui.Text(g.loading ? L"Reading the tables and their keys\u2026" : g.error, Inflate(canvas, -20, -16), Font::Body,
                g.loading ? t.textTertiary : t.danger, DWRITE_TEXT_ALIGNMENT_LEADING, DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        if (g.loading) ui.RequestAnimationFrame();
        return;
    }
    er::Diagram& dg = g.diagram;
    if (!g.laidOut) {
        // Each table as wide as its name or its widest column needs, within reason.
        for (auto& tb : dg.tables) {
            float width = ui.Measure(Widen(tb.name), Font::BodyStrong) + 28;
            for (const auto& c : tb.columns)
                width = std::max(width, er::MarkWidth(tb) + ui.Measure(Widen(c.name), Font::CaptionStrong) + 18 + ui.Measure(Widen(c.type), Font::Caption) + 10);
            tb.w = std::clamp(std::ceil(width), 150.0f, 420.0f);
            tb.h = er::Height(tb);
        }
        er::Layout(dg);
        g.laidOut = true;
        g.fitPending = true;
        g.selected = -1;
    }
    float bl, bt, br, bb;
    er::Bounds(dg, bl, bt, br, bb);
    if (g.fitPending) {
        const float m = 30;
        g.zoom = std::clamp(std::min((RectWidth(canvas) - 2 * m) / std::max(1.0f, br - bl), (RectHeight(canvas) - 2 * m) / std::max(1.0f, bb - bt)),
                            0.1f, 1.25f);
        g.panX = (RectWidth(canvas) - (br - bl) * g.zoom) / 2 - bl * g.zoom;
        g.panY = (RectHeight(canvas) - (bb - bt) * g.zoom) / 2 - bt * g.zoom;
        if ((bb - bt) * g.zoom > RectHeight(canvas) - 2 * m) g.panY = m - bt * g.zoom;  // a tall one: from the top
        g.fitPending = false;
    }
    // Input: the mouse in diagram units.
    const Id cid = MakeId("diagram.canvas");
    const bool over = ui.Hovered(cid, canvas);
    const float mx = (ui.in.mouseX - canvas.left - g.panX) / g.zoom, my = (ui.in.mouseY - canvas.top - g.panY) / g.zoom;
    int hit = -1;
    for (int i = static_cast<int>(dg.tables.size()) - 1; i >= 0 && over; --i) {
        const er::Table& tb = dg.tables[static_cast<size_t>(i)];
        if (mx >= tb.x && mx <= tb.x + tb.w && my >= tb.y && my <= tb.y + tb.h) {
            hit = i;
            break;
        }
    }
    if (over && ui.in.wheel != 0) {  // zoom about the mouse
        const float z = std::clamp(g.zoom * std::pow(1.15f, ui.in.wheel), 0.08f, 3.0f);
        g.panX = ui.in.mouseX - canvas.left - mx * z;
        g.panY = ui.in.mouseY - canvas.top - my * z;
        g.zoom = z;
    }
    if (over && ui.in.leftPressed) {
        ui.active = cid;
        g.dragTable = hit;
        g.selected = hit;
        g.lastX = ui.in.mouseX;
        g.lastY = ui.in.mouseY;
        if (ui.in.doubleClick && hit >= 0) {
            const sqc::ObjectInfo object{g.schema, dg.tables[static_cast<size_t>(hit)].name, sqc::ObjectType::Table, {}};
            g.open = false;
            ui.active = 0;
            Defer([this, object] { ShowObject(object); });
            return;
        }
    }
    if (ui.active == cid) {
        if (ui.in.leftDown) {
            const float dx = ui.in.mouseX - g.lastX, dy = ui.in.mouseY - g.lastY;
            if (g.dragTable >= 0) {
                dg.tables[static_cast<size_t>(g.dragTable)].x += dx / g.zoom;
                dg.tables[static_cast<size_t>(g.dragTable)].y += dy / g.zoom;
            } else {
                g.panX += dx;
                g.panY += dy;
            }
            g.lastX = ui.in.mouseX;
            g.lastY = ui.in.mouseY;
        } else {
            ui.active = 0;
        }
    }
    // The drawing, under the pan and zoom.
    ui.PushClip(Inflate(canvas, -1, -1));
    D2D1_MATRIX_3X2_F old;
    ui.dc->GetTransform(&old);
    ui.dc->SetTransform(D2D1::Matrix3x2F::Scale(g.zoom, g.zoom) * D2D1::Matrix3x2F::Translation(canvas.left + g.panX, canvas.top + g.panY) * old);
    Draw(ui, dg, Screen(t), g.selected);
    ui.dc->SetTransform(old);
    ui.PopClip();
    if (hit >= 0 && ui.active != cid) ui.Tooltip(L"Drag to move  \u00B7  double-click to open in the schema browser");

    // Footer.
    std::wstring foot = sqc::FormatCount(dg.tables.size()) + (dg.tables.size() == 1 ? L" table" : L" tables") + L"  \u00B7  " +
                        sqc::FormatCount(dg.links.size()) + (dg.links.size() == 1 ? L" foreign key" : L" foreign keys") +
                        L"  \u00B7  drag the background to move around, the wheel to zoom  \u00B7  " +
                        std::to_wstring(static_cast<int>(std::round(g.zoom * 100))) + L"%";
    if (!g.note.empty() && ui.now - g.noteAt < 6) foot = g.note;
    ui.Text(foot, D2D1::RectF(L, footY, R, footY + 24), Font::Caption, t.textSecondary);
}
