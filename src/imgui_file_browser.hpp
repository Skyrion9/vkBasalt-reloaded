#pragma once

#include <initializer_list>
#include <optional>
#include <string>
#include <vector>

namespace vkBasalt
{
    // The file browser of the overlay, for everything that asks for a file or folder. Keep one per use, it remembers its folder.
    class FileBrowser
    {
    public:
        struct Entry
        {
            std::string path;
            std::string name;
            bool isFolder = false;
        };
        struct Place
        {
            std::string label;
            std::string folder;
        };

        // extensions: what can be picked, lower case like ".cube". Empty = the user picks a folder.
        // ownPlace: an extra shortcut, in front of the general ones
        explicit FileBrowser(std::initializer_list<const char*> extensions = {}, Place ownPlace = {});

        // Button that shows or hides the browser. Opens at startFolder when that exists, otherwise where it was last.
        void drawButton(const std::string& startFolder, const char* label = "Browse...");
        // Call every frame below the button. Returns the path the user picked, once, and closes.
        std::optional<std::string> draw(float height);
        void refresh() { m_listed = false; }

        // Folders first, then files with one of the extensions, by name without regard to case
        static std::vector<Entry>
        list(const std::string& folder, const std::vector<std::string>& extensions, bool hidden = false);

    private:
        void go(const std::string& folder);
        void drawPlaces();
        void drawPath();

        std::vector<std::string> m_extensions;
        Place m_ownPlace;
        std::vector<Place> m_places;
        std::vector<Entry> m_entries;
        std::string m_folder;
        char m_filter[128] = {};
        bool m_open        = false;
        bool m_listed      = false;
        bool m_showHidden  = false;
        bool m_readable    = true;
    };
} // namespace vkBasalt
