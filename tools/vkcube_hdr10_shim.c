// LD_PRELOAD shim that makes vkcube behave like a native HDR10 game: it only offers the 10 bit HDR10 surface format and
// enables the color space extension. vkcube loads Vulkan through dlsym, so that is where the two functions get replaced.
// Needs a display server with HDR10 swapchains (tools/headless_display.sh, wayland). Built by test_runtime_transitions.sh:
//   cc -shared -fPIC tools/vkcube_hdr10_shim.c -o shim.so -ldl
#define _GNU_SOURCE
#include <dlfcn.h>
#include <string.h>
#include <vulkan/vulkan.h>

#define MAX_EXTENSIONS 64

static PFN_vkGetInstanceProcAddr realGetInstanceProcAddr;
static PFN_vkCreateInstance realCreateInstance;

static VkResult getSurfaceFormats(VkPhysicalDevice device, VkSurfaceKHR surface, uint32_t* count, VkSurfaceFormatKHR* formats)
{
    (void) device;
    (void) surface;
    *count = 1;
    if (formats) {
        formats[0].format     = VK_FORMAT_A2B10G10R10_UNORM_PACK32;
        formats[0].colorSpace = VK_COLOR_SPACE_HDR10_ST2084_EXT;
    }
    return VK_SUCCESS;
}

static VkResult createInstance(const VkInstanceCreateInfo* info, const VkAllocationCallbacks* allocator, VkInstance* instance)
{
    const char* extensions[MAX_EXTENSIONS];
    uint32_t count = info->enabledExtensionCount;
    if (count >= MAX_EXTENSIONS) return VK_ERROR_INITIALIZATION_FAILED;
    memcpy(extensions, info->ppEnabledExtensionNames, count * sizeof(*extensions));
    extensions[count++] = VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME;

    VkInstanceCreateInfo changed    = *info;
    changed.enabledExtensionCount   = count;
    changed.ppEnabledExtensionNames = extensions;
    return realCreateInstance(&changed, allocator, instance);
}

static PFN_vkVoidFunction getInstanceProcAddr(VkInstance instance, const char* name)
{
    PFN_vkVoidFunction real = realGetInstanceProcAddr(instance, name);
    if (!strcmp(name, "vkGetPhysicalDeviceSurfaceFormatsKHR")) return (PFN_vkVoidFunction) getSurfaceFormats;
    if (!strcmp(name, "vkGetInstanceProcAddr")) return (PFN_vkVoidFunction) getInstanceProcAddr;
    if (!strcmp(name, "vkCreateInstance")) {
        realCreateInstance = (PFN_vkCreateInstance) real;
        return (PFN_vkVoidFunction) createInstance;
    }
    return real;
}

__attribute__((visibility("default"))) void* dlsym(void* handle, const char* name)
{
    static void* (*realDlsym)(void*, const char*);
    if (!realDlsym) realDlsym = dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.34");
    if (!realDlsym) realDlsym = dlvsym(RTLD_NEXT, "dlsym", "GLIBC_2.2.5");

    void* real = realDlsym(handle, name);
    if (!real) return real;
    if (!strcmp(name, "vkGetInstanceProcAddr") && !realGetInstanceProcAddr) {
        realGetInstanceProcAddr = (PFN_vkGetInstanceProcAddr) real;
        return (void*) getInstanceProcAddr;
    }
    if (!strcmp(name, "vkGetPhysicalDeviceSurfaceFormatsKHR")) return (void*) getSurfaceFormats;
    if (!strcmp(name, "vkCreateInstance") && !realCreateInstance) {
        realCreateInstance = (PFN_vkCreateInstance) real;
        return (void*) createInstance;
    }
    return real;
}
