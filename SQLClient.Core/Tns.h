#pragma once

// tnsnames.ora (issue #140): the Oracle client's own list of connect aliases, as Toad and SQL
// Developer offer them. The app never needed to read it to connect - an alias typed in the
// service field with no host goes to the client as the connect string, and the client resolves
// it - but nobody remembers their aliases, and an SSH tunnel needs the host behind one.
//
// Pure parsing, so the tests drive it without a client installed. Finding the file (TNS_ADMIN,
// the registry's Oracle homes, Instant Client's folder) is SQLClient.Data's TnsNames.h.
//
// The format, as the client reads it:
//
//     # a comment, to the end of the line
//     ORCL, ORCL.WORLD =
//       (DESCRIPTION =
//         (ADDRESS_LIST = (ADDRESS = (PROTOCOL = TCP)(HOST = dbserver)(PORT = 1521)))
//         (CONNECT_DATA = (SERVICE_NAME = orclpdb1)))
//     IFILE = C:\oracle\shared\tnsnames.ora
//
// Keywords are case-insensitive, whitespace and line breaks fall anywhere, one entry can have
// several names, and IFILE pulls in another file. A parameter's value may itself be a list of
// (KEY = value) pairs, nested as deep as the descriptor goes.

#include <string>
#include <string_view>
#include <vector>

namespace sqc::tns {

struct Entry {
    std::wstring alias;       // as written in the file; an entry with two names is two entries
    std::wstring descriptor;  // the (DESCRIPTION=...) text, comments removed, on one line
    // From the first ADDRESS that has a host, and CONNECT_DATA: what the alias resolves to, for
    // showing beside it and for an SSH tunnel. Empty / 0 when the descriptor doesn't say.
    std::wstring host;
    int port = 0;
    std::wstring service;  // SERVICE_NAME
    std::wstring sid;      // SID, the older way of naming the database
    int addresses = 0;     // how many ADDRESS entries: more than one is failover or load balancing
};

struct File {
    std::vector<Entry> entries;
    std::vector<std::wstring> includes;  // IFILE values, in order, as written
    std::vector<std::wstring> problems;  // "line 12: no closing parenthesis", for a file that doesn't parse
};

File Parse(std::wstring_view text);

// "dbserver:1521/orclpdb1", "dbserver:1521 (SID ORCL)", or the descriptor itself when it names
// no host.
std::wstring Summary(const Entry& entry);

// An alias's entry, case-insensitively, among those given: the client matches names that way.
// Also matches "ORCL" to an entry written "ORCL.WORLD" when the alias has no domain of its own,
// as a client with NAMES.DEFAULT_DOMAIN = WORLD would. nullptr when there is none.
const Entry* Find(const std::vector<Entry>& entries, std::wstring_view alias);

}  // namespace sqc::tns
