#pragma once

// Entity-relationship diagrams (issue #99): a schema's tables - or one table and its
// neighbours - as boxes of columns, joined by their foreign keys, laid out on their own.
//
// Built from the table designer's model (TableDesign.h), the same one schema compare reads
// with Session::LoadDesigns, so a diagram shows exactly the keys the designer would.
//
// The layout is layered, the usual way for a graph that mostly points one way: a table goes
// one column to the right of every table it references, so the referenced (parent) tables sit
// at the left and the arrows of the foreign keys all run right to left. Within a column the
// tables are ordered by where their neighbours are (the barycentre heuristic, a few sweeps
// each way), which keeps most lines from crossing. Tables with no keys to or from the others
// are set out in rows underneath, so they neither stretch the layered part nor hide.
//
// Issue #126: a table only referenced (no foreign keys of its own) is moved right, next to
// the nearest table that references it - without that, everything unreferencing sat in the
// first column and a link from three columns away ran through the boxes between. A link that
// still spans columns gets a slot in each one it crosses (the usual dummy nodes of a layered
// layout: they take part in the ordering, and reserve a gap), and its line runs through them.
//
// Sizes come from the caller: the UI measures the text with its fonts. Positions are in the
// same units, so the UI, the PNG and the SVG all use these numbers.

#include <string>
#include <vector>

#include "TableDesign.h"

namespace sqc::er {

constexpr float kHeaderH = 30;  // the table's name
constexpr float kRowH = 21;     // each column
constexpr float kPadY = 6;      // under the last column

struct Column {
    std::string name, type;
    bool key = false, foreign = false, nullable = true;
};

struct Table {
    std::string schema, name;
    std::vector<Column> columns;
    float x = 0, y = 0, w = 180, h = 0;  // w and h: set by the caller before Layout
};

// Where a link crosses a column of tables it doesn't belong to (issue #126): straight across,
// at y, from left to right.
struct Via {
    float left = 0, right = 0, y = 0;
};

struct Link {
    size_t from = 0, to = 0;  // the referencing table, the referenced one
    std::string name;
    std::vector<size_t> fromColumns, toColumns;  // by index into the tables' columns
    std::vector<Via> via;                         // set by Layout, from the "from" side to the "to" side
};

struct Diagram {
    std::vector<Table> tables;
    std::vector<Link> links;
};

// focus empty: every table of the designs. Otherwise that table and the tables it references
// or is referenced by.
Diagram Build(const std::vector<design::Table>& designs, const std::string& focus = {});
// A table's height for its columns.
float Height(const Table& t);
// The width of the PK / FK marks before the column names: wider when a column is both, which
// shows both marks (issue #126).
float MarkWidth(const Table& t);
constexpr float kMarkW = 30;
// Sets every table's x and y from the sizes. gap: the space between columns of tables, which
// is where the lines run.
void Layout(Diagram& d, float gapX = 90, float gapY = 36);

struct Point {
    float x = 0, y = 0;
};
// The line of a link: cubic Béziers joined end to end - the start, then three points (two
// controls and an end) per piece, so 1 + 3k points - from the side of the first referencing
// column's row to the side of the first referenced column's row, on whichever sides face each
// other, through its vias. A table referencing itself loops out of its right side.
std::vector<Point> Route(const Diagram& d, const Link& link);
// The whole diagram's extent.
void Bounds(const Diagram& d, float& left, float& top, float& right, float& bottom);

// The diagram as an SVG document: the same boxes, rows and lines, in a font the viewer has.
std::string ToSvg(const Diagram& d, const std::string& title);

}  // namespace sqc::er
