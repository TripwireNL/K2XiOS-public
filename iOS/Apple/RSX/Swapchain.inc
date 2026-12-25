// The recorder thread owns the swapchain and queue. AppKit owns the Metal layer.
static VkSurfaceKHR surface;
static VkSwapchainKHR swap;
static std::vector<VkImage> swap_images;
static std::vector<VkSemaphore> sem_render;
static VkSemaphore sem_acquire[BATCHES + 1];
static u32 swap_w, swap_h;
static bool swap_again;
static std::atomic<u32> presented;

void set_window_title(const char*) {}
u32 macFramesPresented() { return presented.load(); }

static void swap_create() {
    VKC(vkDeviceWaitIdle(vk.dev));
    VkSurfaceCapabilitiesKHR caps{};
    VKC(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(vk.phys, surface, &caps));
    swap_w = caps.currentExtent.width;
    swap_h = caps.currentExtent.height;
    if (!swap_w || !swap_h) return;

    u32 count = 0;
    VKC(vkGetPhysicalDeviceSurfaceFormatsKHR(vk.phys, surface, &count, nullptr));
    std::vector<VkSurfaceFormatKHR> formats(count);
    VKC(vkGetPhysicalDeviceSurfaceFormatsKHR(vk.phys, surface, &count, formats.data()));
    auto format = std::find_if(formats.begin(), formats.begin()+count, [](auto f) {
        return f.format == VK_FORMAT_B8G8R8A8_UNORM &&
               f.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR;
    });
    if (format == formats.begin()+count || !(caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT))
        kz_fatal(nullptr, "macOS Vulkan surface lacks the required format or blit support");

    VkSwapchainCreateInfoKHR ci{ VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR };
    ci.surface = surface;
    ci.minImageCount = std::max(3u, caps.minImageCount);
    if (caps.maxImageCount) ci.minImageCount = std::min(ci.minImageCount, caps.maxImageCount);
    ci.imageFormat = format->format;
    ci.imageColorSpace = format->colorSpace;
    ci.imageExtent = caps.currentExtent;
    ci.imageArrayLayers = 1;
    ci.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ci.preTransform = caps.currentTransform;
    ci.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    ci.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    ci.clipped = VK_TRUE;
    ci.oldSwapchain = swap;
    VkSwapchainKHR next;
    VKC(vkCreateSwapchainKHR(vk.dev, &ci, nullptr, &next));
    if (swap) vkDestroySwapchainKHR(vk.dev, swap, nullptr);
    swap = next;

    VKC(vkGetSwapchainImagesKHR(vk.dev, swap, &count, nullptr));
    swap_images.resize(count);
    VKC(vkGetSwapchainImagesKHR(vk.dev, swap, &count, swap_images.data()));
    VkSemaphoreCreateInfo si{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
    while (sem_render.size() < count) {
        VkSemaphore semaphore;
        VKC(vkCreateSemaphore(vk.dev, &si, nullptr, &semaphore));
        sem_render.push_back(semaphore);
    }
    swap_again = false;
}

static void destroyMacSwapchain() {
    if (!surface) return;
    if (swap) vkDestroySwapchainKHR(vk.dev, swap, nullptr);
    for (auto semaphore : sem_render) vkDestroySemaphore(vk.dev, semaphore, nullptr);
    for (auto semaphore : sem_acquire) vkDestroySemaphore(vk.dev, semaphore, nullptr);
    vkDestroySurfaceKHR(vk.inst, surface, nullptr);
    surface = VK_NULL_HANDLE;
}
