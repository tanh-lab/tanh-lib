#include <tanh/core/AbiNamespace.h>
#include <tanh/net/osc/Message.h>
#include <tanh/utils/RealtimeSanitizer.h>

#include <algorithm>
#include <cstddef>
#include <string_view>

// OSC 1.0 address-pattern matching ("OSC Message Dispatching and Pattern Matching"), plus the
// path-traversing wildcard `//` of OSC 1.1. A wildcard never matches '/', so matching the whole
// strings is matching part by part.

namespace thl::inline THL_ABI_NAMESPACE::net::osc {

namespace {

/// Whether @p c is in the character class @p members (the text between '[' or "[!" and ']').
bool class_contains(std::string_view members, char c) noexcept {
    for (size_t i = 0; i < members.size(); ++i) {
        // A '-' between two characters is a range; at the end it is itself.
        if (i + 2 < members.size() && members[i + 1] == '-') {
            const char low = std::min(members[i], members[i + 2]);
            const char high = std::max(members[i], members[i + 2]);
            if (c >= low && c <= high) { return true; }
            i += 2;
        } else if (members[i] == c) {
            return true;
        }
    }
    return false;
}

// Recursion: every recursive call starts after a '*', a '{...}' or a "//" of the pattern, so
// its depth is bounded by the pattern's length.
// NOLINTBEGIN(misc-no-recursion)
bool match(std::string_view pattern, std::string_view address) noexcept {
    size_t p = 0;
    size_t a = 0;
    while (p < pattern.size()) {
        const char c = pattern[p];

        if (c == '/' && p + 1 < pattern.size() && pattern[p + 1] == '/') {
            // "//": '/' and then any number of whole parts. Try the rest of the pattern (from
            // its second '/') at this '/' of the address and at every later one.
            if (a >= address.size() || address[a] != '/') { return false; }
            const std::string_view rest = pattern.substr(p + 1);
            for (size_t s = a; s < address.size(); ++s) {
                if (address[s] == '/' && match(rest, address.substr(s))) { return true; }
            }
            return false;
        }

        switch (c) {
            case '*': {
                while (p < pattern.size() && pattern[p] == '*') { ++p; }
                const std::string_view rest = pattern.substr(p);
                // Any number of characters of the current part.
                for (size_t s = a;; ++s) {
                    if (match(rest, address.substr(s))) { return true; }
                    if (s >= address.size() || address[s] == '/') { return false; }
                }
            }
            case '?':
                if (a >= address.size() || address[a] == '/') { return false; }
                ++p;
                ++a;
                break;
            case '[': {
                size_t first = p + 1;
                const bool negated = first < pattern.size() && pattern[first] == '!';
                if (negated) { ++first; }
                const size_t close = pattern.find(']', first);
                if (close == std::string_view::npos) { return false; }
                if (a >= address.size() || address[a] == '/') { return false; }
                const bool contained =
                    class_contains(pattern.substr(first, close - first), address[a]);
                if (contained == negated) { return false; }
                p = close + 1;
                ++a;
                break;
            }
            case '{': {
                const size_t close = pattern.find('}', p + 1);
                if (close == std::string_view::npos) { return false; }
                const std::string_view alternatives = pattern.substr(p + 1, close - p - 1);
                const std::string_view rest = pattern.substr(close + 1);
                const std::string_view tail = address.substr(a);
                size_t begin = 0;
                while (true) {
                    const size_t comma = alternatives.find(',', begin);
                    const size_t end =
                        comma == std::string_view::npos ? alternatives.size() : comma;
                    const std::string_view alternative = alternatives.substr(begin, end - begin);
                    if (tail.starts_with(alternative) &&
                        match(rest, tail.substr(alternative.size()))) {
                        return true;
                    }
                    if (comma == std::string_view::npos) { return false; }
                    begin = comma + 1;
                }
            }
            default:
                if (a >= address.size() || address[a] != c) { return false; }
                ++p;
                ++a;
                break;
        }
    }
    return a == address.size();
}
// NOLINTEND(misc-no-recursion)

}  // namespace

bool pattern_matches(std::string_view pattern,
                     std::string_view address) noexcept TANH_NONBLOCKING_FUNCTION {
    return match(pattern, address);
}

}  // namespace thl::inline THL_ABI_NAMESPACE::net::osc
