#pragma once

#include <string>
#include <vector>

namespace vkBasalt
{
    // What must not be in a bug report, because it gets posted in public
    struct PersonalData
    {
        std::vector<std::string> homes; // absolute paths, become ~
        std::vector<std::string> names; // user names of the system and of Steam, become <user>
        std::string host;               // becomes <host>
    };

    // Of the running process
    PersonalData collectPersonalData();

    // Works on plain text, line breaks included. Also hides the owner of any /home/NAME, /run/media/NAME and \Users\NAME.
    std::string hidePersonalData(const std::string& text, const PersonalData& data);
} // namespace vkBasalt
