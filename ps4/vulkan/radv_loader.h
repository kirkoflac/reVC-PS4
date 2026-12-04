#ifndef REVC_PS4_RADV_LOADER_H
#define REVC_PS4_RADV_LOADER_H

#include <vulkan/vulkan_core.h>

namespace ps4 {
namespace radv {

// Pass VK_NULL_HANDLE to resolve global commands before creating an instance.
// Both lookups return nullptr when the command is unavailable.
PFN_vkVoidFunction GetInstanceProcAddr(VkInstance instance, const char* name);

// Resolve a device command using the instance that created the device.
// Cache the returned function pointer for repeated calls.
PFN_vkVoidFunction GetDeviceProcAddr(VkInstance instance, VkDevice device,
                                    const char* name);

} // namespace radv
} // namespace ps4

#endif
