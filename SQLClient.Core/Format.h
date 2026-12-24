#pragma once

// The SQL formatter (issue #88): Ctrl+Shift+F in the editor, on the selection or the tab.
//
// It re-lays out the tokens the editor's own lexer (Sql.h) finds, and changes only two things:
// the whitespace between tokens, and the case of keywords (and of identifiers, if asked).
// Strings, quoted names and comments are copied exactly. Before it returns, it lexes what it
// made and compares token by token with what it was given, case aside. A difference means a
// bug here; the text then comes back as it was, rather than as something that might run
// differently.
//
// The layout is one most tools offer: each clause (SELECT, FROM, WHERE, ...) on a line of its
// own at the query's indent; list items and AND / OR conditions on lines one step in;
// subqueries indented inside their parentheses; PL/SQL (and MySQL routine) blocks indented by
// their BEGIN / END, IF / END IF, LOOP / END LOOP and EXCEPTION structure. Blank lines between
// statements are kept; blank lines inside one are not - in this editor a blank line ends the
// statement F9 runs.

#include <string>
#include <string_view>

#include "Sql.h"

namespace sqc {

struct FormatOptions {
    enum class Case { Upper, Lower, Keep };
    Case keywords = Case::Upper;
    // Keep by default: MySQL table names are case-sensitive on a server whose files are.
    Case identifiers = Case::Keep;
    int indent = 4;           // spaces per level
    bool commaFirst = false;  // ", b" at the start of the line rather than "a," at the end
    bool breakAndOr = true;   // AND / OR of a WHERE, HAVING or ON each on a line of its own
};

struct FormatResult {
    std::wstring text;
    bool ok = true;  // false: text is the input, unchanged (the check above failed)
    std::wstring rejected;  // then: what the check refused, for the tests to show
};

FormatResult FormatSql(std::wstring_view text, Dialect dialect, const FormatOptions& options);

}  // namespace sqc
