#include "ttml_utils.h"
#include <cassert>
#include <string>

int main() {
    // Regression test: collapsing multiple spaces before a tag must not shift the closing '>' index.
    const std::string input =
        "<tt itunes:timing=\"Word\"><body><div>"
        "<p begin=\"0\" end=\"1\"><span begin=\"0\">hello</span>   <span begin=\"0.5\">world</span></p>"
        "<translations><text for=\"L1\">a    b  c</text></translations>"
        "<transliterations><text for=\"L1\">kon  nichi   wa</text></transliterations>"
        "</div></body></tt>";
    const std::string expected =
        "<tt itunes:timing=\"Line\"><body><div>"
        "<p begin=\"0\" end=\"1\">hello world</p>"
        "<translations><text for=\"L1\">a b c</text></translations>"
        "<transliterations><text for=\"L1\">kon nichi wa</text></transliterations>"
        "</div></body></tt>";
    assert(syllableTtmlToPlain(input) == expected);

    // Trailing text without tags.
    assert(syllableTtmlToPlain("foo   bar  baz") == "foo bar baz");

    // Single spaces left intact.
    assert(syllableTtmlToPlain("<p>one two three</p>") == "<p>one two three</p>");

    // Unclosed tag preserved safely.
    assert(syllableTtmlToPlain("a  b<p attr=\"1\"") == "a b<p attr=\"1\"");

    return 0;
}
