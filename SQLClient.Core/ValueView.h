#pragma once

// The value viewer's logic (issue #97): what a value is (text, JSON, XML, an image, bytes),
// JSON and XML laid out to read, and bytes as hex dump lines. Pure, so the tests check it; the
// UI (ValueViewer.cpp) draws it and decodes images.

#include <cstddef>
#include <string>
#include <string_view>

namespace sqc::value {

// An image's format from its first bytes: "PNG", "JPEG", "GIF", "BMP", "ICO", "TIFF", "WebP",
// or empty when it is not one Windows decodes.
std::string ImageFormat(std::string_view bytes);

// Not valid UTF-8, or holds a NUL or other control character that text does not: shown as hex.
bool LooksBinary(std::string_view bytes);

// JSON indented two spaces a level, one member or element a line. False (out untouched) when
// it does not parse, with where in `error`; a JSON value has to be all of the text.
bool FormatJson(std::string_view in, std::string& out, std::string& error);

// XML indented two spaces an element: each tag on its own line, text kept with its element
// when the element holds nothing else. Comments, CDATA, <?...?> and <!DOCTYPE> are kept as they
// are. False when the tags do not balance or a tag is not closed; not a validating parser.
bool FormatXml(std::string_view in, std::string& out, std::string& error);

// What the text looks like at a glance: starts with { or [ and parses as JSON, or starts with <.
bool LooksJson(std::string_view text);
bool LooksXml(std::string_view text);

// One line of a hex dump: the offset, 16 bytes in hex (8 + 8) and the printable ASCII,
// "00000010  48 65 6C 6C 6F 20 77 6F  72 6C 64 0A           |Hello world.|".
constexpr size_t kHexBytesPerLine = 16;
std::string HexLine(std::string_view bytes, size_t offset);

// A grid cell's hex ("0x48656C", or Oracle's bare "48656C", either maybe ending in "...") as
// bytes. False if it is not hex.
bool ParseHex(std::string_view text, std::string& bytes);

// Bytes as plain upper-case hex digits, no prefix.
std::string ToHex(std::string_view bytes);

// "512 bytes", "1.5 KB", "12.3 MB".
std::wstring FormatSize(size_t bytes);

}  // namespace sqc::value
