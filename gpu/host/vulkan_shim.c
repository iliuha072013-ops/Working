// SPDX-License-Identifier: GPL-3.0-or-later

// libidroid_vulkan.so: the Vulkan loader of a gpu-host given --driver DIR (gpu-host.cpp,
// use_driver), where the device's own driver is below metal2vulkan's floor (Adreno 740's
// Qualcomm driver has no shaderInt64) and DIR holds one that is not (Mesa's Turnip).
//
// Its soname is libvulkan.so.1, the first name metal2vulkan's runtime opens the loader by, so
// once gpu-host has loaded it (and the library's compile helpers have it preloaded, LD_PRELOAD)
// it is the loader the runtime finds. Its one exported function, vkGetInstanceProcAddr, opens at
// its first call the system's own loader through libadrenotools, which has that loader take the
// driver in IDROID_VULKAN_DRIVER_DIR (libvulkan_freedreno.so, or IDROID_VULKAN_DRIVER_NAME) in
// place of the vendor's, with its hooks from IDROID_VULKAN_HOOK_DIR (the package's native
// library directory), and hands every call to it. The system's loader stays the one that
// presents: Android's swapchain is the loader's, over the driver's VK_ANDROID_native_buffer.
//
// The driver DIR names is the one the device is taken from, and no other: libadrenotools returns
// a loader even where the driver given fails to load (its hook then calls the vendor's), so the
// physical devices are asked which driver they are (VK_DRIVER_ID_MESA_TURNIP) and every other
// one is left out of the count. A host given --driver therefore takes the package's driver or
// no device, drawing on the CPU, where it would otherwise take a vendor driver below
// metal2vulkan's floor and, on a phone, the window server with it.
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <adrenotools/driver.h>

// The types alone: the loader's one exported function is this file's, not the header's.
#define VK_NO_PROTOTYPES 1
#include <vulkan/vulkan.h>

typedef void (*VoidFunction)(void);
typedef VoidFunction (*GetInstanceProcAddr)(void* instance, const char* name);

static GetInstanceProcAddr target;
static pthread_once_t once = PTHREAD_ONCE_INIT;

/** The devices the driver DIR names offers, of the last enumeration, up to this many. */
enum { KEPT_MAX = 8 };
static VkPhysicalDevice kept[KEPT_MAX];
static uint32_t kept_count;
static pthread_mutex_t keep_lock = PTHREAD_MUTEX_INITIALIZER;

static void open_loader(void) {
    const char* dir = getenv("IDROID_VULKAN_DRIVER_DIR");
    const char* hooks = getenv("IDROID_VULKAN_HOOK_DIR");
    const char* name = getenv("IDROID_VULKAN_DRIVER_NAME");
    if (!name) name = "libvulkan_freedreno.so";
    void* loader = NULL;
    if (dir && hooks)
        loader = adrenotools_open_libvulkan(RTLD_NOW, ADRENOTOOLS_DRIVER_CUSTOM, NULL, hooks, dir,
                                            name, NULL, NULL);
    if (loader) {
        fprintf(stderr, "libidroid_vulkan: the driver %s%s\n", dir, name);
    } else {
        // The loader the vendor's driver is behind: its devices are not the driver DIR names, and
        // the enumeration below leaves them out.
        fprintf(stderr, "libidroid_vulkan: no driver %s%s: the system's loader\n", dir ? dir : "",
                name);
        loader = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    }
    if (loader) target = (GetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
}

// vkEnumeratePhysicalDevices, handing on the devices of the driver DIR names alone. The count
// call reads them all, keeps those whose driver is Mesa's Turnip, and says how many; the fill
// call hands on what was kept. No device of another driver is a refusal, never the vendor's.
static VkResult enumerate_kept(VkInstance instance, uint32_t* count, VkPhysicalDevice* devices) {
    typedef VkResult (*Enumerate)(VkInstance, uint32_t*, VkPhysicalDevice*);
    typedef void (*Properties2)(VkPhysicalDevice, VkPhysicalDeviceProperties2*);
    static Enumerate next;
    static Properties2 properties;
    if (!next) next = (Enumerate)target(instance, "vkEnumeratePhysicalDevices");
    if (!next) return VK_ERROR_INITIALIZATION_FAILED;
    if (!properties) properties = (Properties2)target(instance, "vkGetPhysicalDeviceProperties2");
    if (!devices) {
        uint32_t listed = 0;
        VkResult r = next(instance, &listed, NULL);
        if (r != VK_SUCCESS && r != VK_INCOMPLETE) return r;
        VkPhysicalDevice all[KEPT_MAX];
        uint32_t n = listed < KEPT_MAX ? listed : KEPT_MAX;
        r = next(instance, &n, all);
        if (r != VK_SUCCESS && r != VK_INCOMPLETE) return r;
        uint32_t keep = 0;
        for (uint32_t i = 0; i < n; i++) {
            VkPhysicalDeviceDriverProperties driver = {0};
            VkPhysicalDeviceProperties2 props = {0};
            driver.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
            props.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            props.pNext = &driver;
            if (properties) properties(all[i], &props);
            if (properties && driver.driverID == VK_DRIVER_ID_MESA_TURNIP) {
                kept[keep++] = all[i];
            } else {
                fprintf(stderr,
                        "libidroid_vulkan: %s is driver %u, not Mesa's Turnip: left out\n",
                        props.properties.deviceName, (unsigned)driver.driverID);
            }
        }
        pthread_mutex_lock(&keep_lock);
        kept_count = keep;
        pthread_mutex_unlock(&keep_lock);
        if (!keep) {
            fprintf(stderr, "libidroid_vulkan: no device of the driver given: none taken\n");
            return VK_ERROR_INCOMPATIBLE_DRIVER;
        }
        *count = keep;
        return VK_SUCCESS;
    }
    pthread_mutex_lock(&keep_lock);
    uint32_t n = *count < kept_count ? *count : kept_count;
    memcpy(devices, kept, n * sizeof(*devices));
    *count = kept_count;
    pthread_mutex_unlock(&keep_lock);
    return n < kept_count ? VK_INCOMPLETE : VK_SUCCESS;
}

__attribute__((visibility("default"))) VoidFunction vkGetInstanceProcAddr(void* instance,
                                                                          const char* name) {
    pthread_once(&once, open_loader);
    if (!target) return NULL;
    if (strcmp(name, "vkEnumeratePhysicalDevices") == 0) return (VoidFunction)enumerate_kept;
    return target(instance, name);
}
