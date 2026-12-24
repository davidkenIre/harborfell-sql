#include "Engine.h"

#include "Text.h"

namespace sqc {

const wchar_t* EngineName(EngineKind kind) {
    switch (kind) {
        case EngineKind::MySql: return L"MySQL";
        case EngineKind::Sqlite: return L"SQLite";
        case EngineKind::Oracle: return L"Oracle";
        case EngineKind::SqlServer: return L"SQL Server";
    }
    return L"Database";
}

const wchar_t* ObjectTypeName(ObjectType type) {
    switch (type) {
        case ObjectType::Table: return L"Table";
        case ObjectType::View: return L"View";
        case ObjectType::Procedure: return L"Procedure";
        case ObjectType::Function: return L"Function";
        case ObjectType::Trigger: return L"Trigger";
        case ObjectType::Index: return L"Index";
        case ObjectType::Package: return L"Package";
        case ObjectType::Sequence: return L"Sequence";
        case ObjectType::Type: return L"Type";
        case ObjectType::Event: return L"Event";
    }
    return L"Object";
}

const wchar_t* ObjectTypePlural(ObjectType type) {
    switch (type) {
        case ObjectType::Table: return L"Tables";
        case ObjectType::View: return L"Views";
        case ObjectType::Procedure: return L"Procedures";
        case ObjectType::Function: return L"Functions";
        case ObjectType::Trigger: return L"Triggers";
        case ObjectType::Index: return L"Indexes";
        case ObjectType::Package: return L"Packages";
        case ObjectType::Sequence: return L"Sequences";
        case ObjectType::Type: return L"Types";
        case ObjectType::Event: return L"Events";
    }
    return L"Objects";
}

const wchar_t* DetailTabName(DetailTab tab) {
    switch (tab) {
        case DetailTab::Columns: return L"Columns";
        case DetailTab::Data: return L"Data";
        case DetailTab::Indexes: return L"Indexes";
        case DetailTab::Constraints: return L"Constraints";
        case DetailTab::Referential: return L"Referential";
        case DetailTab::Triggers: return L"Triggers";
        case DetailTab::Partitions: return L"Partitions";
        case DetailTab::Statistics: return L"Stats / size";
        case DetailTab::Grants: return L"Grants";
        case DetailTab::Synonyms: return L"Synonyms";
        case DetailTab::Uses: return L"Uses";
        case DetailTab::UsedBy: return L"Used by";
        case DetailTab::Auditing: return L"Auditing";
        case DetailTab::Arguments: return L"Arguments";
        case DetailTab::Attributes: return L"Attributes";
        case DetailTab::Methods: return L"Methods";
        case DetailTab::Errors: return L"Errors";
        case DetailTab::Properties: return L"Properties";
        case DetailTab::Source: return L"Source";
        case DetailTab::Body: return L"Body";
        case DetailTab::Ddl: return L"DDL";
    }
    return L"";
}

std::vector<DetailTab> DetailTabsFor(EngineKind engine, ObjectType type) {
    using T = DetailTab;
    // The order is the order of use: what people look at most comes first, the script last
    // (a code object's script is its content, so it comes first there). Each engine lists
    // only what its catalog can answer - MySQL has no synonyms or dependency catalog of
    // record, SQLite has no grants, partitions or stored code beyond triggers.
    switch (engine) {
        case EngineKind::Oracle:
            switch (type) {
                case ObjectType::Table:
                    return {T::Columns, T::Data, T::Indexes, T::Constraints, T::Referential, T::Triggers, T::Partitions,
                            T::Statistics, T::Grants, T::Synonyms, T::UsedBy, T::Auditing, T::Ddl};
                case ObjectType::View:
                    return {T::Columns, T::Data, T::Triggers, T::Uses, T::UsedBy, T::Grants, T::Synonyms, T::Errors,
                            T::Properties, T::Ddl};
                case ObjectType::Procedure:
                case ObjectType::Function:
                    return {T::Source, T::Arguments, T::Errors, T::Uses, T::UsedBy, T::Grants, T::Synonyms, T::Properties};
                case ObjectType::Package:
                    return {T::Source, T::Body, T::Arguments, T::Errors, T::Uses, T::UsedBy, T::Grants, T::Synonyms,
                            T::Properties};
                case ObjectType::Type:
                    return {T::Source, T::Body, T::Attributes, T::Methods, T::Errors, T::Uses, T::UsedBy, T::Grants,
                            T::Synonyms, T::Properties};
                case ObjectType::Trigger: return {T::Source, T::Properties, T::Uses, T::Errors};
                case ObjectType::Index: return {T::Columns, T::Statistics, T::Partitions, T::Ddl};
                case ObjectType::Sequence: return {T::Properties, T::Grants, T::Synonyms, T::UsedBy, T::Ddl};
                case ObjectType::Event: break;
            }
            break;
        case EngineKind::SqlServer:
            // Issue #115, first stage: what the engine answers from its own calls. The catalog
            // tabs (constraints, referential, grants, dependencies) come with the object
            // browser's stage.
            switch (type) {
                case ObjectType::Table: return {T::Columns, T::Data, T::Indexes, T::Ddl};
                case ObjectType::View: return {T::Columns, T::Data, T::Ddl};
                case ObjectType::Procedure:
                case ObjectType::Function:
                case ObjectType::Trigger: return {T::Source};
                case ObjectType::Sequence: return {T::Ddl};
                default: break;
            }
            break;
        case EngineKind::MySql:
            switch (type) {
                case ObjectType::Table:
                    return {T::Columns, T::Data, T::Indexes, T::Constraints, T::Referential, T::Triggers, T::Partitions,
                            T::Statistics, T::Grants, T::UsedBy, T::Ddl};
                case ObjectType::View: return {T::Columns, T::Data, T::UsedBy, T::Grants, T::Properties, T::Ddl};
                case ObjectType::Procedure:
                case ObjectType::Function: return {T::Source, T::Arguments, T::UsedBy, T::Grants, T::Properties};
                case ObjectType::Trigger:
                case ObjectType::Event: return {T::Source, T::Properties};
                default: break;
            }
            break;
        case EngineKind::Sqlite:
            switch (type) {
                case ObjectType::Table:
                    return {T::Columns, T::Data, T::Indexes, T::Constraints, T::Referential, T::Triggers, T::Statistics,
                            T::UsedBy, T::Ddl};
                case ObjectType::View: return {T::Columns, T::Data, T::Triggers, T::UsedBy, T::Ddl};
                case ObjectType::Trigger: return {T::Source};
                case ObjectType::Index: return {T::Columns, T::Ddl};
                default: break;
            }
            break;
    }
    return {T::Ddl};
}

bool ObjectTypeFromName(const std::string& name, ObjectType& type) {
    std::string n;
    for (char c : name) n += static_cast<char>(c >= 'a' && c <= 'z' ? c - 32 : c);
    if (n.ends_with(" BODY")) n.resize(n.size() - 5);  // a package's body is the package
    static const struct {
        const char* name;
        ObjectType type;
    } names[] = {{"TABLE", ObjectType::Table},         {"BASE TABLE", ObjectType::Table},   {"VIEW", ObjectType::View},
                 {"SYSTEM VIEW", ObjectType::View},    {"MATERIALIZED VIEW", ObjectType::Table},
                 {"PROCEDURE", ObjectType::Procedure}, {"FUNCTION", ObjectType::Function},  {"TRIGGER", ObjectType::Trigger},
                 {"INDEX", ObjectType::Index},         {"PACKAGE", ObjectType::Package},    {"SEQUENCE", ObjectType::Sequence},
                 {"TYPE", ObjectType::Type},           {"EVENT", ObjectType::Event}};
    for (const auto& e : names)
        if (n == e.name) {
            type = e.type;
            return true;
        }
    return false;
}

std::wstring ConnectionProfile::Describe() const {
    if (engine == EngineKind::Sqlite) {
        const size_t slash = file.find_last_of(L"\\/");
        return slash == std::wstring::npos ? file : file.substr(slash + 1);
    }
    if (engine == EngineKind::Oracle && host.empty()) return user.empty() ? service : user + L"@" + service;
    std::wstring s = user.empty() ? host : user + L"@" + host;
    if (port != DefaultPort(engine)) s += L":" + std::to_wstring(port);
    if (engine == EngineKind::Oracle && !service.empty()) s += L"/" + service;
    return s;
}

bool ConnectionProfile::ExternalSignIn() const {
    if (engine == EngineKind::SqlServer) return TrimView(user).empty();
    if (engine != EngineKind::Oracle) return false;
    std::wstring u(TrimView(user));
    constexpr std::wstring_view kSysdba = L" as sysdba";
    if (u.size() > kSysdba.size() && EqualsNoCase(std::wstring_view(u).substr(u.size() - kSysdba.size()), kSysdba))
        u = std::wstring(TrimView(std::wstring_view(u).substr(0, u.size() - kSysdba.size())));
    return u == L"/";
}

std::wstring InstanceProfile::Describe() const {
    ConnectionProfile p;
    p.engine = engine;
    p.host = host;
    p.port = port;
    p.service = service;
    p.file = file;
    return p.Describe();  // no user: the same rules as a connection's
}

namespace {
bool Digits(const std::string& s) {
    if (s.empty() || s.size() > 20) return false;
    for (char c : s)
        if (c < '0' || c > '9') return false;
    return true;
}
}  // namespace

std::string KillStatement(EngineKind engine, const std::string& session, const std::string& serial, KillKind kind) {
    if (!Digits(session)) return {};
    switch (engine) {
        case EngineKind::Oracle: {
            // IMMEDIATE: without it a session busy in a long call is only marked KILLED and
            // keeps its locks until the call returns - the opposite of why one kills it.
            if (!Digits(serial)) return {};
            const std::string id = "'" + session + "," + serial + "'";
            return kind == KillKind::Session ? "ALTER SYSTEM KILL SESSION " + id + " IMMEDIATE" : "ALTER SYSTEM CANCEL SQL " + id;
        }
        case EngineKind::MySql:
            return (kind == KillKind::Session ? "KILL CONNECTION " : "KILL QUERY ") + session;
        case EngineKind::SqlServer:
            // KILL ends the session (rolling back its transaction); SQL Server has no statement-
            // only cancel for another session, so that is not offered (issue #115).
            return kind == KillKind::Session ? "KILL " + session : std::string();
        default:
            return {};
    }
}

std::string OwnSessionQuery(EngineKind engine) {
    switch (engine) {
        case EngineKind::Oracle: return "SELECT SYS_CONTEXT('USERENV', 'SID') FROM dual";
        case EngineKind::MySql: return "SELECT CONNECTION_ID()";
        case EngineKind::SqlServer: return "SELECT @@SPID";
        default: return {};
    }
}

}  // namespace sqc