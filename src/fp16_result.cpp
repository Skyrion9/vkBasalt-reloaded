#include "fp16_result.hpp"

#include "logger.hpp"

#include <sys/utsname.h>
#include <unistd.h>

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

        std::string resultPath()
        {
            const char* home = std::getenv("HOME");
            return std::string(home ? home : ".") + "/.config/vkBasalt-reloaded/fp16_test_results";
        }

        // One line per GPU, so a laptop with two of them keeps both results.
        std::string gpuKey(const VkPhysicalDeviceProperties& gpu)
        {
            return std::to_string(gpu.vendorID) + ":" + std::to_string(gpu.deviceID);
        }

        // The kernel release stands for the OS. /etc/os-release would not work: inside Proton's container it describes the
        // Steam runtime, so native and Proton games would keep invalidating each other's result.
        std::string systemKey(const VkPhysicalDeviceProperties& gpu)
        {
            utsname os{};
            const bool known = uname(&os) == 0;
            return std::to_string(kTestVersion) + ":" + std::to_string(gpu.driverVersion) + ":"
                   + (known ? os.release : "unknown");
        }
    } // namespace

    std::optional<Fp16Result> loadFp16Result(const VkPhysicalDeviceProperties& gpu)
    {
        std::ifstream file(resultPath());
        std::string line;
        while (std::getline(file, line)) {
            std::istringstream fields(line);
            fields.imbue(std::locale::classic());
            std::string lineGpu, lineSystem;
            Fp16Result r;
            if (!(fields >> lineGpu >> lineSystem >> r.width >> r.height >> r.fp32Ms >> r.fp16Ms)) continue;
            if (lineGpu != gpuKey(gpu)) continue;
            if (lineSystem == systemKey(gpu) && r.fp32Ms > 0.0f && r.fp16Ms > 0.0f) return r;
            Logger::info("FP16 test: the saved result is for another driver or kernel version");
            return std::nullopt;
        }
        return std::nullopt;
    }

    void saveFp16Result(const VkPhysicalDeviceProperties& gpu, const Fp16Result& result)
    {
        const std::string path = resultPath();
        std::ostringstream content;
        content.imbue(std::locale::classic());
        content << "# FP16 test results, written by vkBasalt-reloaded. Delete this file to test again.\n"
                << "# gpu test:driver:kernel width height fp32Ms fp16Ms\n";
        {
            std::ifstream old(path);
            std::string line;
            while (std::getline(old, line)) {
                if (!line.empty() && line[0] != '#' && !line.starts_with(gpuKey(gpu) + " ")) content << line << "\n";
            }
        }
        content << gpuKey(gpu) << " " << systemKey(gpu) << " " << result.width << " " << result.height << " "
                << result.fp32Ms << " " << result.fp16Ms << "\n";

        // Another game may read or write the file right now, so it is replaced in one step.
        const std::string temp = path + "." + std::to_string(getpid());
        std::ofstream out(temp);
        out << content.str();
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
