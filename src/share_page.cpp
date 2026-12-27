#include "share_page.hpp"

#include "layer_globals.hpp"
#include "logger.hpp"
#include "user_presets.hpp"

#include <atomic>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <system_error>
#include <utility>

namespace vkBasalt
{
    namespace
    {
        struct Request
        {
            std::string game;
            std::string look;
            std::string name;
        };

        std::mutex g_shareMutex;
        std::optional<Request> g_request;
        std::optional<ShareResult> g_result;
        std::atomic<bool> g_requested = false; // read every frame a screenshot is taken, without the lock

        // Returns the name, empty when it could not be written
        std::string writePicture(const std::filesystem::path& path, const std::vector<uint8_t>& jpeg)
        {
            if (jpeg.empty()) return "";
            std::ofstream file(path, std::ios::binary);
            file.write(reinterpret_cast<const char*>(jpeg.data()), static_cast<std::streamsize>(jpeg.size()));
            file.close();
            return file.fail() ? "" : path.filename().string();
        }

        ShareResult writeFiles(const Request& request, const SharedPictures& pictures)
        {
            namespace fs     = std::filesystem;
            const char* home = std::getenv("HOME");
            const fs::path folder(std::string(home ? home : ".") + "/Downloads");
            std::error_code ec;
            fs::create_directories(folder, ec);
            const std::string name = "vkbasalt-share-" + std::to_string(std::time(nullptr));

            const SharePicture picture{
                .sdr     = pictures.sdr,
                .hdr     = pictures.hdr,
                .off     = pictures.off,
                .sdrFile = writePicture(folder / (name + "-sdr.jpg"), pictures.sdr),
                .hdrFile = writePicture(folder / (name + "-hdr.jpg"), pictures.hdr),
                .offFile = writePicture(folder / (name + "-off.jpg"), pictures.off),
                .autoHdr = pictures.autoHdr};
            const fs::path page = folder / (name + ".html");
            std::ofstream out(page);
            out << makeSharePage(request.game, request.look, picture, request.name);
            out.close();
            if (out.fail()) return {.failed = true, .text = "Could not write to " + folder.string()};
            return {
                .failed = false,
                .text   = "Open this file in your browser to send your look in: " + page.string()
                          + (pictures.sdr.empty() ? " (the picture did not work)" : "")};
        }
    } // namespace

    void requestSharePage(const std::string& game, const std::string& look, const std::string& name)
    {
        std::scoped_lock lock(g_shareMutex);
        g_request           = Request{.game = game, .look = look, .name = name};
        g_requested         = true;
        g_triggerScreenshot = true;
    }

    bool sharePageRequested()
    {
        return g_requested.load();
    }

    PictureReceiver takeSharePageRequest()
    {
        if (!g_requested.exchange(false)) return {};
        std::scoped_lock lock(g_shareMutex);
        if (!g_request) return {};
        Request request = std::move(*g_request);
        g_request.reset();
        return [request = std::move(request)](const SharedPictures& pictures) {
            ShareResult result = writeFiles(request, pictures);
            Logger::info("Share: " + result.text);
            std::scoped_lock resultLock(g_shareMutex);
            g_result = std::move(result);
        };
    }

    std::optional<ShareResult> takeShareResult()
    {
        std::scoped_lock lock(g_shareMutex);
        return std::exchange(g_result, std::nullopt);
    }
} // namespace vkBasalt
