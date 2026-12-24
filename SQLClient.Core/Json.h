#pragma once

// A small JSON value, parser and writer for the Claude API client (issue #13).
//
// Hand-written rather than fetched (nlohmann/json, RapidJSON) for the same reason as the test
// harness: Core has no dependencies, and the app needs only what the Messages API uses -
// build a request body, read streamed events, and echo content blocks back unchanged. That
// last part matters: a thinking block's signature must go back byte-for-byte, so strings are
// kept as UTF-8 exactly as parsed and numbers keep their original text.
//
// Objects keep their members in insertion order (keys and values in parallel vectors, which
// also sidesteps std::pair of an incomplete type), so a dumped request reads in the order it
// was built.

#include <cstdint>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

namespace sqc::json {

struct ParseError : std::runtime_error {
    using std::runtime_error::runtime_error;
};

class Value {
public:
    enum class Type { Null, Bool, Number, String, Array, Object };

    Value() = default;
    Value(std::nullptr_t) {}
    Value(bool b) : type_(Type::Bool), bool_(b) {}
    Value(int n) : Value(static_cast<int64_t>(n)) {}
    Value(int64_t n) : type_(Type::Number), text_(std::to_string(n)) {}
    Value(uint64_t n) : type_(Type::Number), text_(std::to_string(n)) {}
    Value(double d);
    Value(const char* s) : type_(Type::String), text_(s) {}
    Value(std::string s) : type_(Type::String), text_(std::move(s)) {}
    Value(std::string_view s) : type_(Type::String), text_(s) {}

    static Value MakeArray();
    static Value MakeObject();
    static Value RawNumber(std::string text);  // the parser's: keeps the digits as written

    Type type() const { return type_; }
    bool IsNull() const { return type_ == Type::Null; }
    bool IsBool() const { return type_ == Type::Bool; }
    bool IsNumber() const { return type_ == Type::Number; }
    bool IsString() const { return type_ == Type::String; }
    bool IsArray() const { return type_ == Type::Array; }
    bool IsObject() const { return type_ == Type::Object; }

    // Lenient reads: the wrong type gives the empty value, so event handling can read
    // optional fields without a check at every step.
    bool AsBool() const { return type_ == Type::Bool && bool_; }
    int64_t AsInt() const;
    double AsDouble() const;
    const std::string& AsString() const;  // "" unless a string
    const std::string& NumberText() const { return text_; }  // a number's digits as written

    // Arrays
    size_t Size() const { return type_ == Type::Array ? items_.size() : type_ == Type::Object ? keys_.size() : 0; }
    const Value& At(size_t i) const;
    Value& At(size_t i) { return items_.at(i); }
    void Push(Value v);
    const std::vector<Value>& Items() const { return items_; }

    // Objects
    const Value* Find(std::string_view key) const;
    const Value& Get(std::string_view key) const;  // the null value when missing
    Value& operator[](std::string_view key);       // adds the member if missing (makes this an object)
    void Set(std::string_view key, Value v) { (*this)[key] = std::move(v); }
    bool Erase(std::string_view key);
    const std::vector<std::string>& Keys() const { return keys_; }
    const Value& ValueAt(size_t i) const { return items_.at(i); }  // object member i

    bool operator==(const Value& other) const;

private:
    Type type_ = Type::Null;
    bool bool_ = false;
    std::string text_;           // string value, or a number's text
    std::vector<Value> items_;   // array items, or object values
    std::vector<std::string> keys_;  // object keys, parallel to items_
};

Value Parse(std::string_view utf8);  // throws ParseError
std::string Dump(const Value& value);
std::string Quote(std::string_view utf8);  // a JSON string literal

}  // namespace sqc::json
