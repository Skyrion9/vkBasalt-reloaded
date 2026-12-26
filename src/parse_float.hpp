#ifndef PARSE_FLOAT_HPP_INCLUDED
#define PARSE_FLOAT_HPP_INCLUDED

#include <charconv>
#include <string_view>

namespace vkBasalt
{
    // Reads one float at the start of text and moves text behind it. Unlike strtof and stof this ignores the locale of
    // the process (Wine and many games call setlocale, and then "0.5" reads as 0 where the decimal sign is a comma) and
    // never throws. Returns false and leaves text at the unreadable part when there is no number.
    inline bool takeFloat(std::string_view& text, float& result)
    {
        const size_t start = text.find_first_not_of(" \t\r");
        text.remove_prefix(start == std::string_view::npos ? text.size() : start);
        if (!text.empty() && text.front() == '+') text.remove_prefix(1);
        const auto [end, error] = std::from_chars(text.data(), text.data() + text.size(), result);
        if (error != std::errc{}) return false;
        text.remove_prefix(end - text.data());
        return true;
    }
} // namespace vkBasalt

#endif // PARSE_FLOAT_HPP_INCLUDED
