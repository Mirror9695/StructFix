#pragma once

#include <cstddef>
#include <string_view>

namespace structfix::loc {

// Minecraft locale codes look like "en_US", "en-GB" or "zh_CN".
// Only Chinese locales keep the Chinese text; every other locale (including
// unknown / empty ones from console or command blocks) uses English.
inline bool isChinese(std::string_view localeCode) {
    if (localeCode.size() < 2) {
        return false;
    }
    char const first = localeCode[0] | 0x20;
    char const second = localeCode[1] | 0x20;
    if (first != 'z' || second != 'h') {
        return false;
    }
    if (localeCode.size() == 2) {
        return true;
    }
    char const next = localeCode[2];
    return next == '_' || next == '-' || (next >= '0' && next <= '9');
}

inline std::string_view tr(std::string_view localeCode, std::string_view chinese, std::string_view english) {
    return isChinese(localeCode) ? chinese : english;
}

} // namespace structfix::loc
