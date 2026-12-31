// See resources.h.
#include "dream/render/vk/resources.h"

#include <cstring>

#include "dream/render/vk/context.h"

namespace dream::render::vk {

std::uint32_t find_memory_type(VkPhysicalDevice physical, std::uint32_t type_bits,
                               VkMemoryPropertyFlags want) {
    VkPhysicalDeviceMemoryProperties props{};
    vkGetPhysicalDeviceMemoryProperties(physical, &props);
    for (std::uint32_t i = 0; i < props.memoryTypeCount; ++i) {
        if ((type_bits & (1u << i)) && (props.memoryTypes[i].propertyFlags & want) == want)
            return i;
    }
    return UINT32_MAX;
}

HostBuffer::~HostBuffer() {
    destroy();
}

bool HostBuffer::ensure(const Context& ctx, VkDeviceSize bytes, VkBufferUsageFlags usage) {
    if (bytes == 0)
        return true;
    if (buffer_ && bytes <= capacity_)
        return true;
    destroy();
    device_ = ctx.device();

    VkBufferCreateInfo bci{};
    bci.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    bci.size = bytes;
    bci.usage = usage;
    bci.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(device_, &bci, nullptr, &buffer_) != VK_SUCCESS)
        return false;

    VkMemoryRequirements req{};
    vkGetBufferMemoryRequirements(device_, buffer_, &req);
    constexpr auto coherent =
        VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT;
    // Readbacks are walked by the CPU (captures and writeback). Upload
    // buffers are write-only and can keep using write-combined memory.
    std::uint32_t type = UINT32_MAX;
    if (usage == VK_BUFFER_USAGE_TRANSFER_DST_BIT)
        type = find_memory_type(ctx.physical_device(), req.memoryTypeBits,
                                coherent | VK_MEMORY_PROPERTY_HOST_CACHED_BIT);
    if (type == UINT32_MAX)
        type = find_memory_type(ctx.physical_device(), req.memoryTypeBits, coherent);
    if (type == UINT32_MAX) {
        destroy();
        return false;
    }
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = type;
    if (vkAllocateMemory(device_, &mai, nullptr, &memory_) != VK_SUCCESS) {
        destroy();
        return false;
    }
    if (vkBindBufferMemory(device_, buffer_, memory_, 0) != VK_SUCCESS) {
        destroy();
        return false;
    }
    if (vkMapMemory(device_, memory_, 0, req.size, 0, &mapped_) != VK_SUCCESS) {
        destroy();
        return false;
    }
    capacity_ = bytes;
    return true;
}

void HostBuffer::write(const void* data, std::size_t bytes, VkDeviceSize offset) {
    if (mapped_ && bytes)
        std::memcpy(static_cast<char*>(mapped_) + offset, data, bytes);
}

void HostBuffer::destroy() {
    if (!device_)
        return;
    if (mapped_) {
        vkUnmapMemory(device_, memory_);
        mapped_ = nullptr;
    }
    if (buffer_) {
        vkDestroyBuffer(device_, buffer_, nullptr);
        buffer_ = VK_NULL_HANDLE;
    }
    if (memory_) {
        vkFreeMemory(device_, memory_, nullptr);
        memory_ = VK_NULL_HANDLE;
    }
    capacity_ = 0;
}

AttachmentImage::~AttachmentImage() {
    destroy();
}

bool AttachmentImage::create(const Context& ctx, VkFormat format, VkExtent2D extent,
                             VkImageUsageFlags usage, VkImageAspectFlags aspect) {
    destroy();
    device_ = ctx.device();

    VkImageCreateInfo ici{};
    ici.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    ici.imageType = VK_IMAGE_TYPE_2D;
    ici.format = format;
    ici.extent = {extent.width, extent.height, 1};
    ici.mipLevels = 1;
    ici.arrayLayers = 1;
    ici.samples = VK_SAMPLE_COUNT_1_BIT;
    ici.tiling = VK_IMAGE_TILING_OPTIMAL;
    ici.usage = usage;
    ici.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    ici.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(device_, &ici, nullptr, &image_) != VK_SUCCESS)
        return false;

    VkMemoryRequirements req{};
    vkGetImageMemoryRequirements(device_, image_, &req);
    std::uint32_t type = UINT32_MAX;
    if (usage & VK_IMAGE_USAGE_TRANSIENT_ATTACHMENT_BIT) {
        type = find_memory_type(
            ctx.physical_device(), req.memoryTypeBits,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT | VK_MEMORY_PROPERTY_LAZILY_ALLOCATED_BIT);
    }
    if (type == UINT32_MAX) {
        type = find_memory_type(ctx.physical_device(), req.memoryTypeBits,
                                VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    }
    if (type == UINT32_MAX) {
        destroy();
        return false;
    }
    VkMemoryAllocateInfo mai{};
    mai.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    mai.allocationSize = req.size;
    mai.memoryTypeIndex = type;
    if (vkAllocateMemory(device_, &mai, nullptr, &memory_) != VK_SUCCESS) {
        destroy();
        return false;
    }
    vkBindImageMemory(device_, image_, memory_, 0);

    VkImageViewCreateInfo vci{};
    vci.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    vci.image = image_;
    vci.viewType = VK_IMAGE_VIEW_TYPE_2D;
    vci.format = format;
    vci.subresourceRange = {aspect, 0, 1, 0, 1};
    if (vkCreateImageView(device_, &vci, nullptr, &view_) != VK_SUCCESS) {
        destroy();
        return false;
    }
    return true;
}

void AttachmentImage::destroy() {
    if (!device_)
        return;
    if (view_) {
        vkDestroyImageView(device_, view_, nullptr);
        view_ = VK_NULL_HANDLE;
    }
    if (image_) {
        vkDestroyImage(device_, image_, nullptr);
        image_ = VK_NULL_HANDLE;
    }
    if (memory_) {
        vkFreeMemory(device_, memory_, nullptr);
        memory_ = VK_NULL_HANDLE;
    }
}

VkFormat pick_depth_format(VkPhysicalDevice physical) {
    // 32-bit float depth first: the PowerVR's depth is 1/w over a wide range, and the fragment
    // shader writes a logarithm of it, so precision matters more than memory here.
    VkFormat fallback = VK_FORMAT_UNDEFINED;
    for (VkFormat f : {VK_FORMAT_D32_SFLOAT, VK_FORMAT_D32_SFLOAT_S8_UINT,
                       VK_FORMAT_D24_UNORM_S8_UINT, VK_FORMAT_D16_UNORM}) {
        VkFormatProperties props{};
        vkGetPhysicalDeviceFormatProperties(physical, f, &props);
        if (!(props.optimalTilingFeatures & VK_FORMAT_FEATURE_DEPTH_STENCIL_ATTACHMENT_BIT))
            continue;
        // All variants use compatible pipelines. The layered path samples native depth.
        if (props.optimalTilingFeatures & VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT)
            return f;
        if (fallback == VK_FORMAT_UNDEFINED)
            fallback = f;
    }
    return fallback;
}

}  // namespace dream::render::vk
