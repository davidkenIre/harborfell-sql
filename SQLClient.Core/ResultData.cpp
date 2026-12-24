#include "ResultData.h"

#include <algorithm>
#include <cstdlib>

#include "Text.h"

namespace sqc {

namespace {

std::wstring Flatten(const std::string& utf8) {
    std::wstring s = Widen(utf8);
    for (auto& c : s)
        if (c == L'\t' || c == L'\r' || c == L'\n') c = L' ';
    return s;
}

void AppendCsvField(std::string& out, const std::string& value) {
    const bool quote = value.find_first_of(",\"\r\n") != std::string::npos;
    if (!quote) {
        out += value;
        return;
    }
    out += '"';
    for (char c : value) {
        if (c == '"') out += '"';
        out += c;
    }
    out += '"';
}

}  // namespace

std::wstring ToTsv(const ResultData& data, const CellRange& range, bool headers) {
    std::wstring out;
    if (range.Empty()) return out;
    const int lastCol = std::min(range.col1, static_cast<int>(data.columns.size()) - 1);
    const int lastRow = std::min(range.row1, static_cast<int>(data.rows.size()) - 1);
    if (headers) {
        for (int c = range.col0; c <= lastCol; ++c) {
            if (c > range.col0) out += L'\t';
            out += Flatten(data.columns[c].name);
        }
        out += L"\r\n";
    }
    for (int r = range.row0; r <= lastRow; ++r) {
        const Row& row = data.rows[r];
        for (int c = range.col0; c <= lastCol; ++c) {
            if (c > range.col0) out += L'\t';
            if (c < static_cast<int>(row.size()) && !row[c].null) out += Flatten(row[c].text);
        }
        if (r < lastRow) out += L"\r\n";
    }
    return out;
}

std::vector<std::wstring> TextTable(const ResultData& data, size_t maxRows, size_t maxCell) {
    const size_t cols = data.columns.size();
    const size_t rows = std::min(maxRows, data.rows.size());
    if (maxCell < 4) maxCell = 4;
    auto cellText = [&](const std::string& utf8) {
        std::wstring s = Widen(utf8);
        for (wchar_t& c : s)
            if (c == L'\n' || c == L'\r' || c == L'\t') c = L' ';
        if (s.size() > maxCell) s = s.substr(0, maxCell - 3) + L"...";
        return s;
    };
    std::vector<std::vector<std::wstring>> cells(rows);
    std::vector<size_t> width(cols, 1);
    std::vector<std::wstring> names(cols);
    for (size_t c = 0; c < cols; ++c) {
        names[c] = cellText(data.columns[c].name);
        width[c] = std::max<size_t>(1, names[c].size());
    }
    for (size_t r = 0; r < rows; ++r) {
        cells[r].resize(cols);
        for (size_t c = 0; c < cols && c < data.rows[r].size(); ++c) {
            const Cell& cell = data.rows[r][c];
            if (!cell.null) cells[r][c] = cellText(cell.text);
            width[c] = std::max(width[c], cells[r][c].size());
        }
    }
    // A column's values and its name line up on the same side: the right for numbers.
    auto line = [&](auto&& at) {
        std::wstring s;
        for (size_t c = 0; c < cols; ++c) {
            const std::wstring v = at(c);
            const std::wstring pad(width[c] - std::min(width[c], v.size()), L' ');
            if (c) s += L' ';
            s += data.columns[c].numeric ? pad + v : v + (c + 1 < cols ? pad : std::wstring());
        }
        while (!s.empty() && s.back() == L' ') s.pop_back();
        return s;
    };
    std::vector<std::wstring> out;
    out.push_back(line([&](size_t c) { return names[c]; }));
    out.push_back(line([&](size_t c) { return std::wstring(width[c], L'-'); }));
    for (size_t r = 0; r < rows; ++r) out.push_back(line([&](size_t c) { return cells[r][c]; }));
    return out;
}

std::string ToCsv(const ResultData& data, bool headers) {
    std::string out;
    if (headers) {
        for (size_t c = 0; c < data.columns.size(); ++c) {
            if (c) out += ',';
            AppendCsvField(out, data.columns[c].name);
        }
        out += "\r\n";
    }
    for (const Row& row : data.rows) {
        for (size_t c = 0; c < row.size(); ++c) {
            if (c) out += ',';
            if (!row[c].null) AppendCsvField(out, row[c].text);
        }
        out += "\r\n";
    }
    return out;
}

// SQL's number grammar, leading zeros allowed: [+-]digits[.digits][e[+-]digits], or .digits.
static bool SqlNumber(std::string_view s) {
    size_t i = 0;
    auto digits = [&] {
        const size_t from = i;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') ++i;
        return i - from;
    };
    if (i < s.size() && (s[i] == '-' || s[i] == '+')) ++i;
    const size_t whole = digits();
    size_t frac = 0;
    if (i < s.size() && s[i] == '.') {
        ++i;
        frac = digits();
    }
    if (whole + frac == 0) return false;
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        ++i;
        if (i < s.size() && (s[i] == '+' || s[i] == '-')) ++i;
        if (digits() == 0) return false;
    }
    return i == s.size();
}

std::string SqlLiteral(const Cell& cell, bool numeric) {
    if (cell.null) return "NULL";
    // Raw only when it really is a number (issue #85): a numeric SQLite column can hold any
    // text, and that text written unquoted would be SQL in the generated statement.
    if (numeric && SqlNumber(cell.text)) return cell.text;
    std::string out = "'";
    for (char c : cell.text) {
        if (c == '\'') out += '\'';
        out += c;
    }
    out += '\'';
    return out;
}

namespace {

char FoldAscii(char c) { return c >= 'A' && c <= 'Z' ? static_cast<char>(c - 'A' + 'a') : c; }

// A whole cell as a number, or not: "12.5" is, "12 apples" and "" are not.
bool ParseNumber(const std::string& s, double& out) {
    if (s.empty()) return false;
    const char* begin = s.c_str();
    char* end = nullptr;
    out = std::strtod(begin, &end);
    while (end && (*end == ' ' || *end == '\t')) ++end;
    return end && end != begin && *end == 0;
}

int CompareText(const std::string& a, const std::string& b) {
    const size_t n = std::min(a.size(), b.size());
    for (size_t i = 0; i < n; ++i) {
        const char x = FoldAscii(a[i]), y = FoldAscii(b[i]);
        if (x != y) return static_cast<unsigned char>(x) < static_cast<unsigned char>(y) ? -1 : 1;
    }
    if (a.size() != b.size()) return a.size() < b.size() ? -1 : 1;
    return a.compare(b) < 0 ? -1 : a.compare(b) > 0 ? 1 : 0;  // "abc" before "ABC", consistently
}

}  // namespace

bool RowMatches(const Row& row, std::string_view filter) {
    if (filter.empty()) return true;
    for (const Cell& c : row) {
        if (c.null || c.text.size() < filter.size()) continue;
        auto it = std::search(c.text.begin(), c.text.end(), filter.begin(), filter.end(),
                              [](char x, char y) { return FoldAscii(x) == FoldAscii(y); });
        if (it != c.text.end()) return true;
    }
    return false;
}

void ApplyRowView(ResultData& data, RowView& view) {
    // Everything back in one list, each row with its fetch position. Rows fetched since the
    // last call have none yet: they come after all the others.
    uint32_t next = 0;
    for (uint32_t o : view.order) next = std::max(next, o + 1);
    for (uint32_t o : view.hiddenOrder) next = std::max(next, o + 1);
    while (view.order.size() < data.rows.size()) view.order.push_back(next++);
    struct Item {
        Row row;
        uint32_t order;
        double number;
        bool isNumber;
    };
    std::vector<Item> items;
    items.reserve(data.rows.size() + view.hidden.size());
    for (size_t i = 0; i < data.rows.size(); ++i) items.push_back({std::move(data.rows[i]), view.order[i], 0, false});
    for (size_t i = 0; i < view.hidden.size(); ++i) items.push_back({std::move(view.hidden[i]), view.hiddenOrder[i], 0, false});
    data.rows.clear();
    view.order.clear();
    view.hidden.clear();
    view.hiddenOrder.clear();

    const int col = view.sortColumn;
    if (col >= 0 && col < static_cast<int>(data.columns.size())) {
        const bool numeric = data.columns[col].numeric;
        if (numeric)
            for (Item& it : items)
                if (static_cast<size_t>(col) < it.row.size() && !it.row[col].null)
                    it.isNumber = ParseNumber(it.row[col].text, it.number);
        const bool desc = view.descending;
        std::sort(items.begin(), items.end(), [&](const Item& a, const Item& b) {
            const bool an = static_cast<size_t>(col) >= a.row.size() || a.row[col].null;
            const bool bn = static_cast<size_t>(col) >= b.row.size() || b.row[col].null;
            if (an != bn) return bn;  // NULLs last, ascending or descending
            if (!an) {
                int c = 0;
                if (a.isNumber != b.isNumber)
                    c = a.isNumber ? -1 : 1;  // in a numeric column, the odd text value after the numbers
                else if (a.isNumber)
                    c = a.number < b.number ? -1 : a.number > b.number ? 1 : 0;
                else
                    c = CompareText(a.row[col].text, b.row[col].text);
                if (c != 0) return desc ? c > 0 : c < 0;
            }
            return a.order < b.order;
        });
    } else {
        std::sort(items.begin(), items.end(), [](const Item& a, const Item& b) { return a.order < b.order; });
    }
    const std::string filter = Narrow(view.filter);
    for (Item& it : items) {
        if (RowMatches(it.row, filter)) {
            data.rows.push_back(std::move(it.row));
            view.order.push_back(it.order);
        } else {
            view.hidden.push_back(std::move(it.row));
            view.hiddenOrder.push_back(it.order);
        }
    }
}

CellStats SelectionStats(const ResultData& data, const CellRange& range) {
    CellStats s;
    if (range.Empty()) return s;
    for (int r = std::max(0, range.row0); r <= range.row1 && r < static_cast<int>(data.rows.size()); ++r) {
        const Row& row = data.rows[r];
        for (int c = std::max(0, range.col0); c <= range.col1 && c < static_cast<int>(row.size()); ++c) {
            if (row[c].null) continue;
            ++s.values;
            double v = 0;
            if (c < static_cast<int>(data.columns.size()) && data.columns[c].numeric && ParseNumber(row[c].text, v)) {
                s.min = s.numbers == 0 ? v : std::min(s.min, v);
                s.max = s.numbers == 0 ? v : std::max(s.max, v);
                s.sum += v;
                ++s.numbers;
            }
        }
    }
    return s;
}

}  // namespace sqc
