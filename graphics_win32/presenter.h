#pragma once
#include <memory>
#include <span>
#include <vulkan/vulkan_core.h>
namespace pc {
class Presenter {
  struct Impl;
  std::unique_ptr<Impl> p;

public:
  Presenter(VkInstance, VkSurfaceKHR);
  ~Presenter();
  void library(const char *path, const char *game);
  VkShaderModule shader(uint64_t key, int variant);
  void present(std::span<const uint32_t> rgba, uint32_t width, uint32_t height);
};
} // namespace pc
