#include "boot_trace_harness.h"
#include "presenter.h"
#include "../dm/gfx/nvn/dmsh_chain.h"
#include "../dm/gfx/nvn/dmsh_chain_vk.h"
#include <algorithm>
#include <cstdlib>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>
extern "C" {
#include "../dm/gfx/vk_android/vka_shlib.h"
}
namespace pc {
namespace {
void vk(VkResult r) {
  if (r != VK_SUCCESS && r != VK_SUBOPTIMAL_KHR)
    throw std::runtime_error("Vulkan error " + std::to_string(int(r)));
}
void require(bool ok) {
  if (!ok)
    throw std::runtime_error("Vulkan presentation capability missing");
}
} // namespace
struct Presenter::Impl {
  vka_shlib library{};
  std::map<std::pair<uint64_t, int>, VkShaderModule> shaders;
  VkPhysicalDevice gpu{};
  VkDevice device{};
  VkSurfaceKHR surface{};
  VkQueue queue{};
  uint32_t family{};
  VkCommandPool pool{};
  VkCommandBuffer cmd{};
  VkSemaphore available{}, finished{};
  VkSwapchainKHR swap{};
  VkExtent2D extent{};
  VkFormat format{};
  std::vector<VkImage> images;
  VkBuffer staging{};
  VkDeviceMemory memory{};
  uint32_t *pixels{};
  void release() {
    if (!device)
      return;
    vkDeviceWaitIdle(device);
    if (pixels)
      vkUnmapMemory(device, memory);
    pixels = nullptr;
    vkDestroyBuffer(device, staging, nullptr);
    staging = {};
    vkFreeMemory(device, memory, nullptr);
    memory = {};
    vkDestroySwapchainKHR(device, swap, nullptr);
    swap = {};
  }
  ~Impl() {
    if (!device)
      return;
    release();
    for (auto [key, module] : shaders)
      vkDestroyShaderModule(device, module, nullptr);
    vka_shlib_close(&library);
    vkDestroyCommandPool(device, pool, nullptr);
    vkDestroySemaphore(device, available, nullptr);
    vkDestroySemaphore(device, finished, nullptr);
    vkDestroyDevice(device, nullptr);
  }
  void init(VkInstance instance, VkSurfaceKHR surf) {
    surface = surf;
    uint32_t count = 0;
    vk(vkEnumeratePhysicalDevices(instance, &count, nullptr));
    std::vector<VkPhysicalDevice> devices(count);
    vk(vkEnumeratePhysicalDevices(instance, &count, devices.data()));
    for (auto g : devices) {
      uint32_t n;
      vkGetPhysicalDeviceQueueFamilyProperties(g, &n, nullptr);
      std::vector<VkQueueFamilyProperties> props(n);
      vkGetPhysicalDeviceQueueFamilyProperties(g, &n, props.data());
      for (uint32_t i = 0; i < n; i++) {
        VkBool32 ok;
        vk(vkGetPhysicalDeviceSurfaceSupportKHR(g, i, surface, &ok));
        if (ok && (props[i].queueFlags & VK_QUEUE_GRAPHICS_BIT)) {
          gpu = g;
          family = i;
          break;
        }
      }
      if (gpu)
        break;
    }
    require(gpu != VK_NULL_HANDLE);
    float priority = 1;
    VkDeviceQueueCreateInfo q{VK_STRUCTURE_TYPE_DEVICE_QUEUE_CREATE_INFO};
    q.queueFamilyIndex = family;
    q.queueCount = 1;
    q.pQueuePriorities = &priority;
    const char *ext = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
    VkDeviceCreateInfo d{VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO};
    d.queueCreateInfoCount = 1;
    d.pQueueCreateInfos = &q;
    d.enabledExtensionCount = 1;
    d.ppEnabledExtensionNames = &ext;
    vk(vkCreateDevice(gpu, &d, nullptr, &device));
    vkGetDeviceQueue(device, family, 0, &queue);
    VkCommandPoolCreateInfo c{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    c.queueFamilyIndex = family;
    c.flags = VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    vk(vkCreateCommandPool(device, &c, nullptr, &pool));
    VkCommandBufferAllocateInfo a{
        VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    a.commandPool = pool;
    a.commandBufferCount = 1;
    vk(vkAllocateCommandBuffers(device, &a, &cmd));
    VkSemaphoreCreateInfo s{VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO};
    vk(vkCreateSemaphore(device, &s, nullptr, &available));
    vk(vkCreateSemaphore(device, &s, nullptr, &finished));
  }
  void resize(uint32_t width, uint32_t height) {
    release();
    VkSurfaceCapabilitiesKHR caps;
    vk(vkGetPhysicalDeviceSurfaceCapabilitiesKHR(gpu, surface, &caps));
    extent = caps.currentExtent;
    if (extent.width == UINT32_MAX)
      extent = {std::clamp(width, caps.minImageExtent.width,
                           caps.maxImageExtent.width),
                std::clamp(height, caps.minImageExtent.height,
                           caps.maxImageExtent.height)};
    require(extent.width && extent.height &&
            (caps.supportedUsageFlags & VK_IMAGE_USAGE_TRANSFER_DST_BIT));
    uint32_t n;
    vk(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &n, nullptr));
    std::vector<VkSurfaceFormatKHR> formats(n);
    vk(vkGetPhysicalDeviceSurfaceFormatsKHR(gpu, surface, &n, formats.data()));
    auto it = std::find_if(formats.begin(), formats.end(), [](auto f) {
      return f.format == VK_FORMAT_B8G8R8A8_UNORM ||
             f.format == VK_FORMAT_R8G8B8A8_UNORM ||
             f.format == VK_FORMAT_B8G8R8A8_SRGB ||
             f.format == VK_FORMAT_R8G8B8A8_SRGB;
    });
    require(it != formats.end());
    format = it->format;
    VkSwapchainCreateInfoKHR sc{VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR};
    sc.surface = surface;
    sc.minImageCount = caps.minImageCount;
    sc.imageFormat = format;
    sc.imageColorSpace = it->colorSpace;
    sc.imageExtent = extent;
    sc.imageArrayLayers = 1;
    sc.imageUsage = VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    sc.preTransform = caps.currentTransform;
    sc.compositeAlpha = VkCompositeAlphaFlagBitsKHR(
        caps.supportedCompositeAlpha & -caps.supportedCompositeAlpha);
    sc.presentMode = VK_PRESENT_MODE_FIFO_KHR;
    sc.clipped = VK_TRUE;
    vk(vkCreateSwapchainKHR(device, &sc, nullptr, &swap));
    vk(vkGetSwapchainImagesKHR(device, swap, &n, nullptr));
    images.resize(n);
    vk(vkGetSwapchainImagesKHR(device, swap, &n, images.data()));
    VkBufferCreateInfo b{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    b.size = VkDeviceSize(extent.width) * extent.height * 4;
    b.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT;
    vk(vkCreateBuffer(device, &b, nullptr, &staging));
    VkMemoryRequirements req;
    vkGetBufferMemoryRequirements(device, staging, &req);
    VkPhysicalDeviceMemoryProperties props;
    vkGetPhysicalDeviceMemoryProperties(gpu, &props);
    uint32_t t = 0;
    constexpr unsigned flags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT |
                               VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    while (t < props.memoryTypeCount &&
           (!(req.memoryTypeBits & (1u << t)) ||
            (props.memoryTypes[t].propertyFlags & flags) != flags))
      ++t;
    require(t < props.memoryTypeCount);
    VkMemoryAllocateInfo alloc{VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO};
    alloc.allocationSize = req.size;
    alloc.memoryTypeIndex = t;
    vk(vkAllocateMemory(device, &alloc, nullptr, &memory));
    vk(vkBindBufferMemory(device, staging, memory, 0));
    void *ptr;
    vk(vkMapMemory(device, memory, 0, b.size, 0, &ptr));
    pixels = static_cast<uint32_t *>(ptr);
  }
  void draw(std::span<const uint32_t> rgba, uint32_t w, uint32_t h) {
    require(w && h && size_t(w) * h == rgba.size());
    if (!swap)
      resize(w, h);
    uint32_t index;
    auto result = vkAcquireNextImageKHR(device, swap, UINT64_MAX, available,
                                        VK_NULL_HANDLE, &index);
    if (result == VK_ERROR_OUT_OF_DATE_KHR) {
      resize(w, h);
      result = vkAcquireNextImageKHR(device, swap, UINT64_MAX, available,
                                     VK_NULL_HANDLE, &index);
    }
    vk(result);
    for (size_t y = 0; y < extent.height; ++y)
      for (size_t x = 0; x < extent.width; ++x) {
        auto v = rgba[(y * h / extent.height) * w + x * w / extent.width];
        if (format == VK_FORMAT_B8G8R8A8_UNORM ||
            format == VK_FORMAT_B8G8R8A8_SRGB)
          v = (v & 0xff00ff00) | ((v & 255) << 16) | ((v >> 16) & 255);
        pixels[y * extent.width + x] = v;
      }
    vk(vkResetCommandBuffer(cmd, 0));
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    vk(vkBeginCommandBuffer(cmd, &begin));
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.image = images[index];
    barrier.srcQueueFamilyIndex = barrier.dstQueueFamilyIndex =
        VK_QUEUE_FAMILY_IGNORED;
    barrier.subresourceRange = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1};
    barrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                         VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &barrier);
    VkBufferImageCopy copy{};
    copy.imageSubresource = {VK_IMAGE_ASPECT_COLOR_BIT, 0, 0, 1};
    copy.imageExtent = {extent.width, extent.height, 1};
    vkCmdCopyBufferToImage(cmd, staging, images[index], barrier.newLayout, 1,
                           &copy);
    barrier.oldLayout = barrier.newLayout;
    barrier.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    barrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
    barrier.dstAccessMask = 0;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT,
                         VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT, 0, 0, nullptr, 0,
                         nullptr, 1, &barrier);
    vk(vkEndCommandBuffer(cmd));
    VkPipelineStageFlags wait = VK_PIPELINE_STAGE_TRANSFER_BIT;
    VkSubmitInfo submit{VK_STRUCTURE_TYPE_SUBMIT_INFO};
    submit.waitSemaphoreCount = 1;
    submit.pWaitSemaphores = &available;
    submit.pWaitDstStageMask = &wait;
    submit.commandBufferCount = 1;
    submit.pCommandBuffers = &cmd;
    submit.signalSemaphoreCount = 1;
    submit.pSignalSemaphores = &finished;
    vk(vkQueueSubmit(queue, 1, &submit, VK_NULL_HANDLE));
    VkPresentInfoKHR info{VK_STRUCTURE_TYPE_PRESENT_INFO_KHR};
    info.waitSemaphoreCount = 1;
    info.pWaitSemaphores = &finished;
    info.swapchainCount = 1;
    info.pSwapchains = &swap;
    info.pImageIndices = &index;
    auto status = vkQueuePresentKHR(queue, &info);
    vk(vkQueueWaitIdle(queue));
    vk(status);
    if (status == VK_SUBOPTIMAL_KHR)
      release();
  }
};
Presenter::Presenter(VkInstance i, VkSurfaceKHR s)
    : p(std::make_unique<Impl>()) {
  p->init(i, s);
}
Presenter::~Presenter() = default;
void Presenter::present(std::span<const uint32_t> rgba, uint32_t w,
                        uint32_t h) {
  p->draw(rgba, w, h);
}
} // namespace pc

void pc::Presenter::library(const char *path, const char *game) {
  char error[256];
  vka_shlib next{};
  if (!vka_shlib_open(&next, path, DMSH_CHAIN, DMSH_VK_CHAIN, game, DMSH_VK_ABI,
                      error, sizeof error))
    throw std::runtime_error(error);
  vka_shlib_close(&p->library);
  p->library = next;
}
VkShaderModule pc::Presenter::shader(uint64_t key, int variant) {
  auto &lib = p->library;
  if (!lib.h)
    throw std::runtime_error("no shader library");
  auto entry = vka_shlib_find(&lib, key);
  auto mod = entry ? vka_shlib_module(&lib, entry, variant) : nullptr;
  if (!mod)
    throw std::runtime_error("missing shader variant");
  // Unchanged entries survive a delta reload even when their offsets moved.
  auto stamp = std::make_pair(vka_shlib_entry_hash(&lib, entry), variant);
  if (auto found = p->shaders.find(stamp); found != p->shaders.end())
    return found->second;
  char error[256];
  VkShaderModuleCreateInfo info{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
  std::unique_ptr<uint32_t, decltype(&std::free)> words(
      vka_shlib_spirv(&lib, mod, &info.codeSize, error, sizeof error),
      std::free);
  if (!words)
    throw std::runtime_error(error);
  info.pCode = words.get();
  VkShaderModule module{};
  vk(vkCreateShaderModule(p->device, &info, nullptr, &module));
  p->shaders.emplace(stamp, module);
  if (auto t = pc::cpu::BootTrace::current) {
    ++t->shaders;
    t->event("dmsh_vk", ",\"hash\":" + pc::cpu::num(stamp.first) +
                            ",\"key\":" + pc::cpu::num(key));
  }
  return module;
}
