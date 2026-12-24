#include "Json.h"

#include <charconv>
#include <cmath>
#include <cstdio>

namespace sqc::json {

namespace {

const Value& NullValue() {
    static const Value null;
    return null;
}

const std::string& EmptyString() {
    static const std::string empty;
    return empty;
}

void AppendUtf8(std::string& out, uint32_t cp) {
    if (cp < 0x80) {
        out += static_cast<char>(cp);
    } else if (cp < 0x800) {
        out += static_cast<char>(0xC0 | (cp >> 6));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else if (cp < 0x10000) {
        out += static_cast<char>(0xE0 | (cp >> 12));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    } else {
        out += static_cast<char>(0xF0 | (cp >> 18));
        out += static_cast<char>(0x80 | ((cp >> 12) & 0x3F));
        out += static_cast<char>(0x80 | ((cp >> 6) & 0x3F));
        out += static_cast<char>(0x80 | (cp & 0x3F));
    }
}

class Parser {
public:
    explicit Parser(std::string_view s) : s_(s) {}

    Value ParseDocument() {
        Value v = ParseValue(0);
        SkipSpace();
        if (pos_ != s_.size()) Fail("unexpected text after the value");
        return v;
    }

private:
    [[noreturn]] void Fail(const char* what) const {
        throw ParseError(std::string("JSON: ") + what + " at offset " + std::to_string(pos_));
    }

    void SkipSpace() {
        while (pos_ < s_.size() && (s_[pos_] == ' ' || s_[pos_] == '\t' || s_[pos_] == '\n' || s_[pos_] == '\r')) ++pos_;
    }

    bool Consume(std::string_view word) {
        if (s_.substr(pos_, word.size()) != word) return false;
        pos_ += word.size();
        return true;
    }

    Value ParseValue(int depth) {
        // Deep nesting is never legitimate in API traffic; refuse rather than overflow the stack.
        if (depth > 200) Fail("nesting too deep");
        SkipSpace();
        if (pos_ >= s_.size()) Fail("unexpected end");
        const char c = s_[pos_];
        if (c == '{') return ParseObject(depth);
        if (c == '[') return ParseArray(depth);
        if (c == '"') return Value(ParseString());
        if (Consume("true")) return Value(true);
        if (Consume("false")) return Value(false);
        if (Consume("null")) return Value();
        if (c == '-' || (c >= '0' && c <= '9')) return ParseNumber();
        Fail("unexpected character");
    }

    Value ParseObject(int depth) {
        ++pos_;
        Value v = Value::MakeObject();
        SkipSpace();
        if (pos_ < s_.size() && s_[pos_] == '}') {
            ++pos_;
            return v;
        }
        for (;;) {
            SkipSpace();
            if (pos_ >= s_.size() || s_[pos_] != '"') Fail("expected a member name");
            std::string key = ParseString();
            SkipSpace();
            if (pos_ >= s_.size() || s_[pos_] != ':') Fail("expected ':'");
            ++pos_;
            v[key] = ParseValue(depth + 1);
            SkipSpace();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == '}') {
                ++pos_;
                return v;
            }
            Fail("expected ',' or '}'");
        }
    }

    Value ParseArray(int depth) {
        ++pos_;
        Value v = Value::MakeArray();
        SkipSpace();
        if (pos_ < s_.size() && s_[pos_] == ']') {
            ++pos_;
            return v;
        }
        for (;;) {
            v.Push(ParseValue(depth + 1));
            SkipSpace();
            if (pos_ < s_.size() && s_[pos_] == ',') {
                ++pos_;
                continue;
            }
            if (pos_ < s_.size() && s_[pos_] == ']') {
                ++pos_;
                return v;
            }
            Fail("expected ',' or ']'");
        }
    }

    uint32_t Hex4() {
        if (pos_ + 4 > s_.size()) Fail("short \\u escape");
        uint32_t v = 0;
        for (int i = 0; i < 4; ++i) {
            const char c = s_[pos_++];
            v <<= 4;
            if (c >= '0' && c <= '9') v |= c - '0';
            else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
            else Fail("bad \\u escape");
        }
        return v;
    }

    std::string ParseString() {
        ++pos_;  // the opening quote
        std::string out;
        for (;;) {
            if (pos_ >= s_.size()) Fail("unterminated string");
            const char c = s_[pos_++];
            if (c == '"') return out;
            if (static_cast<unsigned char>(c) < 0x20) Fail("control character in a string");
            if (c != '\\') {
                out += c;
                continue;
            }
            if (pos_ >= s_.size()) Fail("unterminated escape");
            const char e = s_[pos_++];
            switch (e) {
                case '"': out += '"'; break;
                case '\\': out += '\\'; break;
                case '/': out += '/'; break;
                case 'b': out += '\b'; break;
                case 'f': out += '\f'; break;
                case 'n': out += '\n'; break;
                case 'r': out += '\r'; break;
                case 't': out += '\t'; break;
                case 'u': {
                    uint32_t cp = Hex4();
                    if (cp >= 0xD800 && cp <= 0xDBFF) {
                        // A surrogate pair; a lone high surrogate becomes U+FFFD.
                        if (pos_ + 6 <= s_.size() && s_[pos_] == '\\' && s_[pos_ + 1] == 'u') {
                            pos_ += 2;
                            const uint32_t low = Hex4();
                            cp = (low >= 0xDC00 && low <= 0xDFFF) ? 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00) : 0xFFFD;
                        } else {
                            cp = 0xFFFD;
                        }
                    } else if (cp >= 0xDC00 && cp <= 0xDFFF) {
                        cp = 0xFFFD;
                    }
                    AppendUtf8(out, cp);
                    break;
                }
                default: Fail("bad escape");
            }
        }
    }

    Value ParseNumber() {
        const size_t start = pos_;
        if (s_[pos_] == '-') ++pos_;
        auto digits = [&] {
            const size_t from = pos_;
            while (pos_ < s_.size() && s_[pos_] >= '0' && s_[pos_] <= '9') ++pos_;
            return pos_ > from;
        };
        if (!digits()) Fail("bad number");
        if (pos_ < s_.size() && s_[pos_] == '.') {
            ++pos_;
            if (!digits()) Fail("bad number");
        }
        if (pos_ < s_.size() && (s_[pos_] == 'e' || s_[pos_] == 'E')) {
            ++pos_;
            if (pos_ < s_.size() && (s_[pos_] == '+' || s_[pos_] == '-')) ++pos_;
            if (!digits()) Fail("bad number");
        }
        return Value::RawNumber(std::string(s_.substr(start, pos_ - start)));
    }

    std::string_view s_;
    size_t pos_ = 0;
};

}  // namespace

Value::Value(double d) : type_(Type::Number) {
    if (!std::isfinite(d)) {
        type_ = Type::Null;
        return;
    }
    char buf[32];
    const auto r = std::to_chars(buf, buf + sizeof(buf), d);
    text_.assign(buf, r.ptr);
}

Value Value::MakeArray() {
    Value v;
    v.type_ = Type::Array;
    return v;
}

Value Value::MakeObject() {
    Value v;
    v.type_ = Type::Object;
    return v;
}

Value Value::RawNumber(std::string text) {
    Value v;
    v.type_ = Type::Number;
    v.text_ = std::move(text);
    return v;
}

int64_t Value::AsInt() const {
    if (type_ != Type::Number) return 0;
    int64_t n = 0;
    const auto r = std::from_chars(text_.data(), text_.data() + text_.size(), n);
    if (r.ec == std::errc() && r.ptr == text_.data() + text_.size()) return n;
    return static_cast<int64_t>(AsDouble());
}

double Value::AsDouble() const {
    if (type_ != Type::Number) return 0;
    double d = 0;
    std::from_chars(text_.data(), text_.data() + text_.size(), d);
    return d;
}

const std::string& Value::AsString() const { return type_ == Type::String ? text_ : EmptyString(); }

const Value& Value::At(size_t i) const { return type_ == Type::Array && i < items_.size() ? items_[i] : NullValue(); }

void Value::Push(Value v) {
    if (type_ != Type::Array) *this = MakeArray();
    items_.push_back(std::move(v));
}

const Value* Value::Find(std::string_view key) const {
    if (type_ != Type::Object) return nullptr;
    for (size_t i = 0; i < keys_.size(); ++i)
        if (keys_[i] == key) return &items_[i];
    return nullptr;
}

const Value& Value::Get(std::string_view key) const {
    const Value* v = Find(key);
    return v ? *v : NullValue();
}

Value& Value::operator[](std::string_view key) {
    if (type_ != Type::Object) *this = MakeObject();
    for (size_t i = 0; i < keys_.size(); ++i)
        if (keys_[i] == key) return items_[i];
    keys_.emplace_back(key);
    items_.emplace_back();
    return items_.back();
}

bool Value::Erase(std::string_view key) {
    if (type_ != Type::Object) return false;
    for (size_t i = 0; i < keys_.size(); ++i)
        if (keys_[i] == key) {
            keys_.erase(keys_.begin() + static_cast<ptrdiff_t>(i));
            items_.erase(items_.begin() + static_cast<ptrdiff_t>(i));
            return true;
        }
    return false;
}

bool Value::operator==(const Value& o) const {
    if (type_ != o.type_) return false;
    switch (type_) {
        case Type::Null: return true;
        case Type::Bool: return bool_ == o.bool_;
        case Type::Number: return text_ == o.text_ || AsDouble() == o.AsDouble();
        case Type::String: return text_ == o.text_;
        case Type::Array: return items_ == o.items_;
        case Type::Object: return keys_ == o.keys_ && items_ == o.items_;
    }
    return false;
}

Value Parse(std::string_view utf8) { return Parser(utf8).ParseDocument(); }

std::string Quote(std::string_view s) {
    std::string out;
    out.reserve(s.size() + 2);
    out += '"';
    for (const char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            case '\b': out += "\\b"; break;
            case '\f': out += "\\f"; break;
            default:
                if (static_cast<unsigned char>(c) < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof(buf), "\\u%04x", static_cast<unsigned>(static_cast<unsigned char>(c)));
                    out += buf;
                } else {
                    out += c;  // UTF-8 passes through as is
                }
        }
    }
    out += '"';
    return out;
}

namespace {

void Write(const Value& v, std::string& out) {
    switch (v.type()) {
        case Value::Type::Null: out += "null"; return;
        case Value::Type::Bool: out += v.AsBool() ? "true" : "false"; return;
        case Value::Type::Number: out += v.NumberText(); return;  // exactly as parsed or formatted
        case Value::Type::String: out += Quote(v.AsString()); return;
        case Value::Type::Array: {
            out += '[';
            for (size_t i = 0; i < v.Size(); ++i) {
                if (i) out += ',';
                Write(v.At(i), out);
            }
            out += ']';
            return;
        }
        case Value::Type::Object: {
            out += '{';
            for (size_t i = 0; i < v.Keys().size(); ++i) {
                if (i) out += ',';
                out += Quote(v.Keys()[i]);
                out += ':';
                Write(v.ValueAt(i), out);
            }
            out += '}';
            return;
        }
    }
}

}  // namespace

std::string Dump(const Value& value) {
    std::string out;
    Write(value, out);
    return out;
}

}  // namespace sqc::json
