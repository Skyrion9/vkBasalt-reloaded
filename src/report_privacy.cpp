#include "report_privacy.hpp"

#include <algorithm>
#include <array>
#include <cctype>
#include <cstddef>
#include <cstdlib>
#include <filesystem>
#include <pwd.h>
#include <string>
#include <string_view>
#include <system_error>
#include <unistd.h>
#include <vector>

namespace vkBasalt
{
    // Letters, digits, _ and everything outside ASCII, so that "max" is not found in "maxLuminance" or "steam_max"
    static bool isNameChar(char c)
    {
        const auto u = static_cast<unsigned char>(c);
        return std::isalnum(u) != 0 || c == '_' || u >= 0x80;
    }

    static bool equalsIgnoringCase(std::string_view a, std::string_view b)
    {
        return std::ranges::equal(a, b, [](char x, char y) {
            return std::tolower(static_cast<unsigned char>(x)) == std::tolower(static_cast<unsigned char>(y));
        });
    }

    static void replaceWord(std::string& text, const std::string& word, const std::string& with)
    {
        if (word.empty()) return;
        for (size_t at = 0; (at = text.find(word, at)) != std::string::npos;) {
            const size_t end = at + word.size();
            // A path starts with its separator, in front of it anything goes ("Z:\home\me")
            const bool startsWord = !isNameChar(word.front()) || at == 0 || !isNameChar(text[at - 1]);
            const bool endsWord   = end >= text.size() || !isNameChar(text[end]);
            if (startsWord && endsWord) {
                text.replace(at, word.size(), with);
                at += with.size();
            } else {
                at = end;
            }
        }
    }

    // The folder behind marker belongs to somebody, whoever it is: a container or Wine may use another name than the system
    static void hideFolderAfter(std::string& text, std::string_view marker)
    {
        static constexpr std::string_view kEnds = "/\\ \t\r\n\"':;,|<>";
        for (size_t at = 0; at + marker.size() < text.size(); at++) {
            if (!equalsIgnoringCase(std::string_view(text).substr(at, marker.size()), marker)) continue;
            const size_t from = at + marker.size();
            const size_t to   = std::min(text.find_first_of(kEnds, from), text.size());
            if (to > from) text.replace(from, to - from, "<user>");
            at = from;
        }
    }

    PersonalData collectPersonalData()
    {
        // Say nothing about anybody, and appear in names of systems, folders and launchers
        static constexpr std::array<std::string_view, 13> kCommon = {
            "root",      "user",   "deck",   "steam", "steamuser", "steamdeck", "gamer",
            "localhost", "ubuntu", "fedora", "arch",  "archlinux", "bazzite"};
        const auto isPersonal = [](std::string_view name) {
            return name.size() >= 2
                   && std::ranges::none_of(kCommon, [&](auto c) { return equalsIgnoringCase(c, name); });
        };

        PersonalData data;
        const auto addHome = [&](const std::string& path) {
            if (path.size() < 2 || path.front() != '/') return;
            std::error_code ec;
            const std::string real = std::filesystem::weakly_canonical(path, ec).string();
            for (std::string home : {path, real}) {
                while (home.size() > 1 && home.back() == '/')
                    home.pop_back();
                if (home.size() > 1 && std::ranges::find(data.homes, home) == data.homes.end())
                    data.homes.push_back(home);
            }
        };
        const auto addName = [&](const char* name) {
            if (name && isPersonal(name) && std::ranges::find(data.names, name) == data.names.end())
                data.names.emplace_back(name);
        };

        if (const char* home = std::getenv("HOME")) addHome(home);
        std::array<char, 4096> buffer{};
        passwd entry{};
        passwd* found = nullptr;
        if (getpwuid_r(getuid(), &entry, buffer.data(), buffer.size(), &found) == 0 && found) {
            if (found->pw_dir) addHome(found->pw_dir);
            addName(found->pw_name);
        }
        // SteamUser and SteamAppUser hold the name of the Steam account, which is half of its login
        for (const char* variable : {"USER", "LOGNAME", "SteamUser", "SteamAppUser"})
            addName(std::getenv(variable));

        std::array<char, 256> host{};
        if (gethostname(host.data(), host.size() - 1) == 0 && isPersonal(host.data())) data.host = host.data();

        // The longer one first, it may contain the other
        const auto longerFirst = [](const std::string& a, const std::string& b) { return a.size() > b.size(); };
        std::ranges::stable_sort(data.homes, longerFirst);
        std::ranges::stable_sort(data.names, longerFirst);
        return data;
    }

    std::string hidePersonalData(const std::string& text, const PersonalData& data)
    {
        std::string result = text;
        for (const std::string& home : data.homes) {
            replaceWord(result, home, "~");
            std::string windows = home; // as Wine shows it, behind "Z:"
            std::ranges::replace(windows, '/', '\\');
            replaceWord(result, windows, "~");
        }
        for (const char* marker : {"/home/", "\\home\\", "/run/media/", "\\run\\media\\", "\\users\\", "/users/"})
            hideFolderAfter(result, marker);
        for (const std::string& name : data.names)
            replaceWord(result, name, "<user>");
        replaceWord(result, data.host, "<host>");
        return result;
    }
} // namespace vkBasalt
