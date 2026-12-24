#pragma once

// The MySQL server the read-only MySQL tests run against, if this machine has one.
//
// The environment variable SQC_TEST_MYSQL_KEY names a registry key that holds the login in
// three string values - MySQLServer, MySQLUsername and MySQLPassword - for example
// "HKLM\SOFTWARE\<Organisation>". The key is named by the environment rather than in the
// source so that the source carries no organisation's registry layout; the password stays
// in the registry and never on a command line. HKLM and HKCU roots are accepted. Unset, or
// any value missing, and the MySQL tests skip rather than fail.

#include <string>

#include "Engine.h"

namespace sqc {

constexpr char kTestMySqlKeyVariable[] = "SQC_TEST_MYSQL_KEY";

// Fills profile from the key. On failure returns false and sets error to a message that
// names exactly what is missing: the variable, the key or the value.
bool ReadTestMySqlProfile(ConnectionProfile& profile, std::wstring& error);

}  // namespace sqc
