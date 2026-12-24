#include "Format.h"

#include <vector>

#include "Text.h"

namespace sqc {

namespace {

bool OneOf(std::wstring_view w, std::initializer_list<std::wstring_view> words) {
    for (std::wstring_view x : words)
        if (w == x) return true;
    return false;
}

// Spaced on both sides when the other side is a word, number or string. Next to another
// operator or punctuation the original spacing is kept: "< >" is not "<>", nor "- -" "--".
bool SpacedOperator(std::wstring_view op) {
    return OneOf(op, {L"=", L"<>", L"!=", L"<=", L">=", L"<", L">", L":=", L"=>", L"||", L"+", L"-", L"*", L"/", L"<=>"});
}

// What SQL*Plus reads as a command of its own, one line long and with no ";" needed. The
// formatter copies such a line as it is, so it stays a line of its own (and SET DEFINE OFF
// keeps meaning what issue #87 reads it as).
bool SqlPlusCommand(std::wstring_view w) {
    return OneOf(w, {L"SET", L"PROMPT", L"PRO", L"REM", L"REMARK", L"DEFINE", L"DEF", L"UNDEFINE", L"UNDEF", L"SPOOL",
                     L"SPO", L"WHENEVER", L"COLUMN", L"COL", L"SHOW", L"SHO", L"PAUSE", L"ACCEPT", L"ACC", L"VARIABLE",
                     L"VAR", L"PRINT", L"TIMING", L"CLEAR", L"BREAK", L"COMPUTE", L"TTITLE", L"BTITLE", L"@", L"@@"});
}

struct Tok {
    uint32_t begin = 0, end = 0;
    TokenKind kind = TokenKind::Whitespace;
    int newlines = 0;     // line breaks between the token before and this one
    bool spaced = false;  // any whitespace between them
};

std::vector<Tok> Significant(std::wstring_view text, Dialect dialect) {
    std::vector<Tok> out;
    int newlines = 0;
    bool spaced = false;
    for (const Token& t : Lex(text, dialect)) {
        if (t.kind == TokenKind::Whitespace || t.kind == TokenKind::Newline) {
            spaced = true;
            newlines += t.kind == TokenKind::Newline;
            continue;
        }
        out.push_back({t.begin, t.end, t.kind, newlines, spaced});
        newlines = 0;
        spaced = false;
    }
    return out;
}

class Formatter {
public:
    Formatter(std::wstring_view text, Dialect dialect, const FormatOptions& options)
        : s_(text), d_(dialect), o_(options), t_(Significant(text, dialect)) {
        if (o_.indent < 1) o_.indent = 1;
    }

    std::wstring Run() {
        for (i_ = 0; i_ < t_.size(); ++i_) Step();
        // Up to the last token's end, not to its last non-blank: an unterminated string or
        // comment runs to the end of the text, line breaks and all.
        out_.resize(end_);
        return out_;
    }

private:
    // Frames, innermost last. Block .. Exception are PL/SQL (or MySQL routine) structure, whose
    // statements are indented under them; Case and Paren are inside a statement.
    enum class K { Block, Decl, If, Loop, Exception, Case, Paren };
    struct Frame {
        K k;
        int level = 0;  // the indent of its opening line, where its END goes
        bool subquery = false, list = false, repeat = false;
        bool statement = false;  // a Case that is PL/SQL's CASE statement, laid out as IF is
    };
    // A query being laid out: its clauses at base, their contents one in. depth: st_.size() when
    // it began, so a parenthesis or CASE opened since is "inside" and laid out inline.
    struct Query {
        int base = 0;
        size_t depth = 0;
        std::wstring first, clause;
        bool between = false;  // a BETWEEN's AND is still to come: not a condition's
    };

    std::wstring_view s_;
    Dialect d_;
    FormatOptions o_;
    std::vector<Tok> t_;
    size_t i_ = 0;
    std::wstring out_;
    size_t end_ = 0;  // where the last token written ends
    bool lastOperator_ = false;  // ... and it was an operator
    bool lineEmpty_ = true;
    int lineLevel_ = 0;
    std::vector<Frame> st_;
    std::vector<Query> qs_;
    bool stmtStart_ = true, pendingBreak_ = false, header_ = false, createTable_ = false, unary_ = false;
    std::wstring stmtFirst_;

    std::wstring_view Text(size_t i) const { return s_.substr(t_[i].begin, t_[i].end - t_[i].begin); }
    // Upper case, for a word; empty for anything else, or past the end.
    std::wstring Word(size_t i) const {
        if (i >= t_.size()) return {};
        const TokenKind k = t_[i].kind;
        if (k != TokenKind::Keyword && k != TokenKind::Identifier && k != TokenKind::Function) return {};
        return ToUpperAscii(Text(i));
    }
    bool Kw(size_t i, std::wstring_view w) const { return i < t_.size() && t_[i].kind == TokenKind::Keyword && Word(i) == w; }
    bool Is(size_t i, std::wstring_view x) const { return i < t_.size() && Text(i) == x; }

    Frame* Top() { return st_.empty() ? nullptr : &st_.back(); }
    bool InQuery() const { return !qs_.empty() && qs_.back().depth == st_.size(); }

    int StmtLevel() const {
        for (size_t j = st_.size(); j-- > 0;) {
            switch (st_[j].k) {
                case K::Exception: return st_[j].level + 2;
                case K::Case:
                    if (!st_[j].statement) continue;
                    return st_[j].level + 2;
                case K::Paren: continue;
                default: return st_[j].level + 1;
            }
        }
        return 0;
    }
    int ContentLevel() const {
        if (InQuery()) return qs_.back().base + 1;
        if (!st_.empty() && st_.back().k == K::Paren) return st_.back().level + 1;
        return StmtLevel() + (stmtStart_ ? 0 : 1);
    }

    // MySQL reads "--" as a comment only before a blank, so "--" written as two minus signs
    // must never be followed by one: a line break there would comment out the rest of the line.
    bool DashesEnd() const {
        return d_ == Dialect::MySql && end_ >= 2 && end_ == out_.size() && out_.compare(end_ - 2, 2, L"--") == 0 &&
               !t_.empty() && i_ < t_.size() && lastOperator_;
    }

    void NewLine(int level, bool blank = false) {
        if (DashesEnd()) return;  // stays on the line: see DashesEnd
        while (!out_.empty() && out_.back() == L' ') out_.pop_back();
        if (!out_.empty() && out_.back() != L'\n') out_ += L'\n';
        if (blank && !out_.empty() && !(out_.size() >= 2 && out_[out_.size() - 2] == L'\n')) out_ += L'\n';
        out_.append(static_cast<size_t>(std::max(0, level) * o_.indent), L' ');
        lineEmpty_ = true;
        lineLevel_ = level;
    }
    void Put(std::wstring_view text, bool space) {
        if (!lineEmpty_ && space && !DashesEnd()) out_ += L' ';
        lastOperator_ = i_ < t_.size() && t_[i_].kind == TokenKind::Operator;
        unary_ = false;  // Plain sets it again, after
        out_ += text;
        lineEmpty_ = false;
        end_ = out_.size();
    }

    // A known function's name before its "(": a call, wherever the "(" is. The lexer says so only
    // when the "(" is on the same line, so "nvl" then "(" on the next line would read as a name
    // the first time and a call once formatted - and format differently the second time.
    bool CallAt(size_t i) const {
        const TokenKind k = t_[i].kind;
        if (k == TokenKind::Function) return true;
        return (k == TokenKind::Identifier || k == TokenKind::Keyword) && Is(i + 1, L"(") && IsFunctionName(Text(i));
    }

    std::wstring Cased(size_t i) const {
        std::wstring x(Text(i));
        const TokenKind k = CallAt(i) ? TokenKind::Function : t_[i].kind;
        FormatOptions::Case c = FormatOptions::Case::Keep;
        if (k == TokenKind::Keyword || k == TokenKind::Function) c = o_.keywords;
        if (k == TokenKind::Identifier) c = o_.identifiers;
        if (k == TokenKind::Keyword) {
            // A keyword used as a name keeps its case: before a "." it qualifies one, and in
            // MySQL a table named like a keyword ("status", "user") is case-sensitive on a
            // server whose file names are.
            const std::wstring prev = i > 0 ? Word(i - 1) : std::wstring();
            if (Is(i + 1, L".") ||
                (d_ == Dialect::MySql && OneOf(prev, {L"FROM", L"JOIN", L"INTO", L"UPDATE", L"TABLE"})))
                c = FormatOptions::Case::Keep;
        }
        if (c == FormatOptions::Case::Upper) return ToUpperAscii(x);
        if (c == FormatOptions::Case::Lower)
            for (wchar_t& ch : x)
                if (ch >= L'A' && ch <= L'Z') ch = static_cast<wchar_t>(ch - L'A' + L'a');
        return x;
    }

    bool SpaceBefore(size_t i) const {
        if (lineEmpty_ || i == 0) return false;
        const std::wstring_view cur = Text(i), prev = Text(i - 1);
        const bool curOp = t_[i].kind == TokenKind::Operator, prevOp = t_[i - 1].kind == TokenKind::Operator;
        const bool curPunct = t_[i].kind == TokenKind::Punctuation, prevPunct = t_[i - 1].kind == TokenKind::Punctuation;
        // Two operators, or an operator against punctuation other than ( ) and ",": as written.
        if ((curOp && prevOp) || (curOp && prevPunct && !OneOf(prev, {L"(", L")", L","})) ||
            (prevOp && curPunct && !OneOf(cur, {L"(", L")", L","})))
            return t_[i].spaced;
        if (unary_) return false;
        if (OneOf(cur, {L",", L";", L")"})) return false;
        if (prev == L"(") return false;
        if (cur == L"." || prev == L".") return t_[i].spaced;
        if (prev == L",") return true;
        if (cur == L"(") {
            if (CallAt(i - 1)) return false;
            // "IN (", "EXISTS (": spaced. VALUES as written: it is MySQL's VALUES(col) too. A type's "VARCHAR(40)", or a name's call "f(" or
            // column list "t (a, b)": as written.
            if (t_[i - 1].kind == TokenKind::Keyword &&
                OneOf(ToUpperAscii(prev), {L"IN", L"AS", L"ON", L"EXISTS", L"AND", L"OR", L"NOT", L"USING",
                                           L"FROM", L"JOIN", L"WHERE", L"SELECT", L"THEN", L"ELSE", L"WHEN", L"RETURN",
                                           L"INTO", L"OVER", L"ANY", L"ALL", L"SOME", L"IS"}))
                return true;
            return t_[i].spaced;
        }
        if (curOp) return SpacedOperator(cur) || t_[i].spaced;
        if (prevOp) return SpacedOperator(prev) || t_[i].spaced;
        return t_[i].spaced;
    }

    bool UnaryAt(size_t i) const {
        if (!OneOf(Text(i), {L"+", L"-"})) return false;
        if (i == 0) return true;
        const TokenKind k = t_[i - 1].kind;
        return k == TokenKind::Operator || k == TokenKind::Keyword || OneOf(Text(i - 1), {L"(", L","});
    }

    void Plain(size_t i) {
        const bool unary = UnaryAt(i);
        Put(Cased(i), SpaceBefore(i));
        unary_ = unary;
    }

    void ResetStatement() {
        while (!st_.empty() && st_.back().k == K::Paren) st_.pop_back();
        while (!qs_.empty() && qs_.back().depth >= st_.size()) qs_.pop_back();
        stmtStart_ = true;
        header_ = createTable_ = unary_ = false;
    }

    // After CREATE: [OR REPLACE] [EDITIONABLE ...] PROCEDURE / FUNCTION / PACKAGE [BODY] /
    // TYPE BODY - a unit whose IS or AS begins its declarations. Not a trigger: its header has
    // "REFERENCING NEW AS n", and its declarations, if any, come after DECLARE.
    bool PlSqlUnit(size_t i) const {
        for (size_t j = i + 1; j < t_.size() && j < i + 8; ++j) {
            const std::wstring w = Word(j);
            if (OneOf(w, {L"PROCEDURE", L"FUNCTION", L"PACKAGE"})) return d_ == Dialect::Oracle;
            if (w == L"TYPE") return Kw(j + 1, L"BODY") && d_ == Dialect::Oracle;
            if (!OneOf(w, {L"OR", L"REPLACE", L"EDITIONABLE", L"NONEDITIONABLE", L"EDITIONING"})) return false;
        }
        return false;
    }
    bool CreatesTable(size_t i) const {
        for (size_t j = i + 1; j < t_.size() && j < i + 5; ++j) {
            if (Kw(j, L"TABLE")) return true;
            if (Is(j, L"(")) return false;
        }
        return false;
    }

    void Comma(int level) {
        // At the start of a line already (a line comment ended the last one): leading, whatever
        // the setting, or the comma would have a line to itself.
        if (o_.commaFirst || lineEmpty_) {
            NewLine(level);
            Put(L",", false);
        } else {
            Put(L",", false);
            NewLine(level);
        }
    }

    void Step() {
        const size_t i = i_;
        const Tok& t = t_[i];
        const std::wstring_view x = Text(i);

        if (t.kind == TokenKind::Comment) {
            if (pendingBreak_ || t.newlines > 0) NewLine(stmtStart_ ? StmtLevel() : ContentLevel(), t.newlines > 1);
            // Spaced only as written: in MySQL "--" is a comment only before a blank, so a space
            // put before "--" at the end of "-----" would start the comment one dash sooner.
            Put(x, t.spaced);
            pendingBreak_ = x.rfind(L"/*", 0) != 0;  // anything else runs to the end of its line
            return;
        }
        if (pendingBreak_) {
            NewLine(stmtStart_ ? StmtLevel() : ContentLevel());
            pendingBreak_ = false;
        }
        if (t.kind == TokenKind::Delimiter && x != L";") {
            // SQL*Plus's "/", a MySQL DELIMITER line, or a changed delimiter ("$$").
            const bool ownLine = x == L"/" || (x.size() >= 9 && EqualsNoCase(x.substr(0, 9), L"DELIMITER"));
            if (ownLine) NewLine(0);
            Put(x, !ownLine && t.spaced);
            st_.clear();
            qs_.clear();
            ResetStatement();
            return;
        }
        if (x == L";") {
            Put(x, false);
            ResetStatement();
            return;
        }

        const std::wstring w = Word(i);
        if (stmtStart_) {
            stmtStart_ = false;
            NewLine(StmtLevel(), t.newlines > 1);
            stmtFirst_ = w;
            if (d_ == Dialect::Oracle && (SqlPlusCommand(w) || x == L"@" || x == L"@@")) {
                // The line as written, to its end.
                Put(x, false);
                while (i_ + 1 < t_.size() && t_[i_ + 1].newlines == 0) {
                    ++i_;
                    Put(Text(i_), t_[i_].spaced);
                }
                ResetStatement();
                return;
            }
            if (w == L"CREATE") {
                header_ = PlSqlUnit(i);
                createTable_ = CreatesTable(i);
            }
            if (OneOf(w, {L"PROCEDURE", L"FUNCTION"}) && Top() && Top()->k == K::Decl) header_ = true;  // in a package body
        }

        const bool kw = t.kind == TokenKind::Keyword;
        Frame* top = Top();
        const bool structural = !top || (top->k != K::Paren && top->k != K::Case);

        if (kw && w == L"END") {
            if (top && top->k == K::Case) {
                const int level = top->level;
                const bool statement = top->statement;
                st_.pop_back();
                if (lineEmpty_ || statement) NewLine(level);
                Plain(i);
                if (Kw(i + 1, L"CASE")) Put(Cased(++i_), true);  // PL/SQL's END CASE
                return;
            }
            if (top && structural) {
                if (top->k == K::Exception) st_.pop_back();
                if (!st_.empty()) {
                    const Frame f = st_.back();
                    st_.pop_back();
                    while (!qs_.empty() && qs_.back().depth > st_.size()) qs_.pop_back();
                    NewLine(f.level);
                    Put(Cased(i), false);
                    // END IF, END LOOP, END WHILE, END REPEAT, END name.
                    if (i + 1 < t_.size() &&
                        (Kw(i + 1, L"IF") || Kw(i + 1, L"LOOP") || Kw(i + 1, L"WHILE") || Kw(i + 1, L"REPEAT") ||
                         t_[i + 1].kind == TokenKind::Identifier || t_[i + 1].kind == TokenKind::Quoted))
                        Put(Cased(++i_), true);
                    return;
                }
            }
            Plain(i);
            return;
        }
        if (kw && w == L"CASE") {
            // At the start of a line inside a block: the CASE statement, whose WHEN branches hold
            // statements. Anywhere else an expression, kept on its line.
            const bool statement = lineEmpty_ && !st_.empty() && !InQuery();
            Plain(i);
            st_.push_back({K::Case, lineLevel_, false, false, false, statement});
            return;
        }
        if (kw && top && top->k == K::Case && top->statement) {
            if (w == L"WHEN" || w == L"ELSE") {
                NewLine(top->level + 1);
                Put(Cased(i), false);
                stmtStart_ = w == L"ELSE";
                return;
            }
            if (w == L"THEN") {
                Plain(i);
                stmtStart_ = true;
                return;
            }
        }
        if (kw && structural) {
            if (w == L"DECLARE" && d_ == Dialect::Oracle) {
                Plain(i);
                st_.push_back({K::Decl, lineLevel_});
                stmtStart_ = true;
                return;
            }
            if (w == L"BEGIN") {
                const std::wstring next = Word(i + 1);
                if (Is(i + 1, L";") || i + 1 >= t_.size() ||
                    OneOf(next, {L"TRANSACTION", L"WORK", L"TRAN", L"DEFERRED", L"IMMEDIATE", L"EXCLUSIVE"})) {
                    Plain(i);  // the transaction statement, not a block
                    return;
                }
                int level = StmtLevel();
                if (top && top->k == K::Decl) {
                    level = top->level;
                    st_.pop_back();
                }
                NewLine(level);
                Put(Cased(i), false);
                st_.push_back({K::Block, level});
                stmtStart_ = true;
                header_ = false;
                return;
            }
            if ((w == L"IS" || w == L"AS") && header_ && !InQuery()) {
                Plain(i);
                st_.push_back({K::Decl, StmtLevel()});
                header_ = false;
                stmtStart_ = true;
                return;
            }
            if (w == L"IF" && lineEmpty_) {
                Put(Cased(i), false);
                st_.push_back({K::If, lineLevel_});
                return;
            }
            if (w == L"THEN" && top && (top->k == K::If || top->k == K::Exception)) {
                Plain(i);
                stmtStart_ = true;
                return;
            }
            if ((w == L"ELSIF" || w == L"ELSEIF" || w == L"ELSE") && top && top->k == K::If) {
                NewLine(top->level);
                Put(Cased(i), false);
                stmtStart_ = w == L"ELSE";
                return;
            }
            if (w == L"LOOP" || (w == L"DO" && d_ == Dialect::MySql && stmtFirst_ == L"WHILE")) {
                Plain(i);
                st_.push_back({K::Loop, lineLevel_});
                stmtStart_ = true;
                return;
            }
            if (w == L"REPEAT" && lineEmpty_) {
                Put(Cased(i), false);
                st_.push_back({K::Loop, lineLevel_, false, false, true});
                stmtStart_ = true;
                return;
            }
            if (w == L"UNTIL" && top && top->k == K::Loop && top->repeat) {
                NewLine(top->level);
                Put(Cased(i), false);
                return;
            }
            if (w == L"EXCEPTION" && top && top->k == K::Block) {
                const int level = top->level;
                NewLine(level);
                Put(Cased(i), false);
                st_.push_back({K::Exception, level});
                return;
            }
            if (w == L"WHEN" && top && top->k == K::Exception) {
                NewLine(top->level + 1);
                Put(Cased(i), false);
                return;
            }
        }

        // Queries.
        if (kw && OneOf(w, {L"SELECT", L"WITH", L"INSERT", L"UPDATE", L"DELETE", L"MERGE"}) && !InQuery()) {
            // Only where a query can begin, so GRANT SELECT, INSERT ON ... stays one line.
            const std::wstring prev = i > 0 ? Word(i - 1) : std::wstring();
            if (lineEmpty_ || (i > 0 && Is(i - 1, L"(")) || OneOf(prev, {L"AS", L"IS", L"ALL"})) {
                Plain(i);
                qs_.push_back({lineLevel_, st_.size(), w, w});
                return;
            }
        }
        if (kw && InQuery()) {
            Query& q = qs_.back();
            bool clause = OneOf(w, {L"FROM", L"WHERE", L"GROUP", L"HAVING", L"ORDER", L"UNION", L"INTERSECT", L"EXCEPT",
                                    L"MINUS", L"LIMIT", L"OFFSET", L"FETCH", L"VALUES", L"RETURNING", L"WINDOW",
                                    L"QUALIFY", L"CONNECT"});
            if (w == L"SELECT" || w == L"WITH") clause = true;  // after UNION, or INSERT ... SELECT
            if (w == L"START" && Kw(i + 1, L"WITH")) clause = true;
            if (w == L"WITH" && i > 0 && Kw(i - 1, L"START")) clause = false;  // START WITH is one clause
            // MERGE's branches each a line; its INSERT's VALUES stays with the INSERT.
            if (q.first == L"MERGE" && (w == L"USING" || w == L"WHEN")) clause = true;
            if (q.first == L"MERGE" && w == L"VALUES") clause = false;
            // Any other VALUES is MySQL's VALUES(col) function, in ON DUPLICATE KEY UPDATE.
            if (w == L"VALUES" && q.clause != q.first) clause = false;  // only straight after INSERT INTO t (...)
            if (w == L"ON" && Kw(i + 1, L"DUPLICATE")) clause = true;
            if (w == L"FOR" && Kw(i + 1, L"UPDATE")) clause = true;
            if (w == L"INTO" && (q.first == L"SELECT" || q.first == L"WITH")) clause = true;
            if (w == L"SET" && q.first == L"UPDATE") clause = true;
            if (w == L"FROM" && q.first == L"DELETE" && q.clause == L"DELETE") clause = false;  // DELETE FROM t
            if (clause) {
                NewLine(q.base);
                Put(Cased(i), false);
                q.clause = w;
                q.between = false;
                return;
            }
            static const std::initializer_list<std::wstring_view> kJoinWords = {L"LEFT", L"RIGHT", L"FULL", L"INNER",
                                                                                 L"CROSS", L"NATURAL", L"OUTER"};
            const std::wstring prev = i > 0 ? Word(i - 1) : std::wstring();
            if ((w == L"JOIN" && !OneOf(prev, kJoinWords)) ||
                (OneOf(w, kJoinWords) && w != L"OUTER" && !OneOf(prev, kJoinWords) &&
                 (Kw(i + 1, L"JOIN") || Kw(i + 1, L"OUTER") || Kw(i + 2, L"JOIN")))) {
                NewLine(q.base);
                Put(Cased(i), false);
                return;
            }
            if (w == L"BETWEEN") {
                q.between = true;
                Plain(i);
                return;
            }
            if (w == L"AND" || w == L"OR") {
                if (w == L"AND" && q.between) {
                    q.between = false;
                    Plain(i);
                    return;
                }
                if (o_.breakAndOr && OneOf(q.clause, {L"WHERE", L"HAVING", L"FROM", L"CONNECT", L"START"})) {
                    NewLine(q.base + 1);
                    Put(Cased(i), false);
                    return;
                }
            }
        }

        if (x == L",") {
            if (top && top->k == K::Paren && top->list) {
                Comma(top->level + 1);
                return;
            }
            if (InQuery()) {
                const Query& q = qs_.back();
                if (OneOf(q.clause, {L"SELECT", L"GROUP", L"ORDER", L"SET", L"VALUES", L"FROM", L"WITH", L"INTO",
                                     L"RETURNING", L"WINDOW"})) {
                    Comma(q.clause == L"WITH" ? q.base : q.base + 1);
                    return;
                }
            }
            Put(x, false);
            return;
        }
        if (x == L"(") {
            const bool sub = Kw(i + 1, L"SELECT") || Kw(i + 1, L"WITH");
            bool list = false;
            if (createTable_) {  // the first parenthesis of CREATE TABLE: its columns, one a line
                list = true;
                createTable_ = false;
            }
            Plain(i);
            st_.push_back({K::Paren, lineLevel_, sub, list});
            if (sub || list) NewLine(lineLevel_ + 1);
            return;
        }
        if (x == L")") {
            if (top && top->k == K::Paren) {
                const Frame f = *top;
                st_.pop_back();
                while (!qs_.empty() && qs_.back().depth > st_.size()) qs_.pop_back();
                if (f.subquery || f.list) NewLine(f.level);
            }
            Put(x, false);
            unary_ = false;
            return;
        }
        Plain(i);
    }
};

// The same tokens in the same order, case aside where case does not matter.
bool SameTokens(std::wstring_view a, std::wstring_view b, Dialect dialect) {
    const auto ta = Significant(a, dialect), tb = Significant(b, dialect);
    if (ta.size() != tb.size()) return false;
    for (size_t i = 0; i < ta.size(); ++i) {
        // A word's kind can change with the space before a "(" ("count (" is a keyword, "count("
        // a call); it is still the same word.
        auto word = [](TokenKind k) { return k == TokenKind::Keyword || k == TokenKind::Identifier || k == TokenKind::Function; };
        if (ta[i].kind != tb[i].kind && !(word(ta[i].kind) && word(tb[i].kind))) return false;
        const std::wstring_view x = a.substr(ta[i].begin, ta[i].end - ta[i].begin);
        const std::wstring_view y = b.substr(tb[i].begin, tb[i].end - tb[i].begin);
        const TokenKind k = ta[i].kind;
        const bool folds = word(k);
        if (k == TokenKind::Comment) {
            // A line comment loses the blanks at its end with the line's: nothing reads them.
            auto rtrim = [](std::wstring_view v) {
                while (!v.empty() && (v.back() == L' ' || v.back() == L'\t')) v.remove_suffix(1);
                return v;
            };
            if (rtrim(x) != rtrim(y)) return false;
            continue;
        }
        if (folds ? !EqualsNoCase(x, y) : x != y) return false;
    }
    return true;
}

}  // namespace

FormatResult FormatSql(std::wstring_view text, Dialect dialect, const FormatOptions& options) {
    FormatResult r;
    r.text = Formatter(text, dialect, options).Run();
    if (!SameTokens(text, r.text, dialect)) {
        r.rejected = std::move(r.text);
        r.text.assign(text);
        r.ok = false;
    }
    return r;
}

}  // namespace sqc
