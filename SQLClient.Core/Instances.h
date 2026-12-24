#pragma once

// Database instances (issue #23): which saved connections log in to the same server, and
// moving the connections saved before instances existed onto them. Pure logic - the registry
// side is ProfileStore - so the tests drive it with plain lists.

#include <functional>
#include <string>
#include <vector>

#include "Engine.h"

namespace sqc {

// What makes two connections the same instance: the engine and where it is. Host names and
// Oracle service names are case-insensitive, so they are compared lower-cased; so is a
// SQLite path (Windows paths are). The port only counts where there is a host.
std::wstring InstanceKey(EngineKind engine, const std::wstring& host, int port, const std::wstring& service,
                         const std::wstring& file);
std::wstring InstanceKey(const InstanceProfile& instance);
std::wstring InstanceKey(const ConnectionProfile& connection);

// A name for an instance nobody named (issue #116): the host's first label, the engine and the
// port - "dbserver | SQL Server | 1433" - with Oracle's service after them, so two databases on one
// server, on different ports or services, are told apart. A TNS alias is "ALIAS | Oracle", a
// SQLite file "accounts.db | SQLite". An IP address is kept whole.
std::wstring DefaultInstanceName(const InstanceProfile& instance);

// Instance names are unique, compared case-insensitively (issue #116). Taken: another instance
// (not selfId) already has it. Unique: the name, or with " (2)", " (3)"... after it when taken.
bool InstanceNameTaken(const std::wstring& name, const std::vector<InstanceProfile>& instances, const std::wstring& selfId);
std::wstring UniqueInstanceName(const std::wstring& name, const std::vector<InstanceProfile>& instances,
                                const std::wstring& selfId);

// The instance's part of a connection, from the connection's own fields (what the connect
// dialog types in for a new instance, and what connections stored before instances existed).
InstanceProfile InstanceFromConnection(const ConnectionProfile& connection);

// Copies where the instance is, and its git folder, into the connection: the engine layer
// and everything downstream read them from the connection.
void ApplyInstance(ConnectionProfile& connection, const InstanceProfile& instance);

// Issue #116: instances named by the old rule (the service, the host, host:port or the file
// name) are renamed to the new one, made unique, so two servers called "dbserver" - Oracle and SQL
// Server - stop looking alike. A name that differs from what the old rule made was typed, and
// is kept. Returns the indexes renamed: save them.
std::vector<size_t> RenameOldDefaultInstanceNames(std::vector<InstanceProfile>& instances);

struct InstanceAssignment {
    std::vector<size_t> changedConnections;  // indexes whose instanceId was set: save them
    std::vector<size_t> changedInstances;    // indexes created, or given a git folder: save them
};

// Gives every connection an instance. A connection whose instanceId names no instance (saved
// before instances existed, or its instance was deleted under it) joins the instance with the
// same InstanceKey, or a new one made from its fields. A new or matched instance with no git
// folder takes the connection's, so the git folders set per connection move onto instances;
// when two connections to one instance had different folders, the first one met wins (the
// connections arrive sorted by name, so that is deterministic). newId makes ids for new ones.
InstanceAssignment AssignInstances(std::vector<ConnectionProfile>& connections, std::vector<InstanceProfile>& instances,
                                   const std::function<std::wstring()>& newId);

}  // namespace sqc
