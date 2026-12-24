#include "OracleDebugger.h"

#include <algorithm>
#include <chrono>

#include "OracleConnection.h"
#include "Text.h"

namespace sqc {

OracleDebugger::OracleDebugger(const ConnectionProfile& profile)
    : target_(std::make_unique<OracleConnection>(profile)), debugger_(std::make_unique<OracleConnection>(profile)) {
    // The target's work stays open until Finish, which asks the user: a debugged procedure that
    // deletes rows must not have committed them by the time the user sees it went wrong.
    target_->SetAutocommit(false);
}

OracleDebugger::~OracleDebugger() {
    try {
        Finish(false);
    } catch (...) {
        // Nothing to report to from a destructor; the sessions close with the connections.
    }
}

std::string OracleDebugger::MissingPrerequisites(Connection& connection) {
    const ExecResult r = connection.Execute(debug::PrivilegesQuery());
    Row row;
    bool connect = false;
    if (r.cursor)
        while (r.cursor->Fetch(row))
            if (!row.empty() && !row[0].null && row[0].text == "DEBUG CONNECT SESSION") connect = true;
    if (connect) return {};
    return "Debugging needs the DEBUG CONNECT SESSION privilege, which this user does not have. "
           "A DBA can grant it with:\n\n    GRANT DEBUG CONNECT SESSION TO <user>;";
}

std::string OracleDebugger::MissingPrerequisites() { return MissingPrerequisites(*debugger_); }

namespace {
const char* CatalogType(ObjectType type, bool body) {
    switch (type) {
        case ObjectType::Procedure: return "PROCEDURE";
        case ObjectType::Function: return "FUNCTION";
        case ObjectType::Trigger: return "TRIGGER";
        case ObjectType::Package: return body ? "PACKAGE BODY" : "PACKAGE";
        case ObjectType::Type: return body ? "TYPE BODY" : "TYPE";
        default: return "";
    }
}
}  // namespace

std::vector<debug::ObjectBreakpoints> OracleDebugger::WithoutDebugInfo(const std::vector<debug::ObjectBreakpoints>& objects) {
    std::vector<debug::ObjectBreakpoints> out;
    for (const auto& o : objects) {
        const ExecResult r = debugger_->Execute(debug::DebugInfoQuery(o.owner, o.name, CatalogType(o.type, o.body)));
        Row row;
        const bool debug = r.cursor && r.cursor->Fetch(row) && !row.empty() && row[0].text == "Y";
        if (r.cursor) r.cursor->Abandon();
        if (!debug) out.push_back(o);
    }
    return out;
}

void OracleDebugger::CompileWithDebug(const debug::ObjectBreakpoints& o) {
    debugger_->Execute(debug::CompileDebugStatement({o.owner, o.name, o.type, ""}, o.body));
}

bool OracleDebugger::TargetHasTransaction() const {
    if (!target_) return false;
    return target_->ClientTransactionState().value_or(true);
}

debug::Stop OracleDebugger::Start(const std::string& block) {
    if (running_) throw DbError("A debug run is already going");
    if (!target_) throw DbError("This debug run has finished; start another");
    // The user's anonymous block is compiled when it runs, and without debug information it has
    // no lines to stop on: a step from the start ran straight through it (found on the test server).
    // PLSQL_DEBUG is deprecated in favour of compiling with debug, but an anonymous block cannot
    // be compiled ahead, and the parameter still works for it - it is what Toad sets too.
    target_->Execute("ALTER SESSION SET PLSQL_DEBUG = TRUE");
    // DBMS_OUTPUT on, before DEBUG_ON (after it, this call would run under the debugger): the
    // debug panel reads the buffer at each stop (issue #52).
    target_->Execute("BEGIN DBMS_OUTPUT.ENABLE(NULL); END;");
    block_ = block;
    const auto id = target_->RunBlock(debug::InitializeBlock(), 1);
    if (!id[0]) throw DbError("DBMS_DEBUG.INITIALIZE gave no session id");
    {
        std::lock_guard lock(mutex_);
        targetError_.clear();
    }
    running_ = true;
    // The user's block: DEBUG_ON made the session's next call run under the debugger, so this
    // returns only when the code has run to the end (or failed, or been aborted).
    thread_ = std::thread([this, block] {
        try {
            target_->Execute(block);
        } catch (const std::exception& e) {
            std::lock_guard lock(mutex_);
            targetError_ = e.what();
        }
        running_ = false;
    });
    debugger_->RunBlock(debug::AttachBlock(*id[0]), 0);
    attached_ = true;
    return Wait(debug::SynchronizeBlock());
}

void OracleDebugger::FillUnitType(debug::Stop& stop) {
    if (!stop.unitType.empty() || stop.name.empty() || stop.Ended()) return;
    stop.unitType = UnitType(stop.owner, stop.name, stop.body);
}

std::string OracleDebugger::UnitType(const std::string& owner, const std::string& name, bool body) {
    const std::string key = owner + "." + name + (body ? ".body" : "");
    if (auto it = unitTypes_.find(key); it != unitTypes_.end()) return it->second;
    // The debugger's session is free at a stop: the target waits for it.
    const std::string sql = "SELECT object_type FROM all_objects WHERE owner = " + debug::Quote(owner) +
                            " AND object_name = " + debug::Quote(name) + " AND object_type IN " +
                            (body ? "('PACKAGE BODY', 'TYPE BODY')" : "('PROCEDURE', 'FUNCTION', 'TRIGGER', 'PACKAGE', 'TYPE')");
    std::string type;
    try {
        const ExecResult r = debugger_->Execute(sql);
        Row row;
        if (r.cursor && r.cursor->Fetch(row) && !row.empty()) type = row[0].text;
        if (r.cursor) r.cursor->Abandon();
    } catch (const DbError&) {
        return {};  // the stop is still worth showing; only its tab can't be found
    }
    unitTypes_[key] = type;
    return type;
}

debug::Stop OracleDebugger::Wait(const std::string& block) {
    // SYNCHRONIZE and CONTINUE wait for the target's next stop. If the target fails before it
    // ever gets to the debugger - a block that does not compile - there is no stop to wait for,
    // and the call would sit out DBMS_DEBUG's timeout: watch the thread and break it instead.
    std::atomic<bool> done{false};
    std::thread watch([this, &done] {
        while (!done) {
            if (!running_) {
                std::this_thread::sleep_for(std::chrono::milliseconds(500));
                if (!done) debugger_->Cancel();
                return;
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(50));
        }
    });
    debug::Stop stop;
    try {
        stop = debug::ParseStop(debugger_->RunBlock(block, debug::kStopOutputs));
        FillUnitType(stop);
    } catch (const DbError&) {
        done = true;
        watch.join();
        if (running_) throw;
        stop.terminated = true;  // broken off because the target had already ended
        stop.reason = "exit";
        return stop;
    }
    done = true;
    watch.join();
    return stop;
}

debug::Stop OracleDebugger::Continue(debug::Step step, bool stopOnExceptions) {
    if (!running_) {
        debug::Stop s;
        s.terminated = true;
        s.reason = "exit";
        return s;
    }
    return Wait(debug::ContinueBlock(step, stopOnExceptions));
}

int OracleDebugger::SetBreakpoint(const debug::Location& at) {
    const auto o = debugger_->RunBlock(debug::SetBreakpointBlock(at), 2);
    const int result = o[0] ? std::atoi(o[0]->c_str()) : -1;
    if (result != 0) return result > 0 ? -result : result;
    return o[1] ? std::atoi(o[1]->c_str()) : 0;
}

void OracleDebugger::DeleteBreakpoint(int number) { debugger_->RunBlock(debug::DeleteBreakpointBlock(number), 1); }

std::string OracleDebugger::Value(const std::string& variable, int frame) {
    const auto o = debugger_->RunBlock(debug::GetValueBlock(variable, frame), 2);
    const int result = o[0] ? std::atoi(o[0]->c_str()) : -1;
    if (result != 0) return "(" + debug::ResultText(result) + ")";
    return o[1] ? *o[1] : "(NULL)";
}

std::vector<debug::Frame> OracleDebugger::Stack() {
    const auto o = debugger_->RunBlock(debug::BacktraceBlock(), 1);
    std::vector<debug::Frame> frames = o[0] ? debug::ParseBacktrace(*o[0]) : std::vector<debug::Frame>{};
    for (debug::Frame& f : frames)
        if (f.unitType.empty() && !f.name.empty()) f.unitType = UnitType(f.owner, f.name, f.body);
    return frames;
}

const std::wstring& OracleDebugger::SourceOf(const debug::Frame& f) {
    const std::string key = f.owner + "." + f.name + "." + f.unitType;
    if (auto it = sources_.find(key); it != sources_.end()) return it->second;
    std::wstring text;
    if (f.name.empty()) {
        text = Widen(block_);
    } else {
        // ALL_SOURCE rather than the code tab: its lines are the ones DBMS_DEBUG numbers, and
        // the frame may be code no tab has open.
        const ExecResult r = debugger_->Execute("SELECT text FROM all_source WHERE owner = " + debug::Quote(f.owner) +
                                                " AND name = " + debug::Quote(f.name) + " AND type = " +
                                                debug::Quote(f.unitType) + " ORDER BY line");
        Row row;
        while (r.cursor && r.cursor->Fetch(row))
            if (!row.empty()) text += Widen(row[0].text);  // each line ends in its own line feed
    }
    return sources_[key] = std::move(text);
}

std::vector<debug::Variable> OracleDebugger::Values(const std::vector<std::string>& names, int frame) {
    std::vector<debug::Variable> out;
    // In handfuls of one out-bind each: a round trip for a stop's worth of variables.
    constexpr size_t kBatch = 25;
    for (size_t i = 0; i < names.size(); i += kBatch) {
        const std::vector<std::string> part(names.begin() + i, names.begin() + std::min(names.size(), i + kBatch));
        const auto o = debugger_->RunBlock(debug::ValuesBlock(part, frame), static_cast<int>(part.size()));
        auto v = debug::ParseValues(part, o);
        out.insert(out.end(), v.begin(), v.end());
    }
    return out;
}

std::vector<debug::Variable> OracleDebugger::Locals(int frame, const std::set<std::string>& expanded) {
    const auto frames = Stack();
    if (frame < 0 || frame >= static_cast<int>(frames.size())) return {};
    const debug::Frame& f = frames[static_cast<size_t>(frame)];
    const debug::Scope scope = debug::ScopeAt(SourceOf(f), f.line);
    TypeScope types = TypesFor(f);
    types.declared = scope.types;
    std::vector<debug::Variable> all = Values(scope.locals, frame), out;
    for (auto& v : all) {
        if (const auto it = scope.types.find(v.name); it != scope.types.end()) v.type = it->second;
        Classify(v, types, frame);
        // "No such variable": the scan offered a name not in scope here - unless it is a record,
        // which GET_VALUE answers that way too (found on the test server), and Classify has kept.
        if (v.result == 3) continue;
        out.push_back(v);
        if (v.Expandable() && expanded.count(v.name)) Expand(v, types, frame, expanded, out);
    }
    return out;
}

namespace {

// Types no dictionary needs asking about: the built-in scalars.
bool BuiltInType(const std::string& t) {
    if (t.empty() || t.find('(') != std::string::npos || t.find(' ') != std::string::npos) return true;
    static const std::set<std::string> names = {
        "NUMBER", "INTEGER", "INT", "SMALLINT", "DECIMAL", "NUMERIC", "FLOAT", "REAL", "PLS_INTEGER", "BINARY_INTEGER",
        "SIMPLE_INTEGER", "NATURAL", "NATURALN", "POSITIVE", "POSITIVEN", "SIGNTYPE", "BINARY_FLOAT", "BINARY_DOUBLE",
        "VARCHAR2", "VARCHAR", "CHAR", "NCHAR", "NVARCHAR2", "STRING", "LONG", "RAW", "ROWID", "UROWID", "DATE",
        "TIMESTAMP", "BOOLEAN", "CLOB", "NCLOB", "BLOB", "BFILE", "SYS_REFCURSOR", "XMLTYPE"};
    return names.count(t) > 0;
}

std::vector<std::string> SplitDots(const std::string& s) {
    std::vector<std::string> out;
    size_t at = 0;
    for (;;) {
        const size_t dot = s.find('.', at);
        out.push_back(s.substr(at, dot == std::string::npos ? std::string::npos : dot - at));
        if (dot == std::string::npos) return out;
        at = dot + 1;
    }
}

// A dictionary row's type as a type text Resolve understands again: owner.package.type for
// a package's, owner.type for a schema type's, the bare name for a built-in.
std::string TypeTextOf(const std::string& owner, const std::string& package, const std::string& name) {
    if (!package.empty()) return owner + "." + package + "." + name;
    if (!owner.empty()) return owner + "." + name;
    return name;
}

}  // namespace

OracleDebugger::TypeScope OracleDebugger::TypesFor(const debug::Frame& f) {
    TypeScope s;
    if (user_.empty()) {
        const ExecResult r = debugger_->Execute("SELECT user FROM dual");
        Row row;
        if (r.cursor && r.cursor->Fetch(row) && !row.empty()) user_ = row[0].text;
        if (r.cursor) r.cursor->Abandon();
    }
    s.owner = f.owner.empty() ? user_ : f.owner;
    s.local = debug::LocalTypes(SourceOf(f));
    if (f.unitType == "PACKAGE BODY" || f.unitType == "PACKAGE") {
        s.package = f.name;
        // A body sees its specification's types by their bare names.
        if (f.unitType == "PACKAGE BODY") {
            debug::Frame spec = f;
            spec.unitType = "PACKAGE";
            for (auto& [name, t] : debug::LocalTypes(SourceOf(spec))) s.local.emplace(name, t);
        }
    }
    return s;
}

debug::TypeInfo OracleDebugger::Resolve(const std::string& type, const TypeScope& scope, int depth) {
    if (depth > 8 || BuiltInType(type)) return {};
    if (const auto it = scope.local.find(type); it != scope.local.end()) return it->second;
    // The unit's own package named in full: PKG.T_REC, OWNER.PKG.T_REC.
    const auto parts = SplitDots(type);
    if (parts.size() >= 2 && parts[parts.size() - 2] == scope.package)
        if (const auto it = scope.local.find(parts.back()); it != scope.local.end()) return it->second;
    const size_t pct = type.find('%');
    if (pct != std::string::npos && type.substr(pct) == "%TYPE") {
        // Another variable's type (v r%TYPE), or a column's - a scalar, or close enough.
        const std::string of = type.substr(0, pct);
        if (const auto it = scope.declared.find(of); it != scope.declared.end() && it->second != type)
            return Resolve(it->second, scope, depth + 1);
        return {};
    }
    const std::string key = scope.owner + "|" + scope.package + "|" + type;
    if (const auto it = dictionaryTypes_.find(key); it != dictionaryTypes_.end()) return it->second;
    debug::TypeInfo t;
    try {
        t = DictionaryType(type, scope);
    } catch (const DbError&) {
        // A dictionary view this release lacks, or no privilege: shown as a value, not expanded.
    }
    return dictionaryTypes_[key] = t;
}

debug::TypeInfo OracleDebugger::DictionaryType(const std::string& type, const TypeScope& scope) {
    using debug::Quote;
    debug::TypeInfo t;
    auto rows = [&](const std::string& sql) {
        std::vector<Row> out;
        const ExecResult r = debugger_->Execute(sql);
        Row row;
        while (r.cursor && r.cursor->Fetch(row)) out.push_back(row);
        return out;
    };
    const size_t pct = type.find('%');
    if (pct != std::string::npos) {
        if (type.substr(pct) != "%ROWTYPE") return t;
        // A table's or view's row. A cursor's %ROWTYPE finds nothing here: still a record, its
        // fields unknown - better shown as one than dropped.
        t.kind = debug::Variable::Kind::Record;
        const auto parts = SplitDots(type.substr(0, pct));
        const std::string table = parts.back();
        const std::string where = parts.size() >= 2 ? "owner = " + Quote(parts[parts.size() - 2])
                                                     : "owner = (SELECT MIN(owner) KEEP (DENSE_RANK FIRST ORDER BY "
                                                       "CASE owner WHEN " + Quote(scope.owner) + " THEN 0 ELSE 1 END) "
                                                       "FROM all_tab_columns WHERE table_name = " + Quote(table) + ")";
        for (const Row& r : rows("SELECT column_name, data_type FROM all_tab_columns WHERE table_name = " + Quote(table) +
                                 " AND " + where + " ORDER BY column_id"))
            if (r.size() >= 2) t.fields.emplace_back(r[0].text, r[1].text);
        return t;
    }
    const auto parts = SplitDots(type);
    // A package's type: PKG.T, OWNER.PKG.T, or a bare T of the unit's own package.
    std::string owner = scope.owner, package, name = parts.back();
    if (parts.size() == 3) owner = parts[0], package = parts[1];
    if (parts.size() == 2) package = parts[0];
    if (parts.size() == 1) package = scope.package;
    if (!package.empty()) {
        const std::string at = " WHERE owner = " + Quote(owner) + " AND package_name = " + Quote(package) +
                               " AND type_name = " + Quote(name);
        const auto kind = rows("SELECT typecode FROM all_plsql_types" + at);
        if (!kind.empty() && !kind[0].empty()) {
            if (kind[0][0].text == "PL/SQL RECORD") {
                t.kind = debug::Variable::Kind::Record;
                for (const Row& r : rows("SELECT attr_name, attr_type_name, attr_type_package, attr_type_owner FROM "
                                         "all_plsql_type_attrs" + at + " ORDER BY attr_no"))
                    if (r.size() >= 4) t.fields.emplace_back(r[0].text, TypeTextOf(r[3].text, r[2].text, r[1].text));
            } else {
                for (const Row& r : rows("SELECT coll_type, elem_type_name, elem_type_package, elem_type_owner FROM "
                                         "all_plsql_coll_types" + at)) {
                    if (r.size() < 4) continue;
                    t.kind = debug::Variable::Kind::Collection;
                    t.indexBy = r[0].text == "PL/SQL INDEX TABLE";
                    t.element = TypeTextOf(r[3].text, r[2].text, r[1].text);
                }
            }
            return t;
        }
    }
    // A schema type: T, or OWNER.T.
    if (parts.size() > 2) return t;
    const std::string typeOwner = parts.size() == 2 ? parts[0] : "";
    const auto found = rows("SELECT owner, typecode FROM all_types WHERE type_name = " + Quote(name) +
                            (typeOwner.empty() ? "" : " AND owner = " + Quote(typeOwner)) +
                            " ORDER BY CASE owner WHEN " + Quote(scope.owner) + " THEN 0 ELSE 1 END, owner");
    if (found.empty() || found[0].size() < 2) return t;
    const std::string at = " WHERE owner = " + Quote(found[0][0].text) + " AND type_name = " + Quote(name);
    if (found[0][1].text == "OBJECT") {
        t.kind = debug::Variable::Kind::Record;
        for (const Row& r : rows("SELECT attr_name, attr_type_name, attr_type_owner FROM all_type_attrs" + at +
                                 " ORDER BY attr_no"))
            if (r.size() >= 3) t.fields.emplace_back(r[0].text, TypeTextOf(r[2].text, "", r[1].text));
    } else if (found[0][1].text == "COLLECTION") {
        for (const Row& r : rows("SELECT elem_type_name, elem_type_owner FROM all_coll_types" + at)) {
            if (r.size() < 2) continue;
            t.kind = debug::Variable::Kind::Collection;
            t.element = TypeTextOf(r[1].text, "", r[0].text);
        }
    }
    return t;
}

void OracleDebugger::Classify(debug::Variable& v, const TypeScope& scope, int frame) {
    using Kind = debug::Variable::Kind;
    const debug::TypeInfo t = Resolve(v.type, scope);
    if (t.kind == Kind::Record && (v.result == 3 || v.result == 0)) {
        v.kind = Kind::Record;
        v.result = 0;
        if (v.value.empty())
            v.value = t.fields.empty() ? "record" : "record, " + std::to_string(t.fields.size()) + " fields";
        if (t.fields.empty()) v.kind = Kind::Scalar;  // nothing to expand it into: a cursor's row
        return;
    }
    // 18: a collection GET_VALUE cannot read whole, whatever the scan made of its type; 40: one
    // that is NULL, not empty - shown as NULL, with nothing to expand.
    if (t.kind == Kind::Collection || v.result == 18 || v.result == 40) {
        v.kind = Kind::Collection;
        if (v.result == 40 || v.result == 32) return;
        int result = 0, total = 0;
        Indexes(v.name, frame, result, total);
        v.result = 0;
        if (result != 0) {
            // GET_INDEXES refuses a table indexed by strings (found on the test server: result 8).
            v.kind = Kind::Scalar;
            v.value = "string keys: watch an element by its key, " + v.name + "('key')";
        } else {
            v.value = total == 0 ? "empty" : std::to_string(total) + (total == 1 ? " element" : " elements");
            if (total == 0) v.kind = Kind::Scalar;
        }
    }
}

void OracleDebugger::Expand(const debug::Variable& v, const TypeScope& scope, int frame,
                            const std::set<std::string>& expanded, std::vector<debug::Variable>& out) {
    if (v.depth >= 6) return;
    const debug::TypeInfo t = Resolve(v.type, scope);
    std::vector<std::string> names, types;
    int total = 0;
    if (v.kind == debug::Variable::Kind::Record) {
        for (const auto& [field, type] : t.fields) {
            names.push_back(debug::FieldName(v.name, field));
            types.push_back(type);
        }
    } else {
        int result = 0;
        const auto indexes = Indexes(v.name, frame, result, total);
        // A type not found says nothing of how it is indexed: GET_INDEXES' 0 first means a
        // nested table or varray (it counts those from 0), anything else an associative array.
        const bool indexBy = t.kind == debug::Variable::Kind::Collection ? t.indexBy : !indexes.empty() && indexes[0] != 0;
        for (long long i : indexes) {
            names.push_back(debug::ElementName(v.name, i, indexBy));
            types.push_back(t.element);
        }
    }
    auto children = Values(names, frame);
    for (size_t i = 0; i < children.size(); ++i) {
        debug::Variable& c = children[i];
        c.type = types[i];
        c.depth = v.depth + 1;
        Classify(c, scope, frame);
        out.push_back(c);
        if (c.Expandable() && expanded.count(c.name)) Expand(c, scope, frame, expanded, out);
    }
    if (total > static_cast<int>(names.size())) {
        debug::Variable more;
        more.more = true;
        more.depth = v.depth + 1;
        more.value = std::to_string(total - static_cast<int>(names.size())) + " more not shown: watch one as " + v.name + "(n)";
        out.push_back(more);
    }
}

std::vector<debug::PackageValues> OracleDebugger::Packages() {
    std::vector<debug::PackageValues> out;
    for (const debug::Frame& f : Stack()) {
        if (f.unitType != "PACKAGE BODY" && f.unitType != "PACKAGE") continue;
        if (std::any_of(out.begin(), out.end(), [&](const debug::PackageValues& p) { return p.owner == f.owner && p.name == f.name; }))
            continue;
        debug::PackageValues p{f.owner, f.name, {}};
        for (const bool body : {false, true}) {
            debug::Frame unit = f;
            unit.unitType = body ? "PACKAGE BODY" : "PACKAGE";
            const auto names = debug::PackageVariables(SourceOf(unit));
            if (names.empty()) continue;
            const auto o = debugger_->RunBlock(debug::PackageValuesBlock(f.owner, f.name, body, names),
                                               static_cast<int>(names.size()));
            for (auto& v : debug::ParseValues(names, o))
                if (v.result != 3) p.values.push_back(std::move(v));
        }
        out.push_back(std::move(p));
    }
    return out;
}

int OracleDebugger::SetValue(int frame, const std::string& assignment) {
    const auto o = debugger_->RunBlock(debug::SetValueBlock(frame, assignment), 1);
    return o[0] ? std::atoi(o[0]->c_str()) : -1;
}

std::vector<std::string> OracleDebugger::Output() {
    std::vector<std::string> lines;
    // A buffer of thousands of lines comes in kOutputLines at a time; enough rounds for a
    // screenful of output, and the rest next stop.
    for (int round = 0; round < 20; ++round) {
        const auto o = debugger_->RunBlock(debug::OutputBlock(), 3);
        if (o[1] && !o[1]->empty()) throw DbError("Reading DBMS_OUTPUT: " + *o[1]);
        if (o[0])
            for (auto& l : debug::SplitLines(*o[0])) lines.push_back(std::move(l));
        if (!o[2] || std::atoi(o[2]->c_str()) < debug::kOutputLines) break;
    }
    return lines;
}

std::optional<bool> OracleDebugger::Condition(const std::wstring& condition, std::string& error) {
    try {
        const auto values = Values(debug::ConditionNames(condition), 0);
        const auto o = debugger_->RunBlock(debug::ConditionBlock(debug::SubstituteCondition(condition, values)), 1);
        // NULL - "x > 5" with x NULL - is not true, so it does not stop, as in PL/SQL's IF.
        return o[0] && *o[0] == "Y";
    } catch (const DbError& e) {
        error = e.what();
        return std::nullopt;
    }
}

std::vector<long long> OracleDebugger::Indexes(const std::string& name, int frame, int& result, int& total) {
    const auto o = debugger_->RunBlock(debug::IndexesBlock(name, frame), 2);
    total = o[1] ? std::atoi(o[1]->c_str()) : 0;
    return debug::ParseIndexes(o[0], result);
}

debug::Stop OracleDebugger::ContinueWith(debug::Step step, const std::map<int, debug::BreakpointOptions>& options,
                                         std::map<int, int>& hits, std::string& note) {
    // No cap on the rounds: a loop of a million passes takes a while (a round trip each, as
    // the condition has to be read where it stopped - DBMS_DEBUG has no conditions of its own),
    // and Stop's Interrupt ends it like any other run that will not stop by itself.
    for (;;) {
        const debug::Stop s = Continue(step);
        if (step != debug::Step::Run || s.Ended() || s.reason != "breakpoint") return s;
        const auto it = options.find(s.breakpoint);
        if (it == options.end() || !it->second.Any()) return s;
        if (!it->second.condition.empty()) {
            std::string error;
            const auto holds = Condition(it->second.condition, error);
            if (!holds) {
                note = "The breakpoint's condition could not be evaluated, so it stopped: " + error;
                return s;
            }
            if (!*holds) continue;
        }
        if (++hits[s.breakpoint] >= it->second.hitCount) return s;
    }
}

std::vector<std::string> OracleDebugger::FinalOutput() {
    if (!attached_ || running_ || !target_) return {};
    if (thread_.joinable()) thread_.join();
    // Under DEBUG_ON every PL/SQL call of the target's runs under the debugger and waits at its
    // first line for it (why DEBUG_OFF hung, issue #49). So the read is run that way on
    // purpose: the target calls GET_LINES on a thread, the debugger, still attached, picks it
    // up with SYNCHRONIZE and runs it to the end, and the lines come back from the target's
    // own call. Its buffer is the only place they are; closing the session loses them.
    std::vector<std::optional<std::string>> outs;
    running_ = true;
    std::thread reader([this, &outs] {
        try {
            outs = target_->RunBlock(debug::FinalOutputBlock(), debug::kFinalOutputs);
        } catch (const std::exception&) {
        }
        running_ = false;
    });
    try {
        debug::Stop s = Wait(debug::SynchronizeBlock());
        for (int i = 0; i < 10 && !s.Ended() && running_; ++i) s = Wait(debug::ContinueBlock(debug::Step::Run, false));
    } catch (const DbError&) {
        target_->Cancel();  // the read is not worth a hang
    }
    reader.join();
    std::vector<std::string> lines;
    for (const auto& o : outs)
        if (o)
            for (auto& l : debug::SplitLines(*o)) lines.push_back(std::move(l));
    return lines;
}

void OracleDebugger::Finish(bool commit) {
    if (running_ && attached_) {
        try {
            Continue(debug::Step::Abort, false);
        } catch (const DbError&) {
            // Aborting a target that ended in the meantime fails; it has ended either way.
        }
    }
    if (running_) target_->Cancel();  // last resort: a target the debugger cannot reach
    if (thread_.joinable()) thread_.join();
    if (attached_) {
        attached_ = false;
        try {
            debugger_->RunBlock(debug::DetachBlock(), 0);
        } catch (const DbError&) {
        }
    }
    if (!target_) return;  // finished already
    // Commit and rollback are OCI calls, not PL/SQL, so they run while debugging is still on.
    // DEBUG_OFF does not: under DEBUG_ON every PL/SQL call of the target's runs under the
    // debugger, "begin dbms_debug.debug_off; end;" included, and with the debugger detached it
    // waits at its first line for good (found on the test server, issue #49). Closing the target session
    // ends its debugging instead, which is why one OracleDebugger is good for one run.
    if (commit)
        target_->Commit();
    else
        target_->Rollback();
    target_.reset();
}

void OracleDebugger::Interrupt() {
    if (running_ && target_) target_->Cancel();
}

std::string OracleDebugger::TargetError() const {
    std::lock_guard lock(mutex_);
    return targetError_;
}

}  // namespace sqc
