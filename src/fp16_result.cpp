#include "fp16_result.hpp"

#include "logger.hpp"
#include "pipeline_cache.hpp"

#include <unistd.h>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <locale>
#include <sstream>
#include <string>
#include <system_error>
#include <vector>

namespace vkBasalt
{
    namespace
    {
        // Raise when the test or the shaders it measures change enough to make old results meaningless.
        constexpr int kTestVersion = 1;
        // Driver versions remembered per GPU, including the current one
        constexpr size_t kMaxResultsPerGpu = 5;
        // Smaller differences count as no change
        constexpr float kSameWithinPercent = 2.0f;

        struct SavedResult
        {
            std::string key; // gpuDriverKey
            Fp16Result result;
        };

        std::string resultPath()
        {
            const char* home = std::getenv("HOME");
            return std::string(home ? home : ".") + "/.config/vkBasalt-reloaded/fp16_test_results";
        }

        // The part of the key that names the GPU without its driver version
        std::string gpuPrefix(const std::string& key)
        {
            return key.substr(0, key.rfind('_') + 1);
        }

        // Results of all GPUs and drivers, oldest first
        std::vector<SavedResult> readResults()
        {
            std::vector<SavedResult> results;
            std::ifstream file(resultPath());
            std::string line;
            while (std::getline(file, line)) {
                std::istringstream fields(line);
                fields.imbue(std::locale::classic());
                SavedResult s;
                int testVersion = 0;
                Fp16Result& r   = s.result;
                if (!(fields >> s.key >> testVersion >> r.width >> r.height >> r.fp32Ms >> r.fp16Ms)) continue;
                if (testVersion == kTestVersion && r.fp32Ms > 0.0f && r.fp16Ms > 0.0f) results.push_back(s);
            }
            return results;
        }
    } // namespace

    Fp16Result::Verdict Fp16Result::verdict() const
    {
        const float percent = changePercent();
        if (percent <= -kSameWithinPercent) return Verdict::Faster;
        if (percent >= kSameWithinPercent) return Verdict::Slower;
        return Verdict::Same;
    }

    std::optional<Fp16Result> loadFp16Result(const VkPhysicalDeviceProperties& gpu)
    {
        const std::string key = gpuDriverKey(gpu);
        for (const SavedResult& s : readResults())
            if (s.key == key) return s.result;
        return std::nullopt;
    }

    bool isUnexpectedFp16Result(const VkPhysicalDeviceProperties& gpu, const Fp16Result& result)
    {
        const std::string prefix = gpuPrefix(gpuDriverKey(gpu));
        int balance              = 0; // above 0 when most results say slower
        for (const SavedResult& s : readResults())
            if (s.key.starts_with(prefix)) balance += static_cast<int>(s.result.verdict());
        return result.verdict() == (balance > 0 ? Fp16Result::Verdict::Faster : Fp16Result::Verdict::Slower);
    }

    void saveFp16Result(const VkPhysicalDeviceProperties& gpu, const Fp16Result& result)
    {
        const std::string key    = gpuDriverKey(gpu);
        const std::string prefix = gpuPrefix(key);

        std::vector<SavedResult> results = readResults();
        std::erase_if(results, [&](const SavedResult& s) { return s.key == key; });
        results.push_back({.key = key, .result = result});
        auto ofThisGpu = [&](const SavedResult& s) { return s.key.starts_with(prefix); };
        while (static_cast<size_t>(std::ranges::count_if(results, ofThisGpu)) > kMaxResultsPerGpu)
            results.erase(std::ranges::find_if(results, ofThisGpu));

        // Another game may read or write the file right now, so it is replaced in one step.
        const std::string path = resultPath();
        const std::string temp = path + "." + std::to_string(getpid());
        std::ofstream out(temp);
        out.imbue(std::locale::classic());
        out << "# FP16 test results, written by vkBasalt-reloaded. Delete this file to test again.\n"
            << "# vendor_device_driver testVersion width height fp32Ms fp16Ms\n";
        for (const SavedResult& s : results) {
            out << s.key << " " << kTestVersion << " " << s.result.width << " " << s.result.height << " "
                << s.result.fp32Ms << " " << s.result.fp16Ms << "\n";
        }
        out.close();
        std::error_code ec;
        if (out) std::filesystem::rename(temp, path, ec);
        if (!out || ec) {
            Logger::warn("FP16 test: could not save the result to " + path);
            std::filesystem::remove(temp, ec);
            return;
        }
        Logger::info("FP16 test: saved the result to " + path);
    }
} // namespace vkBasalt
