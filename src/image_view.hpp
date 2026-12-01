#ifndef IMAGE_VIEW_HPP_INCLUDED
#define IMAGE_VIEW_HPP_INCLUDED
#include <vector>
#include <fstream>
#include <string>
#include <iostream>
#include <vector>
#include <memory>

#include "vulkan_include.hpp"

#include "logical_device.hpp"

namespace vkBasalt
{
    // One view of image (VK_NULL_HANDLE for a null image, so a failed resource does not cascade). usage 0 inherits
    // the image's usage; anything else restricts the view through VkImageViewUsageCreateInfo.
    VkImageView createImageView(
        LogicalDevice* pLogicalDevice,
        VkImage image,
        VkFormat format,
        VkImageViewType viewType  = VK_IMAGE_VIEW_TYPE_2D,
        VkImageAspectFlags aspect = VK_IMAGE_ASPECT_COLOR_BIT,
        VkImageUsageFlags usage   = 0);

    std::vector<VkImageView> createImageViews(
        LogicalDevice* pLogicalDevice,
        VkFormat format,
        const std::vector<VkImage>& images,
        VkImageViewType viewType      = VK_IMAGE_VIEW_TYPE_2D,
        VkImageAspectFlags aspectMask = VK_IMAGE_ASPECT_COLOR_BIT,
        uint32_t mipLevels            = 1);
}

#endif // IMAGE_VIEW_HPP_INCLUDED
