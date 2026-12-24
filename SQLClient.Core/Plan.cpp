#include "Plan.h"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <cwctype>
#include <map>

#include "Text.h"

namespace sqc::plan {

namespace {

std::string Lower(std::string s) {
    for (auto& c : s) c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    return s;
}

int ColumnOf(const ResultData& data, const char* name) {
    for (size_t i = 0; i < data.columns.size(); ++i)
        if (Lower(data.columns[i].name) == Lower(name)) return static_cast<int>(i);
    return -1;
}

double Number(const Row& row, int column) {
    if (column < 0 || static_cast<size_t>(column) >= row.size() || row[column].null || row[column].text.empty()) return -1;
    char* end = nullptr;
    const double v = std::strtod(row[column].text.c_str(), &end);
    return end == row[column].text.c_str() ? -1 : v;
}

std::string Text(const Row& row, int column) {
    if (column < 0 || static_cast<size_t>(column) >= row.size() || row[column].null) return {};
    return row[column].text;
}

// Depths from the parent links, and the nodes put in drawing order (each parent, then its
// children in id order): the engines' rows are in id order, which for Oracle and SQLite is
// already that, but nothing promises it.
void Arrange(Plan& p) {
    std::map<int, std::vector<size_t>> children;
    std::vector<size_t> roots;
    std::map<int, size_t> byId;
    for (size_t i = 0; i < p.nodes.size(); ++i) byId[p.nodes[i].id] = i;
    for (size_t i = 0; i < p.nodes.size(); ++i) {
        const int parent = p.nodes[i].parent;
        if (parent >= 0 && byId.count(parent) && parent != p.nodes[i].id)
            children[parent].push_back(i);
        else
            roots.push_back(i);
    }
    std::vector<Node> out;
    std::vector<bool> seen(p.nodes.size());
    auto walk = [&](auto&& self, size_t i, int depth) -> void {
        if (seen[i]) return;  // a cycle in bad rows: drawn once
        seen[i] = true;
        Node n = p.nodes[i];
        n.depth = depth;
        if (depth == 0) n.parent = -1;
        out.push_back(std::move(n));
        for (size_t c : children[p.nodes[i].id]) self(self, c, depth + 1);
    };
    for (size_t r : roots) walk(walk, r, 0);
    p.nodes = std::move(out);
}

// MySQL's tree: "-> Operation  (cost=1.2 rows=3) (actual time=0.01..0.02 rows=3 loops=1)",
// four spaces deeper per level. A line that does not start with "->" continues the one before.
Plan ParseTree(const std::string& text) {
    Plan p;
    std::vector<int> stack;  // the id at each depth
    size_t start = 0;
    int next = 0;
    while (start <= text.size()) {
        size_t end = text.find('\n', start);
        if (end == std::string::npos) end = text.size();
        std::string line = text.substr(start, end - start);
        start = end + 1;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        size_t indent = 0;
        while (indent < line.size() && line[indent] == ' ') ++indent;
        if (indent == line.size()) {
            if (end == text.size()) break;
            continue;
        }
        if (line.compare(indent, 2, "->") != 0) {
            if (!p.nodes.empty()) p.nodes.back().operation += " " + line.substr(indent);
            if (end == text.size()) break;
            continue;
        }
        Node n;
        n.id = next++;
        n.depth = static_cast<int>(indent / 4);
        std::string body = line.substr(indent + 2);
        while (!body.empty() && body.front() == ' ') body.erase(body.begin());
        // The statistics are the trailing groups in brackets.
        auto group = [&](const std::string& opener) -> std::string {
            const size_t at = body.rfind(opener);
            if (at == std::string::npos) return {};
            const size_t close = body.find(')', at);
            if (close == std::string::npos) return {};
            std::string g = body.substr(at + opener.size(), close - at - opener.size());
            body.erase(at, close - at + 1);
            return g;
        };
        auto value = [](const std::string& g, const std::string& key) -> double {
            const size_t at = g.find(key + "=");
            if (at == std::string::npos) return -1;
            return std::strtod(g.c_str() + at + key.size() + 1, nullptr);
        };
        const std::string actual = group("(actual ");
        const std::string estimate = group("(cost=");
        if (body.find("(never executed)") != std::string::npos) {
            body.erase(body.find("(never executed)"));
            n.actualRows = 0;
            n.starts = 0;
            n.timeMs = 0;
            p.actual = true;
        }
        if (!estimate.empty()) {
            n.cost = std::strtod(estimate.c_str(), nullptr);
            n.rows = value(estimate, " rows");
            p.costs = true;
        } else if (const std::string rowsOnly = group("(rows="); !rowsOnly.empty()) {
            n.rows = std::strtod(rowsOnly.c_str(), nullptr);
        }
        if (!actual.empty()) {
            p.actual = true;
            // time=first..last: milliseconds to the first and the last row, per loop.
            const size_t dots = actual.find("..");
            const double last = dots == std::string::npos ? -1 : std::strtod(actual.c_str() + dots + 2, nullptr);
            const double loops = value(actual, " loops");
            n.actualRows = value(actual, " rows");
            n.starts = loops;
            if (last >= 0) n.timeMs = last * (loops > 0 ? loops : 1);
            if (n.actualRows >= 0 && loops > 0) n.actualRows *= loops;  // MySQL gives rows per loop
        }
        while (!body.empty() && body.back() == ' ') body.pop_back();
        n.operation = body;
        while (static_cast<int>(stack.size()) > n.depth) stack.pop_back();
        n.parent = stack.empty() ? -1 : stack.back();
        if (static_cast<int>(stack.size()) < n.depth) n.depth = static_cast<int>(stack.size());  // a jump: under the last
        stack.push_back(n.id);
        p.nodes.push_back(std::move(n));
        if (end == text.size()) break;
    }
    return p;
}

// The first SELECT keyword of a statement, where a hint goes: past comments and strings.
size_t FirstSelect(std::wstring_view sql) {
    for (const Token& t : Lex(sql, Dialect::Oracle))
        if (t.kind == TokenKind::Keyword && t.end - t.begin == 6) {
            std::wstring w(sql.substr(t.begin, 6));
            for (auto& c : w) c = static_cast<wchar_t>(std::towupper(c));
            if (w == L"SELECT") return t.end;
        }
    return std::wstring_view::npos;
}

// q'<...>' with a delimiter the statement does not hold, so it needs no escaping.
std::wstring QuoteForPlSql(std::wstring_view s) {
    for (const auto& [open, close] : {std::pair{L'[', L']'}, {L'{', L'}'}, {L'<', L'>'}, {L'(', L')'}, {L'!', L'!'}, {L'~', L'~'}, {L'^', L'^'}})
        if (s.find(std::wstring{close, L'\''}) == std::wstring_view::npos && (s.empty() || s.back() != close))
            return L"q'" + std::wstring(1, open) + std::wstring(s) + std::wstring(1, close) + L"'";
    std::wstring out = L"'";
    for (wchar_t c : s) out += c == L'\'' ? std::wstring(L"''") : std::wstring(1, c);
    return out + L"'";
}

std::wstring Trimmed(std::wstring_view sql) {
    std::wstring s(TrimView(sql));
    while (!s.empty() && (s.back() == L';' || std::iswspace(s.back()))) s.pop_back();
    return s;
}

bool AtLeast(const Server& s, int major, int minor, int patch) {
    if (s.major != major) return s.major > major;
    if (s.minor != minor) return s.minor > minor;
    return s.patch >= patch;
}

}  // namespace

Server ParseServer(Dialect dialect, std::string_view version) {
    Server s;
    s.dialect = dialect;
    const std::string lower = Lower(std::string(version));
    s.mariadb = lower.find("mariadb") != std::string::npos;
    size_t i = 0;
    while (i < version.size() && !std::isdigit(static_cast<unsigned char>(version[i]))) ++i;
    int* parts[] = {&s.major, &s.minor, &s.patch};
    for (int* part : parts) {
        int v = 0;
        bool any = false;
        while (i < version.size() && std::isdigit(static_cast<unsigned char>(version[i]))) {
            v = v * 10 + (version[i++] - '0');
            any = true;
        }
        if (any) *part = v;
        if (i < version.size() && version[i] == '.') ++i;
        else break;
    }
    return s;
}

bool CanRunWithStatistics(const Server& s) {
    switch (s.dialect) {
        case Dialect::Oracle: return true;
        case Dialect::Sqlite: return false;
        case Dialect::MySql: return s.mariadb ? AtLeast(s, 10, 1, 0) : AtLeast(s, 8, 0, 18);
        case Dialect::SqlServer: return true;  // STATISTICS PROFILE, every version (issue #121)
    }
    return false;
}

Request Statements(std::wstring_view text, const Server& server, bool actual, uint64_t tag) {
    Request r;
    const std::wstring sql = Trimmed(text);
    if (sql.empty()) return r;
    if (actual) {
        if (!CanRunWithStatistics(server)) {
            r.error = server.dialect == Dialect::Sqlite ? L"SQLite keeps no run statistics: Explain shows its plan."
                                                        : L"This server can't run a statement with statistics: EXPLAIN ANALYZE "
                                                          L"needs MySQL 8.0.18 or later. Explain shows the estimated plan.";
            return r;
        }
        if (Classify(sql) != StatementKind::Query || HoldsLocks(sql, server.dialect)) {
            r.error = L"Explain with statistics runs the statement, so it is for queries only. This one would change data or "
                      L"take locks: Explain shows its plan without running it.";
            return r;
        }
    }
    const std::wstring id = std::to_wstring(tag);
    switch (server.dialect) {
        case Dialect::Sqlite: r.statements = {L"EXPLAIN QUERY PLAN " + sql}; break;
        case Dialect::SqlServer:
            // Each alone in its batch, as SHOWPLAN insists (issue #115). The OFF runs even when
            // the statement fails: an explain run does not stop at an error (App::BeginRun), or
            // the connection would be left explaining everything after it.
            if (actual)
                r.statements = {L"SET STATISTICS PROFILE ON", sql, L"SET STATISTICS PROFILE OFF"};
            else
                r.statements = {L"SET SHOWPLAN_ALL ON", sql, L"SET SHOWPLAN_ALL OFF"};
            break;
        case Dialect::MySql:
            if (server.mariadb)
                r.statements = {(actual ? L"ANALYZE " : L"EXPLAIN ") + sql};
            else if (actual)
                r.statements = {L"EXPLAIN ANALYZE " + sql};
            else
                r.statements = {(AtLeast(server, 8, 0, 16) ? L"EXPLAIN FORMAT=TREE " : L"EXPLAIN ") + sql};
            break;
        case Dialect::Oracle: {
            const std::wstring columns =
                L"SELECT p.id \"ID\", p.parent_id \"PARENT_ID\", p.depth \"DEPTH\","
                L" p.operation || NVL2(p.options, ' ' || p.options, '') \"OPERATION\","
                L" NVL2(p.object_name, NVL2(p.object_owner, p.object_owner || '.', '') || p.object_name, NULL) \"OBJECT\","
                L" p.cost \"COST\", p.cardinality \"ROWS\", p.bytes \"BYTES\","
                L" p.access_predicates \"ACCESS\", p.filter_predicates \"FILTER\"";
            if (!actual) {
                r.statements = {L"EXPLAIN PLAN SET STATEMENT_ID = 'sqc-" + id + L"' FOR " + sql,
                                columns + L" FROM plan_table p WHERE p.statement_id = 'sqc-" + id + L"' ORDER BY p.id"};
                break;
            }
            // Run to the last row (statistics are of the rows fetched), on the server: DBMS_SQL
            // fetches without the rows coming over the network. The hint has the cursor count
            // rows and time per step; the comment is how V$SQL finds this run of it. It goes
            // after the first SELECT, which for a WITH query is inside its first subquery - the
            // hint applies to the whole statement wherever it is (the test checks that).
            const size_t at = FirstSelect(sql);
            if (at == std::wstring::npos) {
                r.error = L"Explain with statistics needs a SELECT.";
                return r;
            }
            const std::wstring tagged =
                sql.substr(0, at) + L" /*+ gather_plan_statistics */ /* sqc-plan-" + id + L" */" + sql.substr(at);
            r.statements = {
                L"DECLARE c INTEGER := DBMS_SQL.OPEN_CURSOR; n INTEGER;\nBEGIN\n  DBMS_SQL.PARSE(c, " + QuoteForPlSql(tagged) +
                    L", DBMS_SQL.NATIVE);\n  n := DBMS_SQL.EXECUTE(c);\n  WHILE DBMS_SQL.FETCH_ROWS(c) > 0 LOOP NULL; END LOOP;\n"
                    L"  DBMS_SQL.CLOSE_CURSOR(c);\nEXCEPTION WHEN OTHERS THEN\n  IF DBMS_SQL.IS_OPEN(c) THEN DBMS_SQL.CLOSE_CURSOR(c); END IF;\n"
                    L"  RAISE;\nEND;",
                // The tag split in two, so this query's own text never matches it; command_type
                // 3 is a SELECT, which leaves out the block above (whose text holds it too).
                columns +
                    L", p.last_output_rows \"ACTUAL_ROWS\", ROUND(p.last_elapsed_time / 1000, 3) \"TIME_MS\","
                    L" p.last_starts \"STARTS\", p.last_cr_buffer_gets \"BUFFERS\""
                    L" FROM v$sql_plan_statistics_all p"
                    L" WHERE (p.sql_id, p.child_number) IN (SELECT sql_id, child_number FROM (SELECT s.sql_id, s.child_number"
                    L" FROM v$sql s WHERE s.sql_text LIKE '%sqc-plan-' || '" +
                    id + L" %' AND s.command_type = 3 ORDER BY s.last_active_time DESC) WHERE ROWNUM = 1) ORDER BY p.id"};
            break;
        }
    }
    return r;
}

Plan Parse(const ResultData& data, Dialect dialect) {
    Plan p;
    if (data.columns.empty() || data.rows.empty()) return p;
    if (dialect == Dialect::Oracle && ColumnOf(data, "PARENT_ID") >= 0 && ColumnOf(data, "OPERATION") >= 0) {
        const int id = ColumnOf(data, "ID"), parent = ColumnOf(data, "PARENT_ID"), op = ColumnOf(data, "OPERATION"),
                  object = ColumnOf(data, "OBJECT"), cost = ColumnOf(data, "COST"), rows = ColumnOf(data, "ROWS"),
                  bytes = ColumnOf(data, "BYTES"), access = ColumnOf(data, "ACCESS"), filter = ColumnOf(data, "FILTER"),
                  actualRows = ColumnOf(data, "ACTUAL_ROWS"), time = ColumnOf(data, "TIME_MS"), starts = ColumnOf(data, "STARTS"),
                  buffers = ColumnOf(data, "BUFFERS");
        p.actual = actualRows >= 0;
        for (const Row& r : data.rows) {
            Node n;
            n.id = static_cast<int>(Number(r, id));
            n.parent = static_cast<int>(Number(r, parent));
            n.operation = Text(r, op);
            n.object = Text(r, object);
            n.cost = Number(r, cost);
            n.rows = Number(r, rows);
            n.bytes = Number(r, bytes);
            const std::string a = Text(r, access), f = Text(r, filter);
            if (!a.empty()) n.predicates = "access: " + a;
            if (!f.empty()) n.predicates += (n.predicates.empty() ? "" : "   ") + std::string("filter: ") + f;
            n.actualRows = Number(r, actualRows);
            n.timeMs = Number(r, time);
            n.starts = Number(r, starts);
            n.buffers = Number(r, buffers);
            p.costs = p.costs || n.cost >= 0;
            p.nodes.push_back(std::move(n));
        }
        Arrange(p);
        return p;
    }
    if (dialect == Dialect::SqlServer && ColumnOf(data, "NodeId") >= 0 && ColumnOf(data, "Parent") >= 0 && ColumnOf(data, "PhysicalOp") >= 0) {
        // Issue #121: SHOWPLAN_ALL's rows, and STATISTICS PROFILE's, which put Rows and
        // Executes in front. A batch's statements each number their nodes from 1, so a node is
        // keyed by statement too; a statement's own row (Parent 0) is its root.
        const int stmt = ColumnOf(data, "StmtId"), node = ColumnOf(data, "NodeId"), parent = ColumnOf(data, "Parent"),
                  physical = ColumnOf(data, "PhysicalOp"), logical = ColumnOf(data, "LogicalOp"), argument = ColumnOf(data, "Argument"),
                  type = ColumnOf(data, "Type"), estimate = ColumnOf(data, "EstimateRows"), cost = ColumnOf(data, "TotalSubtreeCost"),
                  width = ColumnOf(data, "AvgRowSize"), actualRows = ColumnOf(data, "Rows"), executes = ColumnOf(data, "Executes");
        p.actual = actualRows >= 0 && executes >= 0;
        for (const Row& r : data.rows) {
            Node n;
            const int s = std::max(0, static_cast<int>(Number(r, stmt)));
            n.id = s * 100000 + static_cast<int>(Number(r, node));
            const int up = static_cast<int>(Number(r, parent));
            n.parent = up > 0 ? s * 100000 + up : -1;
            const std::string op = Text(r, physical), logic = Text(r, logical), arg = Text(r, argument);
            if (op.empty() || op == "NULL") {
                n.operation = Text(r, type);  // the statement: SELECT, UPDATE...
            } else {
                n.operation = op + (logic.empty() || logic == op ? std::string() : " (" + logic + ")");
                // OBJECT:([db].[schema].[table].[index] AS [alias]): the object, without its
                // database and brackets; the whole argument is the predicates.
                if (const size_t at = arg.find("OBJECT:("); at != std::string::npos) {
                    int depth = 0;
                    size_t end = at + 7;
                    for (; end < arg.size(); ++end) {
                        if (arg[end] == '(') ++depth;
                        else if (arg[end] == ')' && --depth == 0) break;
                    }
                    std::string o = arg.substr(at + 8, end - at - 8), clean;
                    for (char ch : o)
                        if (ch != '[' && ch != ']') clean += ch;
                    const size_t as = clean.find(" AS ");
                    std::string path = as == std::string::npos ? clean : clean.substr(0, as);
                    if (std::count(path.begin(), path.end(), '.') >= 3) path = path.substr(path.find('.') + 1);  // the database
                    n.object = path + (as == std::string::npos ? std::string() : clean.substr(as));
                }
                n.predicates = arg == "NULL" ? std::string() : arg;
            }
            n.cost = Number(r, cost);
            n.rows = Number(r, estimate);
            if (const double w = Number(r, width); w >= 0 && n.rows >= 0) n.bytes = w * n.rows;
            n.actualRows = Number(r, actualRows);
            n.starts = Number(r, executes);
            p.costs = p.costs || n.cost >= 0;
            p.nodes.push_back(std::move(n));
        }
        Arrange(p);
        return p;
    }
    if (dialect == Dialect::Sqlite && ColumnOf(data, "parent") >= 0 && ColumnOf(data, "detail") >= 0) {
        const int id = ColumnOf(data, "id"), parent = ColumnOf(data, "parent"), detail = ColumnOf(data, "detail");
        for (const Row& r : data.rows) {
            Node n;
            n.id = static_cast<int>(Number(r, id));
            n.parent = static_cast<int>(Number(r, parent));
            if (n.parent == 0) n.parent = -1;  // 0: the top
            n.operation = Text(r, detail);
            p.nodes.push_back(std::move(n));
        }
        Arrange(p);
        return p;
    }
    if (dialect == Dialect::MySql) {
        if (data.columns.size() == 1) {  // FORMAT=TREE and EXPLAIN ANALYZE: one text cell
            const std::string text = Text(data.rows[0], 0);
            const size_t first = text.find_first_not_of(" \r\n");
            if (first != std::string::npos && text.compare(first, 2, "->") == 0) return ParseTree(text);
            return p;
        }
        const int table = ColumnOf(data, "table"), type = ColumnOf(data, "type"), selectType = ColumnOf(data, "select_type"),
                  key = ColumnOf(data, "key"), rows = ColumnOf(data, "rows"), filtered = ColumnOf(data, "filtered"),
                  extra = ColumnOf(data, "Extra"), rRows = ColumnOf(data, "r_rows"), rFiltered = ColumnOf(data, "r_filtered");
        if (selectType < 0 || table < 0) return p;
        int next = 0;
        p.actual = rRows >= 0;
        for (const Row& r : data.rows) {
            Node n;
            n.id = next++;
            n.operation = Text(r, selectType);
            if (const std::string t = Text(r, type); !t.empty()) n.operation += ", " + t + (t == "ALL" ? " (full scan)" : "");
            n.object = Text(r, table);
            n.rows = Number(r, rows);
            if (const double fl = Number(r, filtered); fl >= 0 && n.rows >= 0) n.rows = n.rows * fl / 100;
            n.actualRows = Number(r, rRows);
            if (const double rf = Number(r, rFiltered); rf >= 0 && n.actualRows >= 0) n.actualRows = n.actualRows * rf / 100;
            std::string why;
            if (const std::string k = Text(r, key); !k.empty()) why = "key: " + k;
            if (const std::string e = Text(r, extra); !e.empty()) why += (why.empty() ? "" : "   ") + e;
            n.predicates = why;
            p.nodes.push_back(std::move(n));
        }
        return p;  // flat: one row per table, in join order
    }
    return p;
}

std::vector<double> Shares(const Plan& p) {
    std::vector<double> self(p.nodes.size(), 0);
    bool timed = false;
    for (const Node& n : p.nodes) timed = timed || n.timeMs > 0;
    std::map<int, double> childTotal;  // by parent id
    for (const Node& n : p.nodes)
        if (n.parent >= 0) childTotal[n.parent] += std::max(0.0, timed ? n.timeMs : n.cost);
    double total = 0;
    for (size_t i = 0; i < p.nodes.size(); ++i) {
        const Node& n = p.nodes[i];
        const double own = timed ? n.timeMs : n.cost;
        if (own < 0) continue;
        const auto c = childTotal.find(n.id);
        self[i] = std::max(0.0, own - (c == childTotal.end() ? 0.0 : c->second));
        total += self[i];
    }
    if (total <= 0) return std::vector<double>(p.nodes.size(), 0);
    for (double& s : self) s /= total;
    return self;
}

}  // namespace sqc::plan
