#include "imgui_file_browser.hpp"

#include <algorithm>
#include <cctype>
#include <cstdlib>
#include <filesystem>
#include <system_error>
#include <utility>

#include "imgui.h"
#include "test_hooks.hpp"

namespace fs = std::filesystem;

namespace vkBasalt
{
    namespace
    {
        std::string lower(std::string text)
        {
            std::ranges::transform(
                text, text.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
            return text;
        }

        bool isFolder(const std::string& path)
        {
            std::error_code ec;
            return !path.empty() && fs::is_directory(path, ec);
        }

        // Puts the next item on the same line when it still fits
        void sameLineIfFits(const char* nextLabel)
        {
            const ImGuiStyle& style = ImGui::GetStyle();
            const float width       = ImGui::CalcTextSize(nextLabel).x + style.FramePadding.x * 2.0f;
            ImGui::SameLine();
            if (ImGui::GetContentRegionAvail().x < width) ImGui::NewLine();
        }

        // Where desktops mount other drives: /run/media/USER/NAME, /media/USER/NAME, /media/NAME and /mnt/NAME
        void addDrives(std::vector<FileBrowser::Place>& places)
        {
            const char* user = std::getenv("USER");
            std::vector<std::string> parents;
            if (user) {
                parents.push_back(std::string("/run/media/") + user);
                parents.push_back(std::string("/media/") + user);
            }
            parents.emplace_back("/mnt");
            for (const std::string& parent : parents) {
                for (const FileBrowser::Entry& drive : FileBrowser::list(parent, {})) {
                    // Drives without a name are mounted by their long id
                    const std::string label = drive.name.size() > 16 ? drive.name.substr(0, 13) + "..." : drive.name;
                    places.push_back({.label = "Drive " + label, .folder = drive.path});
                }
            }
        }
    } // namespace

    FileBrowser::FileBrowser(std::initializer_list<const char*> extensions, Place ownPlace) :
        m_extensions(extensions.begin(), extensions.end()), m_ownPlace(std::move(ownPlace))
    {
    }

    std::vector<FileBrowser::Entry>
    FileBrowser::list(const std::string& folder, const std::vector<std::string>& extensions, bool hidden)
    {
        std::vector<std::pair<std::string, Entry>> found; // with the name in lower case, to sort by
        std::error_code ec;
        for (fs::directory_iterator it(folder, ec), end; !ec && it != end; it.increment(ec)) {
            Entry entry{.path = it->path().string(), .name = it->path().filename().string()};
            if (!hidden && entry.name.starts_with('.')) continue;
            std::error_code typeError; // a link to nowhere must not end the listing
            entry.isFolder              = it->is_directory(typeError);
            const std::string extension = lower(it->path().extension().string());
            if (!entry.isFolder && std::ranges::find(extensions, extension) == extensions.end()) continue;
            std::string key = lower(entry.name);
            found.emplace_back(std::move(key), std::move(entry));
        }
        std::ranges::sort(found, [](const auto& a, const auto& b) {
            return a.second.isFolder != b.second.isFolder ? a.second.isFolder : a.first < b.first;
        });
        std::vector<Entry> entries;
        entries.reserve(found.size());
        for (auto& [key, entry] : found)
            entries.push_back(std::move(entry));
        return entries;
    }

    void FileBrowser::go(const std::string& folder)
    {
        m_folder    = folder;
        m_filter[0] = '\0';
        m_listed    = false;
    }

    void FileBrowser::drawButton(const std::string& startFolder, const char* label)
    {
        const bool clicked = ImGui::Button(m_open ? "Close Browser" : label);
        logTestWidget(label);
        if (!clicked) return;
        m_open = !m_open;
        if (!m_open) return;

        const char* homeVariable = std::getenv("HOME");
        const std::string home   = homeVariable ? homeVariable : "/";
        m_places.clear();
        if (!m_ownPlace.folder.empty()) m_places.push_back(m_ownPlace);
        m_places.push_back({.label = "Home", .folder = home});
        if (isFolder(home + "/Downloads")) m_places.push_back({.label = "Downloads", .folder = home + "/Downloads"});
        addDrives(m_places);

        if (isFolder(startFolder))
            go(startFolder);
        else if (!isFolder(m_folder))
            go(m_places.front().folder);
        else
            go(m_folder); // files may have been added since
    }

    void FileBrowser::drawPlaces()
    {
        for (size_t i = 0; i < m_places.size(); i++) {
            const Place& place = m_places[i];
            if (i > 0) sameLineIfFits(place.label.c_str());
            ImGui::PushID(static_cast<int>(i));
            if (ImGui::Button(place.label.c_str())) go(place.folder);
            if (ImGui::IsItemHovered()) ImGui::SetTooltip("%s", place.folder.c_str());
            ImGui::PopID();
        }
    }

    void FileBrowser::drawPath()
    {
        // Each part of the path is a button to that folder
        std::string target;
        fs::path part;
        int id = 0;
        for (const fs::path& name : fs::path(m_folder)) {
            if (name.empty()) continue;
            part /= name;
            const std::string label = name.string();
            if (id > 0) sameLineIfFits(label.c_str());
            ImGui::PushID(id++);
            if (ImGui::SmallButton(label.c_str())) target = part.string();
            ImGui::PopID();
        }
        if (!target.empty()) go(target);
    }

    std::optional<std::string> FileBrowser::draw(float height)
    {
        if (!m_open) return std::nullopt;
        const bool picksFolder = m_extensions.empty();
        std::optional<std::string> picked;

        ImGui::PushID(this);
        ImGui::PushID("places");
        drawPlaces();
        ImGui::PopID();
        ImGui::PushID("path");
        drawPath();
        ImGui::PopID();

        ImGui::SetNextItemWidth(ImGui::GetContentRegionAvail().x * 0.6f);
        ImGui::InputTextWithHint("##filter", "Filter names", m_filter, sizeof(m_filter));
        ImGui::SameLine();
        if (ImGui::Checkbox("Hidden", &m_showHidden)) m_listed = false;

        if (!m_listed) {
            std::error_code ec;
            const fs::directory_iterator probe(m_folder, ec);
            m_readable = !ec;
            m_entries  = list(m_folder, m_extensions, m_showHidden);
            m_listed   = true;
        }

        std::string openFolder;
        ImGui::BeginChild("##entries", ImVec2(0, height), true);
        const std::string parent = fs::path(m_folder).parent_path().string();
        if (parent != m_folder && ImGui::Selectable("[..] up")) openFolder = parent;
        const std::string filter = lower(m_filter);
        bool any                 = false;
        for (const Entry& entry : m_entries) {
            if (!filter.empty() && lower(entry.name).find(filter) == std::string::npos) continue;
            any = true;
            ImGui::PushID(entry.path.c_str());
            if (entry.isFolder) ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.75f, 1.0f, 1.0f));
            if (ImGui::Selectable(entry.isFolder ? (entry.name + "/").c_str() : entry.name.c_str())) {
                if (entry.isFolder)
                    openFolder = entry.path;
                else
                    picked = entry.path;
            }
            if (entry.isFolder) ImGui::PopStyleColor();
            logTestWidget(entry.name.c_str());
            ImGui::PopID();
        }
        if (!m_readable)
            ImGui::TextDisabled("This folder cannot be opened");
        else if (!any)
            ImGui::TextDisabled(!filter.empty() ? "Nothing matches the filter" : "Nothing to pick here");
        ImGui::EndChild();

        if (picksFolder) {
            if (ImGui::Button("Use This Folder")) picked = m_folder;
            logTestWidget("Use This Folder");
        }
        ImGui::PopID();

        if (!openFolder.empty()) go(openFolder);
        if (picked) m_open = false;
        return picked;
    }
} // namespace vkBasalt
