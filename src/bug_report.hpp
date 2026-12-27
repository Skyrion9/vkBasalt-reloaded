#pragma once

#include "vulkan_include.hpp"

#include <string>

namespace vkBasalt
{
    class Config;
    struct LogicalDevice;
    struct LogicalSwapchain;

    inline constexpr const char* kIssuesUrl = "https://github.com/Skyrion9/vkBasalt-reloaded/issues";

    struct BugReport
    {
        std::string path;  // of the text file
        std::string error; // empty when it was saved
    };

    // Writes everything a bug report needs into ~/Downloads. The user posts it, so personal data is left out, see report_privacy.
    // Called between frames like the overlay's tabs. pSwapchain may be null.
    BugReport saveBugReport(const LogicalDevice* pDevice, const LogicalSwapchain* pSwapchain, Config& config);

    // VKBASALT_REPORT_AT_FRAME=N saves one at frame N, for when the overlay does not open. Called for every presented frame.
    void saveRequestedBugReport(const LogicalDevice* pDevice, const LogicalSwapchain* pSwapchain, Config* pConfig);

    // What the game told Vulkan about itself. DXVK and vkd3d-proton put their version there. May be null.
    void rememberApplication(const VkApplicationInfo* pInfo);
} // namespace vkBasalt
