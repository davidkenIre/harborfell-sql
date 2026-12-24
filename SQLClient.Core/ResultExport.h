#pragma once

// Result export formats (issue #92): the grid's rows as a file - CSV, Excel, JSON, XML, a
// Markdown or HTML table, or INSERT statements. Pure functions over ResultData, so the tests
// check every format byte for byte; the UI only picks the file and writes the bytes.

#include <optional>
#include <string>
#include <string_view>

#include "ResultData.h"
#include "Sql.h"

namespace sqc {

enum class ExportFormat { Csv, Excel, Json, Xml, Markdown, Html, Insert };

// The format a file name asks for by its extension (case aside), if it is one of these.
std::optional<ExportFormat> ExportFormatForPath(std::wstring_view path);

// The file's bytes. insertTable is the table INSERTs name, as it should appear in the SQL
// (already quoted); empty gives the placeholder table_name, as Copy as INSERT does.
std::string ExportResultData(const ResultData& data, ExportFormat format, std::wstring_view insertTable, Dialect dialect);

std::string ToJson(const ResultData& data);      // an array of objects, NULL as null, numbers unquoted
std::string ToXml(const ResultData& data);       // <results><row><column>value</column>...
std::string ToMarkdown(const ResultData& data);  // a GitHub-style pipe table
std::string ToHtml(const ResultData& data);      // a standalone page with one table
std::string ToInserts(const ResultData& data, std::wstring_view table, Dialect dialect);
std::string ToXlsx(const ResultData& data);      // an Office Open XML workbook, one sheet

// The rows an Excel sheet holds, the header included.
constexpr size_t kExcelMaxRows = 1048576;

// The ZIP container .xlsx is (stored, not compressed: Excel reads either, and a 50 MB sheet
// costs nothing to write). Exposed for its test.
struct ZipEntry {
    std::string name;
    std::string data;
};
std::string StoredZip(const std::vector<ZipEntry>& entries);
uint32_t Crc32(std::string_view data);

}  // namespace sqc
