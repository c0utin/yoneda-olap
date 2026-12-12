#pragma once
#include <utf8proc.h>
#include <stdexcept>
#include <string>
#include <vector>

namespace yoneda {
inline std::vector<std::string> words(const std::string &text) {
    std::vector<std::string> result;
    std::string word;
    for (size_t i = 0; i < text.size();) {
        int32_t c;
        auto n = utf8proc_iterate(reinterpret_cast<const uint8_t *>(text.data() + i), text.size() - i, &c);
        if (n < 0 || !c)
            throw std::runtime_error("Expected UTF-8 text without NULs");
        i += n;
        auto cat = utf8proc_category(c);
        if ((cat >= UTF8PROC_CATEGORY_LU && cat <= UTF8PROC_CATEGORY_NO) || c == '_') {
            uint8_t buf[4];
            auto len = utf8proc_encode_char(utf8proc_tolower(c), buf);
            word.append(reinterpret_cast<char *>(buf), len);
        } else if (!word.empty()) {
            result.push_back(word);
            word.clear();
        }
    }
    if (!word.empty())
        result.push_back(word);
    return result;
}
} // namespace yoneda
