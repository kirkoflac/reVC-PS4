#include "radv_loader.h"

// The PS4 RADV archive exports this entry point even with VK_NO_PROTOTYPES.
extern "C" VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL
vk_icdGetInstanceProcAddr(VkInstance instance, const char* name);

namespace ps4 {
namespace radv {

PFN_vkVoidFunction GetInstanceProcAddr(VkInstance instance, const char* name)
{
    if (!name)
        return nullptr;

    return vk_icdGetInstanceProcAddr(instance, name);
}

PFN_vkVoidFunction GetDeviceProcAddr(VkInstance instance, VkDevice device,
                                    const char* name)
{
    if (instance == VK_NULL_HANDLE || device == VK_NULL_HANDLE || !name)
        return nullptr;

    const auto getDeviceProcAddr = reinterpret_cast<PFN_vkGetDeviceProcAddr>(
        GetInstanceProcAddr(instance, "vkGetDeviceProcAddr"));
    return getDeviceProcAddr ? getDeviceProcAddr(device, name) : nullptr;
}

} // namespace radv
} // namespace ps4
