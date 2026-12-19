#pragma once
#include <cstring>
#include <string>

/* Convert word-timed syllable TTML into line-timed form:
 *   1) itunes:timing="Word" -> "Line"
 *   2) strip per-word <span> wrappers everywhere (main <p> lines as well as
 *      the <text> entries inside <translations> and <transliterations>)
 *   3) collapse runs of 2+ spaces to a single space inside text segments */
inline std::string collapseSpaces(const std::string& s) {
    std::string out;
    out.reserve(s.size());
    bool prevSpace = false;
    for (char c : s) {
        if (c == ' ') {
            if (!prevSpace) out += c;
            prevSpace = true;
        } else {
            out += c;
            prevSpace = false;
        }
    }
    return out;
}

inline std::string syllableTtmlToPlain(const std::string& input) {
    std::string tt = input;
    const char* wordAttr = "itunes:timing=\"Word\"";
    size_t p = tt.find(wordAttr);
    if (p != std::string::npos) {
        tt.replace(p, std::strlen(wordAttr), "itunes:timing=\"Line\"");
    }

    std::string stripped;
    stripped.reserve(tt.size());
    for (size_t i = 0; i < tt.size();) {
        if (tt.compare(i, 6, "<span ") == 0) {
            size_t close = tt.find('>', i);
            i = (close == std::string::npos) ? tt.size() : close + 1;
        } else if (tt.compare(i, 7, "</span>") == 0) {
            i += 7;
        } else {
            stripped += tt[i++];
        }
    }

    std::string result;
    result.reserve(stripped.size());
    size_t pos = 0;
    while (pos < stripped.size()) {
        size_t open = stripped.find('<', pos);
        if (open == std::string::npos) {
            result += collapseSpaces(stripped.substr(pos));
            break;
        }
        if (open > pos) {
            result += collapseSpaces(stripped.substr(pos, open - pos));
        }
        size_t close = stripped.find('>', open);
        if (close == std::string::npos) {
            result += stripped.substr(open);
            break;
        }
        result.append(stripped, open, close - open + 1);
        pos = close + 1;
    }
    return result;
}
