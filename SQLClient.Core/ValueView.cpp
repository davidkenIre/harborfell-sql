#include "ValueView.h"

#include <cctype>
#include <cstdio>
#include <vector>

namespace sqc::value {

namespace {

bool StartsWith(std::string_view s, std::string_view p) { return s.size() >= p.size() && s.substr(0, p.size()) == p; }

std::string_view TrimLeft(std::string_view s) {
    // A UTF-8 byte order mark first, as Notepad saves it, then whitespace.
    if (StartsWith(s, "\xEF\xBB\xBF")) s.remove_prefix(3);
    while (!s.empty() && (s[0] == ' ' || s[0] == '\t' || s[0] == '\r' || s[0] == '\n')) s.remove_prefix(1);
    return s;
}

bool IsSpace(char c) { return c == ' ' || c == '\t' || c == '\r' || c == '\n'; }

// A JSON reader that writes as it reads. Depth is capped: a value nested ten thousand deep is
// more likely an attack on the stack than data anyone wants laid out.
class JsonWriter {
public:
    JsonWriter(std::string_view in, std::string& out) : s_(in), out_(out) {}

    bool Run(std::string& error) {
        Skip();
        if (!Value(0)) {
            error = error_.empty() ? Where("Not JSON") : error_;
            return false;
        }
        Skip();
        if (i_ != s_.size()) {
            error = Where("Unexpected text after the JSON value");
            return false;
        }
        return true;
    }

private:
    std::string Where(const char* what) const {
        size_t line = 1, col = 1;
        for (size_t k = 0; k < i_ && k < s_.size(); ++k) {
            if (s_[k] == '\n') {
                ++line;
                col = 1;
            } else {
                ++col;
            }
        }
        return std::string(what) + " at line " + std::to_string(line) + ", column " + std::to_string(col);
    }
    bool Fail(const char* what) {
        if (error_.empty()) error_ = Where(what);
        return false;
    }
    void Skip() {
        while (i_ < s_.size() && IsSpace(s_[i_])) ++i_;
    }
    void Newline(int depth) {
        out_ += '\n';
        out_.append(static_cast<size_t>(depth) * 2, ' ');
    }
    bool Value(int depth) {
        if (depth > 500) return Fail("Nested too deep");
        if (i_ >= s_.size()) return Fail("Expected a value");
        const char c = s_[i_];
        if (c == '{') return Container(depth, '}', true);
        if (c == '[') return Container(depth, ']', false);
        if (c == '"') return String();
        if (c == '-' || (c >= '0' && c <= '9')) return Number();
        for (std::string_view word : {"true", "false", "null"})
            if (s_.substr(i_, word.size()) == word) {
                out_ += word;
                i_ += word.size();
                return true;
            }
        return Fail("Expected a value");
    }
    bool Container(int depth, char close, bool object) {
        out_ += s_[i_++];
        Skip();
        if (i_ < s_.size() && s_[i_] == close) {  // {} and [] stay on one line
            out_ += s_[i_++];
            return true;
        }
        for (;;) {
            Newline(depth + 1);
            Skip();
            if (object) {
                if (i_ >= s_.size() || s_[i_] != '"') return Fail("Expected a member name in quotes");
                if (!String()) return false;
                Skip();
                if (i_ >= s_.size() || s_[i_] != ':') return Fail("Expected ':'");
                ++i_;
                out_ += ": ";
                Skip();
            }
            if (!Value(depth + 1)) return false;
            Skip();
            if (i_ < s_.size() && s_[i_] == ',') {
                ++i_;
                out_ += ',';
                continue;
            }
            if (i_ < s_.size() && s_[i_] == close) {
                Newline(depth);
                out_ += s_[i_++];
                return true;
            }
            return Fail(object ? "Expected ',' or '}'" : "Expected ',' or ']'");
        }
    }
    bool String() {
        const size_t start = i_++;
        while (i_ < s_.size()) {
            const char c = s_[i_];
            if (c == '"') {
                ++i_;
                out_.append(s_.substr(start, i_ - start));
                return true;
            }
            if (static_cast<unsigned char>(c) < 0x20) return Fail("A control character in a string");
            if (c == '\\') {
                if (++i_ >= s_.size()) break;
                const char e = s_[i_];
                if (e == 'u') {
                    for (int k = 1; k <= 4; ++k)
                        if (i_ + k >= s_.size() || !std::isxdigit(static_cast<unsigned char>(s_[i_ + k])))
                            return Fail("A bad \\u escape");
                    i_ += 4;
                } else if (std::string_view("\"\\/bfnrt").find(e) == std::string_view::npos) {
                    return Fail("A bad escape");
                }
            }
            ++i_;
        }
        return Fail("A string is not closed");
    }
    bool Number() {
        const size_t start = i_;
        auto digits = [&] {
            const size_t from = i_;
            while (i_ < s_.size() && s_[i_] >= '0' && s_[i_] <= '9') ++i_;
            return i_ > from;
        };
        if (s_[i_] == '-') ++i_;
        if (i_ < s_.size() && s_[i_] == '0')
            ++i_;
        else if (!digits())
            return Fail("A bad number");
        if (i_ < s_.size() && s_[i_] == '.') {
            ++i_;
            if (!digits()) return Fail("A bad number");
        }
        if (i_ < s_.size() && (s_[i_] == 'e' || s_[i_] == 'E')) {
            ++i_;
            if (i_ < s_.size() && (s_[i_] == '+' || s_[i_] == '-')) ++i_;
            if (!digits()) return Fail("A bad number");
        }
        out_.append(s_.substr(start, i_ - start));
        return true;
    }

    std::string_view s_;
    std::string& out_;
    size_t i_ = 0;
    std::string error_;
};

}  // namespace

std::string ImageFormat(std::string_view b) {
    if (StartsWith(b, "\x89PNG\r\n\x1A\n")) return "PNG";
    if (StartsWith(b, "\xFF\xD8\xFF")) return "JPEG";
    if (StartsWith(b, "GIF87a") || StartsWith(b, "GIF89a")) return "GIF";
    if (StartsWith(b, "BM") && b.size() > 14) return "BMP";
    if (StartsWith(b, std::string_view("\0\0\1\0", 4)) && b.size() > 6) return "ICO";
    if (StartsWith(b, std::string_view("II*\0", 4)) || StartsWith(b, std::string_view("MM\0*", 4))) return "TIFF";
    if (StartsWith(b, "RIFF") && b.size() >= 12 && b.substr(8, 4) == "WEBP") return "WebP";
    return {};
}

bool LooksBinary(std::string_view s) {
    size_t i = 0;
    while (i < s.size()) {
        const auto c = static_cast<unsigned char>(s[i]);
        if (c < 0x80) {
            if (c < 0x20 && c != '\t' && c != '\n' && c != '\r' && c != '\f') return true;
            ++i;
            continue;
        }
        // A UTF-8 sequence: the lead byte says how many continuation bytes follow.
        const int n = (c & 0xE0) == 0xC0 ? 1 : (c & 0xF0) == 0xE0 ? 2 : (c & 0xF8) == 0xF0 ? 3 : -1;
        if (n < 0 || c == 0xC0 || c == 0xC1) return true;    // not a lead byte, or an overlong one
        if (i + static_cast<size_t>(n) >= s.size()) return true;  // cut off
        for (int k = 1; k <= n; ++k)
            if ((static_cast<unsigned char>(s[i + k]) & 0xC0) != 0x80) return true;
        i += static_cast<size_t>(n) + 1;
    }
    return false;
}

bool FormatJson(std::string_view in, std::string& out, std::string& error) {
    std::string result;
    result.reserve(in.size() + in.size() / 4);
    if (StartsWith(in, "\xEF\xBB\xBF")) in.remove_prefix(3);
    JsonWriter w(in, result);
    if (!w.Run(error)) return false;
    out = std::move(result);
    return true;
}

bool LooksJson(std::string_view text) {
    const std::string_view t = TrimLeft(text);
    if (t.empty() || (t[0] != '{' && t[0] != '[')) return false;
    std::string out, error;
    return FormatJson(t, out, error);
}

bool LooksXml(std::string_view text) {
    const std::string_view t = TrimLeft(text);
    return t.size() > 2 && t[0] == '<' && (std::isalpha(static_cast<unsigned char>(t[1])) || t[1] == '?' || t[1] == '!' || t[1] == '_');
}

bool FormatXml(std::string_view in, std::string& out, std::string& error) {
    if (StartsWith(in, "\xEF\xBB\xBF")) in.remove_prefix(3);
    struct Token {
        enum Kind { Text, Open, Close, Empty, Other } kind;
        std::string_view text, name;
    };
    std::vector<Token> tokens;
    size_t i = 0;
    auto tagName = [](std::string_view tag, size_t from) {
        size_t e = from;
        while (e < tag.size() && !IsSpace(tag[e]) && tag[e] != '>' && tag[e] != '/') ++e;
        return tag.substr(from, e - from);
    };
    while (i < in.size()) {
        if (in[i] != '<') {
            const size_t next = in.find('<', i);
            std::string_view text = in.substr(i, next == std::string_view::npos ? std::string_view::npos : next - i);
            while (!text.empty() && IsSpace(text.front())) text.remove_prefix(1);
            while (!text.empty() && IsSpace(text.back())) text.remove_suffix(1);
            if (!text.empty()) tokens.push_back({Token::Text, text, {}});
            if (next == std::string_view::npos) break;
            i = next;
            continue;
        }
        auto until = [&](std::string_view end) -> size_t {
            const size_t e = in.find(end, i);
            return e == std::string_view::npos ? e : e + end.size();
        };
        size_t end;
        Token::Kind kind;
        if (StartsWith(in.substr(i), "<!--")) {
            end = until("-->");
            kind = Token::Other;
        } else if (StartsWith(in.substr(i), "<![CDATA[")) {
            end = until("]]>");
            kind = Token::Text;
        } else if (StartsWith(in.substr(i), "<?")) {
            end = until("?>");
            kind = Token::Other;
        } else if (StartsWith(in.substr(i), "<!")) {
            // <!DOCTYPE ...> with perhaps an internal subset in [ ]
            int bracket = 0;
            end = std::string_view::npos;
            for (size_t k = i + 2; k < in.size(); ++k) {
                if (in[k] == '[') ++bracket;
                if (in[k] == ']') --bracket;
                if (in[k] == '>' && bracket <= 0) {
                    end = k + 1;
                    break;
                }
            }
            kind = Token::Other;
        } else {
            // A tag: '>' inside a quoted attribute value does not end it.
            char quote = 0;
            end = std::string_view::npos;
            for (size_t k = i + 1; k < in.size(); ++k) {
                const char c = in[k];
                if (quote) {
                    if (c == quote) quote = 0;
                } else if (c == '"' || c == '\'') {
                    quote = c;
                } else if (c == '>') {
                    end = k + 1;
                    break;
                }
            }
            kind = in.substr(i, 2) == "</" ? Token::Close : (end != std::string_view::npos && in[end - 2] == '/') ? Token::Empty : Token::Open;
        }
        if (end == std::string_view::npos) {
            error = "A tag is not closed (at byte " + std::to_string(i) + ")";
            return false;
        }
        Token t{kind, in.substr(i, end - i), {}};
        if (kind == Token::Open || kind == Token::Empty) t.name = tagName(t.text, 1);
        if (kind == Token::Close) t.name = tagName(t.text, 2);
        if ((kind == Token::Open || kind == Token::Close || kind == Token::Empty) && t.name.empty()) {
            error = "A tag has no name (at byte " + std::to_string(i) + ")";
            return false;
        }
        tokens.push_back(t);
        i = end;
    }

    std::string result;
    result.reserve(in.size() + in.size() / 4);
    std::vector<std::string_view> open;
    auto line = [&](std::string_view text) {
        if (!result.empty()) result += '\n';
        result.append(open.size() * 2, ' ');
        result += text;
    };
    for (size_t k = 0; k < tokens.size(); ++k) {
        const Token& t = tokens[k];
        switch (t.kind) {
            case Token::Open:
                // <a>text</a> stays on one line.
                if (k + 2 < tokens.size() && tokens[k + 1].kind == Token::Text && tokens[k + 2].kind == Token::Close &&
                    tokens[k + 2].name == t.name) {
                    line(std::string(t.text) + std::string(tokens[k + 1].text) + std::string(tokens[k + 2].text));
                    k += 2;
                    break;
                }
                line(t.text);
                open.push_back(t.name);
                break;
            case Token::Close:
                if (open.empty() || open.back() != t.name) {
                    error = "</" + std::string(t.name) + "> does not close " +
                            (open.empty() ? std::string("an open element") : "<" + std::string(open.back()) + ">");
                    return false;
                }
                open.pop_back();
                line(t.text);
                break;
            default: line(t.text); break;
        }
    }
    if (!open.empty()) {
        error = "<" + std::string(open.back()) + "> is not closed";
        return false;
    }
    out = std::move(result);
    return true;
}

std::string HexLine(std::string_view bytes, size_t offset) {
    static const char digits[] = "0123456789ABCDEF";
    char head[16];
    std::snprintf(head, sizeof head, "%08zX  ", offset);
    std::string out = head;
    std::string ascii;
    for (size_t k = 0; k < kHexBytesPerLine; ++k) {
        if (k == 8) out += ' ';
        if (offset + k < bytes.size()) {
            const auto b = static_cast<unsigned char>(bytes[offset + k]);
            out += digits[b >> 4];
            out += digits[b & 15];
            out += ' ';
            ascii += b >= 0x20 && b < 0x7F ? static_cast<char>(b) : '.';
        } else {
            out += "   ";
        }
    }
    return out + " |" + ascii + "|";
}

bool ParseHex(std::string_view text, std::string& bytes) {
    if (StartsWith(text, "0x") || StartsWith(text, "0X")) text.remove_prefix(2);
    // The grid's preview of a long value ends "\xE2\x80\xA6" (an ellipsis), maybe " (N bytes)".
    if (const size_t e = text.find("\xE2\x80\xA6"); e != std::string_view::npos) text = text.substr(0, e);
    while (!text.empty() && IsSpace(text.back())) text.remove_suffix(1);
    if (text.size() % 2) return false;
    std::string out;
    out.reserve(text.size() / 2);
    auto nibble = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    for (size_t k = 0; k < text.size(); k += 2) {
        const int hi = nibble(text[k]), lo = nibble(text[k + 1]);
        if (hi < 0 || lo < 0) return false;
        out += static_cast<char>(hi * 16 + lo);
    }
    bytes = std::move(out);
    return true;
}

std::string ToHex(std::string_view bytes) {
    static const char digits[] = "0123456789ABCDEF";
    std::string out;
    out.reserve(bytes.size() * 2);
    for (char ch : bytes) {
        const auto b = static_cast<unsigned char>(ch);
        out += digits[b >> 4];
        out += digits[b & 15];
    }
    return out;
}

std::wstring FormatSize(size_t bytes) {
    if (bytes < 1024) return std::to_wstring(bytes) + (bytes == 1 ? L" byte" : L" bytes");
    wchar_t buf[32];
    const double kb = bytes / 1024.0;
    if (kb < 1024)
        std::swprintf(buf, 32, kb < 10 ? L"%.1f KB" : L"%.0f KB", kb);
    else
        std::swprintf(buf, 32, kb / 1024 < 10 ? L"%.1f MB" : L"%.0f MB", kb / 1024);
    return buf;
}

}  // namespace sqc::value
