#include "Update.h"

#include <array>
#include <cwctype>

#include "Json.h"
#include "Text.h"

namespace sqc::update {

namespace {

// Up to four dot-separated non-negative numbers; at least three, as version.json writes.
std::optional<std::array<unsigned long, 4>> ParseVersion(std::wstring_view text) {
    std::array<unsigned long, 4> parts{};
    size_t count = 0, i = 0;
    while (true) {
        if (count == parts.size() || i >= text.size() || !std::iswdigit(text[i])) return std::nullopt;
        unsigned long n = 0;
        size_t digits = 0;
        while (i < text.size() && std::iswdigit(text[i])) {
            if (++digits > 9) return std::nullopt;  // no field is ever that long; keeps n in range
            n = n * 10 + (text[i++] - L'0');
        }
        parts[count++] = n;
        if (i == text.size()) break;
        if (text[i++] != L'.') return std::nullopt;
    }
    if (count < 3) return std::nullopt;
    return parts;
}

}  // namespace

std::optional<Manifest> ParseManifest(std::string_view utf8) {
    json::Value root;
    try {
        root = json::Parse(utf8);
    } catch (const json::ParseError&) {
        return std::nullopt;
    }
    if (!root.IsObject()) return std::nullopt;
    Manifest m;
    m.version = Widen(root.Get("Version").AsString());
    m.file = Widen(root.Get("File").AsString());
    m.sha256 = Widen(root.Get("Sha256").AsString());
    for (wchar_t& c : m.sha256) c = static_cast<wchar_t>(std::towlower(c));
    if (m.version.empty() || !ParseVersion(m.version)) return std::nullopt;
    return m;
}

bool IsNewer(std::wstring_view candidate, std::wstring_view installed) {
    const auto a = ParseVersion(candidate), b = ParseVersion(installed);
    return a && b && *a > *b;
}

bool ShouldOffer(std::wstring_view candidate, std::wstring_view installed, OfferLevel level) {
    const auto a = ParseVersion(candidate), b = ParseVersion(installed);
    if (!a || !b || !(*a > *b)) return false;
    switch (level) {
        case OfferLevel::EveryBuild: return true;
        case OfferLevel::MinorAndMajor: return (*a)[0] > (*b)[0] || ((*a)[0] == (*b)[0] && (*a)[1] > (*b)[1]);
        case OfferLevel::MajorOnly: return (*a)[0] > (*b)[0];
        case OfferLevel::Never: return false;
    }
    return false;
}

std::wstring InstallerPath(std::wstring_view root, std::wstring_view file) {
    std::wstring path(root);
    while (!path.empty() && (path.back() == L'\\' || path.back() == L'/')) path.pop_back();
    size_t start = 0;
    while (start <= file.size()) {
        size_t end = file.find_first_of(L"/\\", start);
        if (end == std::wstring_view::npos) end = file.size();
        if (end > start) {
            path += L'\\';
            path.append(file.substr(start, end - start));
        }
        start = end + 1;
    }
    return path;
}

std::wstring InstallerUrl(std::wstring_view site, std::wstring_view file) {
    if (site.empty() || site.back() != L'/' || file.empty() || file.front() == L'/') return {};
    // A plain relative path: segments of letters, digits and "._-" only. That rules out a scheme
    // ("https:"), a host ("//evil"), "..", backslashes, queries, fragments and escapes at once.
    size_t start = 0;
    while (start <= file.size()) {
        size_t end = file.find(L'/', start);
        if (end == std::wstring_view::npos) end = file.size();
        const std::wstring_view segment = file.substr(start, end - start);
        if (segment.empty() || segment == L"." || segment == L"..") return {};
        for (wchar_t c : segment)
            if (!((c >= L'a' && c <= L'z') || (c >= L'A' && c <= L'Z') || (c >= L'0' && c <= L'9') || c == L'.' ||
                  c == L'_' || c == L'-'))
                return {};
        start = end + 1;
    }
    return std::wstring(site) + std::wstring(file);
}

}  // namespace sqc::update
