#pragma once

#include <vulkan/vulkan.h>
#include "radv_loader.h"

namespace ps4 {
namespace vulkan {

#define VK_COMMAND(scope, name) extern PFN_##name name;
#include "ps4_vk_commands.inc"
#undef VK_COMMAND

inline PFN_vkVoidFunction vkGetInstanceProcAddr(VkInstance instance, const char* name)
{ return radv::GetInstanceProcAddr(instance, name); }
bool LoadGlobal();
bool LoadInstance(VkInstance instance);
bool LoadDevice(VkDevice device);

constexpr unsigned ScanoutCount = 2;
bool OpenScanout(VkPhysicalDevice gpu, VkDevice device, VkExtent2D extent);
VkImage ScanoutImage(unsigned index);
bool AcquireScanout(uint32_t& index);
bool PresentScanout();
void CloseScanout(VkDevice device);

} // namespace vulkan
} // namespace ps4
