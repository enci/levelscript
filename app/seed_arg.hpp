#pragma once
#include <cctype>
#include <cerrno>
#include <cstdint>
#include <cstdlib>
#include <optional>
#include <string>

// A --seed value, for levelscript and levelscript-debugger. Plain digits are
// decimal, as @seed and the lab write seeds; a 0x prefix or any A-F digit
// makes it hex, as the debugger shows them ("72B709BB"). Write an all-digit
// debugger seed with 0x ("0x00012345"). Empty when it is not a 64-bit
// number, so a typo is an error rather than a different level.
inline std::optional<uint64_t> parse_seed_arg(std::string s) {
    int base = 10;
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        s = s.substr(2);
        base = 16;
    }
    if (s.empty()) return std::nullopt;
    for (char c : s) {
        if (std::isdigit((unsigned char)c)) continue;
        if (!std::isxdigit((unsigned char)c)) return std::nullopt;
        base = 16;
    }
    errno = 0;
    char* end = nullptr;
    unsigned long long v = std::strtoull(s.c_str(), &end, base);
    if (errno == ERANGE || *end != '\0') return std::nullopt;
    return (uint64_t)v;
}
