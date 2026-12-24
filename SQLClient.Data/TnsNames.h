#pragma once

// Finding and reading the Oracle client's tnsnames.ora (issue #140); parsing it is Core's Tns.h.
//
// The folder is looked for where the client itself looks, first hit wins:
//   1. TNS_ADMIN in the environment;
//   2. TNS_ADMIN in the registry, under each HKLM\SOFTWARE\ORACLE\KEY_<home> (a full client
//      install sets it there, not in the environment);
//   3. ORACLE_HOME in the environment, then each KEY_<home>'s ORACLE_HOME, + \network\admin;
//   4. the folder oci.dll is loaded from (Instant Client, found on PATH) + \network\admin.
// A folder counts only if it has a tnsnames.ora: a full client's home often has an empty
// network\admin, and the alias the user typed works from the next place the client looks.
// IFILE includes are followed, relative to the including file's folder, at most 8 deep and
// never into a file already read.

#include <string>
#include <vector>

#include "Tns.h"

namespace sqc {

struct TnsNames {
    std::wstring file;                  // the tnsnames.ora read; empty if none was found
    std::vector<std::wstring> looked;   // the folders tried, in order, for "none found" to say
    std::vector<tns::Entry> entries;    // from the file and its includes, in file order
    std::vector<std::wstring> problems; // "C:\...\tnsnames.ora line 12: ...", and includes that couldn't be read
};

// Reads it now: cheap enough to do each time a picker opens, and a file edited while the app
// runs is then picked up.
TnsNames LoadTnsNames();

}  // namespace sqc
