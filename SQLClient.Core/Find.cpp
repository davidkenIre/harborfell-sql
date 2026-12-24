#include "Find.h"

#include <algorithm>
#include <cwctype>
#include <regex>

namespace sqc {

namespace {

// A word, for whole-word matching, is a SQL identifier: letters, digits, _ and Oracle's $ and #.
// Without $ and #, searching for V as a whole word would stop inside V$SESSION.
bool IsWordChar(wchar_t c) { return std::iswalnum(c) || c == L'_' || c == L'$' || c == L'#'; }

bool AtWordEdges(std::wstring_view text, size_t a, size_t b) {
    if (a > 0 && IsWordChar(text[a - 1]) && IsWordChar(text[a])) return false;
    if (b < text.size() && b > a && IsWordChar(text[b - 1]) && IsWordChar(text[b])) return false;
    return true;
}

std::wregex MakeRegex(std::wstring_view pattern, const FindOptions& o) {
    auto flags = std::regex_constants::ECMAScript | std::regex_constants::multiline;
    if (!o.matchCase) flags |= std::regex_constants::icase;
    return std::wregex(pattern.begin(), pattern.end(), flags);
}

std::string RegexError(const std::regex_error& e) {
    // std::regex_error's what() is the library's wording ("regex_error(error_brack)..."); the
    // find bar says what is wrong in the user's terms.
    switch (e.code()) {
        case std::regex_constants::error_brack: return "Unmatched [ in the expression";
        case std::regex_constants::error_paren: return "Unmatched ( in the expression";
        case std::regex_constants::error_brace: return "Unmatched { in the expression";
        case std::regex_constants::error_badrepeat: return "Nothing to repeat before * + ? or {";
        case std::regex_constants::error_escape: return "Unfinished escape (\\) in the expression";
        case std::regex_constants::error_range: return "Invalid character range in [ ]";
        case std::regex_constants::error_complexity:
        case std::regex_constants::error_stack: return "The expression is too complex for this text";
        default: return "Not a valid regular expression";
    }
}

}  // namespace

FindResult FindAll(std::wstring_view text, std::wstring_view pattern, const FindOptions& o, uint32_t from, uint32_t to,
                   size_t limit) {
    FindResult r;
    if (pattern.empty()) return r;
    const size_t end = std::min<size_t>(to, text.size());
    if (from >= end) return r;
    auto add = [&](size_t a, size_t b) {
        if (b <= a || !(!o.wholeWord || AtWordEdges(text, a, b))) return true;
        if (r.matches.size() >= limit) {
            r.truncated = true;
            return false;
        }
        r.matches.push_back({static_cast<uint32_t>(a), static_cast<uint32_t>(b - a)});
        return true;
    };
    if (!o.regex) {
        const size_t n = pattern.size();
        if (n > end - from) return r;
        for (size_t i = from; i + n <= end;) {
            bool same = true;
            for (size_t k = 0; k < n && same; ++k)
                same = o.matchCase ? text[i + k] == pattern[k] : std::towlower(text[i + k]) == std::towlower(pattern[k]);
            if (same && (!o.wholeWord || AtWordEdges(text, i, i + n))) {
                if (!add(i, i + n)) break;
                i += n;  // no overlapping matches, as in every editor
            } else {
                ++i;
            }
        }
        return r;
    }
    try {
        const std::wregex re = MakeRegex(pattern, o);
        // match_prev_avail: the search starts mid-text, so ^ and \b look at the character before.
        auto flags = from > 0 ? std::regex_constants::match_prev_avail : std::regex_constants::match_default;
        std::wcregex_iterator it(text.data() + from, text.data() + end, re, flags), stop;
        for (; it != stop; ++it) {
            const size_t a = from + static_cast<size_t>(it->position(0));
            if (!add(a, a + static_cast<size_t>(it->length(0)))) break;
        }
    } catch (const std::regex_error& e) {
        r.matches.clear();
        r.error = RegexError(e);
    }
    return r;
}

int NextMatch(const std::vector<TextMatch>& matches, uint32_t selStart, uint32_t selEnd, bool backward) {
    if (matches.empty()) return -1;
    const int n = static_cast<int>(matches.size());
    if (!backward) {
        auto it = std::lower_bound(matches.begin(), matches.end(), selEnd,
                                   [](const TextMatch& m, uint32_t off) { return m.offset < off; });
        // A match starting at selEnd is the next one: a selected match ends there.
        return it == matches.end() ? 0 : static_cast<int>(it - matches.begin());
    }
    auto it = std::lower_bound(matches.begin(), matches.end(), selStart,
                               [](const TextMatch& m, uint32_t off) { return m.offset < off; });
    return it == matches.begin() ? n - 1 : static_cast<int>(it - matches.begin()) - 1;
}

std::wstring ReplacementFor(std::wstring_view text, const TextMatch& m, std::wstring_view pattern,
                            std::wstring_view replacement, const FindOptions& o) {
    if (!o.regex) return std::wstring(replacement);
    try {
        const std::wregex re = MakeRegex(pattern, o);
        std::wcmatch found;
        const wchar_t* begin = text.data() + m.offset;
        auto flags = m.offset > 0 ? std::regex_constants::match_prev_avail : std::regex_constants::match_default;
        // Search from the match's start in the whole remaining text, not just the matched slice,
        // so lookaheads and $ see what follows it as they did when it was found.
        if (std::regex_search(begin, text.data() + text.size(), found, re, flags | std::regex_constants::match_continuous))
            return found.format(std::wstring(replacement));
    } catch (const std::regex_error&) {
    }
    return std::wstring(replacement);
}

ReplaceAllResult ReplaceAll(std::wstring_view text, std::wstring_view pattern, std::wstring_view replacement,
                            const FindOptions& o, uint32_t from, uint32_t to) {
    ReplaceAllResult r;
    const FindResult found = FindAll(text, pattern, o, from, to, SIZE_MAX);
    if (found.matches.empty()) return r;
    r.from = found.matches.front().offset;
    r.to = found.matches.back().End();
    uint32_t at = r.from;
    for (const TextMatch& m : found.matches) {
        r.text.append(text.substr(at, m.offset - at));
        r.text += ReplacementFor(text, m, pattern, replacement, o);
        at = m.End();
    }
    r.count = found.matches.size();
    return r;
}

}  // namespace sqc
