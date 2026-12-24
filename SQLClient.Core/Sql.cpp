#include "Sql.h"

#include <algorithm>
#include <cwctype>
#include <iterator>

#include "Text.h"

namespace sqc {

namespace {

// Uppercase and sorted (ordinal: "_" sorts after the letters), for binary search. The union
// of the MySQL 8, SQLite and Oracle keywords a user is likely to type - highlighting is a
// reading aid, not a parser, so a word that is a keyword in one dialect only is still
// coloured in all of them.
constexpr std::wstring_view kKeywords[] = {
    L"ABORT", L"ACTION", L"ADD", L"AFTER", L"ALGORITHM", L"ALL", L"ALTER", L"ALWAYS", L"ANALYZE", L"AND", L"ANY",
    L"AS", L"ASC", L"ATTACH", L"AUTOINCREMENT", L"AUTO_INCREMENT", L"BEFORE", L"BEGIN", L"BETWEEN", L"BIGINT",
    L"BINARY", L"BLOB", L"BODY", L"BOOLEAN", L"BOTH", L"BY", L"CALL", L"CASCADE", L"CASE", L"CAST", L"CHANGE", L"CHAR",
    L"CHARACTER", L"CHARSET", L"CHECK", L"CLOB", L"COLLATE", L"COLUMN", L"COLUMNS", L"COMMENT", L"COMMIT",
    L"CONFLICT", L"CONNECT", L"CONSTRAINT", L"CONTINUE", L"CREATE", L"CROSS", L"CURRENT", L"CURRENT_DATE",
    L"CURRENT_TIME", L"CURRENT_TIMESTAMP", L"CURSOR", L"DATABASE", L"DATABASES", L"DATE", L"DATETIME", L"DECIMAL",
    L"DECLARE", L"DEFAULT", L"DEFERRABLE", L"DEFERRED", L"DEFINER", L"DELAYED", L"DELETE", L"DELIMITER", L"DESC",
    L"DESCRIBE", L"DETACH", L"DETERMINISTIC", L"DISTINCT", L"DIV", L"DO", L"DOUBLE", L"DROP", L"DUPLICATE", L"EACH",
    L"ELSE", L"ELSEIF", L"ELSIF", L"END", L"ENGINE", L"ENUM", L"ESCAPE", L"EVENT", L"EXCEPT", L"EXCEPTION",
    L"EXCLUSIVE", L"EXECUTE", L"EXISTS", L"EXIT", L"EXPLAIN", L"FAIL", L"FALSE", L"FETCH", L"FILTER", L"FIRST",
    L"FLOAT", L"FOLLOWING", L"FOR", L"FOREIGN", L"FROM", L"FULL", L"FULLTEXT", L"FUNCTION", L"GENERATED", L"GLOB",
    L"GRANT", L"GROUP", L"GROUPS", L"HANDLER", L"HAVING", L"IF", L"IGNORE", L"IMMEDIATE", L"IN", L"INDEX", L"INDEXED",
    L"INNER", L"INOUT", L"INSERT", L"INSTEAD", L"INT", L"INTEGER", L"INTERSECT", L"INTERVAL", L"INTO", L"IS",
    L"ISNULL", L"ITERATE", L"JOIN", L"JSON", L"KEY", L"KEYS", L"KILL", L"LAST", L"LEADING", L"LEAVE", L"LEFT",
    L"LIKE", L"LIMIT", L"LOAD", L"LOCK", L"LONG", L"LONGTEXT", L"LOOP", L"MATCH", L"MATERIALIZED", L"MEDIUMINT",
    L"MEDIUMTEXT", L"MERGE", L"MINUS", L"MOD", L"MODIFY", L"NATURAL", L"NCLOB", L"NO", L"NOCOPY", L"NOT", L"NOTNULL",
    L"NULL", L"NULLS", L"NUMBER", L"NUMERIC", L"NVARCHAR2", L"OF", L"OFFSET", L"ON", L"OR", L"ORDER", L"OTHERS",
    L"OUT", L"OUTER", L"OVER", L"PACKAGE", L"PARTITION", L"PLAN", L"PRAGMA", L"PRECEDING", L"PRIMARY", L"PRIOR",
    L"PROCEDURE", L"PROCESSLIST", L"QUERY", L"RAISE", L"RANGE", L"RAW", L"READ", L"REAL", L"RECURSIVE",
    L"REFERENCES", L"REGEXP", L"REINDEX", L"RELEASE", L"RENAME", L"REPEAT", L"REPLACE", L"RESTRICT", L"RETURN",
    L"RETURNING", L"RETURNS", L"REVOKE", L"RIGHT", L"RLIKE", L"ROLLBACK", L"ROW", L"ROWID", L"ROWNUM", L"ROWS",
    L"SAVEPOINT", L"SCHEMA", L"SCHEMAS", L"SECURITY", L"SELECT", L"SEPARATOR", L"SEQUENCE", L"SESSION", L"SET",
    L"SHOW", L"SIGNAL", L"SMALLINT", L"SQL", L"START", L"STATUS", L"STORED", L"STRAIGHT_JOIN", L"STRICT",
    L"SYNONYM", L"SYSTIMESTAMP", L"TABLE", L"TABLES", L"TEMP", L"TEMPORARY", L"TEXT", L"THEN", L"TIES", L"TIME",
    L"TIMESTAMP", L"TINYINT", L"TO", L"TRAILING", L"TRANSACTION", L"TRIGGER", L"TRIGGERS", L"TRUE", L"TRUNCATE",
    L"TYPE", L"UNBOUNDED", L"UNION", L"UNIQUE", L"UNSIGNED", L"UNTIL", L"UPDATE", L"USE", L"USING", L"VACUUM",
    L"VALUES", L"VARBINARY", L"VARCHAR", L"VARCHAR2", L"VARIABLES", L"VIEW", L"VIRTUAL", L"WARNINGS", L"WHEN",
    L"WHERE", L"WHILE", L"WINDOW", L"WITH", L"WITHOUT", L"WORK", L"WRITE", L"XOR", L"YEAR", L"ZEROFILL",
};

constexpr std::wstring_view kFunctions[] = {
    L"ABS", L"ADDDATE", L"ADD_MONTHS", L"AVG", L"CEIL", L"CEILING", L"CHAR_LENGTH", L"COALESCE", L"CONCAT",
    L"CONCAT_WS", L"CONVERT", L"COUNT", L"CURDATE", L"CURTIME", L"DATEDIFF", L"DATE_ADD", L"DATE_FORMAT",
    L"DATE_SUB", L"DAY", L"DAYOFWEEK", L"DECODE", L"DENSE_RANK", L"EXP", L"EXTRACT", L"FIELD", L"FIND_IN_SET",
    L"FLOOR", L"FORMAT", L"FROM_UNIXTIME", L"GREATEST", L"GROUP_CONCAT", L"HEX", L"HOUR", L"IFNULL", L"IIF",
    L"INITCAP", L"INSTR", L"JSON_ARRAY", L"JSON_EXTRACT", L"JSON_OBJECT", L"JULIANDAY", L"LAG", L"LAST_DAY",
    L"LAST_INSERT_ID", L"LCASE", L"LEAD", L"LEAST", L"LENGTH", L"LISTAGG", L"LN", L"LOCATE", L"LOG", L"LOWER",
    L"LPAD", L"LTRIM", L"MAX", L"MIN", L"MINUTE", L"MONTH", L"MONTHS_BETWEEN", L"NEXT_DAY", L"NOW", L"NTILE",
    L"NULLIF", L"NVL", L"NVL2", L"PRINTF", L"RAND", L"RANDOM", L"RANK", L"REGEXP_INSTR", L"REGEXP_LIKE",
    L"REGEXP_REPLACE", L"REGEXP_SUBSTR", L"ROUND", L"ROW_NUMBER", L"RPAD", L"RTRIM", L"SECOND", L"SIGN", L"SQRT",
    L"STRFTIME", L"STR_TO_DATE", L"SUBSTR", L"SUBSTRING", L"SUBSTRING_INDEX", L"SUM", L"SYSDATE", L"SYS_CONTEXT",
    L"TIMESTAMPDIFF", L"TOTAL", L"TO_CHAR", L"TO_CLOB", L"TO_DATE", L"TO_NUMBER", L"TO_TIMESTAMP", L"TRIM",
    L"TRUNC", L"TYPEOF", L"UCASE", L"UNIX_TIMESTAMP", L"UPPER", L"UUID", L"WEEK",
};

bool InSorted(std::wstring_view word, const std::wstring_view* begin, const std::wstring_view* end) {
    if (word.empty() || word.size() > 40) return false;
    wchar_t buf[48];
    for (size_t i = 0; i < word.size(); ++i) {
        wchar_t c = word[i];
        buf[i] = (c >= L'a' && c <= L'z') ? static_cast<wchar_t>(c - 32) : c;
    }
    return std::binary_search(begin, end, std::wstring_view(buf, word.size()));
}

bool IsIdentStart(wchar_t c) { return (c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || c == L'_' || c >= 0x80; }
bool IsIdentChar(wchar_t c) { return IsIdentStart(c) || (c >= L'0' && c <= L'9') || c == L'$'; }
bool IsDigit(wchar_t c) { return c >= L'0' && c <= L'9'; }
bool IsSpace(wchar_t c) { return c == L' ' || c == L'\t' || c == L'\r' || c == L'\f' || c == L'\v'; }

class Lexer {
public:
    Lexer(std::wstring_view text, Dialect dialect) : s_(text), dialect_(dialect) {}

    std::vector<Token> Run() {
        std::vector<Token> out;
        out.reserve(s_.size() / 3 + 8);
        bool lineStart = true;
        while (i_ < s_.size()) {
            const uint32_t begin = static_cast<uint32_t>(i_);
            TokenKind kind = Next(lineStart);
            lineStart = kind == TokenKind::Newline || (lineStart && kind == TokenKind::Whitespace);
            out.push_back({begin, static_cast<uint32_t>(i_), kind});
        }
        return out;
    }

private:
    wchar_t At(size_t k) const { return k < s_.size() ? s_[k] : L'\0'; }

    void SkipTo(wchar_t close, bool backslashEscapes) {
        // Quoted text: the quote character doubled is an escaped quote in every dialect;
        // MySQL also honours backslash escapes inside strings (unless NO_BACKSLASH_ESCAPES).
        ++i_;
        while (i_ < s_.size()) {
            const wchar_t c = s_[i_];
            if (backslashEscapes && c == L'\\') {
                i_ += 2;
                continue;
            }
            if (c == close) {
                if (At(i_ + 1) == close) {
                    i_ += 2;
                    continue;
                }
                ++i_;
                return;
            }
            ++i_;
        }
        i_ = s_.size();
    }

    void SkipLine() {
        while (i_ < s_.size() && s_[i_] != L'\n') ++i_;
    }

    bool RestOfLineBlank(size_t k) const {
        while (k < s_.size() && s_[k] != L'\n') {
            if (!IsSpace(s_[k])) return false;
            ++k;
        }
        return true;
    }

    bool TryOracleQQuote() {
        size_t k = i_;
        if (At(k) == L'n' || At(k) == L'N') ++k;
        if ((At(k) != L'q' && At(k) != L'Q') || At(k + 1) != L'\'') return false;
        const wchar_t open = At(k + 2);
        if (open == L'\0' || IsSpace(open) || open == L'\n') return false;
        const wchar_t close = open == L'[' ? L']' : open == L'{' ? L'}' : open == L'<' ? L'>' : open == L'(' ? L')' : open;
        k += 3;
        while (k < s_.size() && !(s_[k] == close && At(k + 1) == L'\'')) ++k;
        i_ = k < s_.size() ? k + 2 : s_.size();
        return true;
    }

    bool TryDelimiterDirective() {
        // "DELIMITER $$" at the start of a line (the mysql command-line client's syntax, which
        // Workbench and Toad also accept): the rest of the line is the new delimiter.
        constexpr std::wstring_view kWord = L"DELIMITER";
        if (i_ + kWord.size() >= s_.size()) return false;
        if (!EqualsNoCase(s_.substr(i_, kWord.size()), kWord) || !IsSpace(At(i_ + kWord.size()))) return false;
        size_t k = i_ + kWord.size();
        while (k < s_.size() && IsSpace(s_[k])) ++k;
        size_t e = k;
        while (e < s_.size() && s_[e] != L'\n' && !IsSpace(s_[e])) ++e;
        if (e == k) return false;
        delimiter_ = std::wstring(s_.substr(k, e - k));
        i_ = e;
        SkipLine();
        return true;
    }

    TokenKind Next(bool lineStart) {
        const wchar_t c = s_[i_];
        if (c == L'\n') {
            ++i_;
            return TokenKind::Newline;
        }
        if (IsSpace(c)) {
            while (i_ < s_.size() && IsSpace(s_[i_])) ++i_;
            return TokenKind::Whitespace;
        }
        if (dialect_ == Dialect::MySql && lineStart && (c == L'D' || c == L'd') && TryDelimiterDirective())
            return TokenKind::Delimiter;
        // Oracle: "/" alone on a line ends the statement or PL/SQL block before it, as in
        // SQL*Plus, SQL Developer and Toad. Only alone: "a\n/ b" is still a division.
        if (dialect_ == Dialect::Oracle && lineStart && c == L'/' && RestOfLineBlank(i_ + 1)) {
            ++i_;
            return TokenKind::Delimiter;
        }
        // T-SQL (issue #115): "GO" alone on a line ends the batch: SSMS's and sqlcmd's separator,
        // never sent to the server. A repeat count after it ("GO 5") is accepted, and ignored -
        // running a batch over and over is a load test, not something an editor run should do.
        if (dialect_ == Dialect::SqlServer && lineStart && (c == L'G' || c == L'g') && (At(i_ + 1) == L'O' || At(i_ + 1) == L'o') &&
            !IsIdentChar(At(i_ + 2))) {
            size_t k = i_ + 2;
            while (k < s_.size() && IsSpace(s_[k])) ++k;
            while (k < s_.size() && IsDigit(s_[k])) ++k;
            if (RestOfLineBlank(k)) {
                i_ = k;
                return TokenKind::Delimiter;
            }
        }
        // T-SQL's Unicode strings: N'text'.
        if (dialect_ == Dialect::SqlServer && (c == L'N' || c == L'n') && At(i_ + 1) == L'\'') {
            ++i_;
            SkipTo(L'\'', false);
            return TokenKind::String;
        }
        // T-SQL temporary tables: #name, ##name (global).
        if (dialect_ == Dialect::SqlServer && c == L'#' && (IsIdentStart(At(i_ + 1)) || At(i_ + 1) == L'#')) {
            i_ += At(i_ + 1) == L'#' ? 2 : 1;
            while (i_ < s_.size() && (IsIdentChar(s_[i_]) || s_[i_] == L'#')) ++i_;
            return TokenKind::Identifier;
        }
        // Oracle's alternative quoting: q'[it's]' - the text runs to the matching close
        // character followed by a quote, so it can hold unescaped quotes. N/NQ prefixes too.
        if (dialect_ == Dialect::Oracle && TryOracleQQuote()) return TokenKind::String;
        if (s_.compare(i_, delimiter_.size(), delimiter_) == 0) {
            i_ += delimiter_.size();
            return TokenKind::Delimiter;
        }
        // Comments. MySQL needs whitespace (or end of text) after "--"; "a--1" is a minus minus.
        if (c == L'-' && At(i_ + 1) == L'-' &&
            (dialect_ != Dialect::MySql || i_ + 2 >= s_.size() || IsSpace(At(i_ + 2)) || At(i_ + 2) == L'\n')) {
            SkipLine();
            return TokenKind::Comment;
        }
        if (c == L'#' && dialect_ == Dialect::MySql) {
            SkipLine();
            return TokenKind::Comment;
        }
        if (c == L'/' && At(i_ + 1) == L'*') {
            const size_t close = s_.find(L"*/", i_ + 2);
            i_ = close == std::wstring_view::npos ? s_.size() : close + 2;
            return TokenKind::Comment;
        }
        if (c == L'\'') {
            SkipTo(L'\'', dialect_ == Dialect::MySql);
            return TokenKind::String;
        }
        if (c == L'"') {
            // Double quotes are a string in MySQL's default mode, an identifier in SQLite and Oracle.
            SkipTo(L'"', dialect_ == Dialect::MySql);
            return dialect_ == Dialect::MySql ? TokenKind::String : TokenKind::Quoted;
        }
        if (c == L'`') {
            SkipTo(L'`', false);
            return TokenKind::Quoted;
        }
        if (c == L'[' && (dialect_ == Dialect::Sqlite || dialect_ == Dialect::SqlServer)) {
            SkipTo(L']', false);
            return TokenKind::Quoted;
        }
        if (IsDigit(c) || (c == L'.' && IsDigit(At(i_ + 1)))) {
            if (c == L'0' && (At(i_ + 1) == L'x' || At(i_ + 1) == L'X')) {
                i_ += 2;
                while (i_ < s_.size() && iswxdigit(s_[i_])) ++i_;
                return TokenKind::Number;
            }
            while (i_ < s_.size() && IsDigit(s_[i_])) ++i_;
            if (At(i_) == L'.') {
                ++i_;
                while (i_ < s_.size() && IsDigit(s_[i_])) ++i_;
            }
            if ((At(i_) == L'e' || At(i_) == L'E') &&
                (IsDigit(At(i_ + 1)) || ((At(i_ + 1) == L'+' || At(i_ + 1) == L'-') && IsDigit(At(i_ + 2))))) {
                i_ += 2;
                while (i_ < s_.size() && IsDigit(s_[i_])) ++i_;
            }
            // "1abc" is an identifier in MySQL; keep it one token rather than splitting it.
            if (i_ < s_.size() && IsIdentStart(s_[i_])) {
                while (i_ < s_.size() && IsIdentChar(s_[i_])) ++i_;
                return TokenKind::Identifier;
            }
            return TokenKind::Number;
        }
        // Oracle bind variables (:name, :1); ":=" is PL/SQL assignment, not a variable.
        if (dialect_ == Dialect::Oracle && c == L':' && (IsIdentStart(At(i_ + 1)) || IsDigit(At(i_ + 1)))) {
            ++i_;
            while (i_ < s_.size() && IsIdentChar(s_[i_])) ++i_;
            return TokenKind::Variable;
        }
        if (c == L'@' || (dialect_ == Dialect::Sqlite && (c == L':' || c == L'$' || c == L'?'))) {
            ++i_;
            if (c == L'@' && At(i_) == L'@') ++i_;
            if (At(i_) == L'`' || At(i_) == L'\'' || At(i_) == L'"') {
                SkipTo(At(i_), false);
            } else {
                while (i_ < s_.size() && (IsIdentChar(s_[i_]) || s_[i_] == L'.')) ++i_;
            }
            return TokenKind::Variable;
        }
        if (IsIdentStart(c)) {
            const size_t b = i_;
            // "$" is legal inside a MySQL identifier, so "END$$" would otherwise swallow a
            // "$$" delimiter: stop where the current delimiter starts.
            // Oracle also allows "#" inside a name (v$session's cousins, SYS#...).
            while (i_ < s_.size() &&
                   (IsIdentChar(s_[i_]) || ((dialect_ == Dialect::Oracle || dialect_ == Dialect::SqlServer) && s_[i_] == L'#')) &&
                   !(delimiter_.size() > 1 && s_.compare(i_, delimiter_.size(), delimiter_) == 0))
                ++i_;
            const std::wstring_view word = s_.substr(b, i_ - b);
            size_t k = i_;
            while (k < s_.size() && IsSpace(s_[k])) ++k;
            if (At(k) == L'(' && IsFunctionName(word)) return TokenKind::Function;
            return IsKeyword(word) ? TokenKind::Keyword : TokenKind::Identifier;
        }
        ++i_;
        if (c == L'(' || c == L')' || c == L',' || c == L';' || c == L'.') return TokenKind::Punctuation;
        return TokenKind::Operator;
    }

    std::wstring_view s_;
    Dialect dialect_;
    size_t i_ = 0;
    std::wstring delimiter_ = L";";
};

bool Significant(TokenKind k) {
    return k != TokenKind::Whitespace && k != TokenKind::Newline && k != TokenKind::Comment;
}

// The second significant token, upper-cased ("" if there is none).
std::wstring SecondWord(std::wstring_view statement) {
    int seen = 0;
    for (const Token& t : Lex(statement, Dialect::Oracle)) {
        if (!Significant(t.kind) || seen++ == 0) continue;
        return ToUpperAscii(statement.substr(t.begin, t.end - t.begin));
    }
    return {};
}

// 1: the text starts a PL/SQL block, 0: it does not, -1: not enough words yet to tell.
int PlSqlStart(std::wstring_view text) {
    std::wstring_view words[8];
    int n = 0;
    for (const Token& t : Lex(text, Dialect::Oracle)) {
        if (!Significant(t.kind)) continue;
        if (t.kind != TokenKind::Keyword && t.kind != TokenKind::Identifier) break;  // a name or symbol: the head is over
        words[n++] = text.substr(t.begin, t.end - t.begin);
        if (n == 8) break;
    }
    if (n == 0) return -1;
    if (EqualsNoCase(words[0], L"DECLARE") || EqualsNoCase(words[0], L"BEGIN")) return 1;
    if (!EqualsNoCase(words[0], L"CREATE")) return 0;
    for (int i = 1; i < n; ++i) {
        const std::wstring_view w = words[i];
        for (std::wstring_view block : {L"PROCEDURE", L"FUNCTION", L"PACKAGE", L"TRIGGER", L"TYPE", L"LIBRARY"})
            if (EqualsNoCase(w, block)) return 1;
        bool modifier = false;
        for (std::wstring_view m : {L"OR", L"REPLACE", L"EDITIONABLE", L"NONEDITIONABLE", L"EDITIONING", L"NO", L"FORCE"})
            modifier = modifier || EqualsNoCase(w, m);
        if (!modifier) return 0;  // CREATE TABLE, CREATE OR REPLACE VIEW...
    }
    return -1;
}

}  // namespace

// T-SQL (issue #115): what has to go to the server whole, up to the next GO - as SSMS sends a
// batch - rather than split at its semicolons. 1: it does, 0: it doesn't, -1: not enough words
// yet. Variables live for one batch, so DECLARE and everything after it go together; so do
// BEGIN ... END, IF and WHILE blocks, and the routines and triggers CREATE/ALTER makes (each
// must be alone in its batch anyway). BEGIN TRAN[SACTION] and BEGIN DISTRIBUTED are statements.
static int TsqlBlockStart(std::wstring_view text) {
    std::wstring_view words[6];
    int n = 0;
    for (const Token& t : Lex(text, Dialect::SqlServer)) {
        if (!Significant(t.kind)) continue;
        if (t.kind != TokenKind::Keyword && t.kind != TokenKind::Identifier) break;
        words[n++] = text.substr(t.begin, t.end - t.begin);
        if (n == 6) break;
    }
    if (n == 0) return -1;
    const std::wstring_view first = words[0];
    if (EqualsNoCase(first, L"DECLARE") || EqualsNoCase(first, L"IF") || EqualsNoCase(first, L"WHILE")) return 1;
    if (EqualsNoCase(first, L"BEGIN")) {
        if (n < 2) return -1;
        for (std::wstring_view s : {L"TRAN", L"TRANSACTION", L"DISTRIBUTED"})
            if (EqualsNoCase(words[1], s)) return 0;
        return 1;
    }
    if (!EqualsNoCase(first, L"CREATE") && !EqualsNoCase(first, L"ALTER")) return 0;
    for (int i = 1; i < n; ++i) {
        const std::wstring_view w = words[i];
        for (std::wstring_view block : {L"PROC", L"PROCEDURE", L"FUNCTION", L"TRIGGER"})
            if (EqualsNoCase(w, block)) return 1;
        if (!EqualsNoCase(w, L"OR") && !EqualsNoCase(w, L"ALTER")) return 0;  // CREATE TABLE, CREATE OR ALTER VIEW...
    }
    return -1;
}

bool IsKeyword(std::wstring_view word) { return InSorted(word, std::begin(kKeywords), std::end(kKeywords)); }
std::span<const std::wstring_view> KeywordList() { return kKeywords; }
std::span<const std::wstring_view> FunctionList() { return kFunctions; }
bool IsFunctionName(std::wstring_view word) {
    return InSorted(word, std::begin(kFunctions), std::end(kFunctions));
}

std::vector<Token> Lex(std::wstring_view text, Dialect dialect) { return Lexer(text, dialect).Run(); }

std::vector<Statement> SplitStatements(std::wstring_view text, Dialect dialect) {
    const std::vector<Token> tokens = Lex(text, dialect);
    std::vector<Statement> out;

    Statement cur;
    bool started = false;
    uint32_t lastEnd = 0;
    // Trigger bodies in SQLite contain semicolons: inside CREATE TRIGGER, only a ";" straight
    // after END ends the statement. (MySQL scripts use DELIMITER for the same problem.)
    bool trigger = false;
    int keywordsSeen = 0;
    // Oracle PL/SQL: every ";" belongs to the block, which ends only at a "/" line. Decided
    // from the first few words (IsPlSqlBlock); -1 while they have not settled it yet.
    int plsql = -1;
    std::wstring_view previousWord;
    bool lineHasContent = false;
    uint32_t lineStart = 0;

    auto finish = [&] {
        if (started) {
            cur.end = lastEnd;
            // Blank lines after the last token are trailing whitespace, not breaks. Inside a
            // PL/SQL block they are just layout: F9 must run the whole block, never a paragraph.
            if (plsql == 1) cur.blankLines.clear();
            std::erase_if(cur.blankLines, [&](uint32_t b) { return b >= cur.end; });
            out.push_back(cur);
        }
        cur = {};
        started = false;
        trigger = false;
        keywordsSeen = 0;
        plsql = -1;
        previousWord = {};
    };

    for (const Token& t : tokens) {
        if (t.kind == TokenKind::Newline) {
            if (!lineHasContent && started) cur.blankLines.push_back(lineStart);
            lineHasContent = false;
            lineStart = t.end;
            continue;
        }
        if (t.kind != TokenKind::Whitespace) lineHasContent = true;
        if (t.kind == TokenKind::Delimiter) {
            if ((dialect == Dialect::Oracle || dialect == Dialect::SqlServer) && plsql == 1 && text[t.begin] == L';') {
                // The ";" is PL/SQL syntax and goes to the server with the block; in T-SQL it
                // stays inside the batch, which only a GO ends (issue #115).
                lastEnd = t.end;
                continue;
            }
            const bool directive = text[t.begin] != L';' && (text[t.begin] == L'D' || text[t.begin] == L'd') &&
                                   t.end - t.begin > 9;
            if (trigger && !directive && !EqualsNoCase(previousWord, L"END")) {
                lastEnd = t.end;
                previousWord = {};
                continue;
            }
            finish();
            continue;
        }
        if (t.kind == TokenKind::Comment && !started) continue;  // leading comments belong to no statement
        if (t.kind == TokenKind::Whitespace) continue;
        if (!started) {
            started = true;
            cur.begin = t.begin;
        }
        lastEnd = t.end;
        if (Significant(t.kind)) {
            const std::wstring_view word = text.substr(t.begin, t.end - t.begin);
            if (dialect == Dialect::Sqlite && keywordsSeen < 3 && t.kind == TokenKind::Keyword) {
                if (keywordsSeen == 0 && !EqualsNoCase(word, L"CREATE")) keywordsSeen = 3;
                if (EqualsNoCase(word, L"TRIGGER")) trigger = true;
                ++keywordsSeen;
            }
            if (dialect == Dialect::Oracle && plsql < 0)
                plsql = PlSqlStart(text.substr(cur.begin, t.end - cur.begin));
            else if (dialect == Dialect::SqlServer && plsql < 0)
                plsql = TsqlBlockStart(text.substr(cur.begin, t.end - cur.begin));
            previousWord = word;
        }
    }
    finish();
    return out;
}

bool StatementAtCaret(std::wstring_view text, Dialect dialect, uint32_t caret, uint32_t& begin, uint32_t& end) {
    const std::vector<Statement> all = SplitStatements(text, dialect);
    if (all.empty()) return false;
    // The statement containing the caret, or the last one starting before it (the caret is
    // usually just after the ";" you finished typing), or else the first.
    const Statement* pick = &all.front();
    for (const Statement& s : all) {
        if (s.begin <= caret) pick = &s;
        if (caret >= s.begin && caret <= s.end) break;
    }
    begin = pick->begin;
    end = pick->end;
    // Narrow to the blank-line paragraph around the caret.
    for (uint32_t b : pick->blankLines) {
        if (b <= caret) {
            begin = b;
        } else {
            end = b;
            break;
        }
    }
    // Re-trim: the paragraph may start with the blank line itself or end with whitespace.
    while (begin < end && (text[begin] == L' ' || text[begin] == L'\t' || text[begin] == L'\r' || text[begin] == L'\n'))
        ++begin;
    while (end > begin &&
           (text[end - 1] == L' ' || text[end - 1] == L'\t' || text[end - 1] == L'\r' || text[end - 1] == L'\n'))
        --end;
    if (begin == end) {
        begin = pick->begin;
        end = pick->end;
    }
    return true;
}

std::wstring FirstKeyword(std::wstring_view statement) {
    for (const Token& t : Lex(statement, Dialect::MySql)) {
        if (!Significant(t.kind)) continue;
        if (t.kind == TokenKind::Punctuation && statement[t.begin] == L'(') continue;  // "(SELECT ...) UNION ..."
        return ToUpperAscii(statement.substr(t.begin, t.end - t.begin));
    }
    return {};
}

StatementKind Classify(std::wstring_view statement) {
    const std::wstring k = FirstKeyword(statement);
    auto is = [&](std::initializer_list<std::wstring_view> words) {
        return std::any_of(words.begin(), words.end(), [&](std::wstring_view w) { return k == w; });
    };
    if (is({L"SELECT", L"SHOW", L"DESCRIBE", L"DESC", L"EXPLAIN", L"VALUES", L"TABLE", L"HELP"})) return StatementKind::Query;
    if (k == L"WITH") {
        // A CTE can front an UPDATE or DELETE in MySQL 8 and SQLite; look for one.
        const std::wstring upper = ToUpperAscii(statement);
        for (std::wstring_view w : {L"UPDATE ", L"DELETE ", L"INSERT ", L"REPLACE "})
            if (upper.find(w) != std::wstring::npos) return StatementKind::Dml;
        return StatementKind::Query;
    }
    if (is({L"INSERT", L"UPDATE", L"DELETE", L"REPLACE", L"LOAD", L"CALL", L"MERGE", L"UPSERT", L"HANDLER"}))
        return StatementKind::Dml;
    // Oracle PL/SQL can do anything, so a production connection asks about it like DML:
    // anonymous blocks, and SQL*Plus's EXEC shorthand for one. "BEGIN" alone (or BEGIN WORK,
    // BEGIN TRANSACTION, SQLite's BEGIN IMMEDIATE...) is still the transaction statement.
    if (is({L"DECLARE", L"EXEC", L"EXECUTE"})) return StatementKind::Dml;
    if (k == L"BEGIN") {
        const std::wstring second = SecondWord(statement);
        // T-SQL's BEGIN TRAN and BEGIN DISTRIBUTED TRANSACTION too (issue #124).
        const bool transaction = second.empty() || second == L";" || second == L"WORK" || second == L"TRANSACTION" ||
                                 second == L"TRAN" || second == L"DISTRIBUTED" || second == L"DEFERRED" || second == L"IMMEDIATE" || second == L"EXCLUSIVE";
        return transaction ? StatementKind::Transaction : StatementKind::Dml;
    }
    // ALTER SESSION changes only this connection (NLS settings, CURRENT_SCHEMA).
    if (k == L"ALTER" && SecondWord(statement) == L"SESSION") return StatementKind::Session;
    if (is({L"CREATE", L"ALTER", L"DROP", L"TRUNCATE", L"RENAME", L"GRANT", L"REVOKE", L"REINDEX", L"VACUUM",
            L"ATTACH", L"DETACH", L"OPTIMIZE", L"REPAIR", L"COMMENT", L"PURGE", L"FLASHBACK", L"AUDIT", L"NOAUDIT"}))
        return StatementKind::Ddl;
    if (is({L"START", L"COMMIT", L"ROLLBACK", L"SAVEPOINT", L"RELEASE", L"END", L"XA"}))
        return StatementKind::Transaction;
    if (is({L"USE", L"SET"})) return StatementKind::Session;
    return StatementKind::Other;
}

bool IsModifying(StatementKind kind) { return kind == StatementKind::Dml || kind == StatementKind::Ddl; }

bool HoldsLocks(std::wstring_view statement, Dialect dialect) {
    // The words that matter, upper case, without comments, strings and quoted names, so
    // "-- for update" or 'FOR UPDATE' in a literal doesn't count.
    std::vector<std::wstring> words;
    for (const Token& t : Lex(statement, dialect)) {
        if (t.kind != TokenKind::Keyword && t.kind != TokenKind::Identifier && t.kind != TokenKind::Function) {
            if (t.kind == TokenKind::Whitespace || t.kind == TokenKind::Newline || t.kind == TokenKind::Comment) continue;
            words.emplace_back();  // anything else breaks a phrase
            continue;
        }
        words.push_back(ToUpperAscii(statement.substr(t.begin, t.end - t.begin)));
    }
    auto phrase = [&](std::initializer_list<std::wstring_view> p) {
        for (size_t i = 0; i + p.size() <= words.size(); ++i)
            if (std::equal(p.begin(), p.end(), words.begin() + static_cast<std::ptrdiff_t>(i))) return true;
        return false;
    };
    if (dialect == Dialect::Oracle && words.size() >= 2 && words[0] == L"LOCK" && words[1] == L"TABLE") return true;
    if (Classify(statement) != StatementKind::Query) return false;
    if (phrase({L"FOR", L"UPDATE"})) return dialect != Dialect::Sqlite;  // SQLite has no row locks
    if (dialect == Dialect::MySql) return phrase({L"FOR", L"SHARE"}) || phrase({L"LOCK", L"IN", L"SHARE", L"MODE"});
    // T-SQL (issue #115): locking table hints keep their locks until the transaction ends.
    if (dialect == Dialect::SqlServer)
        for (const auto& w : words)
            if (w == L"UPDLOCK" || w == L"XLOCK" || w == L"HOLDLOCK" || w == L"TABLOCKX" || w == L"SERIALIZABLE") return true;
    return false;
}

std::wstring QuoteIdentifier(std::wstring_view name, Dialect dialect) {
    if (dialect == Dialect::SqlServer) {  // [name], a "]" doubled (issue #115)
        std::wstring out(1, L'[');
        for (wchar_t c : name) {
            out += c;
            if (c == L']') out += c;
        }
        return out + L']';
    }
    const wchar_t q = dialect == Dialect::MySql ? L'`' : L'"';
    std::wstring out(1, q);
    for (wchar_t c : name) {
        out += c;
        if (c == q) out += c;
    }
    out += q;
    return out;
}

bool IsPlSqlBlock(std::wstring_view statement) { return PlSqlStart(statement) == 1; }

std::wstring TopRowsQuery(std::wstring_view qualifiedName, int rows, Dialect dialect) {
    std::wstring sql = L"SELECT *\nFROM " + std::wstring(qualifiedName) + L"\n";
    // FETCH FIRST is Oracle 12c and later (as is ORACLE_MAINTAINED, which the catalog uses).
    // ROWNUM would also cover 11g but reads worse in the editor the query lands in.
    if (dialect == Dialect::Oracle) return sql + L"FETCH FIRST " + std::to_wstring(rows) + L" ROWS ONLY";
    if (dialect == Dialect::SqlServer)
        return L"SELECT TOP (" + std::to_wstring(rows) + L") *\nFROM " + std::wstring(qualifiedName);
    return sql + L"LIMIT " + std::to_wstring(rows);
}

std::vector<std::wstring> ExplainStatements(std::wstring_view sql, Dialect dialect) {
    switch (dialect) {
        case Dialect::MySql: return {L"EXPLAIN " + std::wstring(sql)};
        case Dialect::Sqlite: return {L"EXPLAIN QUERY PLAN " + std::wstring(sql)};
        case Dialect::Oracle:
            return {L"EXPLAIN PLAN FOR " + std::wstring(sql),
                    L"SELECT plan_table_output AS \"Plan\" FROM TABLE(DBMS_XPLAN.DISPLAY())"};
        case Dialect::SqlServer:
            // SHOWPLAN must be alone in its batch: on, the statement (answered with its plan
            // instead of running), off. Issue #115; the plan tree view comes with stage 3.
            return {L"SET SHOWPLAN_TEXT ON", std::wstring(sql), L"SET SHOWPLAN_TEXT OFF"};
    }
    return {};
}

}  // namespace sqc

namespace sqc {
bool KeywordTablesSorted() {
    return std::is_sorted(std::begin(kKeywords), std::end(kKeywords)) &&
           std::is_sorted(std::begin(kFunctions), std::end(kFunctions)) &&
           std::adjacent_find(std::begin(kKeywords), std::end(kKeywords)) == std::end(kKeywords);
}
}  // namespace sqc
