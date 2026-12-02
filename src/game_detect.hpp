#pragma once

#include <string>

namespace vkBasalt
{

    // Compute a unique, human-readable game identifier.
    // Uses Steam AppID + game name when available, falls back to exe path + MD5.
    std::string computeGameId();

    // Returns a clean, human-readable display name.
    // Uses Steam AppID + game name when available, falls back to executable name.
    std::string getGameDisplayName();

} // namespace vkBasalt
