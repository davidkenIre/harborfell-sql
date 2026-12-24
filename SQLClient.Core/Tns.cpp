#include "Tns.h"

#include <cwctype>
#include <memory>

#include "Text.h"

namespace sqc::tns {

namespace {

// One (KEY = value) pair: the value is either text or a list of pairs.
struct Node {
    std::wstring key, value;
    std::vector<Node> children;
};

std::wstring Upper(std::wstring_view s) {
    std::wstring out(s);
    for (auto& c : out) c = static_cast<wchar_t>(std::towupper(c));
    return out;
}

// The text with comments gone. A '#' starts one anywhere outside a quoted value; the client
// has no quoting worth the name in tnsnames.ora, but a double-quoted path in an IFILE can hold
// one, so quotes are respected.
std::wstring StripComments(std::wstring_view text) {
    std::wstring out;
    out.reserve(text.size());
    bool quoted = false, comment = false;
    for (wchar_t c : text) {
        if (comment) {
            if (c == L'\n') {
                comment = false;
                out += c;
            }
            continue;
        }
        if (c == L'"') quoted = !quoted;
        if (c == L'#' && !quoted) {
            comment = true;
            continue;
        }
        out += c;
    }
    return out;
}

class Parser {
public:
    explicit Parser(const std::wstring& text) : s_(text) {}

    File Run() {
        File f;
        for (;;) {
            SkipSpace();
            if (i_ >= s_.size()) break;
            const size_t start = i_;
            // The names, up to '=': "A, B.WORLD".
            std::wstring names;
            while (i_ < s_.size() && s_[i_] != L'=' && s_[i_] != L'(') names += s_[i_++];
            if (i_ >= s_.size() || s_[i_] != L'=') {
                f.problems.push_back(L"line " + std::to_wstring(Line(start)) + L": expected NAME = (DESCRIPTION = ...)");
                SkipToNextEntry(start);
                continue;
            }
            ++i_;  // '='
            SkipSpace();
            std::vector<std::wstring> aliases;
            for (const auto& part : Split(names, L',')) {
                const std::wstring a(TrimView(part));
                if (!a.empty()) aliases.push_back(a);
            }
            if (i_ < s_.size() && s_[i_] == L'(') {
                const size_t open = i_;
                std::vector<Node> nodes;
                std::wstring problem;
                while (i_ < s_.size() && s_[i_] == L'(') {
                    Node n;
                    if (!ParseNode(n, problem)) break;
                    nodes.push_back(std::move(n));
                    SkipSpace();
                }
                if (!problem.empty()) {
                    f.problems.push_back(L"line " + std::to_wstring(Line(open)) + L": " + problem);
                    SkipToNextEntry(start);
                    continue;
                }
                const std::wstring descriptor = OneLine(std::wstring_view(s_).substr(open, i_ - open));
                for (const auto& a : aliases) {
                    if (EqualsNoCase(a, L"IFILE")) continue;  // IFILE = (x) is not a thing; ignore
                    Entry e;
                    e.alias = a;
                    e.descriptor = descriptor;
                    for (const auto& n : nodes) Fill(e, n);
                    f.entries.push_back(std::move(e));
                }
            } else {
                // A bare value: IFILE = path, or a parameter this file has no business with.
                std::wstring value;
                while (i_ < s_.size() && s_[i_] != L'\n') value += s_[i_++];
                value = std::wstring(TrimView(value));
                if (value.size() >= 2 && value.front() == L'"' && value.back() == L'"') value = value.substr(1, value.size() - 2);
                for (const auto& a : aliases)
                    if (EqualsNoCase(a, L"IFILE") && !value.empty()) f.includes.push_back(value);
            }
        }
        return f;
    }

private:
    const std::wstring& s_;
    size_t i_ = 0;

    void SkipSpace() {
        while (i_ < s_.size() && std::iswspace(s_[i_])) ++i_;
    }

    int Line(size_t at) const {
        int n = 1;
        for (size_t k = 0; k < at && k < s_.size(); ++k)
            if (s_[k] == L'\n') ++n;
        return n;
    }

    // After a problem in the entry that began at `from`: on to the next line after that one
    // which starts in column 0 with a name, which is how every entry in a real file begins
    // (continuation lines are indented or start with a parenthesis). From the entry's start, not
    // where the parser gave up: an unclosed parenthesis runs on into the next entry.
    void SkipToNextEntry(size_t from) {
        i_ = from;
        while (i_ < s_.size()) {
            const size_t nl = s_.find(L'\n', i_);
            if (nl == std::wstring::npos) {
                i_ = s_.size();
                return;
            }
            i_ = nl + 1;
            if (i_ < s_.size() && !std::iswspace(s_[i_]) && s_[i_] != L'(' && s_[i_] != L')') return;
        }
    }

    // "(KEY = value)" or "(KEY = (A = 1)(B = 2))", at s_[i_] == '('.
    bool ParseNode(Node& n, std::wstring& problem) {
        ++i_;  // '('
        SkipSpace();
        while (i_ < s_.size() && s_[i_] != L'=' && s_[i_] != L'(' && s_[i_] != L')') n.key += s_[i_++];
        n.key = Upper(TrimView(n.key));
        if (i_ >= s_.size() || s_[i_] != L'=') {
            problem = n.key.empty() ? L"a parenthesis with no KEY = in it" : L"no = after " + n.key;
            return false;
        }
        ++i_;
        SkipSpace();
        if (i_ < s_.size() && s_[i_] == L'(') {
            while (i_ < s_.size() && s_[i_] == L'(') {
                Node child;
                if (!ParseNode(child, problem)) return false;
                n.children.push_back(std::move(child));
                SkipSpace();
            }
        } else {
            while (i_ < s_.size() && s_[i_] != L')' && s_[i_] != L'(') n.value += s_[i_++];
            n.value = std::wstring(TrimView(n.value));
        }
        if (i_ >= s_.size() || s_[i_] != L')') {
            problem = L"no closing parenthesis for " + n.key;
            return false;
        }
        ++i_;
        return true;
    }

    // Every ADDRESS counts; the first one with a host gives the host and its own port (the
    // client's default, 1521, when it names none). Host and port are taken from one ADDRESS
    // together, never a host from one and a port from another.
    static void Fill(Entry& e, const Node& n) {
        if (n.key == L"ADDRESS") {
            ++e.addresses;
            std::wstring host;
            int port = 0;
            HostPort(n, host, port);
            if (e.host.empty() && !host.empty()) {
                e.host = host;
                e.port = port ? port : 1521;
            }
            return;
        }
        if (n.key == L"SERVICE_NAME" && e.service.empty()) e.service = n.value;
        if (n.key == L"SID" && e.sid.empty()) e.sid = n.value;
        for (const auto& c : n.children) Fill(e, c);
    }

    static void HostPort(const Node& n, std::wstring& host, int& port) {
        if (n.key == L"HOST" && host.empty()) host = n.value;
        if (n.key == L"PORT" && port == 0) {
            int v = 0;
            for (wchar_t c : n.value) {
                if (c < L'0' || c > L'9' || v > 65535) {
                    v = 0;
                    break;
                }
                v = v * 10 + (c - L'0');
            }
            if (v > 0 && v <= 65535) port = v;
        }
        for (const auto& c : n.children) HostPort(c, host, port);
    }
    static std::wstring OneLine(std::wstring_view text) {
        std::wstring out;
        bool space = false;
        for (wchar_t c : text) {
            if (std::iswspace(c)) {
                space = true;
                continue;
            }
            // No space next to a parenthesis or '=': "(ADDRESS=(HOST=x))", as it is usually quoted.
            if (space && !out.empty() && out.back() != L'(' && out.back() != L'=' && c != L')' && c != L'=' && c != L'(') out += L' ';
            space = false;
            out += c;
        }
        return out;
    }

    static std::vector<std::wstring> Split(const std::wstring& s, wchar_t sep) {
        std::vector<std::wstring> out(1);
        for (wchar_t c : s) {
            if (c == sep)
                out.emplace_back();
            else
                out.back() += c;
        }
        return out;
    }
};

}  // namespace

File Parse(std::wstring_view text) {
    const std::wstring clean = StripComments(text);
    return Parser(clean).Run();
}

std::wstring Summary(const Entry& e) {
    if (e.host.empty()) return e.descriptor;
    std::wstring s = e.host + L":" + std::to_wstring(e.port ? e.port : 1521);
    if (!e.service.empty())
        s += L"/" + e.service;
    else if (!e.sid.empty())
        s += L" (SID " + e.sid + L")";
    if (e.addresses > 1) s += L"  \u00B7  " + std::to_wstring(e.addresses) + L" addresses";
    return s;
}

const Entry* Find(const std::vector<Entry>& entries, std::wstring_view alias) {
    const std::wstring a(TrimView(alias));
    for (const auto& e : entries)
        if (EqualsNoCase(e.alias, a)) return &e;
    if (a.find(L'.') != std::wstring::npos) return nullptr;
    const Entry* only = nullptr;
    for (const auto& e : entries) {
        const size_t dot = e.alias.find(L'.');
        if (dot == a.size() && EqualsNoCase(std::wstring_view(e.alias).substr(0, dot), a)) {
            if (only) return nullptr;  // two domains: the client would need NAMES.DEFAULT_DOMAIN to choose
            only = &e;
        }
    }
    return only;
}

}  // namespace sqc::tns
