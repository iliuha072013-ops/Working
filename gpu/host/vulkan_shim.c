// SPDX-License-Identifier: GPL-3.0-or-later

// libidroid_vulkan.so: the Vulkan loader of a gpu-host given --driver DIR (gpu-host.cpp,
// use_driver), where the device's own driver is below metal2vulkan's floor (Adreno 740's
// Qualcomm driver has no shaderInt64; the Mali-G610's r32p1 driver is Vulkan 1.1) and DIR holds
// one that is not (Mesa's Turnip for an Adreno, Mesa's PanVK over kbase for a Mali).
//
// Its soname is libvulkan.so.1, the first name metal2vulkan's runtime opens the loader by, so
// once gpu-host has loaded it (and the library's compile helpers have it preloaded, LD_PRELOAD)
// it is the loader the runtime finds. Its one function, vkGetInstanceProcAddr, opens at its first
// call the system's own loader through libadrenotools, which has that loader take the driver in
// IDROID_VULKAN_DRIVER_DIR (IDROID_VULKAN_DRIVER_NAME, else the one for the device's GPU:
// libvulkan_panfrost.so where a Mali's kbase node is there, libvulkan_freedreno.so elsewhere) in
// place of the vendor's, with its hooks from IDROID_VULKAN_HOOK_DIR (the package's native
// library directory), and hands every call to it. The system's loader stays the one that
// presents: Android's swapchain is the loader's, over the driver's VK_ANDROID_native_buffer. Where
// adrenotools opens nothing, the system's loader with the vendor's driver, as without --driver.
#include <dlfcn.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

#include <adrenotools/driver.h>

typedef void (*VoidFunction)(void);
typedef VoidFunction (*GetInstanceProcAddr)(void* instance, const char* name);

static GetInstanceProcAddr target;
static pthread_once_t once = PTHREAD_ONCE_INIT;

// The driver in `dir` for the device's GPU: PanVK where Arm's kbase driver has a Mali's node and
// the directory carries PanVK, Turnip elsewhere.
static const char* default_driver(const char* dir) {
    static const char panvk[] = "libvulkan_panfrost.so";
    if (dir && access("/dev/mali0", F_OK) == 0) {
        char path[4096];
        snprintf(path, sizeof path, "%s%s", dir, panvk);
        if (access(path, F_OK) == 0) return panvk;
    }
    return "libvulkan_freedreno.so";
}

static void open_loader(void) {
    const char* dir = getenv("IDROID_VULKAN_DRIVER_DIR");
    const char* hooks = getenv("IDROID_VULKAN_HOOK_DIR");
    const char* name = getenv("IDROID_VULKAN_DRIVER_NAME");
    if (!name) name = default_driver(dir);
    void* loader = NULL;
    if (dir && hooks)
        loader = adrenotools_open_libvulkan(RTLD_NOW, ADRENOTOOLS_DRIVER_CUSTOM, NULL, hooks, dir,
                                            name, NULL, NULL);
    if (loader) {
        fprintf(stderr, "libidroid_vulkan: the driver %s%s\n", dir, name);
    } else {
        fprintf(stderr, "libidroid_vulkan: no driver %s%s: the system's\n", dir ? dir : "", name);
        loader = dlopen("libvulkan.so", RTLD_NOW | RTLD_LOCAL);
    }
    if (loader) target = (GetInstanceProcAddr)dlsym(loader, "vkGetInstanceProcAddr");
}

__attribute__((visibility("default"))) VoidFunction vkGetInstanceProcAddr(void* instance,
                                                                          const char* name) {
    pthread_once(&once, open_loader);
    return target ? target(instance, name) : NULL;
}
