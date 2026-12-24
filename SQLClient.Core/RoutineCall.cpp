#include "RoutineCall.h"

#include <algorithm>
#include <cwctype>

#include "Sql.h"
#include "Text.h"

namespace sqc::call {

namespace {

std::string Q(const std::string& s) {
    std::string out = "'";
    for (char c : s) {
        if (c == '\'') out += '\'';
        out += c;
    }
    return out + "'";
}

std::wstring QuoteText(const std::wstring& s) {
    std::wstring out = L"'";
    for (wchar_t c : s) {
        if (c == L'\'') out += L'\'';
        out += c;
    }
    return out + L"'";
}

// An identifier as it can be written: unquoted when Oracle would read it back the same (upper
// case, starting with a letter), quoted otherwise.
std::wstring Ident(const std::string& name) {
    bool plain = !name.empty() && name[0] >= 'A' && name[0] <= 'Z';
    for (char c : name)
        if (!((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') || c == '_' || c == '$' || c == '#')) plain = false;
    return plain ? Widen(name) : QuoteIdentifier(Widen(name), Dialect::Oracle);
}

bool IsOneOf(const std::string& s, std::initializer_list<const char*> list) {
    for (const char* x : list)
        if (s == x) return true;
    return false;
}

void Classify(Argument& a, const std::string& plsType, const std::string& typeOwner, const std::string& typeName,
              const std::string& typeSubname) {
    const std::string& t = a.dataType;
    if (t == "PL/SQL BOOLEAN" || t == "BOOLEAN") {
        a.kind = Kind::Boolean;
        a.declared = "BOOLEAN";
    } else if (t == "REF CURSOR") {
        a.kind = Kind::Cursor;
        a.declared = "SYS_REFCURSOR";
    } else if (IsOneOf(t, {"NUMBER", "FLOAT", "BINARY_INTEGER", "PLS_INTEGER", "BINARY_FLOAT", "BINARY_DOUBLE", "INTEGER"})) {
        a.kind = Kind::Number;
        a.declared = plsType.empty() ? t : plsType;
    } else if (IsOneOf(t, {"VARCHAR2", "VARCHAR", "CHAR", "LONG", "NVARCHAR2", "NCHAR"})) {
        a.kind = Kind::Text;
        // The longest PL/SQL string, whatever the formal's own length: it has none to read.
        a.declared = (t == "NVARCHAR2" || t == "NCHAR") ? "NVARCHAR2(16383)" : "VARCHAR2(32767)";
    } else if (t == "RAW") {
        a.kind = Kind::Text;  // typed as hex, converted implicitly
        a.declared = "RAW(32767)";
    } else if (!typeName.empty()) {
        // A named type: an object, a collection, a package's record. XMLTYPE and the like are
        // objects too; they are declared, not typed.
        a.kind = Kind::Complex;
        a.declared = Narrow(Ident(typeOwner)) + "." + Narrow(Ident(typeName)) + (typeSubname.empty() ? "" : "." + Narrow(Ident(typeSubname)));
    } else if (IsOneOf(t, {"PL/SQL RECORD", "PL/SQL TABLE", "TABLE", "VARRAY", "OBJECT"})) {
        a.kind = Kind::Complex;  // %ROWTYPE and the like: no name to declare it by
        a.declared.clear();
    } else {
        // DATE, TIMESTAMP..., INTERVAL..., CLOB, BLOB, NCLOB, ROWID: typed as text and converted
        // by the session's ISO formats (OracleConnection pins them).
        a.kind = Kind::Text;
        a.declared = plsType.empty() ? t : plsType;
    }
}

std::wstring TypeWords(const Argument& a) {
    return Widen(a.dataType == "PL/SQL BOOLEAN" ? "BOOLEAN" : a.dataType);
}

// SQL Server's types (issue #122): numbers and bit typed as they are, binary as a 0x literal
// (also as it is); the rest - strings, dates, uniqueidentifier, xml - quoted as N'...'.
void ClassifyTsql(Argument& a, bool tableType) {
    const std::string& t = a.dataType;
    if (tableType) {
        a.kind = Kind::Complex;  // a table-valued parameter: declared, passed empty unless filled
        a.defaulted = true;      // left out, it is an empty table
    } else if (t == "cursor") {
        a.kind = Kind::Cursor;
        a.declared = "CURSOR";
    } else if (IsOneOf(t, {"tinyint", "smallint", "int", "bigint", "decimal", "numeric", "money", "smallmoney", "float",
                           "real", "bit", "binary", "varbinary", "timestamp"})) {
        a.kind = Kind::Number;
    } else {
        a.kind = Kind::Text;
    }
}

std::wstring TsqlText(const std::wstring& s) { return L"N" + QuoteText(s); }

}  // namespace

std::wstring Routine::Label() const {
    if (dialect == Dialect::SqlServer) {
        std::wstring s = Widen(name) + L"(";
        for (size_t i = 0; i < args.size(); ++i)
            s += (i ? L", " : L"") + Widen(args[i].name) + L" " + Widen(args[i].declared) + (args[i].Out() ? L" OUTPUT" : L"");
        s += L")";
        if (table) s += L" RETURNS TABLE";
        else if (function) s += L" RETURNS " + Widen(result.declared);
        return s;
    }
    std::wstring s = Widen(name) + L"(";
    for (size_t i = 0; i < args.size(); ++i) {
        if (i) s += L", ";
        s += Widen(args[i].name) + (args[i].mode == "IN" ? L"" : L" " + Widen(args[i].mode)) + L" " + TypeWords(args[i]);
    }
    s += L")";
    if (function) s += L" RETURN " + TypeWords(result);
    return s;
}

std::wstring Routine::Qualified() const {
    if (dialect == Dialect::SqlServer)
        return QuoteIdentifier(Widen(owner), Dialect::SqlServer) + L"." + QuoteIdentifier(Widen(name), Dialect::SqlServer);
    const Dialect o = Dialect::Oracle;
    std::wstring s = QuoteIdentifier(Widen(owner), o) + L".";
    if (!package.empty()) s += QuoteIdentifier(Widen(package), o) + L".";
    return s + QuoteIdentifier(Widen(name), o);
}

namespace {

// Issue #122: a row per parameter (and one for the routine itself, so one without parameters is
// still found): name, type (P, FN, IF, TF...), parameter_id (0: a scalar function's return),
// parameter, is_output, base type, the type to DECLARE, is_table_type, has_default_value,
// and the definition - once, on the first row - for the defaults of a T-SQL routine.
std::string TsqlArgumentsQuery(const ObjectInfo& o) {
    auto n = [](const std::string& s) { return "N" + Q(s); };
    const std::string declared =
        "CASE WHEN t.is_table_type = 1 OR t.is_user_defined = 1 THEN QUOTENAME(SCHEMA_NAME(t.schema_id)) + '.' + QUOTENAME(t.name)"
        " WHEN b.name IN ('varchar', 'char', 'varbinary', 'binary') THEN b.name + '(' + CASE WHEN p.max_length = -1 THEN 'max'"
        " ELSE CAST(p.max_length AS varchar(10)) END + ')'"
        " WHEN b.name IN ('nvarchar', 'nchar') THEN b.name + '(' + CASE WHEN p.max_length = -1 THEN 'max'"
        " ELSE CAST(p.max_length / 2 AS varchar(10)) END + ')'"
        " WHEN b.name IN ('decimal', 'numeric') THEN b.name + '(' + CAST(p.precision AS varchar(3)) + ',' + CAST(p.scale AS varchar(3)) + ')'"
        " WHEN b.name IN ('datetime2', 'time', 'datetimeoffset') THEN b.name + '(' + CAST(p.scale AS varchar(3)) + ')'"
        " ELSE b.name END";
    return "SELECT o.name, RTRIM(o.type), p.parameter_id, p.name, p.is_output, b.name, " + declared +
           ", t.is_table_type, p.has_default_value,"
           " CASE WHEN p.parameter_id IS NULL OR p.parameter_id = (SELECT MIN(x.parameter_id) FROM sys.parameters x"
           " WHERE x.object_id = o.object_id) THEN OBJECT_DEFINITION(o.object_id) END"
           " FROM sys.objects o"
           " LEFT JOIN sys.parameters p ON p.object_id = o.object_id"
           " LEFT JOIN sys.types t ON t.user_type_id = p.user_type_id"
           " LEFT JOIN sys.types b ON b.user_type_id = t.system_type_id"
           " WHERE o.schema_id = SCHEMA_ID(" + n(o.schema) + ") AND o.name = " + n(o.name) +
           " ORDER BY p.parameter_id";
}

}  // namespace

bool TsqlHasDefault(std::wstring_view def, std::wstring_view parameter) {
    const std::vector<Token> tokens = Lex(def, Dialect::SqlServer);
    size_t i = 0;
    for (; i < tokens.size(); ++i) {
        const Token& t = tokens[i];
        if (t.kind == TokenKind::Variable && EqualsNoCase(def.substr(t.begin, t.end - t.begin), parameter)) break;
    }
    // The first mention is the declaration: parameters come before the body. Then up to the
    // next "," or the header's end, an "=" at its own level is a default ("@x int = 5 OUTPUT").
    int depth = 0;
    bool first = true;
    for (++i; i < tokens.size(); ++i) {
        const Token& t = tokens[i];
        if (t.kind == TokenKind::Whitespace || t.kind == TokenKind::Newline || t.kind == TokenKind::Comment) continue;
        const std::wstring_view w = def.substr(t.begin, t.end - t.begin);
        const bool leading = first;
        first = false;
        if (w == L"(") {
            ++depth;
        } else if (w == L")") {
            if (--depth < 0) return false;  // a function's parameter list ends
        } else if (depth == 0) {
            if (w == L",") return false;
            if (w == L"=") return true;
            if (t.kind == TokenKind::Keyword && !leading &&  // "@p AS int" is allowed too
                (EqualsNoCase(w, L"AS") || EqualsNoCase(w, L"RETURNS") || EqualsNoCase(w, L"WITH") || EqualsNoCase(w, L"BEGIN")))
                return false;
        }
    }
    return false;
}

std::string ArgumentsQuery(const ObjectInfo& o, const std::string& member, Dialect dialect) {
    if (dialect == Dialect::SqlServer) return TsqlArgumentsQuery(o);
    // DATA_LEVEL 0: the arguments themselves, not the fields of a record argument.
    //
    // A routine without arguments has no row in ALL_ARGUMENTS from 18c on (before, a row with
    // no name and no data type stood for it) - found on the test server, 19c, where a package's
    // no-argument procedure was missing from the dialog. So those come from ALL_PROCEDURES, as
    // a row of that old shape: the subprograms with no argument rows, matched on object and
    // subprogram id.
    std::string args = "owner = " + Q(o.schema) + " AND data_level = 0";
    std::string procs = "p.owner = " + Q(o.schema) + " AND p.object_name = " + Q(o.name);
    std::string name = "p.procedure_name";
    if (o.type == ObjectType::Package) {
        args += " AND package_name = " + Q(o.name);
        procs += " AND p.procedure_name IS NOT NULL";
        if (!member.empty()) {
            args += " AND object_name = " + Q(member);
            procs += " AND p.procedure_name = " + Q(member);
        }
    } else {
        args += " AND package_name IS NULL AND object_name = " + Q(o.name);
        procs += " AND p.procedure_name IS NULL";
        name = "p.object_name";
    }
    return "SELECT object_name, overload, position, argument_name, in_out, data_type, pls_type, type_owner, type_name,"
           " type_subname, defaulted FROM ("
           "SELECT object_name, overload, position, argument_name, in_out, data_type, pls_type, type_owner, type_name,"
           " type_subname, defaulted, sequence AS seq FROM all_arguments WHERE " + args +
           " UNION ALL SELECT " + name + ", p.overload, 1, NULL, 'IN', NULL, NULL, NULL, NULL, NULL, 'N', 0"
           " FROM all_procedures p WHERE " + procs +
           " AND NOT EXISTS (SELECT 1 FROM all_arguments a WHERE a.object_id = p.object_id"
           " AND a.subprogram_id = p.subprogram_id))"
           " ORDER BY object_name, TO_NUMBER(NVL(overload, '0')), seq";
}

std::vector<Routine> ParseArguments(const ObjectInfo& o, const std::vector<std::vector<std::string>>& rows, Dialect dialect) {
    std::vector<Routine> out;
    if (dialect == Dialect::SqlServer) {
        std::wstring definition;
        for (const auto& r : rows) {
            if (r.size() < 10) continue;
            if (out.empty()) {
                Routine routine;
                routine.dialect = Dialect::SqlServer;
                routine.owner = o.schema;
                routine.name = r[0];
                routine.function = r[1] != "P" && r[1] != "PC" && r[1] != "X";
                routine.table = r[1] == "IF" || r[1] == "TF" || r[1] == "FT";
                out.push_back(std::move(routine));
            }
            if (!r[9].empty()) definition = Widen(r[9]);
            if (r[2].empty()) continue;  // the routine's own row: it has no parameters
            Argument a;
            a.name = r[3];
            a.mode = r[4] == "1" ? "OUTPUT" : "IN";
            a.dataType = r[5];
            a.declared = r[6];
            a.defaulted = r[8] == "1" || (!definition.empty() && !a.name.empty() && TsqlHasDefault(definition, Widen(a.name)));
            ClassifyTsql(a, r[7] == "1");
            if (r[2] == "0") {  // a scalar function's return
                out.back().result = std::move(a);
                out.back().result.mode = "IN";
                out.back().result.defaulted = false;
            } else {
                out.back().args.push_back(std::move(a));
            }
        }
        return out;
    }
    for (const auto& r : rows) {
        if (r.size() < 11) continue;
        const std::string& name = r[0];
        const std::string& overload = r[1];
        if (out.empty() || out.back().name != name || out.back().overload != overload) {
            Routine routine;
            routine.owner = o.schema;
            routine.package = o.type == ObjectType::Package ? o.name : std::string();
            routine.name = name;
            routine.overload = overload;
            out.push_back(std::move(routine));
        }
        Routine& routine = out.back();
        if (r[5].empty()) continue;  // the row of a routine with no arguments
        Argument a;
        a.name = r[3];
        a.mode = r[4];
        a.dataType = r[5];
        a.defaulted = r[10] == "Y";
        Classify(a, r[6], r[7], r[8], r[9]);
        if (r[2] == "0" && a.name.empty()) {  // position 0, no name: a function's return
            routine.function = true;
            routine.result = std::move(a);
        } else {
            routine.args.push_back(std::move(a));
        }
    }
    return out;
}

namespace {

// Issue #122: the T-SQL batch calling r; see the header.
std::wstring TsqlCallBlock(const Routine& r, const std::vector<Value>& values) {
    std::wstring ret = L"@return_value";
    for (bool clash = true; clash;) {
        clash = false;
        for (const Argument& a : r.args)
            if (EqualsNoCase(Widen(a.name), ret)) clash = true;
        if (clash) ret += L"_";
    }
    std::wstring decl, after, pass, select;
    std::vector<std::wstring> positional;  // a function's arguments, in order
    for (size_t i = 0; i < r.args.size(); ++i) {
        const Argument& a = r.args[i];
        const Value v = i < values.size() ? values[i] : Value{Value::Use::Null, {}};
        const std::wstring n = Widen(a.name);
        if (v.use == Value::Use::Default && a.defaulted) {
            if (r.function) positional.push_back(L"DEFAULT");
            continue;  // left out of an EXEC
        }
        decl += L"DECLARE " + n + L" " + Widen(a.declared);
        if (a.In() && v.use == Value::Use::Given && a.kind != Kind::Cursor && a.kind != Kind::Complex) {
            std::wstring text = v.text;
            while (!text.empty() && iswspace(text.back())) text.pop_back();
            while (!text.empty() && iswspace(text.front())) text.erase(text.begin());
            decl += L" = " + (!text.empty() && text[0] == L'=' ? text.substr(1)
                              : a.kind == Kind::Number      ? (text.empty() ? L"NULL" : text)
                                                            : TsqlText(text));
        }
        decl += L";";
        if (a.kind == Kind::Complex) decl += L"  -- a table: INSERT its rows here, or it goes empty";
        decl += L"\n";
        if (r.function) {
            positional.push_back(n);
            continue;
        }
        pass += (pass.empty() ? L"\n    " : L",\n    ") + n + L" = " + n + (a.Out() ? L" OUTPUT" : L"");
        if (!a.Out()) continue;
        if (a.kind == Kind::Cursor)
            after += L"-- " + n + L" is a cursor: FETCH from it here\n";
        else
            select += L", " + n + L" AS " + QuoteIdentifier(n, Dialect::SqlServer);
    }
    std::wstring s = decl;
    if (r.function) {
        std::wstring call = r.Qualified() + L"(";
        for (size_t i = 0; i < positional.size(); ++i) call += (i ? L", " : L"") + positional[i];
        call += L")";
        return s + (r.table ? L"SELECT * FROM " + call + L";" : L"SELECT " + call + L" AS [Return value];");
    }
    s += L"DECLARE " + ret + L" int;\n";
    s += L"EXEC " + ret + L" = " + r.Qualified() + pass + L";\n";
    s += after;
    return s + L"SELECT " + ret + L" AS [Return value]" + select + L";";
}

}  // namespace

std::wstring CallBlock(const Routine& r, const std::vector<Value>& values) {
    if (r.dialect == Dialect::SqlServer) return TsqlCallBlock(r, values);
    // Local names: the arguments' own, so the block reads like the call it is - unless one
    // would hide the schema, package or routine the call names (an argument called ACME).
    std::vector<std::wstring> locals;
    auto taken = [&](const std::wstring& n) {
        const std::wstring up = ToUpperAscii(n);
        return up == ToUpperAscii(Widen(r.owner)) || up == ToUpperAscii(Widen(r.package)) || up == ToUpperAscii(Widen(r.name)) ||
               std::find(locals.begin(), locals.end(), n) != locals.end();
    };
    for (const Argument& a : r.args) {
        std::wstring n = Ident(a.name);
        while (taken(n)) n = L"v_" + n;
        locals.push_back(n);
    }
    std::wstring ret = L"ret_value";
    while (taken(ret)) ret += L"_";

    std::wstring decl, after, select, cursors;
    int boolean = 0;
    for (size_t i = 0; i < r.args.size(); ++i) {
        const Argument& a = r.args[i];
        const Value v = i < values.size() ? values[i] : Value{Value::Use::Null, {}};
        if (v.use == Value::Use::Default && a.defaulted) continue;  // not passed at all
        if (a.declared.empty()) {
            decl += L"  -- " + locals[i] + L": its type can't be named here (a %ROWTYPE record?); declare it yourself\n";
            continue;
        }
        decl += L"  " + locals[i] + L" " + Widen(a.declared);
        if (a.In() && v.use == Value::Use::Given && a.kind != Kind::Cursor && a.kind != Kind::Complex) {
            std::wstring text = v.text;
            while (!text.empty() && iswspace(text.back())) text.pop_back();
            while (!text.empty() && iswspace(text.front())) text.erase(text.begin());
            std::wstring literal;
            if (!text.empty() && text[0] == L'=')
                literal = text.substr(1);  // an expression, as typed
            else if (a.kind == Kind::Boolean)
                literal = ToUpperAscii(text) == L"TRUE" ? L"TRUE" : ToUpperAscii(text) == L"FALSE" ? L"FALSE" : L"NULL";
            else if (a.kind == Kind::Number)
                literal = text.empty() ? L"NULL" : text;
            else
                literal = QuoteText(text);
            decl += L" := " + literal;
        }
        decl += L";\n";
        if (!a.Out()) continue;
        switch (a.kind) {
            case Kind::Cursor: cursors += L"  DBMS_SQL.RETURN_RESULT(" + locals[i] + L");\n"; break;
            case Kind::Complex: after += L"  -- " + locals[i] + L" is a record, collection or object: not shown\n"; break;
            case Kind::Boolean: {
                const std::wstring b = L"b_" + std::to_wstring(++boolean);
                decl += L"  " + b + L" VARCHAR2(5);\n";
                after += L"  " + b + L" := CASE WHEN " + locals[i] + L" THEN 'TRUE' WHEN NOT " + locals[i] + L" THEN 'FALSE' END;\n";
                select += (select.empty() ? L"" : L", ") + b + L" AS " + QuoteIdentifier(Widen(a.name), Dialect::Oracle);
                break;
            }
            default:
                select += (select.empty() ? L"" : L", ") + locals[i] + L" AS " + QuoteIdentifier(Widen(a.name), Dialect::Oracle);
        }
    }
    if (r.function) {
        const Argument& res = r.result;
        decl += L"  " + ret + L" " + (res.declared.empty() ? L"VARCHAR2(32767)" : Widen(res.declared)) + L";\n";
        switch (res.kind) {
            case Kind::Cursor: cursors += L"  DBMS_SQL.RETURN_RESULT(" + ret + L");\n"; break;
            case Kind::Complex: after += L"  -- the return value is a record, collection or object: not shown\n"; break;
            case Kind::Boolean:
                decl += L"  b_ret VARCHAR2(5);\n";
                after += L"  b_ret := CASE WHEN " + ret + L" THEN 'TRUE' WHEN NOT " + ret + L" THEN 'FALSE' END;\n";
                select = L"b_ret AS \"Return value\"" + (select.empty() ? L"" : L", " + select);
                break;
            default: select = ret + L" AS \"Return value\"" + (select.empty() ? L"" : L", " + select);
        }
    }
    if (!select.empty()) decl += L"  out_values SYS_REFCURSOR;\n";

    std::wstring call = r.Qualified();
    std::wstring params;
    for (size_t i = 0; i < r.args.size(); ++i) {
        const Value v = i < values.size() ? values[i] : Value{Value::Use::Null, {}};
        if (v.use == Value::Use::Default && r.args[i].defaulted) continue;
        params += (params.empty() ? L"\n    " : L",\n    ") + Ident(r.args[i].name) + L" => " + locals[i];
    }
    if (!params.empty()) call += L"(" + params + L")";

    std::wstring s = decl.empty() ? L"BEGIN\n" : L"DECLARE\n" + decl + L"BEGIN\n";
    s += L"  " + (r.function ? ret + L" := " : L"") + call + L";\n";
    s += after;
    if (!select.empty()) s += L"  OPEN out_values FOR SELECT " + select + L" FROM dual;\n  DBMS_SQL.RETURN_RESULT(out_values);\n";
    s += cursors;
    return s + L"END;";
}

// --- Saved values --------------------------------------------------------------------------

namespace {

// Tabs, line breaks and backslashes escaped, so a value is one field of one line.
std::wstring Escape(const std::wstring& s) {
    std::wstring out;
    for (wchar_t c : s) {
        if (c == L'\\') out += L"\\\\";
        else if (c == L'\t') out += L"\\t";
        else if (c == L'\n') out += L"\\n";
        else if (c == L'\r') out += L"\\r";
        else out += c;
    }
    return out;
}

std::wstring Unescape(const std::wstring& s) {
    std::wstring out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'\\' && i + 1 < s.size()) {
            const wchar_t n = s[++i];
            out += n == L't' ? L'\t' : n == L'n' ? L'\n' : n == L'r' ? L'\r' : n;
        } else {
            out += s[i];
        }
    }
    return out;
}

std::vector<std::wstring> Fields(const std::wstring& line) {
    std::vector<std::wstring> f;
    size_t p = 0;
    for (;;) {
        const size_t t = line.find(L'\t', p);
        f.push_back(line.substr(p, t == std::wstring::npos ? std::wstring::npos : t - p));
        if (t == std::wstring::npos) return f;
        p = t + 1;
    }
}

}  // namespace

std::wstring RoutineKey(const std::wstring& profileId, const Routine& r) {
    return profileId + L"|" + Widen(r.owner) + L"." + (r.package.empty() ? L"" : Widen(r.package) + L".") + Widen(r.name) +
           (r.overload.empty() ? L"" : L"#" + Widen(r.overload));
}

// One routine a line: key, then argument, use (G / N / D) and value, three fields each.
std::wstring SaveValues(const SavedValues& all) {
    std::wstring out;
    for (const auto& [key, args] : all) {
        if (args.empty()) continue;
        out += Escape(key);
        for (const auto& [name, v] : args)
            out += L"\t" + Escape(Widen(name)) + L"\t" + (v.use == Value::Use::Null ? L"N" : v.use == Value::Use::Default ? L"D" : L"G") +
                   L"\t" + Escape(v.text);
        out += L"\n";
    }
    return out;
}

SavedValues LoadValues(const std::wstring& text) {
    SavedValues all;
    size_t start = 0;
    while (start < text.size()) {
        size_t end = text.find(L'\n', start);
        if (end == std::wstring::npos) end = text.size();
        const auto f = Fields(text.substr(start, end - start));
        start = end + 1;
        if (f.size() < 4 || (f.size() - 1) % 3 != 0) continue;
        auto& args = all[Unescape(f[0])];
        for (size_t i = 1; i + 2 < f.size(); i += 3) {
            Value v;
            v.use = f[i + 1] == L"N" ? Value::Use::Null : f[i + 1] == L"D" ? Value::Use::Default : Value::Use::Given;
            v.text = Unescape(f[i + 2]);
            args[Narrow(Unescape(f[i]))] = v;
        }
    }
    return all;
}

}  // namespace sqc::call
