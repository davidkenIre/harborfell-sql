// The value viewer (issue #97): a cell's value in full, the way it reads best - text, JSON or
// XML laid out, a hex dump, or the picture a BLOB holds. It replaces the plain message box that
// double-clicking a cell used to open.
//
// A text value is in the grid whole (every engine fetches CLOBs and TEXT inline). A binary one
// is not: the grid keeps a hex preview of the first bytes, because a thousand rows of
// megabyte BLOBs rendered as hex would be gigabytes nobody reads. So the viewer reads the whole
// value when it opens, by the row's key: it asks for the table's columns and keys (the same
// check Edit makes, issue #85), then SELECTs that one column of that one row on the query
// connection - the one the grid's Save wrote with, so a value saved and not yet committed reads
// as saved.
//
// While the grid is being edited, Load from file puts a file into the cell (text, or bytes for a
// binary column); Save then writes it like any other edit.

#include <algorithm>
#include <wincodec.h>

#include "App.h"
#include "ShellOps.h"
#include "Text.h"
#include "ValueView.h"

using sqc::Narrow;
using sqc::Widen;
namespace value = sqc::value;

namespace {

uint64_t g_valueRequest = 5000;
constexpr size_t kMaxLoadBytes = 16u * 1024 * 1024;  // MySQL's default max_allowed_packet, roughly, as hex
constexpr size_t kOracleMaxBinary = 2000;            // HEXTORAW of a literal: Oracle's limit for RAW in SQL

std::wstring Upper(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(towupper(c));
    return s;
}

std::wstring Extension(const ValueViewer& v) {
    if (!v.imageFormat.empty()) {
        std::wstring e = Widen(v.imageFormat);
        for (auto& c : e) c = static_cast<wchar_t>(towlower(c));
        return e == L"jpeg" ? L"jpg" : e == L"tiff" ? L"tif" : e;
    }
    if (v.formatKind == L"JSON") return L"json";
    if (v.formatKind == L"XML") return L"xml";
    return v.cell.binary ? L"bin" : L"txt";
}

}  // namespace

bool App::ViewerSourceValid() const {
    if (!viewer_.doc || !viewer_.rs) return false;
    for (const auto& d : docs)
        if (d.get() == viewer_.doc)
            for (const auto& r : d->results)
                if (r.get() == viewer_.rs)
                    return viewer_.row >= 0 && viewer_.row < static_cast<int>(r->data.rows.size()) && viewer_.col >= 0 &&
                           viewer_.col < static_cast<int>(r->data.columns.size());
    return false;
}

void App::OpenValueViewer(Document* doc, ResultSet& rs, int row, int col) {
    if (row < 0 || col < 0 || row >= static_cast<int>(rs.data.rows.size()) || col >= static_cast<int>(rs.data.columns.size())) return;
    if (doc && std::none_of(doc->results.begin(), doc->results.end(), [&](const auto& r) { return r.get() == &rs; }))
        doc = nullptr;  // a grid outside the tab's results (a menu opened from the schema browser)
    viewer_ = {};
    viewer_.open = true;
    viewer_.doc = doc;
    viewer_.rs = &rs;
    viewer_.row = row;
    viewer_.col = col;
    viewer_.title = Widen(rs.data.columns[col].name) + L"  \u00B7  row " + std::to_wstring(row + 1);
    viewer_.columnType = Widen(rs.data.columns[col].type);
    viewer_.openedAt = Now();
    const sqc::Cell& cell = rs.data.rows[row][col];
    SetViewerValue(cell, !(cell.binary && cell.truncated), false);
    if (!viewer_.whole) {
        // Only the start: read the whole by the row's key, once the key is known.
        if (!doc || !Connected()) {
            viewer_.note = L"Showing the first " + value::FormatSize(viewer_.bytes.size()) + L" of " + value::FormatSize(cell.size) +
                           L". Open the rows in the SQL editor to read all of it.";
        } else if (rs.edit.targetReady) {
            RequestWholeValue();
        } else if (CheckEditTarget(rs, false)) {
            viewer_.loading = true;
        } else {
            viewer_.note = L"Showing the first " + value::FormatSize(viewer_.bytes.size()) + L" of " + value::FormatSize(cell.size) +
                           L": " + rs.edit.reason;
        }
    }
    Invalidate();
}

// The value to show: what it is decides the mode it opens in.
void App::SetViewerValue(sqc::Cell cell, bool whole, bool raw) {
    ValueViewer& v = viewer_;
    v.cell = std::move(cell);
    v.whole = whole;
    v.bytes.clear();
    v.formatKind.clear();
    v.formatted.clear();
    v.formatError.clear();
    v.imageFormat.clear();
    v.bitmap.Reset();
    v.decodeFailed = false;
    v.lines.clear();
    v.linesWidth = 0;
    v.scroll = 0;
    if (v.cell.null) {
        v.mode = ValueViewer::Mode::Text;
        return;
    }
    if (v.cell.binary) {
        // The bytes themselves (read whole), or the grid's hex of them.
        if (raw) {
            v.bytes = v.cell.text;
        } else {
            std::string parsed;
            if (value::ParseHex(v.cell.text, parsed)) v.bytes = std::move(parsed);
        }
        v.imageFormat = value::ImageFormat(v.bytes);
        // Bytes that are text after all (a BLOB of JSON, say) read as text too.
        if (v.imageFormat.empty() && v.whole && !value::LooksBinary(v.bytes)) {
            std::string out, error;
            if (value::LooksJson(v.bytes) && value::FormatJson(v.bytes, out, error)) {
                v.formatKind = L"JSON";
                v.formatted = Widen(out);
            } else if (value::LooksXml(v.bytes) && value::FormatXml(v.bytes, out, error)) {
                v.formatKind = L"XML";
                v.formatted = Widen(out);
            }
        }
        v.mode = !v.imageFormat.empty() && v.whole ? ValueViewer::Mode::Image
                 : !v.formatKind.empty()           ? ValueViewer::Mode::Formatted
                                                   : ValueViewer::Mode::Hex;
        return;
    }
    v.bytes = v.cell.text;
    std::string out, error;
    if (value::LooksJson(v.cell.text)) {
        v.formatKind = L"JSON";
        if (value::FormatJson(v.cell.text, out, error))
            v.formatted = Widen(out);
        else
            v.formatError = Widen(error);
    } else if (value::LooksXml(v.cell.text)) {
        v.formatKind = L"XML";
        if (value::FormatXml(v.cell.text, out, error))
            v.formatted = Widen(out);
        else
            v.formatError = Widen(error);
    }
    v.mode = !v.formatted.empty() ? ValueViewer::Mode::Formatted : ValueViewer::Mode::Text;
}

void App::ViewerTargetChecked(ResultSet& rs) {
    if (!viewer_.open || viewer_.rs != &rs || !viewer_.loading) return;
    viewer_.loading = false;
    if (rs.edit.targetReady) {
        RequestWholeValue();
    } else {
        viewer_.note = L"Showing the first " + value::FormatSize(viewer_.bytes.size()) + L" of " + value::FormatSize(viewer_.cell.size) +
                       L": " + rs.edit.reason;
    }
}

void App::RequestWholeValue() {
    if (!ViewerSourceValid() || !Connected()) return;
    ResultSet& rs = *viewer_.rs;
    // The key as fetched: an edited key cell would find no row.
    sqc::Row original = rs.data.rows[viewer_.row];
    for (const auto& [cell, was] : rs.edit.originals)
        if (cell.first == viewer_.row && static_cast<size_t>(cell.second) < original.size()) original[cell.second] = was;
    const std::wstring sql = sqc::edit::ValueQuery(rs.edit.target, viewer_.col, original, CurrentDialect());
    if (sql.empty()) {
        viewer_.note = L"Showing the first " + value::FormatSize(viewer_.bytes.size()) + L" of " + value::FormatSize(viewer_.cell.size) +
                       L": the row's key is not all in the result.";
        return;
    }
    viewer_.loading = true;
    viewer_.request = ++g_valueRequest;
    session_->LoadValue(Narrow(sql), viewer_.request);
}

void App::OnValueLoaded(const sqc::SessionEvent& e) {
    if (!viewer_.open || e.run != viewer_.request) return;
    viewer_.loading = false;
    if (e.error || e.rows.empty() || e.rows[0].empty()) {
        viewer_.note = L"Couldn't read the whole value: " + Widen(e.message);
        Invalidate();
        return;
    }
    sqc::Cell cell = e.rows[0][0];
    if (cell.binary) {
        cell.size = cell.text.size();
        cell.truncated = false;
    }
    SetViewerValue(std::move(cell), true, true);
    viewer_.note.clear();
    Invalidate();
}

void App::SaveViewerValue() {
    ValueViewer& v = viewer_;
    if (v.cell.null || !v.whole) return;
    std::wstring name = Widen(v.rs && v.col >= 0 && v.col < static_cast<int>(v.rs->data.columns.size()) ? v.rs->data.columns[v.col].name : "value");
    for (auto& c : name)
        if (wcschr(L"\\/:*?\"<>|", c)) c = L'_';
    auto path = shell::PickSaveFile(hwnd_, shell::FileKind::Value, name + L"." + Extension(v));
    if (!path) return;
    std::wstring error;
    // The value as it is - the bytes, or the text as UTF-8 - not as laid out here.
    if (!shell::WriteBytes(*path, v.cell.binary ? v.bytes : v.cell.text, error))
        ShowMessage(L"Couldn't save the value", error);
    else
        v.note = L"Saved " + value::FormatSize(v.cell.binary ? v.bytes.size() : v.cell.text.size()) + L" to " + shell::FileName(*path) + L".";
}

void App::LoadViewerValue() {
    ValueViewer& v = viewer_;
    if (!ViewerSourceValid()) return;
    ResultSet& rs = *v.rs;
    auto path = shell::PickOpenFile(hwnd_, shell::FileKind::Value, L"Load a file into the cell");
    if (!path || !ViewerSourceValid()) return;
    std::string bytes;
    std::wstring error;
    if (!shell::ReadBytes(*path, bytes, kMaxLoadBytes, error)) {
        ShowMessage(L"Couldn't load the file", error);
        return;
    }
    sqc::Cell cell;
    if (BinaryColumn(rs, v.col) || (rs.data.columns[v.col].type.empty() && value::LooksBinary(bytes))) {
        if (CurrentDialect() == sqc::Dialect::Oracle && bytes.size() > kOracleMaxBinary) {
            ShowMessage(L"Too large for Oracle here",
                        L"Oracle takes at most 2,000 bytes of binary in a statement, and this file is " + value::FormatSize(bytes.size()) +
                            L". Loading larger files needs bind variables, which grid edits do not use yet.");
            return;
        }
        cell = sqc::Cell{"0x" + value::ToHex(bytes), false, true, false, bytes.size()};
    } else {
        if (bytes.rfind("\xEF\xBB\xBF", 0) == 0) bytes.erase(0, 3);  // a BOM is not part of the text
        if (value::LooksBinary(bytes)) {
            ShowMessage(L"Not text", L"This column holds text, and the file is not UTF-8 text.");
            return;
        }
        cell = sqc::Cell{std::move(bytes), false};
    }
    SetEditedCell(rs, v.row, v.col, cell);
    SetViewerValue(cell, true, false);
    v.note = L"Loaded from " + shell::FileName(*path) + L": Save above the grid writes it.";
}

// Copy takes what is shown: the laid-out JSON or XML, the text, or bytes as 0x hex.
void CopyViewerValue(const ValueViewer& v) {
    if (v.cell.null) return;
    SetClipboardText(v.mode == ValueViewer::Mode::Formatted ? v.formatted
                     : v.cell.binary                         ? L"0x" + Widen(value::ToHex(v.bytes))
                                                             : Widen(v.cell.text));
}

bool App::ValueViewerKey(UINT key) {
    if (key == VK_ESCAPE) {
        viewer_.open = false;
        viewer_.bitmap.Reset();
        return true;
    }
    if (key == 'C' && ui.in.ctrl) {
        CopyViewerValue(viewer_);
        return true;
    }
    return true;  // modal: no key reaches the page under it
}

void App::PaintValueViewer(float w, float h) {
    ValueViewer& v = viewer_;
    const Theme& t = theme;
    const float age = static_cast<float>(ui.now - v.openedAt);
    const float a = std::clamp(age / 0.15f, 0.0f, 1.0f);
    if (a < 1) ui.RequestAnimationFrame();
    ui.Fill(D2D1::RectF(0, 0, w, h), WithAlpha(t.overlay, t.overlay.a * a));
    const float dw = std::min(1000.0f, w - 64), dh = std::min(760.0f, h - 64);
    const Rect d = MakeRect(std::round((w - dw) / 2), std::round((h - dh) / 2 + (1 - a) * 12), dw, dh);
    const float footerH = 72;
    for (int i = 1; i <= 6; ++i)
        ui.FillRound(Inflate(D2D1::RectF(d.left, d.top + 4, d.right, d.bottom + 4), i * 2.5f, i * 2.5f), 8 + i * 2.5f,
                     Rgb(0x000000, 0.035f * a));
    ui.FillRound(d, 8, WithAlpha(t.dialog, a));
    ui.PushClip(D2D1::RectF(d.left, d.bottom - footerH, d.right, d.bottom));
    ui.FillRound(d, 8, WithAlpha(t.dialogFooter, a));
    ui.PopClip();
    ui.Line(d.left, d.bottom - footerH, d.right, d.bottom - footerH, t.divider);
    ui.StrokeRound(Inflate(d, 0.5f, 0.5f), 8.5f, t.cardStroke);

    // Header: the column and row, then what the value is.
    ui.Text(v.title, D2D1::RectF(d.left + 24, d.top + 18, d.right - 24, d.top + 46), Font::Subtitle, t.text);
    std::wstring what = v.columnType.empty() ? std::wstring() : Upper(v.columnType) + L"  \u00B7  ";
    const auto lineCount = static_cast<uint64_t>(std::count(v.cell.text.begin(), v.cell.text.end(), '\n') + 1);
    if (v.cell.null)
        what += L"NULL";
    else if (v.cell.binary)
        what += value::FormatSize(v.cell.size ? v.cell.size : v.bytes.size()) +
                (v.imageFormat.empty() ? std::wstring() : L"  \u00B7  " + Widen(v.imageFormat) + L" image") +
                (v.imageW ? L"  \u00B7  " + std::to_wstring(v.imageW) + L" \u00D7 " + std::to_wstring(v.imageH) : L"");
    else
        what += sqc::FormatCount(lineCount) + (lineCount == 1 ? L" line  \u00B7  " : L" lines  \u00B7  ") +
                value::FormatSize(v.cell.text.size()) + (v.formatKind.empty() ? L"" : L"  \u00B7  " + v.formatKind);
    if (v.loading) what += L"  \u00B7  reading the whole value\u2026";
    ui.Text(what, D2D1::RectF(d.left + 24, d.top + 48, d.right - 24, d.top + 68), Font::Caption, t.textSecondary);

    // The modes this value has.
    std::vector<ValueViewer::Mode> modes;
    std::vector<std::wstring_view> labels;
    if (!v.cell.binary || !v.formatKind.empty()) {
        modes.push_back(ValueViewer::Mode::Text);
        labels.push_back(L"Text");
    }
    if (!v.formatKind.empty()) {
        modes.push_back(ValueViewer::Mode::Formatted);
        labels.push_back(v.formatKind);
    }
    if (!v.cell.null) {
        modes.push_back(ValueViewer::Mode::Hex);
        labels.push_back(L"Hex");
    }
    if (!v.imageFormat.empty() && v.whole) {
        modes.push_back(ValueViewer::Mode::Image);
        labels.push_back(L"Image");
    }
    float top = d.top + 78;
    if (modes.size() > 1) {
        int sel = 0;
        for (size_t i = 0; i < modes.size(); ++i)
            if (modes[i] == v.mode) sel = static_cast<int>(i);
        const float sw = 90.0f * labels.size();
        const int picked = ui.Segmented(MakeId("viewer.mode"), MakeRect(d.left + 24, top, sw, 30), labels, sel);
        if (picked >= 0 && picked < static_cast<int>(modes.size()) && modes[picked] != v.mode) {
            v.mode = modes[picked];
            v.scroll = 0;
        }
        top += 40;
    }
    if (!v.note.empty() || !v.formatError.empty()) {
        const std::wstring& n = !v.note.empty() ? v.note : (L"Not laid out as " + v.formatKind + L": " + v.formatError);
        ui.Text(n, D2D1::RectF(d.left + 24, top, d.right - 24, top + 20), Font::Caption, v.note.empty() ? t.warning : t.textSecondary);
        top += 26;
    }

    // The value.
    const Rect box = D2D1::RectF(d.left + 24, top, d.right - 24, d.bottom - footerH - 16);
    ui.FillRound(box, 4, t.editor);
    ui.StrokeRound(Inflate(box, -0.5f, -0.5f), 4, t.controlStroke);
    const Rect inner = D2D1::RectF(box.left + 10, box.top + 8, box.right - 18, box.bottom - 8);
    const Id boxId = MakeId("viewer.value");
    if (v.cell.null) {
        ui.Text(L"NULL", inner, Font::GridItalic, t.gridNull, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else if (v.mode == ValueViewer::Mode::Image) {
        if ((!v.bitmap || v.bitmapDc != ui.dc) && !v.decodeFailed) {
            // Decoded once per device: WIC reads it from memory, Direct2D draws it.
            v.bitmap.Reset();
            v.bitmapDc = ui.dc;
            IWICImagingFactory* wic = gfx_.Wic();
            ComPtr<IWICStream> stream;
            ComPtr<IWICBitmapDecoder> decoder;
            ComPtr<IWICBitmapFrameDecode> frame;
            ComPtr<IWICFormatConverter> converter;
            const bool ok =
                wic && SUCCEEDED(wic->CreateStream(&stream)) &&
                SUCCEEDED(stream->InitializeFromMemory(reinterpret_cast<BYTE*>(v.bytes.data()), static_cast<DWORD>(v.bytes.size()))) &&
                SUCCEEDED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)) &&
                SUCCEEDED(decoder->GetFrame(0, &frame)) && SUCCEEDED(wic->CreateFormatConverter(&converter)) &&
                SUCCEEDED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                                WICBitmapPaletteTypeMedianCut)) &&
                SUCCEEDED(converter->GetSize(&v.imageW, &v.imageH)) &&
                SUCCEEDED(ui.dc->CreateBitmapFromWicBitmap(converter.Get(), nullptr, &v.bitmap));
            if (!ok) {
                v.bitmap.Reset();
                v.decodeFailed = true;
            }
        }
        if (v.bitmap) {
            // Fitted to the box, never enlarged past its own size (a 16-pixel icon stays crisp).
            const float scale = std::min({1.0f, RectWidth(inner) / std::max(1u, v.imageW), RectHeight(inner) / std::max(1u, v.imageH)});
            const float iw = v.imageW * scale, ih = v.imageH * scale;
            const D2D1_RECT_F dest = MakeRect(std::round(inner.left + (RectWidth(inner) - iw) / 2),
                                              std::round(inner.top + (RectHeight(inner) - ih) / 2), iw, ih);
            ui.dc->DrawBitmap(v.bitmap.Get(), &dest, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        } else {
            ui.Text(L"Windows could not decode this " + Widen(v.imageFormat) + L" image. Hex shows its bytes.", inner, Font::Body,
                    t.textSecondary, DWRITE_TEXT_ALIGNMENT_CENTER);
        }
    } else {
        const float charW = std::max(1.0f, ui.Measure(L"0000000000", Font::Mono) / 10);
        const float lineH = 18;
        const float textW = RectWidth(inner);
        size_t lineCount = 0;
        if (v.mode == ValueViewer::Mode::Hex) {
            lineCount = (v.bytes.size() + value::kHexBytesPerLine - 1) / value::kHexBytesPerLine;
        } else {
            if (v.linesMode != v.mode || std::abs(v.linesWidth - textW) > 0.5f || v.lines.empty()) {
                // Lines broken at the width: the font is fixed-width, so by count of characters.
                v.shown = v.mode == ValueViewer::Mode::Formatted ? v.formatted : Widen(v.cell.binary ? v.bytes : v.cell.text);
                v.lines.clear();
                const size_t perLine = std::max<size_t>(8, static_cast<size_t>(textW / charW));
                size_t start = 0;
                const size_t n = v.shown.size();
                while (start <= n) {
                    size_t end = v.shown.find(L'\n', start);
                    if (end == std::wstring::npos) end = n;
                    size_t len = end - start;
                    if (len && v.shown[start + len - 1] == L'\r') --len;
                    do {
                        const size_t take = std::min(len, perLine);
                        v.lines.emplace_back(start, take);
                        start += take;
                        len -= take;
                    } while (len > 0);
                    start = end + 1;
                    if (end == n) break;
                }
                v.linesMode = v.mode;
                v.linesWidth = textW;
            }
            lineCount = v.lines.size();
        }
        const float contentH = lineCount * lineH;
        if (ui.Hovered(boxId, box)) v.scroll -= ui.in.wheel * lineH * 3;
        v.scroll = std::clamp(v.scroll, 0.0f, std::max(0.0f, contentH - RectHeight(inner)));
        ui.PushClip(inner);
        const size_t first = static_cast<size_t>(v.scroll / lineH);
        for (size_t i = first; i < lineCount; ++i) {
            const float y = inner.top + i * lineH - v.scroll;
            if (y > inner.bottom) break;
            const Rect lr = D2D1::RectF(inner.left, y, inner.right + 400, y + lineH);
            if (v.mode == ValueViewer::Mode::Hex)
                ui.Text(Widen(value::HexLine(v.bytes, i * value::kHexBytesPerLine)), lr, Font::Mono, t.text);
            else
                ui.Text(std::wstring_view(v.shown).substr(v.lines[i].first, v.lines[i].second), lr, Font::Mono, t.text);
        }
        ui.PopClip();
        ui.ScrollBar(MakeId("viewer.scroll"), D2D1::RectF(box.right - 12, box.top, box.right, box.bottom), v.scroll, contentH,
                     RectHeight(inner));
    }

    // Footer: Copy, Save to file, Load from file (while editing), Close.
    const float by = d.bottom - footerH + 20, bw = 150;
    float x = d.left + 24;
    const bool editable = ViewerSourceValid() && v.rs->edit.status == ResultEdit::Status::On && !v.doc->running &&
                          v.col < static_cast<int>(v.rs->edit.target.columns.size()) && !v.rs->edit.target.columns[v.col].empty();
    if (ui.Button(MakeId("viewer.copy"), MakeRect(x, by, bw, 32), L"Copy", L'\uE8C8', ButtonStyle::Standard, !v.cell.null && v.whole))
        CopyViewerValue(v);
    x += bw + 8;
    const Id saveId = MakeId("viewer.save");
    const Rect saveR = MakeRect(x, by, bw, 32);
    if (ui.Button(saveId, saveR, L"Save to file\u2026", L'\uE74E', ButtonStyle::Standard, !v.cell.null && v.whole))
        Defer([this] { SaveViewerValue(); });
    if (ui.Hovered(saveId, saveR) && !v.whole) ui.Tooltip(L"Only the start of the value is here");
    x += bw + 8;
    const Id loadId = MakeId("viewer.load");
    const Rect loadR = MakeRect(x, by, bw + 20, 32);
    if (ui.Button(loadId, loadR, L"Load from file\u2026", L'\uE8E5', ButtonStyle::Standard, editable))
        Defer([this] { LoadViewerValue(); });
    if (ui.Hovered(loadId, loadR))
        ui.Tooltip(editable ? L"Put a file's contents in the cell; Save above the grid writes it"
                            : L"Turn on Edit above the grid to load a file into the cell");
    if (ui.Button(MakeId("viewer.close"), MakeRect(d.right - 24 - 120, by, 120, 32), L"Close", 0, ButtonStyle::Accent)) {
        v.open = false;
        v.bitmap.Reset();
    }
}
