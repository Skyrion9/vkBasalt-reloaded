#pragma once

#include "vulkan_include.hpp"

namespace vkBasalt
{
    // Image hooks. vkCreateImageView is always ours (it restricts the usage of views on fake and real swapchain
    // images). vkCreateImage, vkBindImageMemory and vkDestroyImage are ours only with depthCapture=on: they track the
    // game's depth images and re-record the effect command buffers when the first one is bound or the tracked one
    // goes away. Returns our hook for pName, or nullptr when it is not one of these (or depth capture is off).
    PFN_vkVoidFunction getImageHook(const char* pName);
} // namespace vkBasalt
