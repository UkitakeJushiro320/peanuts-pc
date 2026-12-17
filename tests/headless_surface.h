#pragma once
#include "presenter.h"
#include <stdexcept>
struct Headless {
  VkInstance instance{};
  VkSurfaceKHR surface{};
  std::unique_ptr<pc::Presenter> display;
  bool init() {
    const char *ext[] = {VK_KHR_SURFACE_EXTENSION_NAME,
                         VK_EXT_HEADLESS_SURFACE_EXTENSION_NAME};
    VkInstanceCreateInfo info{VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO};
    info.enabledExtensionCount = 2;
    info.ppEnabledExtensionNames = ext;
    auto status = vkCreateInstance(&info, nullptr, &instance);
    if (status == VK_ERROR_EXTENSION_NOT_PRESENT ||
        status == VK_ERROR_INCOMPATIBLE_DRIVER)
      return false;
    if (status != VK_SUCCESS)
      throw std::runtime_error("instance");
    auto create = reinterpret_cast<PFN_vkCreateHeadlessSurfaceEXT>(
        vkGetInstanceProcAddr(instance, "vkCreateHeadlessSurfaceEXT"));
    VkHeadlessSurfaceCreateInfoEXT sc{
        VK_STRUCTURE_TYPE_HEADLESS_SURFACE_CREATE_INFO_EXT};
    if (!create || create(instance, &sc, nullptr, &surface) != VK_SUCCESS)
      throw std::runtime_error("headless");
    display = std::make_unique<pc::Presenter>(instance, surface);
    return true;
  }
  ~Headless() {
    display.reset();
    if (surface)
      vkDestroySurfaceKHR(instance, surface, nullptr);
    if (instance)
      vkDestroyInstance(instance, nullptr);
  }
};
