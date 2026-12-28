#include "Server.h"

#include <algorithm>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <optional>
#include <stdexcept>
#include <thread>

#include "Code.h"
#include "Completion.h"
#include "Engines.h"
#include "Format.h"
#include "ProfileStore.h"
#include "Session.h"
#include "Sql.h"
#include "Text.h"
#include "Variables.h"

namespace sqc::server {

using json::Value;

namespace {

// --- Names on the wire ---------------------------------------------------------------------
// Words, not the enums' numbers: those are the profile store's, and a message should be
// readable in the extension's log.

constexpr const char* kEngines[] = {"mysql", "sqlite", "oracle", "sqlserver"};
constexpr const char* kEnvironments[] = {"none", "development", "test", "production"};
constexpr const char* kSsl[] = {"disabled", "preferred", "required"};
constexpr const char* kSshAuth[] = {"agent", "key", "password"};
constexpr const char* kObjectTypes[] = {"table", "view", "procedure", "function", "trigger", "index", "package", "sequence", "type", "event"};
static_assert(std::size(kObjectTypes) == kObjectTypeCount);
constexpr const char* kBindTypes[] = {"text", "number", "date", "null"};

template <typename E, size_t N>
E FromName(const char* const (&names)[N], const Value& v, E fallback, const char* what) {
    if (v.IsNull()) return fallback;
    for (size_t i = 0; i < N; ++i)
        if (v.AsString() == names[i]) return static_cast<E>(i);
    throw std::invalid_argument(std::string("Unknown ") + what + ": " + v.AsString());
}

template <typename E, size_t N>
const char* ToName(const char* const (&names)[N], E e) {
    const size_t i = static_cast<size_t>(e);
    return i < N ? names[i] : names[0];
}

std::wstring WideAt(const Value& v, const char* key) { return Widen(v.Get(key).AsString()); }

Value ObjectToJson(const ObjectInfo& o) {
    Value v = Value::MakeObject();
    v["schema"] = o.schema;
    v["name"] = o.name;
    v["type"] = ToName(kObjectTypes, o.type);
    if (!o.detail.empty()) v["detail"] = o.detail;
    return v;
}

ObjectInfo ObjectFromJson(const Value& v) {
    if (!v.IsObject() || v.Get("name").AsString().empty()) throw std::invalid_argument("An object with a name is needed.");
    ObjectInfo o;
    o.schema = v.Get("schema").AsString();
    o.name = v.Get("name").AsString();
    o.type = FromName(kObjectTypes, v.Get("type"), ObjectType::Table, "object type");
    o.detail = v.Get("detail").AsString();
    return o;
}

// The text completion inserts for a name, when it is not the name itself: quoted where it must
// be, and Oracle's folded names in lower case for someone typing in lower case. Both forms are
// sent with the name, so the editor needs no round trip per keystroke.
void AddInsertText(Value& v, const std::string& name, Dialect d) {
    const std::wstring wide = Widen(name);
    const std::string plain = Narrow(complete::InsertText(wide, L"", d, false));
    const std::string lower = Narrow(complete::InsertText(wide, L"a", d, false));
    if (plain != name) v["insert"] = plain;
    if (lower != plain) v["insertLower"] = lower;
}

Value CellToJson(const Cell& c) {
    if (c.null) return Value();
    if (!c.truncated) return Value(c.text);
    // Only the start of a large value: marked, so a grid can't pass it off as the whole.
    Value v = Value::MakeObject();
    v["text"] = c.text;
    v["size"] = static_cast<uint64_t>(c.size);
    return v;
}

Value Strings(const std::vector<std::string>& in) {
    Value v = Value::MakeArray();
    for (const auto& s : in) v.Push(s);
    return v;
}

std::string Preview(std::wstring_view statement) {
    std::wstring s(TrimView(statement));
    for (wchar_t& c : s)
        if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
    if (s.size() > 200) s = s.substr(0, 200) + L"\u2026";
    return Narrow(s);
}

// Offsets on the wire are UTF-16 indices, which is what both JavaScript strings and this
// platform's wchar_t hold, so they need no translating.
uint32_t OffsetAt(const Value& params, const char* key, const std::wstring& text) {
    const int64_t n = params.Get(key).AsInt();
    return static_cast<uint32_t>(std::clamp<int64_t>(n, 0, static_cast<int64_t>(text.size())));
}

Dialect DialectAt(const Value& params) {
    return DialectOf(FromName(kEngines, params.Get("engine"), EngineKind::MySql, "engine"));
}

const char* KindName(complete::Kind k) {
    switch (k) {
        case complete::Kind::Keyword: return "keyword";
        case complete::Kind::Object: return "object";
        case complete::Kind::Column: return "column";
        case complete::Kind::Member: return "member";
        case complete::Kind::None: break;
    }
    return "none";
}

Value TableToJson(const complete::TableRef& t) {
    Value v = Value::MakeObject();
    v["schema"] = Narrow(t.schema);
    v["name"] = Narrow(t.name);
    v["alias"] = Narrow(t.alias);
    return v;
}

Value Analyze(const Value& params) {
    const std::wstring text = WideAt(params, "text");
    const Dialect d = DialectAt(params);
    const uint32_t caret = OffsetAt(params, "caret", text);
    // The statement around the caret only, as the desktop editor does: another statement's
    // tables are not this one's.
    uint32_t b = 0, e = static_cast<uint32_t>(text.size());
    if (!StatementAtCaret(text, d, caret, b, e) || caret < b || caret > e) {
        b = 0;
        e = static_cast<uint32_t>(text.size());
    }
    const complete::Context c = complete::Analyze(std::wstring_view(text).substr(b, e - b), caret - b, d);
    Value v = Value::MakeObject();
    v["kind"] = KindName(c.kind);
    v["wordBegin"] = static_cast<uint64_t>(b + c.wordBegin);
    v["prefix"] = Narrow(c.prefix);
    v["qualifier"] = Narrow(c.qualifier);
    v["outer"] = Narrow(c.outer);
    Value tables = Value::MakeArray();
    for (const auto& t : c.tables) tables.Push(TableToJson(t));
    v["tables"] = std::move(tables);
    if (c.kind == complete::Kind::Member && c.outer.empty())
        if (const auto* t = complete::Resolve(c.tables, c.qualifier)) v["resolved"] = TableToJson(*t);
    return v;
}

Value Format(const Value& params) {
    FormatOptions o;
    constexpr const char* cases[] = {"upper", "lower", "keep"};
    o.keywords = FromName(cases, params.Get("keywords"), FormatOptions::Case::Upper, "keyword case");
    if (params.Get("indent").IsNumber()) o.indent = static_cast<int>(std::clamp<int64_t>(params.Get("indent").AsInt(), 1, 16));
    o.commaFirst = params.Get("commaFirst").AsBool();
    const FormatResult r = FormatSql(WideAt(params, "text"), DialectAt(params), o);
    Value v = Value::MakeObject();
    v["text"] = Narrow(r.text);
    v["ok"] = r.ok;
    return v;
}

Value Keywords() {
    Value v = Value::MakeObject();
    Value k = Value::MakeArray(), f = Value::MakeArray();
    for (auto w : KeywordList()) k.Push(Narrow(w));
    for (auto w : FunctionList()) f.Push(Narrow(w));
    v["keywords"] = std::move(k);
    v["functions"] = std::move(f);
    return v;
}

}  // namespace

bool AsksOnProduction(std::wstring_view statement) {
    switch (Classify(statement)) {
        case StatementKind::Query:
        case StatementKind::Transaction:
        case StatementKind::Session: return false;
        default: return true;
    }
}

ConnectionProfile ProfileFromJson(const Value& v) {
    if (!v.IsObject()) throw std::invalid_argument("A connection profile is needed.");
    ConnectionProfile p;
    p.id = WideAt(v, "id");
    p.name = WideAt(v, "name");
    p.engine = FromName(kEngines, v.Get("engine"), EngineKind::MySql, "engine");
    p.environment = FromName(kEnvironments, v.Get("environment"), Environment::None, "environment");
    p.host = WideAt(v, "host");
    p.port = v.Get("port").IsNumber() ? static_cast<int>(v.Get("port").AsInt()) : DefaultPort(p.engine);
    p.user = WideAt(v, "user");
    p.password = WideAt(v, "password");
    p.schema = WideAt(v, "schema");
    p.ssl = FromName(kSsl, v.Get("ssl"), SslMode::Preferred, "TLS mode");
    p.service = WideAt(v, "service");
    p.file = WideAt(v, "file");
    p.createIfMissing = v.Get("createIfMissing").AsBool();
    if (const Value& s = v.Get("ssh"); s.IsObject()) {
        p.ssh.host = WideAt(s, "host");
        if (s.Get("port").IsNumber()) p.ssh.port = static_cast<int>(s.Get("port").AsInt());
        p.ssh.user = WideAt(s, "user");
        p.ssh.auth = FromName(kSshAuth, s.Get("auth"), SshAuth::Agent, "SSH sign-in");
        p.ssh.keyFile = WideAt(s, "keyFile");
        p.ssh.secret = WideAt(s, "secret");
    }
    return p;
}

Value ProfileToJson(const ConnectionProfile& p) {
    Value v = Value::MakeObject();
    v["id"] = Narrow(p.id);
    v["name"] = Narrow(p.name);
    v["engine"] = ToName(kEngines, p.engine);
    v["environment"] = ToName(kEnvironments, p.environment);
    v["host"] = Narrow(p.host);
    v["port"] = p.port;
    v["user"] = Narrow(p.user);
    v["password"] = Narrow(p.password);
    v["schema"] = Narrow(p.schema);
    v["ssl"] = ToName(kSsl, p.ssl);
    v["service"] = Narrow(p.service);
    v["file"] = Narrow(p.file);
    v["createIfMissing"] = p.createIfMissing;
    v["savePassword"] = p.savePassword;
    if (p.ssh.On()) {
        Value s = Value::MakeObject();
        s["host"] = Narrow(p.ssh.host);
        s["port"] = p.ssh.port;
        s["user"] = Narrow(p.ssh.user);
        s["auth"] = ToName(kSshAuth, p.ssh.auth);
        s["keyFile"] = Narrow(p.ssh.keyFile);
        s["secret"] = Narrow(p.ssh.secret);
        v["ssh"] = std::move(s);
    }
    return v;
}

// --- A live session ------------------------------------------------------------------------

struct Server::Live {
    std::string id;
    ConnectionProfile profile;

    // Held while events are taken AND sent, and while a run is started and answered. Both of
    // the session's workers can drain: without it one could take [a, b], the other send c
    // first, and rows would arrive out of order. And a run's first events must not overtake
    // the reply that tells the client the run's number.
    std::mutex drain;

    // Requests waiting for an answer. Session's metadata events do not say which call they
    // answer (a MetadataFailed not even which kind), but its metadata worker is one thread
    // with a queue and every call used here emits exactly one event, so they answer in order.
    // The lock is held across queueing the call, to keep the two orders the same.
    struct Waiting {
        Value id;
        std::function<Value(const SessionEvent&)> answer;
    };
    std::mutex waitingLock;
    std::deque<Waiting> metadata;
    std::deque<Value> transaction;  // Commit, Rollback, SetAutocommit: one event each, in order
    Value connect;                  // the connect request, until it is answered

    // Last, so it is destroyed first: its threads use everything above.
    std::unique_ptr<Session> session;

    void Ask(const Value& request, std::function<Value(const SessionEvent&)> answer, const std::function<void(Session&)>& call) {
        std::lock_guard l(waitingLock);
        metadata.push_back({request, std::move(answer)});
        call(*session);
    }
};

struct Server::Closing {
    std::mutex lock;
    std::condition_variable done;
    int count = 0;
};

Server::Server(Send send) : send_(std::move(send)), closing_(std::make_shared<Closing>()) {}

Server::~Server() {
    std::vector<std::string> ids;
    {
        std::lock_guard l(sessionsLock_);
        for (const auto& [id, live] : sessions_) ids.push_back(id);
    }
    for (const auto& id : ids) Close(id);
    std::unique_lock l(closing_->lock);
    closing_->done.wait_for(l, std::chrono::seconds(5), [&] { return closing_->count == 0; });
    // One still closing after that uses this object from its drain; main.cpp ends the process
    // straight after, without running destructors, so nothing gets to touch it.
}

void Server::Write(const Value& message) {
    const std::string line = json::Dump(message);
    std::lock_guard l(sendLock_);
    send_(line);
}

void Server::Reply(const Value& id, Value result) {
    if (id.IsNull()) return;
    Value m = Value::MakeObject();
    m["jsonrpc"] = "2.0";
    m["id"] = id;
    m["result"] = std::move(result);
    Write(m);
}

void Server::Fail(const Value& id, int code, const std::string& message) {
    Value m = Value::MakeObject();
    m["jsonrpc"] = "2.0";
    m["id"] = id;
    Value e = Value::MakeObject();
    e["code"] = code;
    e["message"] = message;
    m["error"] = std::move(e);
    Write(m);
}

void Server::Notify(const char* method, Value params) {
    Value m = Value::MakeObject();
    m["jsonrpc"] = "2.0";
    m["method"] = method;
    m["params"] = std::move(params);
    Write(m);
}

void Server::Handle(const std::string& line) {
    Value message;
    try {
        message = json::Parse(line);
    } catch (const std::exception& e) {
        Fail(Value(), kParseError, e.what());
        return;
    }
    const Value id = message.Get("id");
    const std::string method = message.Get("method").AsString();
    if (method.empty()) {
        Fail(id, kInvalidRequest, "Not a request.");
        return;
    }
    try {
        bool deferred = false;  // answered later, by a session's event
        Value result = Dispatch(method, message.Get("params"), id, deferred);
        if (!deferred) Reply(id, std::move(result));
    } catch (const std::invalid_argument& e) {
        Fail(id, kInvalidParams, e.what());
    } catch (const std::out_of_range&) {
        Fail(id, kUnknownMethod, "Unknown method: " + method);
    } catch (const std::exception& e) {
        Fail(id, kFailed, e.what());
    }
}

std::shared_ptr<Server::Live> Server::Find(const Value& params) {
    std::lock_guard l(sessionsLock_);
    const auto it = sessions_.find(params.Get("session").AsString());
    if (it == sessions_.end()) throw std::runtime_error("This connection is closed.");
    return it->second;
}

Value Server::Dispatch(const std::string& method, const Value& params, const Value& id, bool& deferred) {
    // --- No connection needed
    if (method == "initialize") {
        Value v = Value::MakeObject();
        v["protocol"] = kProtocol;
        return v;
    }
    if (method == "language/keywords") return Keywords();
    if (method == "language/analyze") return Analyze(params);
    if (method == "language/format") return Format(params);
    if (method == "desktop/profiles") {
        // The desktop app's saved connections, for the extension's import. Its everyday key by
        // name: SettingsKey() is this process's own (main.cpp), not the app's. Load may finish
        // the app's own upgrade of profiles older than instances (issue #23), exactly as the
        // app would at its next start; nothing else is written.
        Value v = Value::MakeArray();
        for (const auto& p : ProfileStore(L"Software\\HarborfellSQL").Load()) v.Push(ProfileToJson(p));
        return v;
    }
    if (method == "connection/test") {
        // Off this thread: it blocks for as long as the server takes to answer.
        const ConnectionProfile p = ProfileFromJson(params.Get("profile"));
        deferred = true;
        {
            std::lock_guard l(closing_->lock);
            ++closing_->count;
        }
        std::thread([this, p, id, closing = closing_] {
            const TestResult r = TestConnection(p);
            Value v = Value::MakeObject();
            v["ok"] = r.ok;
            v["message"] = Narrow(r.message);
            Reply(id, std::move(v));
            std::lock_guard l(closing->lock);
            --closing->count;
            closing->done.notify_all();
        }).detach();
        return {};
    }
    if (method == "connection/open") {
        deferred = true;
        Connect(params, id);
        return {};
    }
    if (method == "connection/close") {
        Close(params.Get("session").AsString());
        return Value::MakeObject();
    }

    // --- On an open connection
    static const char* const known[] = {"run", "cancel", "commit", "rollback", "setAutocommit", "catalog/schemas",
                                        "catalog/databases", "catalog/useDatabase", "catalog/objects", "catalog/columns",
                                        "catalog/members", "catalog/ddl", "catalog/topRows"};
    if (std::none_of(std::begin(known), std::end(known), [&](const char* k) { return method == k; })) throw std::out_of_range(method);

    const std::shared_ptr<Live> held = Find(params);
    Live& live = *held;
    const Dialect dialect = DialectOf(live.profile.engine);

    if (method == "run") return Run(live, params, id, deferred);
    if (method == "cancel") {
        live.session->Cancel();
        return Value::MakeObject();
    }
    if (method == "commit" || method == "rollback" || method == "setAutocommit") {
        // Session would queue it behind the statement running now; a Commit pressed then most
        // likely means "commit what I see", not "whatever that ends up doing".
        if (live.session->Busy()) throw std::runtime_error("A statement is still running on this connection.");
        deferred = true;
        std::lock_guard l(live.waitingLock);
        live.transaction.push_back(id);
        if (method == "commit") live.session->Commit();
        else if (method == "rollback") live.session->Rollback();
        else live.session->SetAutocommit(params.Get("on").AsBool());
        return {};
    }
    if (method == "catalog/topRows") {
        const ObjectInfo o = ObjectFromJson(params.Get("object"));
        std::wstring name = QuoteIdentifier(Widen(o.name), dialect);
        if (!o.schema.empty()) name = QuoteIdentifier(Widen(o.schema), dialect) + L"." + name;
        const int rows = params.Get("rows").IsNumber() ? static_cast<int>(std::clamp<int64_t>(params.Get("rows").AsInt(), 1, 1000000)) : 100;
        Value v = Value::MakeObject();
        v["sql"] = Narrow(TopRowsQuery(name, rows, dialect));
        return v;
    }

    deferred = true;
    if (method == "catalog/schemas") {
        live.Ask(id, [](const SessionEvent& e) { return Strings(e.names); }, [](Session& s) { s.LoadSchemas(); });
    } else if (method == "catalog/databases" || method == "catalog/useDatabase") {
        const std::string database = params.Get("database").AsString();
        if (method == "catalog/useDatabase" && database.empty()) throw std::invalid_argument("Which database?");
        live.Ask(id,
                 [](const SessionEvent& e) {
                     Value v = Value::MakeObject();
                     v["names"] = Strings(e.names);
                     v["current"] = e.database;
                     return v;
                 },
                 [&](Session& s) { method == "catalog/databases" ? s.LoadDatabases() : s.UseDatabase(database); });
    } else if (method == "catalog/objects") {
        const std::string schema = params.Get("schema").AsString();
        live.Ask(id,
                 [dialect](const SessionEvent& e) {
                     Value v = Value::MakeArray();
                     for (const auto& o : e.objects) {
                         Value j = ObjectToJson(o);
                         AddInsertText(j, o.name, dialect);
                         v.Push(std::move(j));
                     }
                     return v;
                 },
                 [&](Session& s) { s.LoadObjects(schema); });
    } else if (method == "catalog/columns") {
        const ObjectInfo o = ObjectFromJson(params.Get("object"));
        live.Ask(id,
                 [dialect](const SessionEvent& e) {
                     Value v = Value::MakeArray();
                     for (const auto& c : e.tableColumns) {
                         Value j = Value::MakeObject();
                         j["name"] = c.name;
                         j["type"] = c.type;
                         j["nullable"] = c.nullable;
                         if (!c.key.empty()) j["key"] = c.key;
                         if (!c.comment.empty()) j["comment"] = c.comment;
                         AddInsertText(j, c.name, dialect);
                         v.Push(std::move(j));
                     }
                     return v;
                 },
                 [&](Session& s) { s.LoadColumns(o); });
    } else if (method == "catalog/members") {
        const ObjectInfo o = ObjectFromJson(params.Get("object"));
        live.Ask(id,
                 [dialect](const SessionEvent& e) {
                     Value v = Value::MakeArray();
                     for (const auto& m : e.members) {
                         if (m.name.empty()) continue;  // Specification and Body: reached through catalog/ddl
                         Value j = Value::MakeObject();
                         j["name"] = m.name;
                         j["detail"] = m.detail;
                         AddInsertText(j, m.name, dialect);
                         v.Push(std::move(j));
                     }
                     return v;
                 },
                 [&](Session& s) { s.LoadMembers(o); });
    } else {  // catalog/ddl
        const ObjectInfo o = ObjectFromJson(params.Get("object"));
        const bool body = params.Get("body").AsBool();
        // Code as it was written, the rest as the server describes it.
        const bool code = code::IsCode(o.type);
        live.Ask(id, [](const SessionEvent& e) { return Value(e.ddl); },
                 [&](Session& s) { code ? s.LoadSource(0, o, body) : s.LoadTableDetails(o); });
    }
    return {};
}

void Server::Connect(const Value& params, const Value& id) {
    auto live = std::make_shared<Live>();
    live->id = std::to_string(next_++);
    live->profile = ProfileFromJson(params.Get("profile"));
    live->connect = id;
    Live* raw = live.get();  // the session is Live's own, and gone before it: never a dangling one
    live->session = std::make_unique<Session>(live->profile, [this, raw] { Drain(*raw); });
    {
        std::lock_guard l(sessionsLock_);
        sessions_[live->id] = live;
    }
    live->session->Connect(params.Get("autocommit").AsBool());
}

void Server::Close(const std::string& session) {
    std::shared_ptr<Live> live;
    {
        std::lock_guard l(sessionsLock_);
        const auto it = sessions_.find(session);
        if (it == sessions_.end()) return;
        live = std::move(it->second);
        sessions_.erase(it);
        std::lock_guard c(closing_->lock);
        ++closing_->count;
    }
    // On a thread of its own. ~Session joins its workers, and one of them may be sitting in a
    // connect that takes a minute to time out - or may be the thread that called this (a
    // failed connect, from Drain), which can't join itself.
    std::thread([live = std::move(live), closing = closing_]() mutable {
        live->session.reset();
        live.reset();
        std::lock_guard l(closing->lock);
        --closing->count;
        closing->done.notify_all();
    }).detach();
}

Value Server::Run(Live& live, const Value& params, const Value& id, bool& deferred) {
    const std::wstring text = WideAt(params, "text");
    const Dialect d = DialectOf(live.profile.engine);
    std::vector<std::wstring> given;
    if (params.Get("caret").IsNumber()) {
        uint32_t b = 0, e = 0;
        if (StatementAtCaret(text, d, OffsetAt(params, "caret", text), b, e)) given.push_back(text.substr(b, e - b));
    } else {
        for (const auto& s : SplitStatements(text, d)) given.push_back(text.substr(s.begin, s.end - s.begin));
    }
    if (given.empty()) throw std::runtime_error("There is no statement to run here.");
    if (live.session->Busy()) throw std::runtime_error("A statement is still running on this connection.");

    // Variables (issue #87): their values are asked for once, all together, and come back with
    // the same request sent again.
    const vars::Scan scan = vars::Find(given, d);
    if (scan.definesOnly) throw std::runtime_error("Nothing to run: SET DEFINE applies to the statements after it in a script.");
    const Value& values = params.Get("variables");
    Value missing = Value::MakeArray();
    std::map<std::wstring, std::wstring> substitutions;
    for (const auto& v : scan.variables) {
        const Value& value = values.Get(Narrow(v.key));
        if (!value.IsObject()) {
            Value m = Value::MakeObject();
            m["key"] = Narrow(v.key);
            m["name"] = Narrow(v.name);
            m["bind"] = v.bind;
            missing.Push(std::move(m));
        } else if (!v.bind) {
            substitutions[v.key] = WideAt(value, "text");
        }
    }
    Value reply = Value::MakeObject();
    if (missing.Size()) {
        reply["needsVariables"] = std::move(missing);
        return reply;
    }

    std::vector<std::wstring> statements;
    RunOptions options;
    for (const auto& s : scan.statements) {
        statements.push_back(vars::Substitute(s, d, substitutions));
        std::vector<BindValue> binds;
        for (const auto& b : s.binds) {
            const Value& value = values.Get(Narrow(b.key));
            BindValue bind;
            bind.name = Narrow(b.driverName);
            bind.type = FromName(kBindTypes, value.Get("type"), BindValue::Type::Text, "variable type");
            const std::wstring raw = WideAt(value, "text");
            if (const std::wstring why = vars::CheckValue(bind.type, raw); !why.empty())
                throw std::runtime_error(Narrow(b.key + L": " + why));
            // A number or date without the blanks around it, which the drivers refuse.
            bind.text = Narrow(bind.type == BindValue::Type::Text ? raw : std::wstring(TrimView(raw)));
            binds.push_back(std::move(bind));
        }
        options.binds.push_back(std::move(binds));
    }

    // Production (issue #9). After substitution: "&verb FROM t" is judged by what will run.
    if (live.profile.environment == Environment::Production && !params.Get("confirmed").AsBool()) {
        int count = 0;
        std::string first;
        for (const auto& s : statements)
            if (AsksOnProduction(s) && count++ == 0) first = Preview(s);
        if (count) {
            Value c = Value::MakeObject();
            c["first"] = first;
            c["count"] = count;
            reply["needsConfirmation"] = std::move(c);
            return reply;
        }
    }

    if (params.Get("fetchLimit").IsNumber())
        options.fetchLimit = static_cast<size_t>(std::clamp<int64_t>(params.Get("fetchLimit").AsInt(), 1, 1000000));
    if (params.Get("stopOnError").IsBool()) options.stopOnError = params.Get("stopOnError").AsBool();
    options.serverOutput = true;
    std::vector<std::string> utf8;
    for (const auto& s : statements) utf8.push_back(Narrow(s));
    reply["statements"] = Strings(utf8);

    deferred = true;
    std::lock_guard l(live.drain);  // see Live::drain: the reply goes before the run's events
    reply["run"] = live.session->Run(std::move(utf8), std::move(options));
    Reply(id, std::move(reply));
    return {};
}

void Server::Drain(Live& live) {
    using T = SessionEvent::Type;
    std::lock_guard drain(live.drain);
    for (const SessionEvent& e : live.session->TakeEvents()) {
        Value p = Value::MakeObject();
        p["session"] = live.id;
        auto run = [&](const char* what) {
            p["run"] = e.run;
            p["event"] = what;
            if (e.statement >= 0) p["statement"] = e.statement;
        };
        switch (e.type) {
            case T::Connected:
                p["version"] = e.message;
                p["schema"] = e.schema;
                p["database"] = e.database;
                Reply(live.connect, std::move(p));
                break;
            case T::ConnectFailed:
                Fail(live.connect, kFailed, e.message);
                Close(live.id);
                break;
            case T::StatementStarted:
                run("statementStarted");
                Notify("run/event", std::move(p));
                break;
            case T::ResultStarted: {
                run("resultStarted");
                Value columns = Value::MakeArray();
                for (const auto& c : e.columns) {
                    Value j = Value::MakeObject();
                    j["name"] = c.name;
                    j["type"] = c.type;
                    j["numeric"] = c.numeric;
                    columns.Push(std::move(j));
                }
                p["columns"] = std::move(columns);
                Notify("run/event", std::move(p));
                break;
            }
            case T::Rows: {
                run("rows");
                Value rows = Value::MakeArray();
                for (const auto& r : e.rows) {
                    Value row = Value::MakeArray();
                    for (const auto& c : r) row.Push(CellToJson(c));
                    rows.Push(std::move(row));
                }
                p["rows"] = std::move(rows);
                Notify("run/event", std::move(p));
                break;
            }
            case T::ResultFinished:
                run("resultFinished");
                p["count"] = e.count;
                p["limited"] = e.limited;
                Notify("run/event", std::move(p));
                break;
            case T::StatementFinished:
                run("statementFinished");
                p["error"] = e.error;
                p["message"] = e.message;
                p["affected"] = e.affected;
                p["elapsed"] = e.elapsed;
                if (!e.output.empty()) p["output"] = Strings(e.output);
                if (e.outputCut) p["outputCut"] = true;
                Notify("run/event", std::move(p));
                break;
            case T::RunFinished:
                run("runFinished");
                p["cancelled"] = e.cancelled;
                p["pendingChanges"] = e.pendingChanges;
                p["locksOnly"] = e.locksOnly;
                p["schema"] = e.schema;
                p["database"] = e.database;
                Notify("run/event", std::move(p));
                break;
            case T::TransactionEnded: {
                Value id;
                {
                    std::lock_guard l(live.waitingLock);
                    if (live.transaction.empty()) break;
                    id = std::move(live.transaction.front());
                    live.transaction.pop_front();
                }
                if (e.error) {
                    Fail(id, kFailed, e.message);
                    break;
                }
                p["message"] = e.message;
                p["pendingChanges"] = e.pendingChanges;
                p["locksOnly"] = e.locksOnly;
                Reply(id, std::move(p));
                break;
            }
            case T::Schemas:
            case T::Databases:
            case T::Objects:
            case T::Columns:
            case T::Members:
            case T::TableDetails:
            case T::SourceLoaded:
            case T::MetadataFailed: {
                Live::Waiting w;
                {
                    std::lock_guard l(live.waitingLock);
                    if (live.metadata.empty()) break;
                    w = std::move(live.metadata.front());
                    live.metadata.pop_front();
                }
                if (e.error) Fail(w.id, kFailed, e.message);
                else Reply(w.id, w.answer(e));
                break;
            }
            default: break;  // events of calls this server never makes
        }
    }
}

}  // namespace sqc::server
