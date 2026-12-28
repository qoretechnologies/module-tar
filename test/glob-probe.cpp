/** Compares GlobPattern with fnmatch() of the system, and counts its steps
*/
#include "GlobPattern.h"

#include <clocale>
#include <cstdio>
#include <cstring>
#include <fnmatch.h>

static bool never() {
    return false;
}

static bool has_bytes(const std::string& s) {
    return std::any_of(s.begin(), s.end(), [](char c) { return c & 0x80; });
}

static int fnmatch_bytes(const std::string& p, const std::string& n) {
    setlocale(LC_CTYPE, "C");
    int rc = fnmatch(p.c_str(), n.c_str(), 0);
    setlocale(LC_CTYPE, "C.UTF-8");
    return rc;
}

int main() {
    if (!setlocale(LC_ALL, "C.UTF-8")) {
        printf("no UTF-8 locale\n");
        return 2;
    }
    // each pattern of up to four parts with each name of up to four characters
    const std::vector<std::string> parts = {"*", "?", "a", "b", "/", ".", "\\", "\\*", "[", "]", "[ab]", "[!a]", "[^a",
        "-", "[a-c]", "[]a]", "[[:alpha:]]", "[[:digit:]", "\xc3\xa4", "[\xc3\xa4-\xc3\xb6]"};
    const std::vector<std::string> chars = {"a", "b", "/", ".", "*", "\\", "[", "]", "-", "1", "!", "\xc3\xa4"};
    std::vector<std::string> patterns = {"", "[", "[]", "[!]", "[a", "[a-", "[a-]", "[-a]", "[]-a]", "[[.a.]]", "[[=a=]b]",
        "[[.a.]-c]", "[[:alpha:][:digit:]]", "[[:none:]]", "[[:none:]a]", "[a[:none:]]", "[[:alpha]", "[[:alpha:]", "[[:]",
        "[[:a]", "[c-a]", "[\\]]", "[\\a-\\c]", "[a\\", "[!!]", "[!\\]a]", "*[*", "*\\", "**", "a**b", "*a*b", "*a*b*a",
        "[a-c-e]", "[/]", "[!/]", "[--a]", "[[a]", "[[:upper:]]", "[[-a]", "[[]", "[a-[.c.]]",
        "[a-cb-da]", "[cab]", "[b-ac]", "[b-a]", "[!b-a]", "[!ca-b]", "[ba-ca-a]", "[a-ab-bA-B]",
        "[a-eb]", "[[:alpha:]1[:alpha:]]"};
    std::vector<std::string> names = {"", "aab", "abcabc", "abab", "A", "ABC", "a/b", ".a", "\xff", "a\xff", "\xc3",
        "[:alpha", "[:alpha]", "[a", "[a]", "a]", "c]", "[]", "aaaaab", "\xe4\xbd\xa0", "\xf0\x9f\x98\x80", "e", "-]"};
    auto combine = [](const std::vector<std::string>& from, std::vector<std::string>& to, int max) {
        std::vector<std::string> last = {""};
        for (int i = 0; i < max; ++i) {
            std::vector<std::string> next;
            for (const std::string& a : last) {
                for (const std::string& b : from) {
                    next.push_back(a + b);
                }
            }
            to.insert(to.end(), next.begin(), next.end());
            last.swap(next);
        }
    };
    combine(parts, patterns, 3);
    combine(chars, names, 3);
    size_t count = 0;
    size_t different = 0;
    for (const std::string& p : patterns) {
        GlobPattern pattern(p);
        for (const std::string& n : names) {
            // two unfinished sets, which glibc takes the other way round than "[a-" and "[a"
            if ((p == "[[." || p == "[[-") && p == n) {
                continue;
            }
            ++count;
            bool expected = !fnmatch(p.c_str(), n.c_str(), 0);
            // where the characters do not match, glibc also compares the bytes; GlobPattern does not
            if (pattern.match(n, never) != expected
                && (!(has_bytes(p) || has_bytes(n)) || !fnmatch_bytes(p, n) != expected) && ++different <= 40) {
                printf("'%s' '%s': fnmatch() %d\n", p.c_str(), n.c_str(), expected);
            }
        }
    }
    printf("%zu comparisons, %zu different\n", count, different);

    // the number of steps
    std::string p;
    for (int i = 0; i < 100; ++i) {
        p += "*a";
    }
    uint64_t steps = 0;
    const std::string name(4000, 'a');
    if (GlobPattern(p + "b").match(name, never, &steps) || steps > 5 * (p.size() + 1) * name.size()) {
        printf("%llu steps\n", (unsigned long long)steps);
        ++different;
    }
    int asked = 0;
    if (GlobPattern("*" + std::string(1000, 'a') + "b").match(name, [&asked]() { return ++asked == 3; }) != -1
        || asked != 3) {
        printf("not ended\n");
        ++different;
    }
    return different ? 1 : 0;
}
