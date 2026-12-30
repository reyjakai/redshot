// rs_vulkan.c — Unified Dynamic Vulkan 1.3/1.4 Swapchain Presenter (Windows + Linux X11)
// Dynamically loads vulkan-1.dll (Windows) or libvulkan.so.1 (Linux) lazily on editor open,
// presents Blood-rendered BGRA8 frames via MAILBOX swapchain, and releases 100% of GPU state on close.

#ifdef _WIN32
#include <windows.h>
#include <vulkan/vulkan.h>
#include <vulkan/vulkan_win32.h>
#else
#include "rs_linux_x11.h"
#include <vulkan/vulkan.h>
#include <dlfcn.h>
#ifndef VK_KHR_XLIB_SURFACE_EXTENSION_NAME
#define VK_KHR_XLIB_SURFACE_EXTENSION_NAME "VK_KHR_xlib_surface"
#endif
#ifndef VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR
#define VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR ((VkStructureType)1000004000)
#endif
typedef VkFlags VkXlibSurfaceCreateFlagsKHR;
typedef struct {
    VkStructureType             sType;
    const void                 *pNext;
    VkXlibSurfaceCreateFlagsKHR flags;
    RsDisplay                  *dpy;
    RsWindow                    window;
} RsVkXlibSurfaceCreateInfoKHR;
typedef VkResult (VKAPI_PTR *PFN_rsVkCreateXlibSurfaceKHR)(
    VkInstance, const RsVkXlibSurfaceCreateInfoKHR *, const VkAllocationCallbacks *, VkSurfaceKHR *);
#endif

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef struct RsVkCtx {
#ifdef _WIN32
    HMODULE                     vk_lib;
    PFN_vkCreateWin32SurfaceKHR CreatePlatformSurfaceKHR;
#else
    void                       *vk_lib;
    PFN_rsVkCreateXlibSurfaceKHR CreatePlatformSurfaceKHR;
#endif
    PFN_vkGetInstanceProcAddr   get_inst_proc;

    PFN_vkCreateInstance                          CreateInstance;
    PFN_vkDestroyInstance                         DestroyInstance;
    PFN_vkEnumeratePhysicalDevices                EnumeratePhysicalDevices;
    PFN_vkGetPhysicalDeviceProperties             GetPhysicalDeviceProperties;
    PFN_vkGetPhysicalDeviceQueueFamilyProperties  GetPhysicalDeviceQueueFamilyProperties;
    PFN_vkGetPhysicalDeviceMemoryProperties       GetPhysicalDeviceMemoryProperties;
    PFN_vkCreateDevice                            CreateDevice;
    PFN_vkGetDeviceProcAddr                       GetDeviceProcAddr;
    PFN_vkDestroySurfaceKHR                       DestroySurfaceKHR;
    PFN_vkGetPhysicalDeviceSurfaceSupportKHR      GetPhysicalDeviceSurfaceSupportKHR;
    PFN_vkGetPhysicalDeviceSurfaceCapabilitiesKHR GetPhysicalDeviceSurfaceCapabilitiesKHR;
    PFN_vkGetPhysicalDeviceSurfaceFormatsKHR      GetPhysicalDeviceSurfaceFormatsKHR;
    PFN_vkGetPhysicalDeviceSurfacePresentModesKHR GetPhysicalDeviceSurfacePresentModesKHR;

    PFN_vkDestroyDevice               DestroyDevice;
    PFN_vkGetDeviceQueue              GetDeviceQueue;
    PFN_vkDeviceWaitIdle              DeviceWaitIdle;
    PFN_vkCreateSwapchainKHR          CreateSwapchainKHR;
    PFN_vkDestroySwapchainKHR         DestroySwapchainKHR;
    PFN_vkGetSwapchainImagesKHR       GetSwapchainImagesKHR;
    PFN_vkAcquireNextImageKHR         AcquireNextImageKHR;
    PFN_vkQueuePresentKHR             QueuePresentKHR;
    PFN_vkCreateCommandPool           CreateCommandPool;
    PFN_vkDestroyCommandPool          DestroyCommandPool;
    PFN_vkAllocateCommandBuffers      AllocateCommandBuffers;
    PFN_vkResetCommandBuffer          ResetCommandBuffer;
    PFN_vkBeginCommandBuffer          BeginCommandBuffer;
    PFN_vkEndCommandBuffer            EndCommandBuffer;
    PFN_vkCmdPipelineBarrier          CmdPipelineBarrier;
    PFN_vkCmdCopyBufferToImage        CmdCopyBufferToImage;
    PFN_vkQueueSubmit                 QueueSubmit;
    PFN_vkCreateSemaphore             CreateSemaphore;
    PFN_vkDestroySemaphore            DestroySemaphore;
    PFN_vkCreateFence                 CreateFence;
    PFN_vkDestroyFence                DestroyFence;
    PFN_vkWaitForFences               WaitForFences;
    PFN_vkResetFences                 ResetFences;
    PFN_vkCreateBuffer                CreateBuffer;
    PFN_vkDestroyBuffer               DestroyBuffer;
    PFN_vkGetBufferMemoryRequirements GetBufferMemoryRequirements;
    PFN_vkAllocateMemory              AllocateMemory;
    PFN_vkFreeMemory                  FreeMemory;
    PFN_vkBindBufferMemory            BindBufferMemory;
    PFN_vkMapMemory                   MapMemory;
    PFN_vkUnmapMemory                 UnmapMemory;

    VkInstance       instance;
    VkSurfaceKHR     surface;
    VkPhysicalDevice phys_dev;
    uint32_t         queue_family;
    VkDevice         device;
    VkQueue          queue;
    VkCommandPool    cmd_pool;
    VkCommandBuffer  cmd_buf;
    VkSemaphore      sem_avail;
    VkSemaphore      sem_done;
    VkFence          fence;

    VkSwapchainKHR   swapchain;
    VkFormat         swap_fmt;
    uint32_t         swap_w;
    uint32_t         swap_h;
    uint32_t         img_count;
    VkImage          images[8];

    VkBuffer         staging_buf;
    VkDeviceMemory   staging_mem;
    void            *staging_ptr;
    size_t           staging_cap;

    char             gpu_name[256];
    int              swap_is_bgra;
} RsVkCtx;

#define LOAD_INST(c, name) do { \
    (c)->name = (PFN_vk##name)(c)->get_inst_proc((c)->instance, "vk" #name); \
    if (!(c)->name) goto fail; \
} while (0)

#define LOAD_DEV(c, name) do { \
    (c)->name = (PFN_vk##name)(c)->GetDeviceProcAddr((c)->device, "vk" #name); \
    if (!(c)->name) goto fail; \
} while (0)

static uint32_t find_mem_type(RsVkCtx *c, uint32_t filter, VkMemoryPropertyFlags props) {
    VkPhysicalDeviceMemoryProperties mp;
    c->GetPhysicalDeviceMemoryProperties(c->phys_dev, &mp);
    for (uint32_t i = 0; i < mp.memoryTypeCount; i++) {
        if ((filter & (1u << i)) && ((mp.memoryTypes[i].propertyFlags & props) == props)) return i;
    }
    return UINT32_MAX;
}

static void destroy_staging(RsVkCtx *c) {
    if (c->staging_ptr && c->staging_mem) { c->UnmapMemory(c->device, c->staging_mem); c->staging_ptr = NULL; }
    if (c->staging_buf) { c->DestroyBuffer(c->device, c->staging_buf, NULL); c->staging_buf = VK_NULL_HANDLE; }
    if (c->staging_mem) { c->FreeMemory(c->device, c->staging_mem, NULL); c->staging_mem = VK_NULL_HANDLE; }
    c->staging_cap = 0;
}

static int ensure_staging(RsVkCtx *c, size_t need_bytes) {
    if (c->staging_cap >= need_bytes && c->staging_ptr != NULL) return 1;
    destroy_staging(c);

    VkBufferCreateInfo bci = {0};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = (VkDeviceSize)need_bytes;
    bci.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (c->CreateBuffer(c->device, &bci, NULL, &c->staging_buf) != VK_SUCCESS) return 0;

    VkMemoryRequirements req;
    c->GetBufferMemoryRequirements(c->device, c->staging_buf, &req);
    uint32_t mt = find_mem_type(c, req.memoryTypeBits,
                                VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (mt == UINT32_MAX) { destroy_staging(c); return 0; }

    VkMemoryAllocateInfo mai = {0};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = mt;
    if (c->AllocateMemory(c->device, &mai, NULL, &c->staging_mem) != VK_SUCCESS ||
        c->BindBufferMemory(c->device, c->staging_buf, c->staging_mem, 0) != VK_SUCCESS ||
        c->MapMemory(c->device, c->staging_mem, 0, (VkDeviceSize)need_bytes, 0, &c->staging_ptr) != VK_SUCCESS) {
        destroy_staging(c);
        return 0;
    }
    c->staging_cap = need_bytes;
    return 1;
}

static int recreate_swapchain(RsVkCtx *c, uint32_t req_w, uint32_t req_h) {
    if (c->device == VK_NULL_HANDLE) return 0;
    c->DeviceWaitIdle(c->device);

    VkSurfaceCapabilitiesKHR caps;
    if (c->GetPhysicalDeviceSurfaceCapabilitiesKHR(c->phys_dev, c->surface, &caps) != VK_SUCCESS) return 0;

    uint32_t w = caps.currentExtent.width;
    uint32_t h = caps.currentExtent.height;
    if (w == UINT32_MAX || h == UINT32_MAX) {
        w = req_w; h = req_h;
        if (w < caps.minImageExtent.width) w = caps.minImageExtent.width;
        if (w > caps.maxImageExtent.width) w = caps.maxImageExtent.width;
        if (h < caps.minImageExtent.height) h = caps.minImageExtent.height;
        if (h > caps.maxImageExtent.height) h = caps.maxImageExtent.height;
    }
    if (w == 0 || h == 0) return 0;

    uint32_t fmt_n = 0;
    c->GetPhysicalDeviceSurfaceFormatsKHR(c->phys_dev, c->surface, &fmt_n, NULL);
    if (fmt_n == 0) return 0;
    VkSurfaceFormatKHR fmts[32];
    if (fmt_n > 32) fmt_n = 32;
    c->GetPhysicalDeviceSurfaceFormatsKHR(c->phys_dev, c->surface, &fmt_n, fmts);

    VkSurfaceFormatKHR chosen = fmts[0];
    c->swap_is_bgra = 1;
    for (uint32_t i = 0; i < fmt_n; i++) {
        if (fmts[i].format == VK_FORMAT_B8G8R8A8_UNORM) { chosen = fmts[i]; c->swap_is_bgra = 1; break; }
    }
    if (chosen.format == VK_FORMAT_R8G8B8A8_UNORM) c->swap_is_bgra = 0;

    uint32_t want_imgs = caps.minImageCount + 1;
    if (caps.maxImageCount > 0 && want_imgs > caps.maxImageCount) want_imgs = caps.maxImageCount;
    if (want_imgs > 8) want_imgs = 8;

    VkPresentModeKHR present_mode = VK_PRESENT_MODE_FIFO_KHR;
    uint32_t pm_n = 0;
    if (c->GetPhysicalDeviceSurfacePresentModesKHR &&
        c->GetPhysicalDeviceSurfacePresentModesKHR(c->phys_dev, c->surface, &pm_n, NULL) == VK_SUCCESS && pm_n > 0) {
        VkPresentModeKHR pms[16];
        if (pm_n > 16) pm_n = 16;
        if (c->GetPhysicalDeviceSurfacePresentModesKHR(c->phys_dev, c->surface, &pm_n, pms) == VK_SUCCESS) {
            int has_imm = 0;
            for (uint32_t i = 0; i < pm_n; i++) {
                if (pms[i] == VK_PRESENT_MODE_MAILBOX_KHR) { present_mode = VK_PRESENT_MODE_MAILBOX_KHR; break; }
                if (pms[i] == VK_PRESENT_MODE_IMMEDIATE_KHR) has_imm = 1;
            }
            if (present_mode == VK_PRESENT_MODE_FIFO_KHR && has_imm) present_mode = VK_PRESENT_MODE_IMMEDIATE_KHR;
        }
    }

    VkSwapchainKHR old_sc = c->swapchain;
    VkSwapchainCreateInfoKHR sci = {0};
    sci.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    sci.surface = c->surface;
    sci.minImageCount = want_imgs;
    sci.imageFormat = chosen.format;
    sci.imageColorSpace = chosen.colorSpace;
    sci.imageExtent.width = w;
    sci.imageExtent.height = h;
    sci.imageArrayLayers = 1;
    sci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    sci.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    sci.preTransform = caps.currentTransform;
    sci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    sci.presentMode = present_mode;
    sci.clipped = VK_TRUE;
    sci.oldSwapchain = old_sc;

    VkSwapchainKHR new_sc = VK_NULL_HANDLE;
    VkResult res = c->CreateSwapchainKHR(c->device, &sci, NULL, &new_sc);
    if (old_sc != VK_NULL_HANDLE) c->DestroySwapchainKHR(c->device, old_sc, NULL);
    if (res != VK_SUCCESS) { c->swapchain = VK_NULL_HANDLE; return 0; }

    c->swapchain = new_sc;
    c->swap_fmt = chosen.format;
    c->swap_w = w;
    c->swap_h = h;
    c->img_count = 8;
    c->GetSwapchainImagesKHR(c->device, c->swapchain, &c->img_count, c->images);
    return ensure_staging(c, (size_t)w * (size_t)h * 4);
}

void rs_vk_destroy(RsVkCtx *c) {
    if (c == NULL) return;
    if (c->device) {
        if (c->DeviceWaitIdle) c->DeviceWaitIdle(c->device);
        destroy_staging(c);
        if (c->swapchain && c->DestroySwapchainKHR) c->DestroySwapchainKHR(c->device, c->swapchain, NULL);
        if (c->fence && c->DestroyFence) c->DestroyFence(c->device, c->fence, NULL);
        if (c->sem_avail && c->DestroySemaphore) c->DestroySemaphore(c->device, c->sem_avail, NULL);
        if (c->sem_done && c->DestroySemaphore) c->DestroySemaphore(c->device, c->sem_done, NULL);
        if (c->cmd_pool && c->DestroyCommandPool) c->DestroyCommandPool(c->device, c->cmd_pool, NULL);
        if (c->DestroyDevice) c->DestroyDevice(c->device, NULL);
    }
    if (c->surface && c->DestroySurfaceKHR) c->DestroySurfaceKHR(c->instance, c->surface, NULL);
    if (c->instance && c->DestroyInstance) c->DestroyInstance(c->instance, NULL);
    if (c->vk_lib) {
#ifdef _WIN32
        FreeLibrary(c->vk_lib);
#else
        dlclose(c->vk_lib);
#endif
    }
    free(c);
}

#ifdef _WIN32
RsVkCtx *rs_vk_create(HWND hwnd, uint32_t w, uint32_t h) {
    if (!hwnd) return NULL;
#else
RsVkCtx *rs_vk_create(RsDisplay *dpy, RsWindow win, uint32_t w, uint32_t h) {
    if (!dpy || !win) return NULL;
#endif
    RsVkCtx *c = (RsVkCtx *)calloc(1, sizeof(RsVkCtx));
    if (!c) return NULL;

#ifdef _WIN32
    c->vk_lib = LoadLibraryW(L"vulkan-1.dll");
    if (!c->vk_lib) goto fail;
    c->get_inst_proc = (PFN_vkGetInstanceProcAddr)GetProcAddress(c->vk_lib, "vkGetInstanceProcAddr");
    const char *exts[] = { VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_WIN32_SURFACE_EXTENSION_NAME };
#else
    c->vk_lib = dlopen("libvulkan.so.1", RTLD_LAZY);
    if (!c->vk_lib) c->vk_lib = dlopen("libvulkan.so", RTLD_LAZY);
    if (!c->vk_lib) goto fail;
    c->get_inst_proc = (PFN_vkGetInstanceProcAddr)dlsym(c->vk_lib, "vkGetInstanceProcAddr");
    const char *exts[] = { VK_KHR_SURFACE_EXTENSION_NAME, VK_KHR_XLIB_SURFACE_EXTENSION_NAME };
#endif
    if (!c->get_inst_proc) goto fail;
    c->CreateInstance = (PFN_vkCreateInstance)c->get_inst_proc(NULL, "vkCreateInstance");
    if (!c->CreateInstance) goto fail;

    VkApplicationInfo app = {0};
    app.sType = VK_STRUCTURE_TYPE_APPLICATION_INFO;
    app.pApplicationName = "Redshot";
    app.applicationVersion = VK_MAKE_VERSION(0, 4, 3);
    app.pEngineName = "RedshotVulkan";
    app.engineVersion = VK_MAKE_VERSION(0, 4, 3);
    app.apiVersion = VK_API_VERSION_1_3;

    VkInstanceCreateInfo ici = {0};
    ici.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    ici.pApplicationInfo = &app;
    ici.enabledExtensionCount = 2;
    ici.ppEnabledExtensionNames = exts;
    if (c->CreateInstance(&ici, NULL, &c->instance) != VK_SUCCESS) goto fail;

    LOAD_INST(c, DestroyInstance);
    LOAD_INST(c, EnumeratePhysicalDevices);
    LOAD_INST(c, GetPhysicalDeviceProperties);
    LOAD_INST(c, GetPhysicalDeviceQueueFamilyProperties);
    LOAD_INST(c, GetPhysicalDeviceMemoryProperties);
    LOAD_INST(c, CreateDevice);
    LOAD_INST(c, GetDeviceProcAddr);
    LOAD_INST(c, DestroySurfaceKHR);
    LOAD_INST(c, GetPhysicalDeviceSurfaceSupportKHR);
    LOAD_INST(c, GetPhysicalDeviceSurfaceCapabilitiesKHR);
    LOAD_INST(c, GetPhysicalDeviceSurfaceFormatsKHR);
    LOAD_INST(c, GetPhysicalDeviceSurfacePresentModesKHR);

#ifdef _WIN32
    c->CreatePlatformSurfaceKHR = (PFN_vkCreateWin32SurfaceKHR)c->get_inst_proc(c->instance, "vkCreateWin32SurfaceKHR");
    if (!c->CreatePlatformSurfaceKHR) goto fail;
    VkWin32SurfaceCreateInfoKHR srf = {0};
    srf.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    srf.hinstance = GetModuleHandleW(NULL);
    srf.hwnd = hwnd;
    if (c->CreatePlatformSurfaceKHR(c->instance, &srf, NULL, &c->surface) != VK_SUCCESS) goto fail;
#else
    c->CreatePlatformSurfaceKHR = (PFN_rsVkCreateXlibSurfaceKHR)c->get_inst_proc(c->instance, "vkCreateXlibSurfaceKHR");
    if (!c->CreatePlatformSurfaceKHR) goto fail;
    RsVkXlibSurfaceCreateInfoKHR srf = {0};
    srf.sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR;
    srf.dpy = dpy;
    srf.window = win;
    if (c->CreatePlatformSurfaceKHR(c->instance, &srf, NULL, &c->surface) != VK_SUCCESS) goto fail;
#endif

    uint32_t dev_n = 0;
    c->EnumeratePhysicalDevices(c->instance, &dev_n, NULL);
    if (dev_n == 0) goto fail;
    VkPhysicalDevice devs[16];
    if (dev_n > 16) dev_n = 16;
    c->EnumeratePhysicalDevices(c->instance, &dev_n, devs);

    int best_score = -1;
    for (uint32_t i = 0; i < dev_n; i++) {
        uint32_t qn = 0;
        c->GetPhysicalDeviceQueueFamilyProperties(devs[i], &qn, NULL);
        VkQueueFamilyProperties qps[32];
        if (qn > 32) qn = 32;
        c->GetPhysicalDeviceQueueFamilyProperties(devs[i], &qn, qps);
        uint32_t fq = UINT32_MAX;
        for (uint32_t q = 0; q < qn; q++) {
            VkBool32 sup = VK_FALSE;
            c->GetPhysicalDeviceSurfaceSupportKHR(devs[i], q, c->surface, &sup);
            if ((qps[q].queueFlags & VK_QUEUE_GRAPHICS_BIT) && sup) { fq = q; break; }
        }
        if (fq == UINT32_MAX) continue;
        VkPhysicalDeviceProperties props;
        c->GetPhysicalDeviceProperties(devs[i], &props);
        int score = (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_DISCRETE_GPU) ? 100 :
                    (props.deviceType == VK_PHYSICAL_DEVICE_TYPE_INTEGRATED_GPU) ? 50 : 10;
        if (score > best_score) {
            best_score = score;
            c->phys_dev = devs[i];
            c->queue_family = fq;
            snprintf(c->gpu_name, sizeof(c->gpu_name), "Vulkan %u.%u · %s",
                     VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion), props.deviceName);
        }
    }
    if (c->phys_dev == VK_NULL_HANDLE) goto fail;

    float prio = 1.0f;
    VkDeviceQueueCreateInfo qci = {0};
    qci.sType = VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO;
    qci.queueFamilyIndex = c->queue_family;
    qci.queueCount = 1;
    qci.pQueuePriorities = &prio;

    const char *dev_exts[] = { VK_KHR_SWAPCHAIN_EXTENSION_NAME };
    VkDeviceCreateInfo dci = {0};
    dci.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    dci.queueCreateInfoCount = 1;
    dci.pQueueCreateInfos = &qci;
    dci.enabledExtensionCount = 1;
    dci.ppEnabledExtensionNames = dev_exts;
    if (c->CreateDevice(c->phys_dev, &dci, NULL, &c->device) != VK_SUCCESS) goto fail;

    LOAD_DEV(c, DestroyDevice);
    LOAD_DEV(c, GetDeviceQueue);
    LOAD_DEV(c, DeviceWaitIdle);
    LOAD_DEV(c, CreateSwapchainKHR);
    LOAD_DEV(c, DestroySwapchainKHR);
    LOAD_DEV(c, GetSwapchainImagesKHR);
    LOAD_DEV(c, AcquireNextImageKHR);
    LOAD_DEV(c, QueuePresentKHR);
    LOAD_DEV(c, CreateCommandPool);
    LOAD_DEV(c, DestroyCommandPool);
    LOAD_DEV(c, AllocateCommandBuffers);
    LOAD_DEV(c, ResetCommandBuffer);
    LOAD_DEV(c, BeginCommandBuffer);
    LOAD_DEV(c, EndCommandBuffer);
    LOAD_DEV(c, CmdPipelineBarrier);
    LOAD_DEV(c, CmdCopyBufferToImage);
    LOAD_DEV(c, QueueSubmit);
    LOAD_DEV(c, CreateSemaphore);
    LOAD_DEV(c, DestroySemaphore);
    LOAD_DEV(c, CreateFence);
    LOAD_DEV(c, DestroyFence);
    LOAD_DEV(c, WaitForFences);
    LOAD_DEV(c, ResetFences);
    LOAD_DEV(c, CreateBuffer);
    LOAD_DEV(c, DestroyBuffer);
    LOAD_DEV(c, GetBufferMemoryRequirements);
    LOAD_DEV(c, AllocateMemory);
    LOAD_DEV(c, FreeMemory);
    LOAD_DEV(c, BindBufferMemory);
    LOAD_DEV(c, MapMemory);
    LOAD_DEV(c, UnmapMemory);

    c->GetDeviceQueue(c->device, c->queue_family, 0, &c->queue);

    VkCommandPoolCreateInfo cpci = {0};
    cpci.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    cpci.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    cpci.queueFamilyIndex = c->queue_family;
    if (c->CreateCommandPool(c->device, &cpci, NULL, &c->cmd_pool) != VK_SUCCESS) goto fail;

    VkCommandBufferAllocateInfo cbai = {0};
    cbai.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    cbai.commandPool = c->cmd_pool;
    cbai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY;
    cbai.commandBufferCount = 1;
    if (c->AllocateCommandBuffers(c->device, &cbai, &c->cmd_buf) != VK_SUCCESS) goto fail;

    VkSemaphoreCreateInfo smci = {0};
    smci.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;
    if (c->CreateSemaphore(c->device, &smci, NULL, &c->sem_avail) != VK_SUCCESS ||
        c->CreateSemaphore(c->device, &smci, NULL, &c->sem_done) != VK_SUCCESS) goto fail;

    VkFenceCreateInfo fci = {0};
    fci.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;
    fci.flags = VK_FENCE_CREATE_SIGNALED_BIT;
    if (c->CreateFence(c->device, &fci, NULL, &c->fence) != VK_SUCCESS) goto fail;

    if (!recreate_swapchain(c, w, h)) goto fail;
    return c;

fail:
    rs_vk_destroy(c);
    return NULL;
}

const char *rs_vk_gpu_name(const RsVkCtx *c) {
    if (c != NULL && c->gpu_name[0] != '\0') return c->gpu_name;
#ifdef _WIN32
    return "Software GDI Fallback";
#else
    return "Software X11 Fallback";
#endif
}

int rs_vk_present_bgra(RsVkCtx *c, const uint8_t *bgra, uint32_t w, uint32_t h) {
    if (!c || !bgra || w == 0 || h == 0) return 0;
    if (c->swapchain == VK_NULL_HANDLE || c->swap_w != w || c->swap_h != h) {
        if (!recreate_swapchain(c, w, h)) return 0;
    }

    c->WaitForFences(c->device, 1, &c->fence, VK_TRUE, UINT64_MAX);

    uint32_t img_idx = 0;
    VkResult ar = c->AcquireNextImageKHR(c->device, c->swapchain, UINT64_MAX, c->sem_avail, VK_NULL_HANDLE, &img_idx);
    if (ar == VK_ERROR_OUT_OF_DATE_KHR || ar == VK_SUBOPTIMAL_KHR) {
        if (!recreate_swapchain(c, w, h)) return 0;
        ar = c->AcquireNextImageKHR(c->device, c->swapchain, UINT64_MAX, c->sem_avail, VK_NULL_HANDLE, &img_idx);
        if (ar != VK_SUCCESS && ar != VK_SUBOPTIMAL_KHR) return 0;
    } else if (ar != VK_SUCCESS) {
        return 0;
    }

    uint32_t cw = (w < c->swap_w) ? w : c->swap_w;
    uint32_t ch = (h < c->swap_h) ? h : c->swap_h;
    if (!ensure_staging(c, (size_t)c->swap_w * (size_t)c->swap_h * 4)) return 0;

    uint8_t *dst = (uint8_t *)c->staging_ptr;
    if (c->swap_is_bgra && cw == c->swap_w && ch == c->swap_h) {
        memcpy(dst, bgra, (size_t)cw * (size_t)ch * 4);
    } else {
        for (uint32_t y = 0; y < ch; y++) {
            const uint8_t *s = bgra + (size_t)y * (size_t)w * 4;
            uint8_t *d = dst + (size_t)y * (size_t)c->swap_w * 4;
            if (c->swap_is_bgra) {
                memcpy(d, s, (size_t)cw * 4);
            } else {
                for (uint32_t x = 0; x < cw; x++) {
                    d[x * 4 + 0] = s[x * 4 + 2];
                    d[x * 4 + 1] = s[x * 4 + 1];
                    d[x * 4 + 2] = s[x * 4 + 0];
                    d[x * 4 + 3] = 255;
                }
            }
        }
    }

    c->ResetFences(c->device, 1, &c->fence);
    c->ResetCommandBuffer(c->cmd_buf, 0);

    VkCommandBufferBeginInfo bi = {0};
    bi.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    bi.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    c->BeginCommandBuffer(c->cmd_buf, &bi);

    VkImageMemoryBarrier b1 = {0};
    b1.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    b1.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b1.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    b1.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b1.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b1.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    b1.image = c->images[img_idx];
    b1.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    b1.subresourceRange.levelCount = 1;
    b1.subresourceRange.layerCount = 1;
    c->CmdPipelineBarrier(c->cmd_buf, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                          VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b1);

    VkBufferImageCopy reg = {0};
    reg.bufferRowLength = c->swap_w;
    reg.bufferImageHeight = c->swap_h;
    reg.imageSubresource.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
    reg.imageSubresource.layerCount = 1;
    reg.imageExtent.width = cw;
    reg.imageExtent.height = ch;
    reg.imageExtent.depth = 1;
    c->CmdCopyBufferToImage(c->cmd_buf, c->staging_buf, c->images[img_idx],
                            VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &reg);

    VkImageMemoryBarrier b2 = b1;
    b2.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    b2.dstAccessMask = 0;
    b2.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    b2.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    c->CmdPipelineBarrier(c->cmd_buf, VK_PIPELINE_STAGE_TRANSFER_BIT,
                          VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &b2);

    c->EndCommandBuffer(c->cmd_buf);

    VkPipelineStageFlags wait_stage = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo si = {0};
    si.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    si.waitSemaphoreCount = 1;
    si.pWaitSemaphores = &c->sem_avail;
    si.pWaitDstStageMask = &wait_stage;
    si.commandBufferCount = 1;
    si.pCommandBuffers = &c->cmd_buf;
    si.signalSemaphoreCount = 1;
    si.pSignalSemaphores = &c->sem_done;
    if (c->QueueSubmit(c->queue, 1, &si, c->fence) != VK_SUCCESS) return 0;

    VkPresentInfoKHR pi = {0};
    pi.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    pi.waitSemaphoreCount = 1;
    pi.pWaitSemaphores = &c->sem_done;
    pi.swapchainCount = 1;
    pi.pSwapchains = &c->swapchain;
    pi.pImageIndices = &img_idx;
    VkResult pr = c->QueuePresentKHR(c->queue, &pi);
    return (pr == VK_SUCCESS || pr == VK_SUBOPTIMAL_KHR) ? 1 : 0;
}
