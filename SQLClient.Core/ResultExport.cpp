#include "ResultExport.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstdio>
#include <cstdlib>

#include "Text.h"

namespace sqc {

namespace {

std::wstring LowerExtension(std::wstring_view path) {
    const size_t dot = path.find_last_of(L'.');
    const size_t slash = path.find_last_of(L"\\/");
    if (dot == std::wstring_view::npos || (slash != std::wstring_view::npos && dot < slash)) return {};
    std::wstring ext(path.substr(dot + 1));
    for (auto& c : ext)
        if (c >= L'A' && c <= L'Z') c = static_cast<wchar_t>(c - L'A' + L'a');
    return ext;
}

// JSON's number grammar: -?(0|[1-9][0-9]*)(\.[0-9]+)?([eE][+-]?[0-9]+)? - "007", "+1", ".5",
// "NaN" and "1." are numbers to a database but not to JSON, so those stay strings.
bool JsonNumber(std::string_view s) {
    size_t i = 0;
    auto digits = [&] {
        const size_t from = i;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
        return i > from;
    };
    if (i < s.size() && s[i] == '-') ++i;
    if (i < s.size() && s[i] == '0')
        ++i;
    else if (!digits())
        return false;
    if (i < s.size() && s[i] == '.') {
        ++i;
        if (!digits()) return false;
    }
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        ++i;
        if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
        if (!digits()) return false;
    }
    return i == s.size() && !s.empty();
}

void JsonString(std::string& out, std::string_view s) {
    out += '"';
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof buf, "\\u%04x", c);
                    out += buf;
                } else {
                    out += static_cast<char>(c);
                }
        }
    }
    out += '"';
}

// XML text: the five escapes, and the control characters XML 1.0 cannot carry at all dropped
// (a NUL in a VARCHAR would otherwise make Excel refuse the whole workbook).
void XmlText(std::string& out, std::string_view s) {
    for (unsigned char c : s) {
        switch (c) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            case '\'': out += "&apos;"; break;
            default:
                if (c >= 0x20 || c == '\t' || c == '\n' || c == '\r') out += static_cast<char>(c);
        }
    }
}

// A column name as an XML element name: letters, digits, _ - . kept, the rest _, and a name
// that starts badly (a digit, "xml") gets a leading _.
std::string XmlName(std::string_view name) {
    std::string out;
    for (unsigned char c : name) {
        const bool ok = (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '-' ||
                        c == '.' || c >= 0x80;
        out += ok ? static_cast<char>(c) : '_';
    }
    if (out.empty()) return "column";
    const char f = out[0];
    std::string lower = out.substr(0, 3);
    for (auto& c : lower) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    if ((f >= '0' && f <= '9') || f == '-' || f == '.' || lower == "xml") out = "_" + out;
    return out;
}

std::string ColumnLetters(size_t c) {
    std::string s;
    ++c;
    while (c > 0) {
        const size_t rem = (c - 1) % 26;
        s.insert(s.begin(), static_cast<char>('A' + rem));
        c = (c - 1) / 26;
    }
    return s;
}

// A number Excel keeps exactly: it holds 15 significant digits, so a 19-digit id written as a
// number would come back rounded - those go in as text, as Excel itself does on paste.
bool ExcelNumber(const std::string& s) {
    if (!JsonNumber(s)) return false;
    size_t digits = 0;
    bool leading = true;
    for (char c : s) {
        if (c == 'e' || c == 'E') break;
        if (c < '0' || c > '9') continue;
        if (leading && c == '0') continue;
        leading = false;
        ++digits;
    }
    return digits <= 15;
}

void Put16(std::string& out, uint16_t v) {
    out += static_cast<char>(v & 0xFF);
    out += static_cast<char>(v >> 8);
}
void Put32(std::string& out, uint32_t v) {
    for (int i = 0; i < 4; ++i) out += static_cast<char>((v >> (8 * i)) & 0xFF);
}

}  // namespace

std::optional<ExportFormat> ExportFormatForPath(std::wstring_view path) {
    const std::wstring ext = LowerExtension(path);
    if (ext == L"csv") return ExportFormat::Csv;
    if (ext == L"xlsx") return ExportFormat::Excel;
    if (ext == L"json") return ExportFormat::Json;
    if (ext == L"xml") return ExportFormat::Xml;
    if (ext == L"md" || ext == L"markdown") return ExportFormat::Markdown;
    if (ext == L"html" || ext == L"htm") return ExportFormat::Html;
    if (ext == L"sql") return ExportFormat::Insert;
    return std::nullopt;
}

std::string ToJson(const ResultData& data) {
    std::string out = "[";
    for (size_t r = 0; r < data.rows.size(); ++r) {
        out += r ? ",\n  {" : "\n  {";
        for (size_t c = 0; c < data.columns.size(); ++c) {
            if (c) out += ", ";
            JsonString(out, data.columns[c].name);
            out += ": ";
            const Cell* cell = c < data.rows[r].size() ? &data.rows[r][c] : nullptr;
            if (!cell || cell->null)
                out += "null";
            else if (data.columns[c].numeric && JsonNumber(cell->text))
                out += cell->text;
            else
                JsonString(out, cell->text);
        }
        out += "}";
    }
    out += data.rows.empty() ? "]\n" : "\n]\n";
    return out;
}

std::string ToXml(const ResultData& data) {
    std::vector<std::string> names;
    for (const auto& col : data.columns) names.push_back(XmlName(col.name));
    std::string out = "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\r\n<results>\r\n";
    for (const auto& row : data.rows) {
        out += "  <row>\r\n";
        for (size_t c = 0; c < data.columns.size(); ++c) {
            out += "    <" + names[c];
            if (c >= row.size() || row[c].null) {
                out += " null=\"true\"/>\r\n";
                continue;
            }
            out += ">";
            XmlText(out, row[c].text);
            out += "</" + names[c] + ">\r\n";
        }
        out += "  </row>\r\n";
    }
    out += "</results>\r\n";
    return out;
}

std::string ToMarkdown(const ResultData& data) {
    auto cell = [](std::string_view s) {
        std::string out;
        for (char c : s) {
            if (c == '|')
                out += "\\|";
            else if (c == '\n')
                out += "<br>";
            else if (c != '\r')
                out += c;
        }
        return out;
    };
    std::string out = "|";
    for (const auto& col : data.columns) out += " " + cell(col.name) + " |";
    out += "\r\n|";
    for (const auto& col : data.columns) out += col.numeric ? " ---: |" : " --- |";
    out += "\r\n";
    for (const auto& row : data.rows) {
        out += "|";
        for (size_t c = 0; c < data.columns.size(); ++c)
            out += " " + (c < row.size() && !row[c].null ? cell(row[c].text) : std::string()) + " |";
        out += "\r\n";
    }
    return out;
}

std::string ToHtml(const ResultData& data) {
    std::string out =
        "<!DOCTYPE html>\r\n<html>\r\n<head>\r\n<meta charset=\"utf-8\">\r\n<title>Result</title>\r\n<style>\r\n"
        "table { border-collapse: collapse; font-family: Segoe UI, sans-serif; font-size: 14px; }\r\n"
        "th, td { border: 1px solid #ccc; padding: 4px 8px; vertical-align: top; }\r\n"
        "th { background: #f3f3f3; text-align: left; }\r\n"
        ".n { text-align: right; } .null { color: #999; font-style: italic; }\r\n"
        "td { white-space: pre-wrap; }\r\n"
        "</style>\r\n</head>\r\n<body>\r\n<table>\r\n<thead><tr>";
    for (const auto& col : data.columns) {
        out += col.numeric ? "<th class=\"n\">" : "<th>";
        XmlText(out, col.name);
        out += "</th>";
    }
    out += "</tr></thead>\r\n<tbody>\r\n";
    for (const auto& row : data.rows) {
        out += "<tr>";
        for (size_t c = 0; c < data.columns.size(); ++c) {
            const bool numeric = data.columns[c].numeric;
            if (c >= row.size() || row[c].null) {
                out += numeric ? "<td class=\"n null\">NULL</td>" : "<td class=\"null\">NULL</td>";
                continue;
            }
            out += numeric ? "<td class=\"n\">" : "<td>";
            XmlText(out, row[c].text);
            out += "</td>";
        }
        out += "</tr>\r\n";
    }
    out += "</tbody>\r\n</table>\r\n</body>\r\n</html>\r\n";
    return out;
}

std::string ToInserts(const ResultData& data, std::wstring_view table, Dialect dialect) {
    std::wstring cols;
    for (const auto& col : data.columns) {
        if (!cols.empty()) cols += L", ";
        cols += QuoteIdentifier(Widen(col.name), dialect);
    }
    const std::string head =
        "INSERT INTO " + Narrow(table.empty() ? std::wstring_view(L"table_name") : table) + " (" + Narrow(cols) + ") VALUES (";
    std::string out;
    for (const auto& row : data.rows) {
        out += head;
        for (size_t c = 0; c < data.columns.size(); ++c) {
            if (c) out += ", ";
            out += c < row.size() ? SqlLiteral(row[c], data.columns[c].numeric) : "NULL";
        }
        out += ");\r\n";
    }
    return out;
}

uint32_t Crc32(std::string_view data) {
    static const std::array<uint32_t, 256> table = [] {
        std::array<uint32_t, 256> t{};
        for (uint32_t i = 0; i < 256; ++i) {
            uint32_t c = i;
            for (int k = 0; k < 8; ++k) c = c & 1 ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            t[i] = c;
        }
        return t;
    }();
    uint32_t crc = 0xFFFFFFFFu;
    for (unsigned char b : data) crc = table[(crc ^ b) & 0xFF] ^ (crc >> 8);
    return crc ^ 0xFFFFFFFFu;
}

std::string StoredZip(const std::vector<ZipEntry>& entries) {
    std::string out, central;
    // 1 January 2000, 00:00, in DOS form: a zero date is "invalid" to some readers.
    const uint16_t dosTime = 0, dosDate = static_cast<uint16_t>(((2000 - 1980) << 9) | (1 << 5) | 1);
    for (const auto& e : entries) {
        const uint32_t offset = static_cast<uint32_t>(out.size());
        const uint32_t crc = Crc32(e.data);
        const uint32_t size = static_cast<uint32_t>(e.data.size());
        Put32(out, 0x04034b50);
        Put16(out, 20);
        Put16(out, 0x0800);  // names are UTF-8
        Put16(out, 0);       // stored
        Put16(out, dosTime);
        Put16(out, dosDate);
        Put32(out, crc);
        Put32(out, size);
        Put32(out, size);
        Put16(out, static_cast<uint16_t>(e.name.size()));
        Put16(out, 0);
        out += e.name;
        out += e.data;

        Put32(central, 0x02014b50);
        Put16(central, 20);
        Put16(central, 20);
        Put16(central, 0x0800);
        Put16(central, 0);
        Put16(central, dosTime);
        Put16(central, dosDate);
        Put32(central, crc);
        Put32(central, size);
        Put32(central, size);
        Put16(central, static_cast<uint16_t>(e.name.size()));
        Put16(central, 0);  // extra
        Put16(central, 0);  // comment
        Put16(central, 0);  // disk
        Put16(central, 0);  // internal attributes
        Put32(central, 0);  // external attributes
        Put32(central, offset);
        central += e.name;
    }
    const uint32_t centralAt = static_cast<uint32_t>(out.size());
    out += central;
    Put32(out, 0x06054b50);
    Put16(out, 0);
    Put16(out, 0);
    Put16(out, static_cast<uint16_t>(entries.size()));
    Put16(out, static_cast<uint16_t>(entries.size()));
    Put32(out, static_cast<uint32_t>(central.size()));
    Put32(out, centralAt);
    Put16(out, 0);
    return out;
}

std::string ToXlsx(const ResultData& data) {
    // Inline strings rather than a shared-string table: one pass, and Excel converts them on
    // the first save. Style 1 is the bold header row.
    std::string sheet =
        "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n"
        "<worksheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
        "<sheetViews><sheetView workbookViewId=\"0\"><pane ySplit=\"1\" topLeftCell=\"A2\" activePane=\"bottomLeft\" "
        "state=\"frozen\"/></sheetView></sheetViews><sheetData>";
    std::vector<std::string> letters;
    for (size_t c = 0; c < data.columns.size(); ++c) letters.push_back(ColumnLetters(c));
    auto text = [&](std::string& out, const std::string& ref, std::string_view s, bool header) {
        out += "<c r=\"" + ref + "\" t=\"inlineStr\"" + (header ? " s=\"1\"" : "") + "><is><t xml:space=\"preserve\">";
        // Excel's limit for a cell is 32,767 characters; past it the workbook will not open.
        XmlText(out, s.size() > 32767 ? s.substr(0, 32767) : s);
        out += "</t></is></c>";
    };
    sheet += "<row r=\"1\">";
    for (size_t c = 0; c < data.columns.size(); ++c) text(sheet, letters[c] + "1", data.columns[c].name, true);
    sheet += "</row>";
    const size_t rows = std::min(data.rows.size(), kExcelMaxRows - 1);
    for (size_t r = 0; r < rows; ++r) {
        const std::string n = std::to_string(r + 2);
        sheet += "<row r=\"" + n + "\">";
        const Row& row = data.rows[r];
        for (size_t c = 0; c < data.columns.size() && c < row.size(); ++c) {
            if (row[c].null) continue;
            if (data.columns[c].numeric && ExcelNumber(row[c].text))
                sheet += "<c r=\"" + letters[c] + n + "\"><v>" + row[c].text + "</v></c>";
            else
                text(sheet, letters[c] + n, row[c].text, false);
        }
        sheet += "</row>";
    }
    sheet += "</sheetData></worksheet>";

    std::vector<ZipEntry> files;
    files.push_back({"[Content_Types].xml",
                     "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n"
                     "<Types xmlns=\"http://schemas.openxmlformats.org/package/2006/content-types\">"
                     "<Default Extension=\"rels\" ContentType=\"application/vnd.openxmlformats-package.relationships+xml\"/>"
                     "<Default Extension=\"xml\" ContentType=\"application/xml\"/>"
                     "<Override PartName=\"/xl/workbook.xml\" "
                     "ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.sheet.main+xml\"/>"
                     "<Override PartName=\"/xl/worksheets/sheet1.xml\" "
                     "ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.worksheet+xml\"/>"
                     "<Override PartName=\"/xl/styles.xml\" "
                     "ContentType=\"application/vnd.openxmlformats-officedocument.spreadsheetml.styles+xml\"/>"
                     "</Types>"});
    files.push_back({"_rels/.rels",
                     "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n"
                     "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
                     "<Relationship Id=\"rId1\" "
                     "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument\" "
                     "Target=\"xl/workbook.xml\"/></Relationships>"});
    files.push_back({"xl/workbook.xml",
                     "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n"
                     "<workbook xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\" "
                     "xmlns:r=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships\">"
                     "<sheets><sheet name=\"Result\" sheetId=\"1\" r:id=\"rId1\"/></sheets></workbook>"});
    files.push_back({"xl/_rels/workbook.xml.rels",
                     "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n"
                     "<Relationships xmlns=\"http://schemas.openxmlformats.org/package/2006/relationships\">"
                     "<Relationship Id=\"rId1\" "
                     "Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/worksheet\" "
                     "Target=\"worksheets/sheet1.xml\"/>"
                     "<Relationship Id=\"rId2\" Type=\"http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles\" "
                     "Target=\"styles.xml\"/></Relationships>"});
    files.push_back({"xl/styles.xml",
                     "<?xml version=\"1.0\" encoding=\"UTF-8\" standalone=\"yes\"?>\r\n"
                     "<styleSheet xmlns=\"http://schemas.openxmlformats.org/spreadsheetml/2006/main\">"
                     "<fonts count=\"2\"><font><sz val=\"11\"/><name val=\"Calibri\"/></font>"
                     "<font><b/><sz val=\"11\"/><name val=\"Calibri\"/></font></fonts>"
                     "<fills count=\"2\"><fill><patternFill patternType=\"none\"/></fill>"
                     "<fill><patternFill patternType=\"gray125\"/></fill></fills>"
                     "<borders count=\"1\"><border><left/><right/><top/><bottom/><diagonal/></border></borders>"
                     "<cellStyleXfs count=\"1\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\"/></cellStyleXfs>"
                     "<cellXfs count=\"2\"><xf numFmtId=\"0\" fontId=\"0\" fillId=\"0\" borderId=\"0\" xfId=\"0\"/>"
                     "<xf numFmtId=\"0\" fontId=\"1\" fillId=\"0\" borderId=\"0\" xfId=\"0\" applyFont=\"1\"/></cellXfs>"
                     "</styleSheet>"});
    files.push_back({"xl/worksheets/sheet1.xml", std::move(sheet)});
    return StoredZip(files);
}

std::string ExportResultData(const ResultData& data, ExportFormat format, std::wstring_view insertTable, Dialect dialect) {
    switch (format) {
        case ExportFormat::Csv: return "\xEF\xBB\xBF" + ToCsv(data, true);  // the BOM Excel needs to read UTF-8
        case ExportFormat::Excel: return ToXlsx(data);
        case ExportFormat::Json: return ToJson(data);
        case ExportFormat::Xml: return ToXml(data);
        case ExportFormat::Markdown: return ToMarkdown(data);
        case ExportFormat::Html: return ToHtml(data);
        case ExportFormat::Insert: return ToInserts(data, insertTable, dialect);
    }
    return {};
}

}  // namespace sqc
