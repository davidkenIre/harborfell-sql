#pragma once

// Importing a CSV or Excel file into a table (issue #91): reading the file into rows of text,
// guessing each column's type, and the CREATE TABLE and INSERT statements that load it. Pure,
// so the tests check the parsing and the SQL; the session runs the statements (Session::Import)
// and the UI is ImportDialog.cpp.

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "Sql.h"

namespace sqc::import {

// The file as rows of UTF-8 text. An empty cell is "" (loaded as NULL).
struct Table {
    std::vector<std::string> header;
    std::vector<std::vector<std::string>> rows;
};

// ---- CSV ------------------------------------------------------------------------------------

// The delimiter the first lines use most consistently: comma, semicolon, tab or bar (comma
// when nothing stands out).
char DetectDelimiter(std::string_view text);

// RFC 4180: quoted fields may hold the delimiter, newlines and doubled quotes. With header the
// first record names the columns; otherwise they are Column1, Column2... Short records are
// padded to the widest.
Table ParseCsv(std::string_view text, char delimiter, bool header);

// ---- Excel (.xlsx) ----------------------------------------------------------------------------

// The workbook's sheet names, in order.
bool XlsxSheets(std::string_view file, std::vector<std::string>& names, std::string& error);
// One sheet's cells as text: shared and inline strings, numbers as Excel stores them, a number
// in a date format as an ISO date ("2024-03-01", or "2024-03-01 14:30:00" with a time), TRUE /
// FALSE for booleans. The first row is the header when `header`.
bool ReadXlsx(std::string_view file, size_t sheet, bool header, Table& table, std::string& error);

// Zip and deflate, as .xlsx needs them (no encryption, no zip64). Exposed for the tests.
bool ZipEntry(std::string_view zip, std::string_view name, std::string& out, std::string& error);
bool Inflate(std::string_view in, std::string& out);

// ---- Types and statements -------------------------------------------------------------------

// How a file's dates are written when they are not ISO: 3/4/2024 is 3 April or March 4.
enum class DateOrder { Iso, Dmy, Mdy };
// A date, with or without a time, as ISO "YYYY-MM-DD[ HH:MM:SS]". Accepts ISO (with "T" or
// a space, "/" for "-"), and with Dmy or Mdy also d/m/yyyy, d-m-yyyy and d.m.yyyy.
bool ToIsoDate(std::string_view text, DateOrder order, std::string& iso);

enum class Kind { Integer, Decimal, Date, DateTime, Text };
struct Guess {
    Kind kind = Kind::Text;
    size_t maxLength = 0;               // characters, of the longest value
    int digits = 0, scale = 0;          // Decimal: digits before the point, and after
    bool large = false;                 // Integer: past 32 bits
};
// What each column holds, from every row. A column of numbers with a leading zero ("007") is
// text: zip codes and ids keep their zeros.
std::vector<Guess> GuessColumns(const Table& table, DateOrder order);
// The column type for a guess, as each engine spells it.
std::wstring SqlType(const Guess& guess, Dialect dialect);
// The kind of an existing table's column, from its type ("NUMBER(10)", "datetime", "TEXT").
Kind KindOfType(const std::string& type, Dialect dialect);
// A header as a column name: letters, digits and underscores, not starting with a digit;
// upper case for Oracle (so it needs no quotes there). Unique among `taken`.
std::wstring ColumnName(std::string_view header, Dialect dialect, std::vector<std::wstring>& taken);

// What to load and how (filled in by the dialog, run by Session::Import).
struct Plan {
    std::wstring create;                // CREATE TABLE, or empty to load an existing table
    std::wstring table;                 // as it appears in SQL
    std::vector<std::wstring> columns;  // the target columns, quoted
    std::vector<int> source;            // for each, the file column it takes
    std::vector<Kind> kinds;            // for each, how its values are written
    DateOrder dates = DateOrder::Iso;
    // Rows between commits; 0: once, at the end; kNoCommit: left in the transaction.
    size_t commitEvery = 0;
    // The file row of the table's first row (the header is row 1), for "row N" in the reasons a row was refused.
    size_t firstLine = 1;
};
constexpr size_t kNoCommit = static_cast<size_t>(-1);

std::wstring CreateTable(const std::wstring& quotedTable, const std::vector<std::wstring>& quotedColumns,
                         const std::vector<std::wstring>& types, Dialect dialect);
// One row's values as "(1, 'Pear', DATE '...')": empty is NULL, numbers only when they are
// numbers, dates converted to ISO (Oracle: TO_DATE).
std::string RowValues(const Plan& plan, const std::vector<std::string>& row, Dialect dialect);
// One INSERT of these rows (each from RowValues): multi-row VALUES on MySQL and SQLite,
// INSERT ALL on Oracle.
std::wstring InsertSql(const Plan& plan, const std::vector<std::string>& values, Dialect dialect);
// Rows per INSERT, and the most SQL one INSERT carries before it is cut early.
size_t BatchRows(Dialect dialect);
constexpr size_t kBatchBytes = 1u << 20;

}  // namespace sqc::import
