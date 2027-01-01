// Stage 74: Vulkan in a Windows program on Proxima, through SwiftShader's vulkan-1.dll
// (built for Windows with mingw). Headless: instance, device, clear an image, copy it to
// memory and read it back. With "win N": a window, a VK_KHR_win32_surface swapchain and N
// presented frames. Prints "VKWIN done, failures N of M"; the exit code is N.
#define VK_USE_PLATFORM_WIN32_KHR
#define VK_NO_PROTOTYPES
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <vulkan/vulkan.h>

static int fails, checks;
static void check(int ok, const char* what) { checks++; if (!ok) { fails++; printf("VKWIN FAIL %s\n", what); } }

static PFN_vkGetInstanceProcAddr gipa;
static VkInstance inst;
static VkDevice dev;
#define IF(name) PFN_##name name = (PFN_##name)gipa(inst, #name)

static LRESULT CALLBACK wproc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == WM_CLOSE) { PostQuitMessage(0); return 0; }
    return DefWindowProcA(h, m, w, l);
}

static uint32_t find_mem(VkPhysicalDeviceMemoryProperties* mp, uint32_t bits, VkMemoryPropertyFlags want) {
    for (uint32_t i = 0; i < mp->memoryTypeCount; i++)
        if ((bits & (1u << i)) && (mp->memoryTypes[i].propertyFlags & want) == want) return i;
    return 0;
}

int main(int argc, char** argv) {
    int frames = (argc > 2 && !strcmp(argv[1], "win")) ? atoi(argv[2]) : 0;
    HMODULE vk = LoadLibraryA("vulkan-1.dll");
    check(vk != NULL, "vulkan-1.dll loads");
    if (!vk) { printf("VKWIN done, failures %d of %d\n", fails, checks); return fails; }
    gipa = (PFN_vkGetInstanceProcAddr)GetProcAddress(vk, "vkGetInstanceProcAddr");
    check(gipa != NULL, "vkGetInstanceProcAddr");

    PFN_vkCreateInstance vkCreateInstance = (PFN_vkCreateInstance)gipa(NULL, "vkCreateInstance");
    const char* exts[] = { "VK_KHR_surface", "VK_KHR_win32_surface" };
    VkApplicationInfo app = { VK_STRUCTURE_TYPE_APPLICATION_INFO, NULL, "vkwin", 1, "proxima", 1, VK_API_VERSION_1_1 };
    VkInstanceCreateInfo ici = { VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO, NULL, 0, &app, 0, NULL, frames ? 2 : 0, exts };
    VkResult r = vkCreateInstance(&ici, NULL, &inst);
    check(r == VK_SUCCESS, "vkCreateInstance");
    if (r) { printf("VKWIN done, failures %d of %d\n", fails, checks); return fails; }

    IF(vkEnumeratePhysicalDevices); IF(vkGetPhysicalDeviceProperties); IF(vkGetPhysicalDeviceMemoryProperties);
    IF(vkGetPhysicalDeviceQueueFamilyProperties); IF(vkCreateDevice); IF(vkGetDeviceProcAddr);
    uint32_t n = 1;
    VkPhysicalDevice pd;
    r = vkEnumeratePhysicalDevices(inst, &n, &pd);
    check(r >= 0 && n == 1, "one device");
    VkPhysicalDeviceProperties props;
    vkGetPhysicalDeviceProperties(pd, &props);
    printf("VKWIN device: %s, Vulkan %u.%u\n", props.deviceName, VK_VERSION_MAJOR(props.apiVersion), VK_VERSION_MINOR(props.apiVersion));
    VkPhysicalDeviceMemoryProperties mp;
    vkGetPhysicalDeviceMemoryProperties(pd, &mp);

    float prio = 1;
    VkDeviceQueueCreateInfo qci = { VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO, NULL, 0, 0, 1, &prio };
    const char* dexts[] = { "VK_KHR_swapchain" };
    VkDeviceCreateInfo dci = { VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO, NULL, 0, 1, &qci, 0, NULL, frames ? 1 : 0, dexts, NULL };
    r = vkCreateDevice(pd, &dci, NULL, &dev);
    check(r == VK_SUCCESS, "vkCreateDevice");
#define DF(name) PFN_##name name = (PFN_##name)vkGetDeviceProcAddr(dev, #name)
    DF(vkGetDeviceQueue); DF(vkCreateImage); DF(vkGetImageMemoryRequirements); DF(vkAllocateMemory);
    DF(vkBindImageMemory); DF(vkCreateBuffer); DF(vkGetBufferMemoryRequirements); DF(vkBindBufferMemory);
    DF(vkCreateCommandPool); DF(vkAllocateCommandBuffers); DF(vkBeginCommandBuffer); DF(vkEndCommandBuffer);
    DF(vkCmdPipelineBarrier); DF(vkCmdClearColorImage); DF(vkCmdCopyImageToBuffer); DF(vkQueueSubmit);
    DF(vkCreateFence); DF(vkWaitForFences); DF(vkResetFences); DF(vkMapMemory); DF(vkResetCommandBuffer);
    DF(vkDeviceWaitIdle);
    VkQueue q;
    vkGetDeviceQueue(dev, 0, 0, &q);

    // clear a 64x64 image, copy it into memory the program can read
    VkImageCreateInfo imci = { VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO, NULL, 0, VK_IMAGE_TYPE_2D, VK_FORMAT_R8G8B8A8_UNORM,
        { 64, 64, 1 }, 1, 1, VK_SAMPLE_COUNT_1_BIT, VK_IMAGE_TILING_OPTIMAL,
        VK_IMAGE_USAGE_TRANSFER_DST_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL, VK_IMAGE_LAYOUT_UNDEFINED };
    VkImage img;
    check(vkCreateImage(dev, &imci, NULL, &img) == VK_SUCCESS, "vkCreateImage");
    VkMemoryRequirements mr;
    vkGetImageMemoryRequirements(dev, img, &mr);
    VkMemoryAllocateInfo mai = { VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO, NULL, mr.size, find_mem(&mp, mr.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) };
    VkDeviceMemory imem, bmem;
    vkAllocateMemory(dev, &mai, NULL, &imem);
    vkBindImageMemory(dev, img, imem, 0);
    VkBufferCreateInfo bci = { VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO, NULL, 0, 64 * 64 * 4, VK_BUFFER_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL };
    VkBuffer buf;
    vkCreateBuffer(dev, &bci, NULL, &buf);
    vkGetBufferMemoryRequirements(dev, buf, &mr);
    mai.allocationSize = mr.size;
    mai.memoryTypeIndex = find_mem(&mp, mr.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    vkAllocateMemory(dev, &mai, NULL, &bmem);
    vkBindBufferMemory(dev, buf, bmem, 0);

    VkCommandPoolCreateInfo cpci = { VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO, NULL, VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT, 0 };
    VkCommandPool pool;
    vkCreateCommandPool(dev, &cpci, NULL, &pool);
    VkCommandBufferAllocateInfo cbai = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO, NULL, pool, VK_COMMAND_BUFFER_LEVEL_PRIMARY, 1 };
    VkCommandBuffer cb;
    vkAllocateCommandBuffers(dev, &cbai, &cb);
    VkCommandBufferBeginInfo cbbi = { VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO, NULL, VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT, NULL };
    VkImageSubresourceRange all = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    vkBeginCommandBuffer(cb, &cbbi);
    VkImageMemoryBarrier b1 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
        VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, 0, img, all };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b1);
    VkClearColorValue cc = { .float32 = { 0.25f, 0.5f, 0.75f, 1.0f } };
    vkCmdClearColorImage(cb, img, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &cc, 1, &all);
    VkImageMemoryBarrier b2 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, VK_ACCESS_TRANSFER_READ_BIT,
        VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, 0, 0, img, all };
    vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &b2);
    VkBufferImageCopy reg = { 0, 0, 0, { VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1 }, { 0, 0, 0 }, { 64, 64, 1 } };
    vkCmdCopyImageToBuffer(cb, img, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL, buf, 1, &reg);
    vkEndCommandBuffer(cb);
    VkFenceCreateInfo fci = { VK_STRUCTURE_TYPE_FENCE_CREATE_INFO, NULL, 0 };
    VkFence fence;
    vkCreateFence(dev, &fci, NULL, &fence);
    VkSubmitInfo si = { VK_STRUCTURE_TYPE_SUBMIT_INFO, NULL, 0, NULL, NULL, 1, &cb, 0, NULL };
    check(vkQueueSubmit(q, 1, &si, fence) == VK_SUCCESS, "vkQueueSubmit");
    check(vkWaitForFences(dev, 1, &fence, VK_TRUE, 5000000000ULL) == VK_SUCCESS, "the GPU work finishes");
    uint32_t* px = NULL;
    vkMapMemory(dev, bmem, 0, VK_WHOLE_SIZE, 0, (void**)&px);
    int good = px != NULL;
    for (int i = 0; good && i < 64 * 64; i++) good = px[i] == 0xFFBF8040u;
    if (px && !good) printf("VKWIN pixel 0 is %08x\n", px[0]);
    check(good, "the cleared image reads back");

    if (frames) {
        IF(vkCreateWin32SurfaceKHR); IF(vkGetPhysicalDeviceSurfaceSupportKHR); IF(vkGetPhysicalDeviceSurfaceCapabilitiesKHR);
        DF(vkCreateSwapchainKHR); DF(vkGetSwapchainImagesKHR); DF(vkAcquireNextImageKHR); DF(vkQueuePresentKHR);
        WNDCLASSA wc = { 0 };
        wc.lpfnWndProc = wproc;
        wc.hInstance = GetModuleHandleA(NULL);
        wc.lpszClassName = "vkwin";
        RegisterClassA(&wc);
        HWND w = CreateWindowExA(0, "vkwin", "Vulkan on Proxima", WS_OVERLAPPEDWINDOW | WS_VISIBLE,
                                 60, 60, 480, 320, NULL, NULL, wc.hInstance, NULL);
        check(w != NULL, "a window");
        VkWin32SurfaceCreateInfoKHR sci = { VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR, NULL, 0, wc.hInstance, w };
        VkSurfaceKHR surf;
        check(vkCreateWin32SurfaceKHR(inst, &sci, NULL, &surf) == VK_SUCCESS, "vkCreateWin32SurfaceKHR");
        VkBool32 ok = 0;
        vkGetPhysicalDeviceSurfaceSupportKHR(pd, 0, surf, &ok);
        check(ok, "the queue presents");
        VkSurfaceCapabilitiesKHR caps;
        vkGetPhysicalDeviceSurfaceCapabilitiesKHR(pd, surf, &caps);
        printf("VKWIN surface %ux%u\n", caps.currentExtent.width, caps.currentExtent.height);
        VkSwapchainCreateInfoKHR swci = { VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR, NULL, 0, surf, caps.minImageCount < 2 ? 2 : caps.minImageCount,
            VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR, caps.currentExtent, 1,
            VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT, VK_SHARING_MODE_EXCLUSIVE, 0, NULL,
            VK_SURFACE_TRANSFORM_IDENTITY_BIT_KHR, VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR, VK_PRESENT_MODE_FIFO_KHR, VK_TRUE, VK_NULL_HANDLE };
        VkSwapchainKHR sc;
        check(vkCreateSwapchainKHR(dev, &swci, NULL, &sc) == VK_SUCCESS, "vkCreateSwapchainKHR");
        uint32_t ni = 0;
        vkGetSwapchainImagesKHR(dev, sc, &ni, NULL);
        VkImage simg[8];
        if (ni > 8) ni = 8;
        vkGetSwapchainImagesKHR(dev, sc, &ni, simg);
        DWORD t0 = GetTickCount();
        int shown = 0;
        MSG msg;
        for (int f = 0; f < frames; f++) {
            while (PeekMessageA(&msg, NULL, 0, 0, PM_REMOVE)) { if (msg.message == WM_QUIT) f = frames; DispatchMessageA(&msg); }
            uint32_t idx;
            vkResetFences(dev, 1, &fence);
            if (vkAcquireNextImageKHR(dev, sc, 1000000000ULL, VK_NULL_HANDLE, fence, &idx) < 0) break;
            vkWaitForFences(dev, 1, &fence, VK_TRUE, 1000000000ULL);
            vkResetFences(dev, 1, &fence);
            vkResetCommandBuffer(cb, 0);
            vkBeginCommandBuffer(cb, &cbbi);
            VkImageMemoryBarrier p1 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, 0, VK_ACCESS_TRANSFER_WRITE_BIT,
                VK_IMAGE_LAYOUT_UNDEFINED, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 0, 0, simg[idx], all };
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, NULL, 0, NULL, 1, &p1);
            float t = (float)(f % 120) / 120.0f;
            VkClearColorValue c2 = { .float32 = { t, 0.35f, 1.0f - t, 1.0f } };
            vkCmdClearColorImage(cb, simg[idx], VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, &c2, 1, &all);
            VkImageMemoryBarrier p2 = { VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER, NULL, VK_ACCESS_TRANSFER_WRITE_BIT, 0,
                VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, VK_IMAGE_LAYOUT_PRESENT_SRC_KHR, 0, 0, simg[idx], all };
            vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, NULL, 0, NULL, 1, &p2);
            vkEndCommandBuffer(cb);
            vkQueueSubmit(q, 1, &si, fence);
            vkWaitForFences(dev, 1, &fence, VK_TRUE, 1000000000ULL);
            VkPresentInfoKHR pi = { VK_STRUCTURE_TYPE_PRESENT_INFO_KHR, NULL, 0, NULL, 1, &sc, &idx, NULL };
            if (vkQueuePresentKHR(q, &pi) >= 0) shown++;
        }
        printf("VKWIN %d frames presented in %lu ms\n", shown, (unsigned long)(GetTickCount() - t0));
        check(shown == frames, "every frame presents");
    }
    vkDeviceWaitIdle(dev);
    printf("VKWIN done, failures %d of %d\n", fails, checks);
    return fails;
}
