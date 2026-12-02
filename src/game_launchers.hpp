#pragma once

#include <string>

namespace vkBasalt
{
    // Where a game was launched from (Steam, Lutris, Heroic, plain Wine), read from the environment, the launchers'
    // own files and the Wine command line. game_detect combines these into the game id; nothing here is cached.
    // Every lookup returns an empty string when it does not apply.

    // Config id safe form of a name: letters and digits kept, spaces, '-' and '_' become one '_', the rest dropped.
    std::string sanitizeGameName(const std::string& s);

    // Steam AppID from SteamGameId / SteamAppId; empty for 0, "default" (Lutris placeholder) and non numeric values.
    std::string getSteamAppId();
    // Sanitized game name from the Steam app manifest of appId.
    std::string findSteamGameName(const std::string& appId);

    // Lutris game name from the env or the game YAML.
    std::string findLutrisGameName();
    // Lutris slug from the game YAML: stable across re-installs, unlike LUTRIS_GAME_UUID.
    std::string findLutrisSlug();

    // The game .exe from the Wine command line (the running binary is the Wine loader).
    std::string findWineGameExe();
    // Game name from the WINEPREFIX directory, skipping generic names such as "default".
    std::string getWinePrefixGameName();
    // Game name when WINEPREFIX is a Heroic prefix (Heroic sets no env var of its own).
    std::string findHeroicGameName();
} // namespace vkBasalt
