#pragma once

// A result set as the UI holds it: columns plus the rows fetched so far. Rows stay UTF-8 (as
// the engines return them); the grid converts only the cells it draws, so a 100,000-row
// result costs one copy of its text, not two.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "Engine.h"

namespace sqc {

struct ResultData {
    std::vector<Column> columns;
    std::vector<Row> rows;
    bool complete = false;  // every row has been fetched
    bool limited = false;   // fetching stopped at the fetch limit; there are more rows
};

// A rectangular cell range, inclusive, in row/column indices.
struct CellRange {
    int row0 = 0, col0 = 0, row1 = -1, col1 = -1;
    bool Empty() const { return row1 < row0 || col1 < col0; }
};

// Tab-separated, the format Excel and every grid paste accept. NULL becomes an empty cell;
// tabs and newlines inside values become spaces so the paste keeps its shape.
std::wstring ToTsv(const ResultData& data, const CellRange& range, bool headers);

// RFC 4180 CSV: values with a comma, quote or newline are quoted, quotes doubled. NULL is an
// empty field. UTF-8 is what the file gets (the caller adds the BOM Excel wants).
std::string ToCsv(const ResultData& data, bool headers);

// A value as an SQL literal, for "copy as INSERT".
std::string SqlLiteral(const Cell& cell, bool numeric);

// A result as a plain-text table, for Run script's text output (issue #104), the way SQL*Plus
// prints one: the column names, a rule of dashes under each, then a line a row, each column as
// wide as its widest value (up to maxCell characters; longer ones end in "..."). Numbers are
// right-aligned, NULL is blank, a line break inside a value is shown as a space. At most
// maxRows rows; the caller says how many more there were.
std::vector<std::wstring> TextTable(const ResultData& data, size_t maxRows, size_t maxCell = 60);

// Sort and filter of the rows already fetched (issue #89): neither runs the query again. The
// rows are rearranged in place, so the grid, its selection, Copy and Export all work on what
// is shown with no index mapping between them; RowView remembers what that takes to undo -
// each row's place in the fetch order, and the rows the filter has put aside.
struct RowView {
    int sortColumn = -1;  // -1: the order the server returned
    bool descending = false;
    std::wstring filter;  // shown: rows with a cell containing this, case aside
    std::vector<uint32_t> order;        // fetch position of rows[i]; empty until first used
    std::vector<Row> hidden;            // the rows the filter left out
    std::vector<uint32_t> hiddenOrder;  // and their fetch positions
    bool Active() const { return sortColumn >= 0 || !filter.empty(); }
    size_t Total(const ResultData& data) const { return data.rows.size() + hidden.size(); }
};

// Puts data.rows in view.sortColumn's order (or back in fetch order), the filter's rows only.
// NULLs sort last either way; a numeric column sorts by value, text ignores ASCII case. Ties
// keep their fetch order. Rows appended to data.rows since the last call (a fetch) join in.
void ApplyRowView(ResultData& data, RowView& view);

// Whether a row has a cell containing `filter` (ASCII case ignored; NULL never matches).
bool RowMatches(const Row& row, std::string_view filterUtf8);

// The status bar's figures for a selection (issue #89): how many cells have a value, and the
// sum, average, least and greatest of those in numeric columns.
struct CellStats {
    size_t values = 0, numbers = 0;
    double sum = 0, min = 0, max = 0;
};
CellStats SelectionStats(const ResultData& data, const CellRange& range);

}  // namespace sqc
