#include "ps4_vk_backend.h"
#include "radv_loader.h"
#include "videoout.h"
#include "ps4_platform.h"

#include <cstdio>
#include <cstdint>
#include <orbis/Sysmodule.h>


namespace ps4 {
namespace vulkan {

#define VK_COMMAND(scope, name) PFN_##name name;
#include "ps4_vk_commands.inc"
#undef VK_COMMAND

#define LOAD_COMMAND(name, resolve) \
    name = reinterpret_cast<PFN_##name>(resolve); \
    if (!name) { fprintf(stderr, "[vulkan] missing %s\n", #name); return false; }

bool LoadGlobal()
{
#define LOAD_Global(name) LOAD_COMMAND(name, radv::GetInstanceProcAddr(VK_NULL_HANDLE, #name))
#define LOAD_Instance(name)
#define LOAD_Device(name)
#define VK_COMMAND(scope, name) LOAD_##scope(name)
#include "ps4_vk_commands.inc"
#undef VK_COMMAND
#undef LOAD_Global
#undef LOAD_Instance
#undef LOAD_Device
    return true;
}

bool LoadInstance(VkInstance instance)
{
#define LOAD_Global(name)
#define LOAD_Instance(name) LOAD_COMMAND(name, radv::GetInstanceProcAddr(instance, #name))
#define LOAD_Device(name)
#define VK_COMMAND(scope, name) LOAD_##scope(name)
#include "ps4_vk_commands.inc"
#undef VK_COMMAND
#undef LOAD_Global
#undef LOAD_Instance
#undef LOAD_Device
    return true;
}

bool LoadDevice(VkDevice device)
{
#define LOAD_Global(name)
#define LOAD_Instance(name)
#define LOAD_Device(name) LOAD_COMMAND(name, vkGetDeviceProcAddr(device, #name))
#define VK_COMMAND(scope, name) LOAD_##scope(name)
#include "ps4_vk_commands.inc"
#undef VK_COMMAND
#undef LOAD_Global
#undef LOAD_Instance
#undef LOAD_Device
    return true;
}

#undef LOAD_COMMAND

namespace {

videoout::Presenter presenter;
static_assert(ScanoutCount == videoout::Presenter::BufferCount, "scanout count mismatch");
struct Scanout {
    VkImage image;
    VkDeviceMemory memory;
    void* mapped;
};
Scanout buffers[ScanoutCount];

bool VkSucceeded(VkResult result, const char* operation)
{
    if (result != VK_SUCCESS)
        fprintf(stderr, "[vulkan] %s failed (%d)\n", operation, result);
    return result == VK_SUCCESS;
}

constexpr VkDeviceSize ScanoutAlignment = 2 * 1024 * 1024;
constexpr VkFormat ScanoutFormat = VK_FORMAT_R8G8B8A8_UNORM;

bool AllocateScanout(VkPhysicalDevice gpu, VkDevice device, VkExtent2D extent,
                     Scanout& buffer, void*& address, uint32_t& pitch)
{
    VkImageCreateInfo image{};
    image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image.imageType = VK_IMAGE_TYPE_2D;
    image.format = ScanoutFormat;
    image.extent = {extent.width, extent.height, 1};
    image.mipLevels = image.arrayLayers = 1;
    image.samples = VK_SAMPLE_COUNT_1_BIT;
    image.tiling = VK_IMAGE_TILING_LINEAR;
    image.usage = VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT | VK_IMAGE_USAGE_TRANSFER_SRC_BIT;
    if (!VkSucceeded(vkCreateImage(device, &image, nullptr, &buffer.image), "create scanout image"))
        return false;

    VkMemoryRequirements req{};
    VkPhysicalDeviceMemoryProperties memory{};
    vkGetImageMemoryRequirements(device, buffer.image, &req);
    vkGetPhysicalDeviceMemoryProperties(gpu, &memory);
    constexpr auto flags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT |
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    uint32_t type = 0;
    for (; type < memory.memoryTypeCount; ++type)
        if ((req.memoryTypeBits & (1u << type)) &&
            (memory.memoryTypes[type].propertyFlags & flags) == flags)
            break;
    if (type == memory.memoryTypeCount) {
        fprintf(stderr, "[vulkan] no coherent device-local scanout memory\n");
        return false;
    }

    VkImageSubresource subresource{VK_IMAGE_ASPECT_COLOR_BIT, 0, 0};
    VkSubresourceLayout layout{};
    vkGetImageSubresourceLayout(device, buffer.image, &subresource, &layout);

    VkMemoryAllocateInfo allocation{};
    allocation.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocation.allocationSize = req.size + ScanoutAlignment;
    allocation.memoryTypeIndex = type;
    if (!VkSucceeded(vkAllocateMemory(device, &allocation, nullptr, &buffer.memory), "allocate scanout") ||
        !VkSucceeded(vkMapMemory(device, buffer.memory, 0, VK_WHOLE_SIZE, 0, &buffer.mapped), "map scanout"))
        return false;

    const auto base = reinterpret_cast<uintptr_t>(buffer.mapped);
    const auto offset = (0 - (base + layout.offset)) & (ScanoutAlignment - 1);
    if (offset % req.alignment != 0 ||
        !VkSucceeded(vkBindImageMemory(device, buffer.image, buffer.memory, offset), "bind scanout"))
        return false;

    address = reinterpret_cast<void*>(base + offset + layout.offset);
    pitch = static_cast<uint32_t>(layout.rowPitch / 4);
    return true;
}

} // namespace

bool OpenScanout(VkPhysicalDevice gpu, VkDevice device, VkExtent2D extent)
{
    VkFormatProperties properties{};
    vkGetPhysicalDeviceFormatProperties(gpu, ScanoutFormat, &properties);
    if (!(properties.linearTilingFeatures & VK_FORMAT_FEATURE_COLOR_ATTACHMENT_BIT)) {
        fprintf(stderr, "[vulkan] RADV cannot render to linear RGBA8 scanout\n");
        return false;
    }

    void* addresses[ScanoutCount]{};
    uint32_t pitch[ScanoutCount]{};
    for (unsigned i = 0; i < ScanoutCount; ++i)
        if (!AllocateScanout(gpu, device, extent, buffers[i], addresses[i], pitch[i])) {
            CloseScanout(device);
            return false;
        }

    const int load = sceSysmoduleLoadModuleInternal(ORBIS_SYSMODULE_INTERNAL_VIDEO_OUT);
    fprintf(stderr, "[vulkan] VideoOut module %#x\n", load);
    const int result = pitch[0] == pitch[1]
        ? presenter.Open(addresses, extent.width, extent.height, pitch[0]) : -1;
    fprintf(stderr, "[vulkan] VideoOut open %#x (%ux%u, pitch %u)\n",
            result, extent.width, extent.height, pitch[0]);
    if (result < 0)
        CloseScanout(device);
    return result == 0;
}

VkImage ScanoutImage(unsigned index) { return buffers[index].image; }

bool AcquireScanout(uint32_t& index)
{
    int next = 0;
    const int result = presenter.WaitForBuffer(next);
    if (result < 0) {
        PS4_Log("[vulkan] VideoOut acquire failed (%#x)", result);
        PS4_Exit(1);
        return false;
    }
    index = next;
    return true;
}

bool PresentScanout()
{
    const int result = presenter.Flip();
    if (result < 0) {
        PS4_Log("[vulkan] VideoOut flip failed (%#x)", result);
        PS4_Exit(1);
    }
    static bool firstFlip = true;
    if (firstFlip) {
        PS4_Log("[vulkan] first frame submitted to VideoOut");
        firstFlip = false;
    }
    return result == 0;
}

void CloseScanout(VkDevice device)
{
    const int result = presenter.Close();
    if (result < 0) {
        fprintf(stderr, "[vulkan] VideoOut close failed (%#x)\n", result);
        return;
    }
    for (auto& buffer : buffers) {
        if (buffer.image)
            vkDestroyImage(device, buffer.image, nullptr);
        if (buffer.mapped)
            vkUnmapMemory(device, buffer.memory);
        if (buffer.memory)
            vkFreeMemory(device, buffer.memory, nullptr);
        buffer = {};
    }
}

} // namespace vulkan
} // namespace ps4
