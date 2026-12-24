#pragma once

// Find and replace in the SQL editor (issue #83): the searching, in Core so that what users
// notice when it is wrong - whole words, case, regex groups, wrap-around, replace-all - is
// unit tested. The UI's find bar only keeps the options and draws the matches.
//
// Everything works on offsets into TextBuffer::GetText() ("\n"-joined lines), which
// TextBuffer::PosOf / OffsetOf turn into line and column.

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace sqc {

struct FindOptions {
    bool matchCase = false;
    bool wholeWord = false;  // also applies to a regex: the match must start and end at word edges
    bool regex = false;      // ECMAScript, with ^ and $ at line ends
    bool operator==(const FindOptions&) const = default;
};

struct TextMatch {
    uint32_t offset = 0, length = 0;
    uint32_t End() const { return offset + length; }
};

struct FindResult {
    std::vector<TextMatch> matches;  // in order, never overlapping, never empty
    std::string error;               // an invalid regex, said for the find bar; matches is then empty
    bool truncated = false;          // stopped at the limit
};

// The matches of pattern in text[from, to). An empty pattern finds nothing. A regex that can
// match empty text (a*, ^) skips its empty matches rather than looping on them.
FindResult FindAll(std::wstring_view text, std::wstring_view pattern, const FindOptions& options, uint32_t from = 0,
                   uint32_t to = UINT32_MAX, size_t limit = 10000);

// The index of the match to go to from a selection [selStart, selEnd): forward, the first match
// that starts at or after selEnd (so a selected match moves on to the next); backward, the last
// that starts before selStart. Both wrap round. -1 when there are no matches.
int NextMatch(const std::vector<TextMatch>& matches, uint32_t selStart, uint32_t selEnd, bool backward);

// What one match is replaced with: the replacement as typed, or for a regex with $1, $& and
// $$ expanded from that match.
std::wstring ReplacementFor(std::wstring_view text, const TextMatch& match, std::wstring_view pattern,
                            std::wstring_view replacement, const FindOptions& options);

// Replace all: the span [from, to) of text that changes - from the first match to the end of
// the last - and what it becomes, so the editor applies it as one edit and so one undo step.
struct ReplaceAllResult {
    uint32_t from = 0, to = 0;
    std::wstring text;
    size_t count = 0;
};
ReplaceAllResult ReplaceAll(std::wstring_view text, std::wstring_view pattern, std::wstring_view replacement,
                            const FindOptions& options, uint32_t from = 0, uint32_t to = UINT32_MAX);

}  // namespace sqc
