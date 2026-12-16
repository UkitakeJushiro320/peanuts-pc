#include "win32_compat.h"
#include <SDL.h>
#include <SDL_syswm.h>
#include <vulkan/vulkan.h>
#include <stdexcept>

VkSurfaceKHR create_surface(VkInstance instance, SDL_Window* window) {
    SDL_SysWMinfo info{};
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(window, &info) || info.subsystem != SDL_SYSWM_WINDOWS)
        throw std::runtime_error("SDL did not provide a Win32 window");
    VkWin32SurfaceCreateInfoKHR desc{};
    desc.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
    desc.hwnd = info.info.win.window;
    desc.hinstance = GetModuleHandleW(nullptr);
    VkSurfaceKHR surface{};
    if (vkCreateWin32SurfaceKHR(instance, &desc, nullptr, &surface) != VK_SUCCESS)
        throw std::runtime_error("vkCreateWin32SurfaceKHR failed");
    return surface;
}
