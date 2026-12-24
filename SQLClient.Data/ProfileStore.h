#pragma once

// Saved connections, one registry key each under HKCU\Software\HarborfellSQL\Connections
// (issue #5), and the database instances they log in to under ...\Instances (issue #23). The
// password, when the user asks to remember it, is encrypted with DPAPI for the current Windows
// user (CryptProtectData), so a copied registry export or another account on the machine
// cannot read it.
//
// A connection names its instance (the "Instance" value), and Load fills in the instance's
// host, port, service, file and git folder, so the rest of the app reads them off the
// connection as it always did. A connection also keeps its own copy of those values, rewritten
// whenever its instance is saved: a version from before instances (0.1.6 and earlier) reads
// them from there, and it may still be installed and running against the same keys.

#include <string>
#include <vector>

#include "AppPaths.h"
#include "Engine.h"

namespace sqc {

class ProfileStore {
public:
    // The root key is a parameter so the tests can use a throwaway one; Connections and
    // Instances are subkeys of it.
    explicit ProfileStore(std::wstring rootPath = sqc::SettingsKey());  // issue #131: the profile's key

    // Sorted by name, each with its instance applied. Connections saved before instances
    // existed are given one here (AssignInstances) and saved, so this can write.
    std::vector<ConnectionProfile> Load();
    // Assigns an id to a new profile. A profile with no (or an unknown) instanceId joins the
    // instance its host/port/service/file match, or makes a new one from them; either way the
    // profile comes back with that instance applied.
    void Save(ConnectionProfile& profile);
    void Remove(const std::wstring& id);

    std::vector<InstanceProfile> LoadInstances() const;  // sorted by name
    // Assigns an id to a new instance, and rewrites the copies held by its connections.
    void SaveInstance(InstanceProfile& instance);
    void RemoveInstance(const std::wstring& id);  // the caller makes sure nothing uses it

private:
    std::wstring connectionsPath_, instancesPath_;
};

}  // namespace sqc
