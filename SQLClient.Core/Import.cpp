#include "Import.h"

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <cwctype>
#include <map>

#include "GridEdit.h"
#include "ResultData.h"
#include "Text.h"

namespace sqc::import {

namespace {

// ---- CSV ------------------------------------------------------------------------------------

std::vector<std::vector<std::string>> Records(std::string_view s, char delim, size_t maxRecords) {
    std::vector<std::vector<std::string>> out;
    std::vector<std::string> record;
    std::string field;
    bool quoted = false, any = false;
    size_t i = 0;
    if (s.substr(0, 3) == "\xEF\xBB\xBF") i = 3;
    auto endRecord = [&] {
        record.push_back(std::move(field));
        field.clear();
        // A line with nothing on it is no record (a file's last newline, a blank line).
        if (!(record.size() == 1 && record[0].empty() && !any)) out.push_back(std::move(record));
        record.clear();
        any = false;
    };
    for (; i < s.size() && out.size() < maxRecords; ++i) {
        const char c = s[i];
        if (quoted) {
            if (c == '"') {
                if (i + 1 < s.size() && s[i + 1] == '"') {
                    field += '"';
                    ++i;
                } else {
                    quoted = false;
                }
            } else {
                field += c;
            }
            continue;
        }
        if (c == '"' && field.empty()) {
            quoted = any = true;
        } else if (c == delim) {
            record.push_back(std::move(field));
            field.clear();
            any = true;
        } else if (c == '\r' || c == '\n') {
            if (c == '\r' && i + 1 < s.size() && s[i + 1] == '\n') ++i;
            endRecord();
        } else {
            field += c;
            any = true;
        }
    }
    if ((any || !field.empty() || !record.empty()) && out.size() < maxRecords) endRecord();
    return out;
}

// ---- Zip and deflate ------------------------------------------------------------------------

uint32_t Le(std::string_view s, size_t at, int bytes) {
    uint32_t v = 0;
    for (int k = bytes - 1; k >= 0; --k) v = (v << 8) | static_cast<unsigned char>(s[at + k]);
    return v;
}

// RFC 1951, after Mark Adler's puff.c: small and plain, which is what an importer of a
// spreadsheet now and then needs; speed is not the point.
struct Bits {
    const unsigned char* p;
    size_t n, pos = 0;
    uint32_t buf = 0;
    int count = 0;
    bool ok = true;
    int Get(int need) {
        while (count < need) {
            if (pos >= n) {
                ok = false;
                return 0;
            }
            buf |= static_cast<uint32_t>(p[pos++]) << count;
            count += 8;
        }
        const int v = static_cast<int>(buf & ((1u << need) - 1));
        buf >>= need;
        count -= need;
        return v;
    }
};

struct Huffman {
    std::array<short, 16> count{};
    std::array<short, 320> symbol{};
};

void Build(Huffman& h, const short* lengths, int n) {
    h.count.fill(0);
    for (int s = 0; s < n; ++s) h.count[lengths[s]]++;
    std::array<short, 16> offs{};
    for (int len = 1; len < 15; ++len) offs[len + 1] = static_cast<short>(offs[len] + h.count[len]);
    for (int s = 0; s < n; ++s)
        if (lengths[s]) h.symbol[offs[lengths[s]]++] = static_cast<short>(s);
}

int Decode(Bits& b, const Huffman& h) {
    int code = 0, first = 0, index = 0;
    for (int len = 1; len <= 15; ++len) {
        code |= b.Get(1);
        if (!b.ok) return -1;
        const int count = h.count[len];
        if (code - count < first) return h.symbol[index + (code - first)];
        index += count;
        first += count;
        first <<= 1;
        code <<= 1;
    }
    return -1;
}

bool Codes(Bits& b, std::string& out, const Huffman& lit, const Huffman& dist) {
    static const short lbase[29] = {3, 4, 5, 6, 7, 8, 9, 10, 11, 13, 15, 17, 19, 23, 27, 31, 35, 43, 51, 59, 67, 83, 99, 115, 131, 163, 195, 227, 258};
    static const short lext[29] = {0, 0, 0, 0, 0, 0, 0, 0, 1, 1, 1, 1, 2, 2, 2, 2, 3, 3, 3, 3, 4, 4, 4, 4, 5, 5, 5, 5, 0};
    static const short dbase[30] = {1, 2, 3, 4, 5, 7, 9, 13, 17, 25, 33, 49, 65, 97, 129, 193, 257, 385, 513, 769, 1025, 1537, 2049, 3073,
                                    4097, 6145, 8193, 12289, 16385, 24577};
    static const short dext[30] = {0, 0, 0, 0, 1, 1, 2, 2, 3, 3, 4, 4, 5, 5, 6, 6, 7, 7, 8, 8, 9, 9, 10, 10, 11, 11, 12, 12, 13, 13};
    for (;;) {
        int sym = Decode(b, lit);
        if (sym < 0) return false;
        if (sym < 256) {
            out += static_cast<char>(sym);
        } else if (sym == 256) {
            return true;
        } else {
            sym -= 257;
            if (sym >= 29) return false;
            const int len = lbase[sym] + b.Get(lext[sym]);
            const int ds = Decode(b, dist);
            if (ds < 0 || ds >= 30) return false;
            const size_t d = static_cast<size_t>(dbase[ds] + b.Get(dext[ds]));
            if (!b.ok || d > out.size()) return false;
            const size_t from = out.size() - d;
            for (int k = 0; k < len; ++k) out += out[from + k];  // may overlap: byte by byte
        }
    }
}

// ---- A little XML, enough for the parts of an .xlsx -----------------------------------------

std::string Unescape(std::string_view s) {
    std::string out;
    out.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != '&') {
            out += s[i];
            continue;
        }
        const size_t semi = s.find(';', i);
        if (semi == std::string_view::npos) {
            out += s[i];
            continue;
        }
        const std::string_view e = s.substr(i + 1, semi - i - 1);
        uint32_t cp = 0;
        if (e == "amp") cp = '&';
        else if (e == "lt") cp = '<';
        else if (e == "gt") cp = '>';
        else if (e == "quot") cp = '"';
        else if (e == "apos") cp = '\'';
        else if (!e.empty() && e[0] == '#') cp = static_cast<uint32_t>(std::strtoul(std::string(e.substr(e.size() > 1 && (e[1] == 'x' || e[1] == 'X') ? 2 : 1)).c_str(), nullptr, e.size() > 1 && (e[1] == 'x' || e[1] == 'X') ? 16 : 10));
        if (!cp) {
            out += s[i];
            continue;
        }
        // As UTF-8.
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
        i = semi;
    }
    return out;
}

// A pull reader over tags: each Next() is a start, end or empty-element tag, with the text
// before it. Names lose their namespace prefix ("x:row" is "row").
struct Xml {
    std::string_view s;
    size_t i = 0;
    std::string_view name, attrs, text;
    bool end = false, empty = false;
    bool Next() {
        for (;;) {
            const size_t lt = s.find('<', i);
            if (lt == std::string_view::npos) return false;
            text = s.substr(i, lt - i);
            if (s.substr(lt, 4) == "<!--") {
                const size_t e = s.find("-->", lt);
                if (e == std::string_view::npos) return false;
                i = e + 3;
                continue;
            }
            if (s.substr(lt, 9) == "<![CDATA[") {
                const size_t e = s.find("]]>", lt);
                if (e == std::string_view::npos) return false;
                i = e + 3;
                continue;
            }
            const size_t gt = s.find('>', lt);
            if (gt == std::string_view::npos) return false;
            i = gt + 1;
            std::string_view tag = s.substr(lt + 1, gt - lt - 1);
            if (!tag.empty() && (tag[0] == '?' || tag[0] == '!')) continue;
            end = !tag.empty() && tag[0] == '/';
            if (end) tag.remove_prefix(1);
            empty = !tag.empty() && tag.back() == '/';
            if (empty) tag.remove_suffix(1);
            size_t sp = 0;
            while (sp < tag.size() && !std::isspace(static_cast<unsigned char>(tag[sp]))) ++sp;
            name = tag.substr(0, sp);
            if (const size_t colon = name.find(':'); colon != std::string_view::npos) name.remove_prefix(colon + 1);
            attrs = tag.substr(sp);
            return true;
        }
    }
    std::string Attr(std::string_view key) const {
        size_t at = 0;
        while ((at = attrs.find(key, at)) != std::string_view::npos) {
            const bool startOk = at == 0 || std::isspace(static_cast<unsigned char>(attrs[at - 1])) || attrs[at - 1] == ':';
            size_t e = at + key.size();
            while (e < attrs.size() && std::isspace(static_cast<unsigned char>(attrs[e]))) ++e;
            if (startOk && e < attrs.size() && attrs[e] == '=') {
                ++e;
                while (e < attrs.size() && std::isspace(static_cast<unsigned char>(attrs[e]))) ++e;
                if (e < attrs.size() && (attrs[e] == '"' || attrs[e] == '\'')) {
                    const char q = attrs[e];
                    const size_t close = attrs.find(q, e + 1);
                    if (close != std::string_view::npos) return Unescape(attrs.substr(e + 1, close - e - 1));
                }
            }
            at += key.size();
        }
        return {};
    }
};

bool DateFormatCode(std::string code) {
    // Quoted text and [colour] / [$-locale] parts say nothing about dates.
    std::string plain;
    bool quote = false;
    int bracket = 0;
    for (char c : code) {
        if (c == '"') quote = !quote;
        else if (!quote && c == '[') ++bracket;
        else if (!quote && c == ']') --bracket;
        else if (!quote && bracket == 0) plain += static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    if (plain.find("general") != std::string::npos) return false;
    return plain.find('y') != std::string::npos || plain.find('d') != std::string::npos || plain.find('h') != std::string::npos ||
           plain.find("ss") != std::string::npos;
}

// Days since 1970-01-01 to a civil date (Howard Hinnant's algorithm).
void CivilFromDays(int64_t z, int& y, unsigned& m, unsigned& d) {
    z += 719468;
    const int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    const unsigned doe = static_cast<unsigned>(z - era * 146097);
    const unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    const int64_t yy = static_cast<int64_t>(yoe) + era * 400;
    const unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    const unsigned mp = (5 * doy + 2) / 153;
    d = doy - (153 * mp + 2) / 5 + 1;
    m = mp < 10 ? mp + 3 : mp - 9;
    y = static_cast<int>(yy + (m <= 2));
}

std::string SerialToIso(double serial) {
    // Excel's day 0 is 1899-12-30 for any date after its phantom 1900-02-29, which is all of them
    // in practice. 25569 days separate it from 1970-01-01.
    const double whole = std::floor(serial);
    int64_t seconds = static_cast<int64_t>(std::llround((serial - whole) * 86400.0));
    int64_t days = static_cast<int64_t>(whole) - 25569;
    if (seconds >= 86400) {
        ++days;
        seconds -= 86400;
    }
    int y;
    unsigned m, d;
    CivilFromDays(days, y, m, d);
    char buf[40];
    if (seconds == 0)
        std::snprintf(buf, sizeof buf, "%04d-%02u-%02u", y, m, d);
    else
        std::snprintf(buf, sizeof buf, "%04d-%02u-%02u %02d:%02d:%02d", y, m, d, static_cast<int>(seconds / 3600),
                      static_cast<int>(seconds / 60 % 60), static_cast<int>(seconds % 60));
    return buf;
}

// "C12" to its column, 2.
int ColumnOf(std::string_view ref) {
    int col = 0;
    size_t i = 0;
    for (; i < ref.size() && std::isalpha(static_cast<unsigned char>(ref[i])); ++i)
        col = col * 26 + (std::toupper(static_cast<unsigned char>(ref[i])) - 'A' + 1);
    return i == 0 ? -1 : col - 1;
}

struct Workbook {
    std::vector<std::string> names, paths;
};

bool OpenWorkbook(std::string_view file, Workbook& wb, std::string& error) {
    std::string workbook, rels;
    if (!ZipEntry(file, "xl/workbook.xml", workbook, error)) return false;
    if (!ZipEntry(file, "xl/_rels/workbook.xml.rels", rels, error)) return false;
    std::map<std::string, std::string> targets;
    Xml r{rels};
    while (r.Next())
        if (!r.end && r.name == "Relationship") {
            std::string target = r.Attr("Target");
            if (!target.empty() && target[0] == '/') target.erase(0, 1);  // absolute: from the package root
            else target = "xl/" + target;
            targets[r.Attr("Id")] = target;
        }
    Xml w{workbook};
    while (w.Next())
        if (!w.end && w.name == "sheet") {
            wb.names.push_back(w.Attr("name"));
            wb.paths.push_back(targets[w.Attr("r:id").empty() ? w.Attr("id") : w.Attr("r:id")]);
        }
    if (wb.names.empty()) {
        error = "The workbook has no sheets.";
        return false;
    }
    return true;
}

bool IsDigits(std::string_view s) {
    return !s.empty() && std::all_of(s.begin(), s.end(), [](char c) { return c >= '0' && c <= '9'; });
}

size_t Utf8Length(std::string_view s) {
    size_t n = 0;
    for (char c : s) n += (static_cast<unsigned char>(c) & 0xC0) != 0x80;
    return n;
}

}  // namespace

// ---- CSV ------------------------------------------------------------------------------------

char DetectDelimiter(std::string_view text) {
    const char candidates[] = {',', ';', '\t', '|'};
    char best = ',';
    size_t bestScore = 0;
    for (char c : candidates) {
        const auto records = Records(text, c, 20);
        if (records.empty()) continue;
        const size_t width = records[0].size();
        if (width < 2) continue;
        size_t consistent = 0;
        for (const auto& r : records) consistent += r.size() == width;
        const size_t score = consistent * 1000 + width;
        if (score > bestScore) {
            bestScore = score;
            best = c;
        }
    }
    return best;
}

Table ParseCsv(std::string_view text, char delimiter, bool header) {
    Table t;
    auto records = Records(text, delimiter, static_cast<size_t>(-1));
    size_t width = 0;
    for (const auto& r : records) width = std::max(width, r.size());
    if (header && !records.empty()) {
        t.header = std::move(records.front());
        records.erase(records.begin());
    }
    t.header.resize(width);
    for (size_t c = 0; c < width; ++c)
        if (t.header[c].empty()) t.header[c] = "Column" + std::to_string(c + 1);
    for (auto& r : records) r.resize(width);
    t.rows = std::move(records);
    return t;
}

// ---- Zip, deflate, xlsx ----------------------------------------------------------------------

bool Inflate(std::string_view in, std::string& out) {
    Bits b{reinterpret_cast<const unsigned char*>(in.data()), in.size()};
    out.clear();
    int last;
    do {
        last = b.Get(1);
        const int type = b.Get(2);
        if (!b.ok) return false;
        if (type == 0) {  // stored
            b.buf = 0;
            b.count = 0;
            if (b.pos + 4 > b.n) return false;
            const unsigned len = b.p[b.pos] | (b.p[b.pos + 1] << 8);
            const unsigned nlen = b.p[b.pos + 2] | (b.p[b.pos + 3] << 8);
            b.pos += 4;
            if (len != (~nlen & 0xFFFF) || b.pos + len > b.n) return false;
            out.append(reinterpret_cast<const char*>(b.p + b.pos), len);
            b.pos += len;
        } else if (type == 1) {  // fixed codes, built once (a function-local static is thread-safe)
            struct Fixed {
                Huffman lit, dist;
                Fixed() {
                    short l[288];
                    int s = 0;
                    for (; s < 144; ++s) l[s] = 8;
                    for (; s < 256; ++s) l[s] = 9;
                    for (; s < 280; ++s) l[s] = 7;
                    for (; s < 288; ++s) l[s] = 8;
                    Build(lit, l, 288);
                    short d[30];
                    for (auto& x : d) x = 5;
                    Build(dist, d, 30);
                }
            };
            static const Fixed fixed;
            if (!Codes(b, out, fixed.lit, fixed.dist)) return false;
        } else if (type == 2) {  // dynamic codes
            static const short order[19] = {16, 17, 18, 0, 8, 7, 9, 6, 10, 5, 11, 4, 12, 3, 13, 2, 14, 1, 15};
            const int nlen = b.Get(5) + 257, ndist = b.Get(5) + 1, ncode = b.Get(4) + 4;
            if (!b.ok || nlen > 286 || ndist > 30) return false;
            short lengths[320] = {};
            for (int k = 0; k < ncode; ++k) lengths[order[k]] = static_cast<short>(b.Get(3));
            Huffman lencode;
            Build(lencode, lengths, 19);
            int index = 0;
            std::fill(std::begin(lengths), std::end(lengths), static_cast<short>(0));
            while (index < nlen + ndist) {
                int sym = Decode(b, lencode);
                if (sym < 0) return false;
                if (sym < 16) {
                    lengths[index++] = static_cast<short>(sym);
                    continue;
                }
                short len = 0;
                int repeat;
                if (sym == 16) {
                    if (index == 0) return false;
                    len = lengths[index - 1];
                    repeat = 3 + b.Get(2);
                } else if (sym == 17) {
                    repeat = 3 + b.Get(3);
                } else {
                    repeat = 11 + b.Get(7);
                }
                if (index + repeat > nlen + ndist) return false;
                while (repeat--) lengths[index++] = len;
            }
            if (lengths[256] == 0) return false;
            Huffman lit, dist;
            Build(lit, lengths, nlen);
            Build(dist, lengths + nlen, ndist);
            if (!Codes(b, out, lit, dist)) return false;
        } else {
            return false;
        }
    } while (!last);
    return b.ok;
}

bool ZipEntry(std::string_view zip, std::string_view name, std::string& out, std::string& error) {
    // The end-of-central-directory record is in the last 64 KB (its comment can be that long).
    size_t eocd = std::string_view::npos;
    for (size_t at = zip.size() >= 22 ? zip.size() - 22 : 0; zip.size() >= 22; --at) {
        if (Le(zip, at, 4) == 0x06054b50) {
            eocd = at;
            break;
        }
        if (at == 0 || zip.size() - at > 65557) break;
    }
    if (eocd == std::string_view::npos) {
        error = "Not an Excel workbook (.xlsx): no zip directory.";
        return false;
    }
    const uint32_t entries = Le(zip, eocd + 10, 2), cdOffset = Le(zip, eocd + 16, 4);
    size_t at = cdOffset;
    for (uint32_t k = 0; k < entries; ++k) {
        if (at + 46 > zip.size() || Le(zip, at, 4) != 0x02014b50) break;
        const uint32_t method = Le(zip, at + 10, 2), compressed = Le(zip, at + 20, 4), size = Le(zip, at + 24, 4);
        const uint32_t nameLen = Le(zip, at + 28, 2), extraLen = Le(zip, at + 30, 2), commentLen = Le(zip, at + 32, 2);
        const uint32_t local = Le(zip, at + 42, 4);
        if (at + 46 + nameLen > zip.size()) break;
        const std::string_view entry = zip.substr(at + 46, nameLen);
        at += 46 + nameLen + extraLen + commentLen;
        if (entry != name) continue;
        if (local + 30 > zip.size() || Le(zip, local, 4) != 0x04034b50) break;
        const size_t data = local + 30 + Le(zip, local + 26, 2) + Le(zip, local + 28, 2);
        if (data + compressed > zip.size()) break;
        const std::string_view bytes = zip.substr(data, compressed);
        if (method == 0) {
            out.assign(bytes);
        } else if (method == 8) {
            if (!Inflate(bytes, out)) {
                error = "The workbook is damaged: " + std::string(name) + " does not decompress.";
                return false;
            }
        } else {
            error = "The workbook uses a compression Harborfell does not read (method " + std::to_string(method) + ").";
            return false;
        }
        if (out.size() != size) {
            error = "The workbook is damaged: " + std::string(name) + " has the wrong size.";
            return false;
        }
        return true;
    }
    error = "Not an Excel workbook (.xlsx): no " + std::string(name) + ".";
    return false;
}

bool XlsxSheets(std::string_view file, std::vector<std::string>& names, std::string& error) {
    Workbook wb;
    if (!OpenWorkbook(file, wb, error)) return false;
    names = wb.names;
    return true;
}

bool ReadXlsx(std::string_view file, size_t sheet, bool header, Table& table, std::string& error) {
    Workbook wb;
    if (!OpenWorkbook(file, wb, error)) return false;
    if (sheet >= wb.paths.size()) {
        error = "No such sheet.";
        return false;
    }
    // Shared strings: <si> holds <t>, or runs of <r><t>; <rPh> is a reading guide, not text.
    std::vector<std::string> strings;
    std::string xml, ignore;
    if (ZipEntry(file, "xl/sharedStrings.xml", xml, ignore)) {
        Xml x{xml};
        std::string current;
        bool inSi = false, inT = false, inPh = false;
        while (x.Next()) {
            if (inT && !inPh) current += Unescape(x.text);
            if (x.name == "si") {
                if (!x.end) {
                    inSi = true;
                    current.clear();
                }
                if (x.end || x.empty) {
                    strings.push_back(current);
                    inSi = false;
                }
            } else if (x.name == "t" && inSi) {
                inT = !x.end && !x.empty;
            } else if (x.name == "rPh") {
                inPh = !x.end && !x.empty;
            }
        }
    }
    // Styles: which cell formats are dates.
    std::vector<bool> dateStyle;
    if (ZipEntry(file, "xl/styles.xml", xml, ignore)) {
        std::map<int, bool> customDate;
        Xml x{xml};
        bool inXfs = false;
        while (x.Next()) {
            if (x.name == "numFmt" && !x.end) customDate[std::atoi(x.Attr("numFmtId").c_str())] = DateFormatCode(x.Attr("formatCode"));
            if (x.name == "cellXfs") inXfs = !x.end && !x.empty;
            if (inXfs && x.name == "xf" && !x.end) {
                const int id = std::atoi(x.Attr("numFmtId").c_str());
                const bool builtIn = (id >= 14 && id <= 22) || (id >= 45 && id <= 47);
                dateStyle.push_back(builtIn || (customDate.count(id) && customDate[id]));
            }
        }
    }
    std::string sheetXml;
    if (!ZipEntry(file, wb.paths[sheet], sheetXml, error)) return false;
    Xml x{sheetXml};
    std::vector<std::vector<std::string>> rows;
    std::vector<std::string> row;
    int col = -1;
    std::string type, value, style;
    bool inV = false, inIs = false, inT = false, inRow = false;
    size_t width = 0;
    while (x.Next()) {
        if ((inV || (inIs && inT)) && !x.text.empty()) value += Unescape(x.text);
        if (x.name == "row") {
            if (!x.end) {
                inRow = true;
                row.clear();
            }
            if (x.end || x.empty) {
                // Trailing empty cells do not widen the table.
                while (!row.empty() && row.back().empty()) row.pop_back();
                width = std::max(width, row.size());
                rows.push_back(std::move(row));
                row.clear();
                inRow = false;
            }
        } else if (x.name == "c" && inRow) {
            if (!x.end) {
                const std::string ref = x.Attr("r");
                col = ref.empty() ? static_cast<int>(row.size()) : ColumnOf(ref);
                type = x.Attr("t");
                style = x.Attr("s");
                value.clear();
            }
            if (x.end || x.empty) {
                std::string text;
                if (type == "s") {
                    const size_t k = static_cast<size_t>(std::atoll(value.c_str()));
                    text = k < strings.size() ? strings[k] : std::string();
                } else if (type == "b") {
                    text = value == "1" ? "TRUE" : "FALSE";
                } else if (type.empty() || type == "n") {
                    const size_t s = style.empty() ? 0 : static_cast<size_t>(std::atoi(style.c_str()));
                    if (!value.empty() && s < dateStyle.size() && dateStyle[s])
                        text = SerialToIso(std::atof(value.c_str()));
                    else
                        text = value;
                } else {
                    text = value;  // str (a formula's text), inlineStr, e (an error such as #N/A)
                }
                if (col >= 0 && col < 16384) {
                    if (static_cast<int>(row.size()) <= col) row.resize(static_cast<size_t>(col) + 1);
                    row[static_cast<size_t>(col)] = std::move(text);
                }
            }
        } else if (x.name == "v") {
            inV = !x.end && !x.empty;
        } else if (x.name == "is") {
            inIs = !x.end && !x.empty;
        } else if (x.name == "t" && inIs) {
            inT = !x.end && !x.empty;
        }
    }
    // Rows with nothing in them at the end (formatting Excel kept) are not data.
    while (!rows.empty() && rows.back().empty()) rows.pop_back();
    table = {};
    if (header && !rows.empty()) {
        table.header = std::move(rows.front());
        rows.erase(rows.begin());
    }
    table.header.resize(width);
    for (size_t c = 0; c < width; ++c)
        if (table.header[c].empty()) table.header[c] = "Column" + std::to_string(c + 1);
    for (auto& r : rows) r.resize(width);
    table.rows = std::move(rows);
    return true;
}

// ---- Types and statements -------------------------------------------------------------------

bool ToIsoDate(std::string_view text, DateOrder order, std::string& iso) {
    // Split into numbers and the separators between them.
    std::vector<int> n;
    std::vector<size_t> widths;
    std::string seps;
    size_t i = 0;
    while (i < text.size() && n.size() < 7) {
        if (!std::isdigit(static_cast<unsigned char>(text[i]))) return false;
        size_t j = i;
        int v = 0;
        while (j < text.size() && std::isdigit(static_cast<unsigned char>(text[j])) && j - i < 9) v = v * 10 + (text[j++] - '0');
        n.push_back(v);
        widths.push_back(j - i);
        if (j < text.size()) {
            seps += text[j];
            ++j;
        }
        i = j;
    }
    if (n.size() != 3 && n.size() != 5 && n.size() != 6 && n.size() != 7) return false;
    int y, m, d;
    const char s0 = seps.empty() ? 0 : seps[0];
    if (widths[0] == 4) {  // year first: always ISO order
        if (s0 != '-' && s0 != '/') return false;
        y = n[0];
        m = n[1];
        d = n[2];
    } else {
        if (order == DateOrder::Iso || widths[2] != 4 || (s0 != '/' && s0 != '-' && s0 != '.')) return false;
        y = n[2];
        m = order == DateOrder::Dmy ? n[1] : n[0];
        d = order == DateOrder::Dmy ? n[0] : n[1];
    }
    if (seps.size() >= 2 && seps[1] != s0) return false;
    static const int days[12] = {31, 29, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    if (m < 1 || m > 12 || d < 1 || d > days[m - 1] || y < 1 || y > 9999) return false;
    if (m == 2 && d == 29 && !(y % 4 == 0 && (y % 100 != 0 || y % 400 == 0))) return false;
    char buf[32];
    std::snprintf(buf, sizeof buf, "%04d-%02d-%02d", y, m, d);
    iso = buf;
    if (n.size() >= 5) {
        const char t = seps.size() > 2 ? seps[2] : 0;
        if (t != ' ' && t != 'T') return false;
        const int hh = n[3], mm = n[4], ss = n.size() >= 6 ? n[5] : 0;
        if (hh > 23 || mm > 59 || ss > 59 || (seps.size() > 3 && seps[3] != ':') || (n.size() >= 6 && seps.size() > 4 && seps[4] != ':'))
            return false;
        std::snprintf(buf, sizeof buf, " %02d:%02d:%02d", hh, mm, ss);
        iso += buf;  // fractions of a second are dropped: DATE and DATETIME keep none
    }
    return true;
}

std::vector<Guess> GuessColumns(const Table& table, DateOrder order) {
    const size_t cols = table.header.size();
    std::vector<Guess> out(cols);
    for (size_t c = 0; c < cols; ++c) {
        bool integer = true, decimal = true, date = true, time = false, any = false;
        Guess& g = out[c];
        std::string iso;
        for (const auto& r : table.rows) {
            const std::string& v = r[c];
            g.maxLength = std::max(g.maxLength, Utf8Length(v));
            if (v.empty()) continue;
            any = true;
            std::string_view digits = v;
            if (!digits.empty() && (digits[0] == '-' || digits[0] == '+')) digits.remove_prefix(1);
            const bool leadingZero = digits.size() > 1 && digits[0] == '0' && digits[1] != '.';
            if (integer && (!IsDigits(digits) || leadingZero || digits.size() > 18)) integer = false;
            if (integer && digits.size() > 9) g.large = true;
            if (decimal) {
                const size_t dot = digits.find('.');
                const std::string_view whole = digits.substr(0, dot), frac = dot == std::string_view::npos ? "" : digits.substr(dot + 1);
                if (leadingZero || (!IsDigits(whole) && !(whole.empty() && !frac.empty())) || (dot != std::string_view::npos && !IsDigits(frac)) ||
                    whole.size() + frac.size() > 38)
                    decimal = false;
                else {
                    g.digits = std::max(g.digits, static_cast<int>(whole.size()));
                    g.scale = std::max(g.scale, static_cast<int>(frac.size()));
                }
            }
            if (date) {
                if (!ToIsoDate(v, order, iso))
                    date = false;
                else if (iso.size() > 10)
                    time = true;
            }
        }
        g.kind = !any ? Kind::Text : integer ? Kind::Integer : decimal ? Kind::Decimal : date ? (time ? Kind::DateTime : Kind::Date) : Kind::Text;
    }
    return out;
}

std::wstring SqlType(const Guess& g, Dialect dialect) {
    auto text = [&](size_t n) -> std::wstring {
        const size_t sizes[] = {50, 100, 255, 1000, 4000};
        for (size_t s : sizes)
            if (n <= s) return dialect == Dialect::Oracle ? L"VARCHAR2(" + std::to_wstring(s) + L" CHAR)" : L"VARCHAR(" + std::to_wstring(s) + L")";
        return dialect == Dialect::Oracle ? L"CLOB" : n <= 16000 ? L"TEXT" : L"LONGTEXT";
    };
    switch (dialect) {
        case Dialect::Sqlite:
            // SQLite has no date type, but DATE / DATETIME say what the column holds, to people and
            // to KindOfType (the values go in as ISO text, which their NUMERIC affinity keeps).
            return g.kind == Kind::Integer    ? L"INTEGER"
                   : g.kind == Kind::Decimal  ? L"REAL"
                   : g.kind == Kind::Date     ? L"DATE"
                   : g.kind == Kind::DateTime ? L"DATETIME"
                                              : L"TEXT";
        case Dialect::Oracle:
            switch (g.kind) {
                case Kind::Integer: return g.large ? L"NUMBER(19)" : L"NUMBER(10)";
                case Kind::Decimal: return L"NUMBER";
                case Kind::Date:
                case Kind::DateTime: return L"DATE";
                case Kind::Text: return text(g.maxLength);
            }
            break;
        case Dialect::SqlServer:  // issue #115: NVARCHAR, so any text survives
            switch (g.kind) {
                case Kind::Integer: return g.large ? L"BIGINT" : L"INT";
                case Kind::Decimal: {
                    const int scale = std::min(g.scale, 30), digits = std::min(g.digits + scale, 38);
                    return L"DECIMAL(" + std::to_wstring(std::max(digits, scale + 1)) + L"," + std::to_wstring(scale) + L")";
                }
                case Kind::Date: return L"DATE";
                case Kind::DateTime: return L"DATETIME2(0)";
                case Kind::Text: {
                    const size_t sizes[] = {50, 100, 255, 1000, 4000};
                    for (size_t s : sizes)
                        if (g.maxLength <= s) return L"NVARCHAR(" + std::to_wstring(s) + L")";
                    return L"NVARCHAR(MAX)";
                }
            }
            break;
        default:  // MySQL
            switch (g.kind) {
                case Kind::Integer: return g.large ? L"BIGINT" : L"INT";
                case Kind::Decimal: {
                    const int scale = std::min(g.scale, 30), digits = std::min(g.digits + scale, 65);
                    return L"DECIMAL(" + std::to_wstring(std::max(digits, scale + 1)) + L"," + std::to_wstring(scale) + L")";
                }
                case Kind::Date: return L"DATE";
                case Kind::DateTime: return L"DATETIME";
                case Kind::Text: return text(g.maxLength);
            }
    }
    return L"TEXT";
}

Kind KindOfType(const std::string& type, Dialect dialect) {
    std::string t;
    for (char c : type) t += static_cast<char>(std::toupper(static_cast<unsigned char>(c)));
    auto has = [&](const char* s) { return t.find(s) != std::string::npos; };
    if (has("DATETIME") || has("TIMESTAMP")) return Kind::DateTime;
    if (has("DATE")) return dialect == Dialect::Oracle ? Kind::DateTime : Kind::Date;
    if (has("CHAR") || has("TEXT") || has("CLOB") || has("BLOB") || has("BINARY") || has("RAW") || has("ENUM") || has("SET") ||
        has("JSON"))
        return Kind::Text;
    if (has("INT")) return Kind::Integer;
    if (has("NUM") || has("DEC") || has("FLOAT") || has("DOUBLE") || has("REAL") || has("BIT")) return Kind::Decimal;
    return Kind::Text;
}

std::wstring ColumnName(std::string_view header, Dialect dialect, std::vector<std::wstring>& taken) {
    std::wstring name;
    bool gap = false;
    for (wchar_t c : Widen(header)) {
        if (iswalnum(c) || c == L'_') {
            if (gap && !name.empty()) name += L'_';
            name += dialect == Dialect::Oracle ? static_cast<wchar_t>(towupper(c)) : c;
            gap = false;
        } else {
            gap = true;
        }
    }
    if (name.empty()) name = dialect == Dialect::Oracle ? L"COLUMN" : L"column";
    if (iswdigit(name[0])) name = (dialect == Dialect::Oracle ? L"C_" : L"c_") + name;
    if (name.size() > 60) name.resize(60);
    std::wstring unique = name;
    auto lower = [](std::wstring s) {
        for (auto& c : s) c = static_cast<wchar_t>(towlower(c));
        return s;
    };
    auto clash = [&](const std::wstring& n) {
        return std::any_of(taken.begin(), taken.end(), [&](const std::wstring& t) { return lower(t) == lower(n); });
    };
    for (int k = 2; clash(unique); ++k) unique = name + L"_" + std::to_wstring(k);
    taken.push_back(unique);
    return unique;
}

std::wstring CreateTable(const std::wstring& quotedTable, const std::vector<std::wstring>& quotedColumns,
                         const std::vector<std::wstring>& types, Dialect) {
    std::wstring sql = L"CREATE TABLE " + quotedTable + L" (";
    for (size_t c = 0; c < quotedColumns.size(); ++c)
        sql += (c ? L",\n    " : L"\n    ") + quotedColumns[c] + L" " + (c < types.size() ? types[c] : L"");
    return sql + L"\n)";
}

std::string RowValues(const Plan& plan, const std::vector<std::string>& row, Dialect dialect) {
    std::string out = "(";
    for (size_t c = 0; c < plan.columns.size(); ++c) {
        if (c) out += ", ";
        const int from = c < plan.source.size() ? plan.source[c] : -1;
        const std::string& v = from >= 0 && static_cast<size_t>(from) < row.size() ? row[static_cast<size_t>(from)] : std::string();
        const Kind kind = c < plan.kinds.size() ? plan.kinds[c] : Kind::Text;
        if (v.empty()) {
            out += "NULL";
            continue;
        }
        std::string iso;
        if ((kind == Kind::Date || kind == Kind::DateTime) && ToIsoDate(v, plan.dates, iso)) {
            if (dialect == Dialect::Oracle)
                out += "TO_DATE('" + iso + (iso.size() > 10 ? "', 'YYYY-MM-DD HH24:MI:SS')" : "', 'YYYY-MM-DD')");
            else
                out += "'" + iso + "'";
            continue;
        }
        // Numbers only when they are numbers (SqlLiteral checks); anything else quoted, and a
        // value that does not fit its column is the server's to refuse - and the row's reason.
        out += edit::Literal(Cell{v}, kind == Kind::Integer || kind == Kind::Decimal, dialect);
    }
    return out + ")";
}

std::wstring InsertSql(const Plan& plan, const std::vector<std::string>& values, Dialect dialect) {
    std::wstring cols;
    for (size_t c = 0; c < plan.columns.size(); ++c) cols += (c ? L", " : L"") + plan.columns[c];
    if (dialect == Dialect::Oracle && values.size() > 1) {
        std::wstring sql = L"INSERT ALL";
        for (const auto& v : values) sql += L"\n  INTO " + plan.table + L" (" + cols + L") VALUES " + Widen(v);
        return sql + L"\nSELECT 1 FROM DUAL";
    }
    std::wstring sql = L"INSERT INTO " + plan.table + L" (" + cols + L") VALUES ";
    for (size_t k = 0; k < values.size(); ++k) sql += (k ? L",\n  " : L"") + Widen(values[k]);
    return sql;
}

size_t BatchRows(Dialect dialect) { return dialect == Dialect::Oracle ? 100 : 500; }

}  // namespace sqc::import
