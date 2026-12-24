// The import dialog (issue #91): a CSV or Excel file into a table - a new one, created from the
// file's columns with types guessed from their values, or one that is there, its columns
// matched to the file's by name.
//
// The file is read and parsed here, on the UI thread, once per change of how to read it (the
// delimiter, the header row, the sheet): a file worth importing interactively parses in well
// under a second, and doing it here keeps the preview, the guesses and the rows loaded the same
// table. The loading itself is a Session job on the query connection (Session::Import), so it
// is in the tab's transaction: Commit and Rollback on the toolbar apply to it, and "Leave in
// the transaction" means exactly that.
//
// Rejected for now: bind variables for the rows. The binds of issue #87 are one statement's
// values; a multi-row INSERT of literals goes through the same SqlLiteral / edit::Literal
// quoting the grid's Save uses (issue #85), and a batch is one round trip instead of hundreds.

#include <algorithm>
#include <filesystem>

#include "App.h"
#include "FileLog.h"
#include "Import.h"
#include "ShellOps.h"
#include "Sql.h"
#include "Text.h"

using sqc::Narrow;
using sqc::Widen;
namespace imp = sqc::import;

namespace {

uint64_t g_importRequest = 900000;  // Columns events: above the edit (1000+) and viewer (5000+) requests
constexpr size_t kMaxFileBytes = 512u * 1024 * 1024;
constexpr size_t kPreviewRows = 200;
constexpr float kRowH = 36;

std::wstring Lower(std::wstring s) {
    for (auto& c : s) c = static_cast<wchar_t>(towlower(c));
    return s;
}

const wchar_t* KindWord(imp::Kind k) {
    switch (k) {
        case imp::Kind::Integer: return L"whole numbers";
        case imp::Kind::Decimal: return L"numbers";
        case imp::Kind::Date: return L"dates";
        case imp::Kind::DateTime: return L"dates and times";
        default: return L"text";
    }
}

}  // namespace

void App::OpenImport(const std::string& schema, const sqc::ObjectInfo* table) {
    if (!Connected()) return;
    ImportDialog& m = importer_;
    m = ImportDialog{};
    m.open = true;
    m.workspace = ws_->id;
    m.schema = schema;
    m.openedAt = ui.now;
    if (table) {
        m.existing = *table;
        m.toNew = false;
        m.columnsRequest = g_importRequest++;
        m.columnsLoading = true;
        session_->LoadEditInfo(*table, m.columnsRequest);
    }
    Defer([this] { ChooseImportFile(); });
    Invalidate();
}

bool App::ImportValid() const { return importer_.open && ws_->id == importer_.workspace && Connected(); }

void App::ChooseImportFile() {
    ImportDialog& m = importer_;
    if (!ImportValid() || m.running) return;
    auto path = shell::PickOpenFile(hwnd_, shell::FileKind::Import, L"Import a CSV or Excel file");
    if (!path || !ImportValid()) return;
    std::wstring ext = Lower(std::filesystem::path(*path).extension().wstring());
    m.readError.clear();
    m.text.clear();
    m.bytes.clear();
    m.sheets.clear();
    m.sheet = 0;
    m.finished = false;
    m.result.clear();
    m.refused.clear();
    m.xlsx = ext == L".xlsx" || ext == L".xlsm";
    m.path = *path;
    std::wstring error;
    if (m.xlsx) {
        std::string err;
        if (!shell::ReadBytes(*path, m.bytes, kMaxFileBytes, error)) {
            m.readError = error;
        } else if (!imp::XlsxSheets(m.bytes, m.sheets, err)) {
            m.readError = Widen(err);
        }
    } else {
        std::wstring text;
        if (!shell::ReadTextFile(*path, text, error))
            m.readError = error;
        else
            m.text = Narrow(text);  // UTF-8 whatever the file was (UTF-16, ANSI from Excel's "CSV")
    }
    if (m.toNew || m.tableName.empty()) {
        std::vector<std::wstring> taken;
        m.tableName = imp::ColumnName(Narrow(std::filesystem::path(*path).stem().wstring()), CurrentDialect(), taken);
        m.tableBox = {};
    }
    ParseImportFile();
}

void App::ParseImportFile() {
    ImportDialog& m = importer_;
    m.table.reset();
    m.preview = {};
    m.previewGrid = {};
    m.guesses.clear();
    m.newColumns.clear();
    if (!m.readError.empty() || m.path.empty()) return;
    auto table = std::make_shared<imp::Table>();
    if (m.xlsx) {
        std::string err;
        if (!imp::ReadXlsx(m.bytes, static_cast<size_t>(m.sheet), m.header, *table, err)) {
            m.readError = Widen(err);
            return;
        }
    } else {
        static const char delims[] = {0, ',', ';', '\t', '|'};
        m.detected = m.delimiter == 0 ? imp::DetectDelimiter(m.text) : delims[m.delimiter];
        *table = imp::ParseCsv(m.text, m.detected, m.header);
    }
    if (table->header.empty()) {
        m.readError = L"The file has no columns.";
        return;
    }
    const sqc::Dialect dialect = CurrentDialect();
    m.guesses = imp::GuessColumns(*table, static_cast<imp::DateOrder>(m.dates));
    std::vector<std::wstring> taken;
    for (size_t c = 0; c < table->header.size(); ++c) {
        ImportDialog::NewColumn n;
        n.name = imp::ColumnName(table->header[c], dialect, taken);
        n.type = imp::SqlType(m.guesses[c], dialect);
        m.newColumns.push_back(std::move(n));
        m.preview.columns.push_back({table->header[c], Narrow(m.newColumns.back().type), m.guesses[c].kind == imp::Kind::Integer || m.guesses[c].kind == imp::Kind::Decimal});
    }
    for (size_t r = 0; r < table->rows.size() && r < kPreviewRows; ++r) {
        sqc::Row row;
        for (const auto& v : table->rows[r]) row.push_back(sqc::Cell{v, false});
        m.preview.rows.push_back(std::move(row));
    }
    m.preview.complete = true;
    m.table = std::move(table);
    MapImportColumns();
}

// Each column of the table that is there takes the file's column of the same name (as a column
// name would be made of it: "Order Date" is ORDER_DATE); with no header row, and no names to go
// by, they go in order.
void App::MapImportColumns() {
    ImportDialog& m = importer_;
    m.mapping.assign(m.tableColumns.size(), -1);
    if (!m.table) return;
    const sqc::Dialect dialect = CurrentDialect();
    bool any = false;
    for (size_t i = 0; i < m.tableColumns.size(); ++i) {
        std::vector<std::wstring> none;
        const std::wstring want = Lower(Widen(m.tableColumns[i].name));
        for (size_t c = 0; c < m.table->header.size(); ++c) {
            std::vector<std::wstring> taken;
            if (Lower(Widen(m.table->header[c])) == want || Lower(imp::ColumnName(m.table->header[c], dialect, taken)) == want) {
                m.mapping[i] = static_cast<int>(c);
                any = true;
                break;
            }
        }
    }
    if (!any && !m.header)
        for (size_t i = 0; i < m.mapping.size() && i < m.table->header.size(); ++i) m.mapping[i] = static_cast<int>(i);
}

bool App::OnImportColumns(const sqc::SessionEvent& e) {
    ImportDialog& m = importer_;
    if (!m.open || m.columnsRequest == 0 || e.run != m.columnsRequest) return false;
    m.columnsLoading = false;
    if (e.error) {
        m.columnsError = Widen(e.message);
    } else {
        m.tableColumns = e.tableColumns;
        MapImportColumns();
    }
    Invalidate();
    return true;
}

// The plan the Import button runs, or why there is none yet.
std::wstring App::BuildImportPlan(imp::Plan& plan) const {
    const ImportDialog& m = importer_;
    if (!m.table) return L"Choose a file to import.";
    if (m.table->rows.empty()) return L"The file has no rows to import.";
    const sqc::Dialect dialect = CurrentDialect();
    plan = {};
    plan.dates = static_cast<imp::DateOrder>(m.dates);
    plan.firstLine = m.header ? 2 : 1;
    plan.commitEvery = m.commit == 0 ? 0 : m.commit == 1 ? 1000 : imp::kNoCommit;
    if (m.toNew) {
        std::wstring name = m.tableName;
        while (!name.empty() && iswspace(name.back())) name.pop_back();
        if (name.empty()) return L"Name the new table.";
        plan.table = QualifiedName({m.schema, Narrow(name), sqc::ObjectType::Table, {}});
        std::vector<std::wstring> types, seen;
        for (size_t c = 0; c < m.newColumns.size(); ++c) {
            const auto& n = m.newColumns[c];
            if (!n.include) continue;
            if (n.name.empty()) return L"Every column needs a name (or leave it out).";
            if (n.type.empty()) return L"Every column needs a type: " + n.name + L" has none.";
            if (std::find(seen.begin(), seen.end(), Lower(n.name)) != seen.end()) return L"Two columns are called " + n.name + L".";
            seen.push_back(Lower(n.name));
            plan.columns.push_back(sqc::QuoteIdentifier(n.name, dialect));
            types.push_back(n.type);
            plan.source.push_back(static_cast<int>(c));
            // The type as guessed: the values are what the guess found (dates read in the order
            // chosen), whatever the type's name says. Typed over: what the type says.
            const bool asGuessed = c < m.guesses.size() && n.type == imp::SqlType(m.guesses[c], dialect);
            plan.kinds.push_back(asGuessed ? m.guesses[c].kind : imp::KindOfType(Narrow(n.type), dialect));
        }
        if (plan.columns.empty()) return L"Every column is left out.";
        plan.create = imp::CreateTable(plan.table, plan.columns, types, dialect);
    } else {
        if (m.columnsLoading) return L"Reading the table's columns\u2026";
        if (!m.columnsError.empty()) return L"The table's columns could not be read: " + m.columnsError;
        plan.table = QualifiedName(m.existing);
        for (size_t i = 0; i < m.tableColumns.size(); ++i) {
            if (i >= m.mapping.size() || m.mapping[i] < 0) continue;
            plan.columns.push_back(sqc::QuoteIdentifier(Widen(m.tableColumns[i].name), dialect));
            plan.source.push_back(m.mapping[i]);
            plan.kinds.push_back(imp::KindOfType(m.tableColumns[i].type, dialect));
        }
        if (plan.columns.empty()) return L"No column of the table takes a column of the file: pick one for each column below.";
    }
    return {};
}

void App::StartImport() {
    ImportDialog& m = importer_;
    if (!ImportValid() || m.running) return;
    imp::Plan plan;
    const std::wstring why = BuildImportPlan(plan);
    if (!why.empty()) return;
    if (session_->Busy()) {
        ShowMessage(L"A query is running", L"Wait for it to finish, or cancel it, then import.");
        return;
    }
    auto go = [this, plan] {
        ImportDialog& d = importer_;
        if (!ImportValid() || d.running) return;
        d.running = true;
        d.finished = false;
        d.done = 0;
        d.total = d.table->rows.size();
        d.result.clear();
        d.refused.clear();
        d.created = !plan.create.empty();
        d.run = session_->Import(plan, d.table, CurrentDialect());
        FileLog::Write(L"%s: import of %s into %s started", current.name.c_str(), d.path.c_str(), plan.table.c_str());
    };
    // Production safety (issue #9), as for a run that changes data.
    if (settings.confirmProduction && current.environment == sqc::Environment::Production) {
        Confirm(L"Import on Production?",
                L"This loads " + sqc::FormatCount(m.table->rows.size()) + L" rows into " + plan.table + L" on " + current.name +
                    L", a Production connection." + (plan.create.empty() ? L"" : L"\n\nIt creates the table first."),
                L"Import", true, go);
        return;
    }
    go();
}

void App::OnImportEvent(const sqc::SessionEvent& e) {
    ImportDialog& m = importer_;
    if (!m.open || e.run != m.run) {
        // The dialog was closed while it ran: the transaction state still changed.
        if (e.type == sqc::SessionEvent::Type::ImportFinished) {
            pendingChanges = e.pendingChanges;
            pendingLocksOnly = e.locksOnly;
        }
        return;
    }
    if (e.type == sqc::SessionEvent::Type::ImportProgress) {
        m.done = e.count;
        Invalidate();
        return;
    }
    m.running = false;
    m.finished = true;
    m.refused = e.names;
    m.refusedCount = static_cast<uint64_t>(std::max<int64_t>(0, e.affected));
    m.resultError = e.error;
    pendingChanges = e.pendingChanges;
    pendingLocksOnly = e.locksOnly;
    std::wstring r = L"Loaded " + sqc::FormatCount(e.count) + (e.count == 1 ? L" row" : L" rows");
    if (m.refusedCount) r += L"; " + sqc::FormatCount(m.refusedCount) + L" refused";
    if (e.cancelled) r += L". Cancelled";
    if (e.error) r = (e.count ? r + L". Stopped: " : L"Not imported: ") + Widen(e.message);
    if (!e.error) {
        if (e.pendingChanges)
            r += L". Not committed yet: Commit or Rollback on the toolbar.";
        else
            r += L".";
    }
    m.result = r;
    FileLog::Write(L"%s: import %s", current.name.c_str(), r.c_str());
    if (m.created) RefreshTree();
    Invalidate();
}

bool App::ImportDialogKey(UINT key) {
    ImportDialog& m = importer_;
    if (key == VK_ESCAPE) {
        if (m.running) return true;
        m.open = false;
        ui.focus = 0;
        return true;
    }
    return false;  // the boxes have the rest
}

void App::PaintImportDialog(float w, float h) {
    ImportDialog& m = importer_;
    if (!ImportValid()) {
        if (!m.running) m.open = false;
        return;
    }
    const Theme& t = theme;
    const sqc::Dialect dialect = CurrentDialect();
    const float age = static_cast<float>(ui.now - m.openedAt);
    const float a = std::clamp(age / 0.15f, 0.0f, 1.0f);
    if (a < 1) ui.RequestAnimationFrame();
    ui.Fill(D2D1::RectF(0, 0, w, h), WithAlpha(t.overlay, t.overlay.a * a));
    const float dw = std::min(1100.0f, w - 64), dh = std::min(820.0f, h - 48);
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
    const bool idle = !m.running;
    (void)dialect;
    const float L = d.left + 24, R = d.right - 24;

    // Header.
    ui.Text(m.toNew ? L"Import into a new table" : L"Import into " + QualifiedName(m.existing),
            D2D1::RectF(L, d.top + 18, R, d.top + 46), Font::Subtitle, t.text);
    float y = d.top + 56;

    // The file, and how to read it.
    const float fileBtnW = 130;
    ui.FillRound(D2D1::RectF(L, y, R - fileBtnW - 8, y + 32), 4, t.control);
    ui.StrokeRound(D2D1::RectF(L + 0.5f, y + 0.5f, R - fileBtnW - 8.5f, y + 31.5f), 4, t.controlStroke);
    std::wstring fileLine = m.path.empty() ? L"No file chosen" : m.path;
    if (m.table) fileLine += L"   \u00B7   " + sqc::FormatCount(m.table->rows.size()) + L" rows, " + sqc::FormatCount(m.table->header.size()) + L" columns";
    ui.Text(fileLine, D2D1::RectF(L + 10, y + 6, R - fileBtnW - 18, y + 28), Font::Body, m.path.empty() ? t.textTertiary : t.text);
    if (ui.Button(MakeId("import.file"), MakeRect(R - fileBtnW, y, fileBtnW, 32), L"Choose file\u2026", L'\uE8E5', ButtonStyle::Standard, idle))
        Defer([this] { ChooseImportFile(); });
    y += 44;

    bool reparse = false;
    float x = L;
    if (m.xlsx && m.sheets.size() > 1) {
        ui.Text(L"Sheet", D2D1::RectF(x, y + 6, x + 50, y + 28), Font::Body, t.textSecondary);
        x += 50;
        std::vector<std::wstring> names;
        for (const auto& s : m.sheets) names.push_back(Widen(s));
        const float sw = std::min(360.0f, 110.0f * names.size());
        if (names.size() <= 4) {
            std::vector<std::wstring_view> labels(names.begin(), names.end());
            const int picked = ui.Segmented(MakeId("import.sheet"), MakeRect(x, y, sw, 32), labels, m.sheet);
            if (idle && picked >= 0 && picked != m.sheet) {
                m.sheet = picked;
                reparse = true;
            }
        } else {
            const Rect br = MakeRect(x, y, 200, 32);
            if (ui.Button(MakeId("import.sheetmenu"), br, names[static_cast<size_t>(m.sheet)] + L"  \u25BE", 0, ButtonStyle::Standard, idle)) {
                std::vector<MenuItem> items;
                for (size_t i = 0; i < names.size(); ++i)
                    items.push_back({names[i], {}, static_cast<int>(i) == m.sheet, true, [this, i] {
                                         importer_.sheet = static_cast<int>(i);
                                         ParseImportFile();
                                     }});
                ShowMenu(std::move(items), &br);
            }
        }
        x += (names.size() <= 4 ? sw : 200) + 24;
    } else if (!m.xlsx && !m.path.empty()) {
        ui.Text(L"Delimiter", D2D1::RectF(x, y + 6, x + 76, y + 28), Font::Body, t.textSecondary);
        x += 76;
        static const std::wstring_view delims[] = {L"Auto", L",", L";", L"Tab", L"|"};
        const int picked = ui.Segmented(MakeId("import.delim"), MakeRect(x, y, 260, 32), delims, m.delimiter);
        if (idle && picked >= 0 && picked != m.delimiter) {
            m.delimiter = picked;
            reparse = true;
        }
        x += 272;
        if (m.delimiter == 0 && m.table) {
            const wchar_t* found = m.detected == '\t' ? L"Tab" : m.detected == ';' ? L";" : m.detected == '|' ? L"|" : L",";
            ui.Text(std::wstring(L"(") + found + L")", D2D1::RectF(x - 4, y + 7, x + 40, y + 28), Font::Caption, t.textTertiary);
        }
        x += 36;
    }
    if (!m.path.empty()) {
        const Rect hr = MakeRect(x, y, 190, 32);
        ui.Text(L"First row is names", D2D1::RectF(hr.left, y + 6, hr.right - 50, y + 28), Font::Body, t.textSecondary);
        bool header = m.header;
        if (ui.Toggle(MakeId("import.header"), hr, header) && idle) {
            m.header = header;
            reparse = true;
        }
        x += 214;
        ui.Text(L"Dates", D2D1::RectF(x, y + 6, x + 48, y + 28), Font::Body, t.textSecondary);
        x += 48;
        static const std::wstring_view orders[] = {L"Y-M-D", L"D/M/Y", L"M/D/Y"};
        const int picked = ui.Segmented(MakeId("import.dates"), MakeRect(x, y, 210, 32), orders, m.dates);
        if (idle && picked >= 0 && picked != m.dates) {
            m.dates = picked;
            reparse = true;
        }
        const Id tipId = MakeId("import.datestip");
        if (ui.Hovered(tipId, MakeRect(x, y, 210, 32)))
            ui.Tooltip(L"How to read dates like 03/04/2024; ISO dates (2024-04-03) are read either way");
        y += 44;
    }
    if (reparse) Defer([this] { ParseImportFile(); });

    // The preview.
    const float previewH = std::clamp((RectHeight(d) - 400) * 0.45f, 110.0f, 240.0f);
    const Rect pr = D2D1::RectF(L, y, R, y + previewH);
    if (!m.readError.empty()) {
        ui.FillRound(pr, 4, t.editor);
        ui.Text(m.readError, Inflate(pr, -16, -16), Font::Body, t.danger, DWRITE_TEXT_ALIGNMENT_CENTER);
    } else if (m.table) {
        DataGrid(ui, MakeId("import.preview"), pr, m.preview, m.previewGrid);
    } else {
        ui.FillRound(pr, 4, t.editor);
        ui.Text(L"A CSV, tab-separated or Excel (.xlsx) file", Inflate(pr, -16, -16), Font::Body, t.textTertiary,
                DWRITE_TEXT_ALIGNMENT_CENTER);
    }
    y += previewH + 12;

    // Where it goes.
    if (!m.existing.name.empty()) {
        static const std::wstring_view targets[] = {L"Existing table", L"New table"};
        const int picked = ui.Segmented(MakeId("import.target"), MakeRect(L, y, 260, 32), targets, m.toNew ? 1 : 0);
        if (idle && picked >= 0 && (picked == 1) != m.toNew) {
            m.toNew = picked == 1;
            m.scroll = 0;
        }
        x = L + 276;
    } else {
        x = L;
    }
    if (m.toNew) {
        ui.Text(L"Table", D2D1::RectF(x, y + 6, x + 46, y + 28), Font::Body, t.textSecondary);
        const std::wstring schemaPrefix =
            dialect == sqc::Dialect::Sqlite && m.schema == "main" ? std::wstring() : sqc::QuoteIdentifier(Widen(m.schema), dialect) + L".";
        const float pw = schemaPrefix.empty() ? 0 : ui.Measure(schemaPrefix, Font::Body) + 6;
        ui.Text(schemaPrefix, D2D1::RectF(x + 46, y + 6, x + 46 + pw, y + 28), Font::Body, t.textTertiary);
        ui.TextBox(MakeId("import.table"), MakeRect(x + 46 + pw, y, 260, 32), m.tableName, m.tableBox, L"table name");
    }
    // Committing: only when there is a transaction to commit.
    const float cx = R - 420;
    if (!autocommit) {
        ui.Text(L"Commit", D2D1::RectF(cx, y + 6, cx + 58, y + 28), Font::Body, t.textSecondary);
        static const std::wstring_view commits[] = {L"At the end", L"Every 1,000", L"Don't"};
        const int picked = ui.Segmented(MakeId("import.commit"), MakeRect(cx + 58, y, 362, 32), commits, m.commit);
        if (idle && picked >= 0) m.commit = picked;
        if (ui.Hovered(MakeId("import.committip"), MakeRect(cx + 58 + 241, y, 121, 32)))
            ui.Tooltip(L"Leave the rows in the transaction: Commit or Rollback on the toolbar");
    } else {
        ui.Text(L"Autocommit is on: each batch of rows commits as it goes in.", D2D1::RectF(cx, y + 7, R, y + 28), Font::Caption,
                t.textTertiary, DWRITE_TEXT_ALIGNMENT_TRAILING);
    }
    y += 44;

    // The columns.
    const Rect lr = D2D1::RectF(L, y, R, d.bottom - footerH - 12);
    ui.FillRound(lr, 4, t.card);
    ui.StrokeRound(Inflate(lr, -0.5f, -0.5f), 4, t.cardStroke);
    const float headerH = 28;
    const float colA = lr.left + 14, colB = lr.left + 14 + (RectWidth(lr) - 28) * 0.36f, colC = lr.left + 14 + (RectWidth(lr) - 28) * 0.68f;
    ui.Text(m.toNew ? L"File column" : L"Table column", D2D1::RectF(colA, lr.top + 6, colB, lr.top + 24), Font::CaptionStrong, t.textSecondary);
    ui.Text(m.toNew ? L"Column" : L"Takes the file's column", D2D1::RectF(colB, lr.top + 6, colC, lr.top + 24), Font::CaptionStrong,
            t.textSecondary);
    ui.Text(m.toNew ? L"Type" : L"Values look like", D2D1::RectF(colC, lr.top + 6, lr.right - 14, lr.top + 24), Font::CaptionStrong,
            t.textSecondary);
    ui.Line(lr.left, lr.top + headerH, lr.right, lr.top + headerH, t.divider);
    const Rect inner = D2D1::RectF(lr.left, lr.top + headerH + 1, lr.right - 12, lr.bottom - 2);
    const size_t count = m.toNew ? m.newColumns.size() : m.tableColumns.size();
    const float contentH = count * kRowH + 8;
    const Id listId = MakeId("import.list");
    if (ui.Hovered(listId, inner)) m.scroll -= ui.in.wheel * kRowH * 2;
    m.scroll = std::clamp(m.scroll, 0.0f, std::max(0.0f, contentH - RectHeight(inner)));
    ui.PushClip(inner);
    if (!m.toNew && m.columnsLoading) {
        ui.Text(L"Reading the table's columns\u2026", Inflate(inner, -14, -10), Font::Body, t.textTertiary);
    } else if (!m.toNew && !m.columnsError.empty()) {
        ui.Text(m.columnsError, Inflate(inner, -14, -10), Font::Body, t.danger);
    } else if (count == 0) {
        ui.Text(m.toNew ? L"The file's columns appear here." : L"The table has no columns to show.", Inflate(inner, -14, -10), Font::Body,
                t.textTertiary);
    }
    for (size_t i = 0; i < count; ++i) {
        const float ry = inner.top + 4 + i * kRowH - m.scroll;
        if (ry + kRowH < inner.top || ry > inner.bottom) continue;
        const uint64_t salt = static_cast<uint64_t>(i);
        if (m.toNew) {
            auto& n = m.newColumns[i];
            bool include = n.include;
            const Rect tr = MakeRect(colA - 6, ry, 44, 30);
            if (ui.Toggle(MakeId("import.include", salt), tr, include) && idle) n.include = include;
            const std::wstring src = m.table ? Widen(m.table->header[i]) : L"";
            ui.Text(src, D2D1::RectF(colA + 46, ry + 5, colB - 12, ry + 27), Font::Body, n.include ? t.text : t.textDisabled);
            if (n.include) {
                ui.TextBox(MakeId("import.name", salt), MakeRect(colB, ry, colC - colB - 12, 30), n.name, n.nameBox, L"name");
                ui.TextBox(MakeId("import.type", salt), MakeRect(colC, ry, lr.right - 26 - colC - 130, 30), n.type, n.typeBox, L"type");
                if (i < m.guesses.size())
                    ui.Text(KindWord(m.guesses[i].kind), D2D1::RectF(lr.right - 26 - 122, ry + 7, lr.right - 26, ry + 27), Font::Caption,
                            t.textTertiary);
            } else {
                ui.Text(L"left out", D2D1::RectF(colB, ry + 5, colC, ry + 27), Font::Caption, t.textTertiary);
            }
        } else {
            const auto& col = m.tableColumns[i];
            ui.Text(Widen(col.name), D2D1::RectF(colA, ry + 5, colB - 12, ry + 27), Font::Body, t.text);
            const float tw = ui.Measure(Widen(col.name), Font::Body);
            ui.Text(Widen(col.type) + (col.nullable ? L"" : L"  NOT NULL"), D2D1::RectF(colA + tw + 10, ry + 7, colB - 12, ry + 27),
                    Font::Caption, t.textTertiary);
            const int src = i < m.mapping.size() ? m.mapping[i] : -1;
            const std::wstring label =
                src >= 0 && m.table ? Widen(m.table->header[static_cast<size_t>(src)]) : std::wstring(L"(nothing: its default)");
            const Rect br = MakeRect(colB, ry, colC - colB - 12, 30);
            if (ui.Button(MakeId("import.map", salt), br, label + L"  \u25BE", 0, ButtonStyle::Standard, idle && m.table != nullptr)) {
                std::vector<MenuItem> items;
                items.push_back({L"(nothing: its default)", {}, src < 0, true, [this, i] {
                                     if (i < importer_.mapping.size()) importer_.mapping[i] = -1;
                                 }});
                for (size_t c = 0; c < m.table->header.size(); ++c)
                    items.push_back({Widen(m.table->header[c]), {}, static_cast<int>(c) == src, true, [this, i, c] {
                                         if (i < importer_.mapping.size()) importer_.mapping[i] = static_cast<int>(c);
                                     }});
                ShowMenu(std::move(items), &br);
            }
            if (src >= 0 && static_cast<size_t>(src) < m.guesses.size())
                ui.Text(KindWord(m.guesses[static_cast<size_t>(src)].kind), D2D1::RectF(colC, ry + 7, lr.right - 14, ry + 27), Font::Caption,
                        t.textSecondary);
        }
    }
    ui.PopClip();
    ui.ScrollBar(MakeId("import.scroll"), D2D1::RectF(lr.right - 12, inner.top, lr.right, inner.bottom), m.scroll, contentH,
                 RectHeight(inner));

    // Footer: what will happen or what did, then the buttons.
    imp::Plan plan;
    const std::wstring why = BuildImportPlan(plan);
    const float by = d.bottom - footerH + 20;
    std::wstring status;
    D2D1_COLOR_F statusColor = t.textSecondary;
    if (m.running) {
        status = L"Importing\u2026  " + sqc::FormatCount(m.done) + L" of " + sqc::FormatCount(m.total) + L" rows";
        const float frac = m.total ? static_cast<float>(m.done) / m.total : 0;
        const Rect bar = D2D1::RectF(L, by + 30, L + 360, by + 34);
        ui.FillRound(bar, 2, t.controlStroke);
        ui.FillRound(D2D1::RectF(bar.left, bar.top, bar.left + RectWidth(bar) * frac, bar.bottom), 2, t.accent);
    } else if (m.finished) {
        status = m.result;
        statusColor = m.resultError ? t.danger : m.refusedCount ? t.warning : t.success;
    } else if (!why.empty()) {
        status = why;
        statusColor = t.textTertiary;
    } else {
        status = (m.toNew ? L"Creates " + plan.table + L", then loads " : L"Loads ") + sqc::FormatCount(m.table->rows.size()) +
                 L" rows" + (m.toNew ? L"" : L" into " + plan.table) + L".";
    }
    float right = R;
    const float closeW = 110;
    if (ui.Button(MakeId("import.close"), MakeRect(right - closeW, by, closeW, 32), L"Close", 0,
                  m.finished ? ButtonStyle::Accent : ButtonStyle::Standard, idle)) {
        m.open = false;
        ui.focus = 0;
    }
    right -= closeW + 8;
    if (m.running) {
        if (ui.Button(MakeId("import.cancel"), MakeRect(right - 140, by, 140, 32), L"Cancel import", 0, ButtonStyle::Standard))
            session_->Cancel();
        right -= 148;
    } else if (!m.finished) {
        if (ui.Button(MakeId("import.go"), MakeRect(right - 120, by, 120, 32), L"Import", L'\uE896', ButtonStyle::Accent, why.empty()))
            Defer([this] { StartImport(); });
        right -= 128;
    }
    if (m.finished && !m.refused.empty()) {
        if (ui.Button(MakeId("import.refused"), MakeRect(right - 170, by, 170, 32), L"Show refused rows", 0, ButtonStyle::Standard)) {
            std::wstring all;
            for (const auto& r : m.refused) all += Widen(r) + L"\n";
            if (m.refusedCount > m.refused.size())
                all += L"\u2026and " + sqc::FormatCount(m.refusedCount - m.refused.size()) + L" more.\n";
            ShowValue(L"Refused rows", all);
        }
        right -= 178;
    }
    ui.Text(status, D2D1::RectF(L, by - 2, right - 12, by + 28), Font::Body, statusColor);
}
