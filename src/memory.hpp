#ifndef MEMORY_HPP_INCLUDED
#define MEMORY_HPP_INCLUDED

#include "logical_device.hpp"

#include <cstdint>

namespace vkBasalt
{
    inline constexpr uint32_t kNoMemoryType = UINT32_MAX;

    // Index of the first memory type allowed by typeBits that has all of properties, or kNoMemoryType when none does.
    // Callers that can fail cleanly check for kNoMemoryType instead of allocating from a type outside typeBits.
    uint32_t findMemoryType(LogicalDevice* pLogicalDevice, uint32_t typeBits, VkMemoryPropertyFlags properties);

    // Same lookup for callers without a failure path: logs an error and returns 0 when no type matches.
    uint32_t findMemoryTypeIndex(LogicalDevice* pLogicalDevice, uint32_t typeFilter, VkMemoryPropertyFlags properties);
}

#endif // MEMORY_HPP_INCLUDED
