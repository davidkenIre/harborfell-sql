#include "ServerOutput.h"

namespace sqc::output {

std::string OutputBlock() {
    const std::string n = std::to_string(kBinds);
    const std::string cut = std::to_string(kLineBytes);
    const std::string room = std::to_string(4000 - kLineBytes - 2);  // the last bind still takes a full-length line
    std::string b =
        "declare\n"
        "  type parts is table of varchar2(4000) index by pls_integer;\n"
        "  o parts;\n"
        "  k pls_integer := 1;\n"
        "  l varchar2(32767);\n"
        "  st integer;\n"
        "  more integer := 0;\n"
        "begin\n"
        "  for i in 1 .. " + n + " loop o(i) := null; end loop;\n"
        "  loop\n"
        // Checked before a line is taken: one read out of the buffer that then did not fit
        // would be lost, as GET_LINE cannot put it back.
        "    if k = " + n + " and nvl(lengthb(o(k)), 0) > " + room + " then more := 1; exit; end if;\n"
        "    dbms_output.get_line(l, st);\n"
        "    exit when st <> 0;\n"
        "    if lengthb(l) > " + cut + " then l := substrb(l, 1, " + std::to_string(kLineBytes - 3) + ") || '...'; end if;\n"
        "    if nvl(lengthb(o(k)), 0) + nvl(lengthb(l), 0) + 1 > 4000 then k := k + 1; end if;\n"
        "    o(k) := o(k) || l || chr(10);\n"
        "  end loop;\n";
    for (int i = 1; i <= kBinds; ++i) b += "  :o" + std::to_string(i) + " := o(" + std::to_string(i) + ");\n";
    b += "  :o" + std::to_string(kBinds + 1) + " := more;\nend;";
    return b;
}

std::vector<std::string> ReadOutput(const std::vector<std::optional<std::string>>& answer, bool& more) {
    std::vector<std::string> lines;
    more = answer.size() > static_cast<size_t>(kBinds) && answer[kBinds] && *answer[kBinds] == "1";
    for (size_t i = 0; i < answer.size() && i < static_cast<size_t>(kBinds); ++i) {
        if (!answer[i]) continue;
        // Every line ends with chr(10), an empty PUT_LINE('') too, so each piece up to one is a
        // line and nothing after the last is.
        const std::string& s = *answer[i];
        size_t start = 0;
        for (size_t end = s.find('\n'); end != std::string::npos; end = s.find('\n', start)) {
            lines.push_back(s.substr(start, end - start));
            start = end + 1;
        }
    }
    return lines;
}

}  // namespace sqc::output
