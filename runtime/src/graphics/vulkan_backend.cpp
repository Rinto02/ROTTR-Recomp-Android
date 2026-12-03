#include "graphics/vulkan_backend.h"
#include "graphics/dxgi_vk_format.h"
#include "rottr/dxvk_caps_shim.h"
#include "rottr/bc_decode.h"
#include "rottr/boot_report.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <limits>
#include <vector>

namespace rottr::gfx::d3d11 {
namespace {
VkAccessFlags accessForLayout(VkImageLayout layout) {
    switch (layout) {
    case VK_IMAGE_LAYOUT_UNDEFINED: return 0;
    case VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL: return VK_ACCESS_TRANSFER_WRITE_BIT;
    case VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL: return VK_ACCESS_TRANSFER_READ_BIT;
    case VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL: return VK_ACCESS_SHADER_READ_BIT;
    case VK_IMAGE_LAYOUT_COLOR_ATTACHMENT_OPTIMAL:
        return VK_ACCESS_COLOR_ATTACHMENT_READ_BIT | VK_ACCESS_COLOR_ATTACHMENT_WRITE_BIT;
    case VK_IMAGE_LAYOUT_DEPTH_STENCIL_ATTACHMENT_OPTIMAL:
        return VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_READ_BIT | VK_ACCESS_DEPTH_STENCIL_ATTACHMENT_WRITE_BIT;
    default: return VK_ACCESS_MEMORY_READ_BIT | VK_ACCESS_MEMORY_WRITE_BIT;
    }
}
VkImageLayout readableLayout(uint32_t bindFlags) {
    return (bindFlags & BindShaderResource) ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
}
}

VulkanBackend::VulkanBackend(VkPhysicalDevice physical, VkDevice device, VkQueue queue, uint32_t family)
    : physical_(physical), device_(device), queue_(queue) {
    if (device_ == VK_NULL_HANDLE || queue_ == VK_NULL_HANDLE) return;
    // S37: record and act on the real device capability instead of assuming it.
    VkPhysicalDeviceFeatures features{};
    if (physical_ != VK_NULL_HANDLE) vkGetPhysicalDeviceFeatures(physical_, &features);
    rottr::DxvkCaps caps;
    caps.textureCompressionBC = features.textureCompressionBC == VK_TRUE;
    supportsBc_ = rottr::dxvk_caps_shim_check_bc_support(caps);
    VkCommandPoolCreateInfo info{}; info.sType = VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO;
    info.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT | VK_COMMAND_POOL_CREATE_RESET_COMMAND_BUFFER_BIT;
    info.queueFamilyIndex = family;
    if (vkCreateCommandPool(device_, &info, nullptr, &pool_) != VK_SUCCESS) return;
    VkPipelineCacheCreateInfo cacheInfo{};
    cacheInfo.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    if (vkCreatePipelineCache(device_, &cacheInfo, nullptr, &pipelineCache_) != VK_SUCCESS)
        pipelineCache_ = VK_NULL_HANDLE;
}
VulkanBackend::~VulkanBackend() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (device_ == VK_NULL_HANDLE) return;
    vkDeviceWaitIdle(device_);
    if (drawCommand_ != VK_NULL_HANDLE) vkFreeCommandBuffers(device_, pool_, 1, &drawCommand_);
    drawCommand_ = VK_NULL_HANDLE; renderPassActive_ = false;
    for (VkPipeline pipeline : pipelines_)
        if (pipeline != VK_NULL_HANDLE) vkDestroyPipeline(device_, pipeline, nullptr);
    pipelines_.clear();
    for (auto& entry : allocations_) destroyAllocation(entry.second);
    allocations_.clear();
    if (pipelineCache_ != VK_NULL_HANDLE) vkDestroyPipelineCache(device_, pipelineCache_, nullptr);
    if (pool_ != VK_NULL_HANDLE) vkDestroyCommandPool(device_, pool_, nullptr);
}
void VulkanBackend::loadPipelineCache(const std::string& path) {
    if (device_ == VK_NULL_HANDLE || path.empty()) return;
    FILE* f = std::fopen(path.c_str(), "rb");
    if (f == nullptr) return;
    std::vector<uint8_t> blob;
    uint8_t buf[4096];
    size_t n;
    while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0)
        blob.insert(blob.end(), buf, buf + n);
    std::fclose(f);
    if (blob.empty()) return;
    VkPipelineCacheCreateInfo info{};
    info.sType = VK_STRUCTURE_TYPE_PIPELINE_CACHE_CREATE_INFO;
    info.initialDataSize = blob.size();
    info.pInitialData = blob.data();
    VkPipelineCache loaded = VK_NULL_HANDLE;
    if (vkCreatePipelineCache(device_, &info, nullptr, &loaded) != VK_SUCCESS)
        return;

    if (pipelineCache_ == VK_NULL_HANDLE) {
        pipelineCache_ = loaded;
        return;
    }
    const VkResult merged = vkMergePipelineCaches(device_, pipelineCache_, 1, &loaded);
    vkDestroyPipelineCache(device_, loaded, nullptr);
    (void)merged;
}
void VulkanBackend::savePipelineCache(const std::string& path) {
    if (device_ == VK_NULL_HANDLE || pipelineCache_ == VK_NULL_HANDLE || path.empty())
        return;
    size_t sz = 0;
    if (vkGetPipelineCacheData(device_, pipelineCache_, &sz, nullptr) != VK_SUCCESS || sz == 0)
        return;
    std::vector<uint8_t> blob(sz);
    if (vkGetPipelineCacheData(device_, pipelineCache_, &sz, blob.data()) != VK_SUCCESS)
        return;
    FILE* f = std::fopen(path.c_str(), "wb");
    if (f == nullptr) return;
    const size_t written = std::fwrite(blob.data(), 1, blob.size(), f);
    const bool flushed = std::fflush(f) == 0;
    std::fclose(f);
    (void)written;
    (void)flushed;
}
bool VulkanBackend::valid() const {
    return physical_ != VK_NULL_HANDLE && device_ != VK_NULL_HANDLE &&
           queue_ != VK_NULL_HANDLE && pool_ != VK_NULL_HANDLE && pipelineCache_ != VK_NULL_HANDLE;
}
uint32_t VulkanBackend::memoryType(uint32_t bits, VkMemoryPropertyFlags required) const {
    VkPhysicalDeviceMemoryProperties props{};
    vkGetPhysicalDeviceMemoryProperties(physical_, &props);
    for (uint32_t i = 0; i < props.memoryTypeCount; ++i)
        if ((bits & (1U << i)) && (props.memoryTypes[i].propertyFlags & required) == required) return i;
    return UINT32_MAX;
}
bool VulkanBackend::beginCommands(VkCommandBuffer& command) {
    VkCommandBufferAllocateInfo alloc{}; alloc.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO;
    alloc.commandPool = pool_; alloc.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; alloc.commandBufferCount = 1;
    if (vkAllocateCommandBuffers(device_, &alloc, &command) != VK_SUCCESS) return false;
    VkCommandBufferBeginInfo begin{}; begin.sType = VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO;
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(command, &begin) != VK_SUCCESS) {
        vkFreeCommandBuffers(device_, pool_, 1, &command); command = VK_NULL_HANDLE; return false;
    }
    return true;
}
bool VulkanBackend::endCommands(VkCommandBuffer command) {
    if (vkEndCommandBuffer(command) != VK_SUCCESS) { vkFreeCommandBuffers(device_, pool_, 1, &command); return false; }
    VkSubmitInfo submit{}; submit.sType = VK_STRUCTURE_TYPE_SUBMIT_INFO;
    submit.commandBufferCount = 1; submit.pCommandBuffers = &command;
    const VkResult submitted = vkQueueSubmit(queue_, 1, &submit, VK_NULL_HANDLE);
    const VkResult waited = submitted == VK_SUCCESS ? vkQueueWaitIdle(queue_) : submitted;
    vkFreeCommandBuffers(device_, pool_, 1, &command);
    return waited == VK_SUCCESS;
}
void VulkanBackend::destroyAllocation(Allocation& a) {
    if (a.view) vkDestroyImageView(device_, a.view, nullptr);
    if (a.buffer) vkDestroyBuffer(device_, a.buffer, nullptr);
    if (a.image) vkDestroyImage(device_, a.image, nullptr);
    if (a.memory) vkFreeMemory(device_, a.memory, nullptr);
    a = {};
}
bool VulkanBackend::createBuffer(const BufferDesc& desc, const void* initial, uint64_t& handle) {
    std::lock_guard<std::mutex> lock(mutex_);
    handle = 0; if (!valid() || desc.byteWidth == 0) return false;
    Allocation a; a.kind = ResourceKind::Buffer; a.size = desc.byteWidth;
    VkBufferUsageFlags usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT;
    if (desc.bindFlags & BindVertexBuffer) usage |= VK_BUFFER_USAGE_VERTEX_BUFFER_BIT;
    if (desc.bindFlags & BindIndexBuffer) usage |= VK_BUFFER_USAGE_INDEX_BUFFER_BIT;
    if (desc.bindFlags & BindConstantBuffer) usage |= VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT;
    if (desc.bindFlags & BindShaderResource) usage |= VK_BUFFER_USAGE_STORAGE_BUFFER_BIT;
    VkBufferCreateInfo info{}; info.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
    info.size = desc.byteWidth; info.usage = usage; info.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    if (vkCreateBuffer(device_, &info, nullptr, &a.buffer) != VK_SUCCESS) return false;
    VkMemoryRequirements req{}; vkGetBufferMemoryRequirements(device_, a.buffer, &req);
    const uint32_t type = memoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
    if (type == UINT32_MAX) { destroyAllocation(a); return false; }
    VkMemoryAllocateInfo mem{}; mem.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO; mem.allocationSize = req.size; mem.memoryTypeIndex = type;
    if (vkAllocateMemory(device_, &mem, nullptr, &a.memory) != VK_SUCCESS ||
        vkBindBufferMemory(device_, a.buffer, a.memory, 0) != VK_SUCCESS) { destroyAllocation(a); return false; }
    if (initial) {
        void* mapped = nullptr;
        if (vkMapMemory(device_, a.memory, 0, desc.byteWidth, 0, &mapped) != VK_SUCCESS) { destroyAllocation(a); return false; }
        std::memcpy(mapped, initial, desc.byteWidth); vkUnmapMemory(device_, a.memory);
    }
    handle = nextHandle_++; allocations_.emplace(handle, a); return true;
}
bool VulkanBackend::createTexture2D(const Texture2DDesc& desc, const SubresourceData* initial, uint64_t& handle) {
    std::lock_guard<std::mutex> lock(mutex_);
    handle = 0; if (!valid() || desc.width == 0 || desc.height == 0 ||
        desc.mipLevels == 0 || desc.arraySize == 0 || desc.sampleCount == 0) return false;
    const FormatInfo* format = findFormat(desc.format); if (!format) return false;

    // S37: a GPU without textureCompressionBC cannot sample a BC image. Decode
    // every supplied subresource to RGBA8 and upload that instead.
    std::vector<std::vector<uint8_t>> decodedStorage;
    std::vector<SubresourceData> decodedSubresources;
    const SubresourceData* uploadData = initial;
    const FormatInfo* storageFormat = format;
    if (format->compressed && !supportsBc_) {
        if (initial == nullptr) return false;  // no CPU data to decode from
        storageFormat = findFormat(format->srgb ? DxgiFormat::R8G8B8A8UnormSrgb
                                                : DxgiFormat::R8G8B8A8Unorm);
        if (storageFormat == nullptr) return false;
        const size_t subresourceCount = static_cast<size_t>(desc.mipLevels) * desc.arraySize;
        decodedStorage.resize(subresourceCount);
        decodedSubresources.assign(subresourceCount, SubresourceData{});
        for (uint32_t layer = 0; layer < desc.arraySize; ++layer) {
            for (uint32_t mip = 0; mip < desc.mipLevels; ++mip) {
                const size_t index = static_cast<size_t>(layer) * desc.mipLevels + mip;
                const uint32_t width = std::max(1U, desc.width >> mip);
                const uint32_t height = std::max(1U, desc.height >> mip);
                const SubresourceData& sub = initial[index];
                if (!rottr::rottr_bc_decode_rgba8(static_cast<uint32_t>(desc.format),
                                                  sub.data, width, height,
                                                  sub.rowPitch, decodedStorage[index]))
                    return false;
                decodedSubresources[index].data = decodedStorage[index].data();
                decodedSubresources[index].rowPitch = width * 4;
                decodedSubresources[index].slicePitch = 0;
            }
        }
        uploadData = decodedSubresources.data();
        char line[128];
        std::snprintf(line, sizeof(line),
                      "S37: textureCompressionBC=0; decoded BC texture %ux%u (format %u) to RGBA8",
                      desc.width, desc.height, static_cast<unsigned>(desc.format));
        rottr::logBootReport(line);
    }
    uint32_t maxDimension = std::max(desc.width, desc.height);
    uint32_t maxMipLevels = 1;
    while (maxDimension > 1) { maxDimension >>= 1U; ++maxMipLevels; }
    if (desc.mipLevels > maxMipLevels || (uploadData && (desc.sampleCount != 1 || storageFormat->depthStencil))) return false;
    Allocation a; a.kind = ResourceKind::Texture2D; a.width = desc.width; a.height = desc.height;
    a.mipLevels = desc.mipLevels; a.arraySize = desc.arraySize; a.format = static_cast<VkFormat>(storageFormat->vkFormat);
    a.bindFlags = desc.bindFlags; a.samples = static_cast<VkSampleCountFlagBits>(desc.sampleCount);
    a.subresourceLayouts.assign(static_cast<size_t>(desc.mipLevels) * desc.arraySize, VK_IMAGE_LAYOUT_UNDEFINED);
    a.aspect = storageFormat->depthStencil ? (desc.format == DxgiFormat::D24UnormS8Uint ? (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT) : VK_IMAGE_ASPECT_DEPTH_BIT) : VK_IMAGE_ASPECT_COLOR_BIT;
    VkImageUsageFlags usage = VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    if (desc.bindFlags & BindShaderResource) usage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    if (desc.bindFlags & BindRenderTarget) usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    if (desc.bindFlags & BindDepthStencil) usage |= VK_IMAGE_USAGE_DEPTH_STENCIL_ATTACHMENT_BIT;
    if (desc.bindFlags & BindUnorderedAccess) usage |= VK_IMAGE_USAGE_STORAGE_BIT;
    VkImageCreateInfo image{}; image.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    image.imageType = VK_IMAGE_TYPE_2D; image.format = a.format;
    image.extent = {desc.width, desc.height, 1}; image.mipLevels = desc.mipLevels; image.arrayLayers = desc.arraySize;
    image.samples = static_cast<VkSampleCountFlagBits>(desc.sampleCount);
    image.tiling = VK_IMAGE_TILING_OPTIMAL; image.usage = usage; image.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    image.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    if (vkCreateImage(device_, &image, nullptr, &a.image) != VK_SUCCESS) return false;
    VkMemoryRequirements req{}; vkGetImageMemoryRequirements(device_, a.image, &req);
    const uint32_t type = memoryType(req.memoryTypeBits, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT);
    if (type == UINT32_MAX) { destroyAllocation(a); return false; }
    VkMemoryAllocateInfo mem{}; mem.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO; mem.allocationSize = req.size; mem.memoryTypeIndex = type;
    if (vkAllocateMemory(device_, &mem, nullptr, &a.memory) != VK_SUCCESS ||
        vkBindImageMemory(device_, a.image, a.memory, 0) != VK_SUCCESS) { destroyAllocation(a); return false; }
    VkImageViewCreateInfo view{}; view.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    view.image = a.image; view.viewType = desc.arraySize > 1 ? VK_IMAGE_VIEW_TYPE_2D_ARRAY : VK_IMAGE_VIEW_TYPE_2D;
    view.format = a.format; view.subresourceRange = {a.aspect, 0, desc.mipLevels, 0, desc.arraySize};
    if (vkCreateImageView(device_, &view, nullptr, &a.view) != VK_SUCCESS) { destroyAllocation(a); return false; }
    if (uploadData) {
        if (desc.sampleCount != 1) { destroyAllocation(a); return false; }
        const uint64_t subresourceCount64 = static_cast<uint64_t>(desc.mipLevels) * desc.arraySize;
        if (subresourceCount64 > std::numeric_limits<uint32_t>::max()) { destroyAllocation(a); return false; }
        const uint32_t subresourceCount = static_cast<uint32_t>(subresourceCount64);
        VkPhysicalDeviceProperties properties{};
        vkGetPhysicalDeviceProperties(physical_, &properties);
        VkDeviceSize alignment = std::max<VkDeviceSize>(4, properties.limits.optimalBufferCopyOffsetAlignment);
        alignment = std::max<VkDeviceSize>(alignment, storageFormat->bytesPerBlock);
        struct Upload { VkBufferImageCopy region; const uint8_t* data; uint32_t rowPitch; uint32_t rows; VkDeviceSize offset; };
        std::vector<Upload> uploads; uploads.reserve(subresourceCount);
        VkDeviceSize stagingSize = 0;
        for (uint32_t layer = 0; layer < desc.arraySize; ++layer) {
            for (uint32_t mip = 0; mip < desc.mipLevels; ++mip) {
                const uint32_t index = layer * desc.mipLevels + mip;
                const SubresourceData& sub = uploadData[index];
                const uint32_t width = std::max(1U, desc.width >> mip);
                const uint32_t height = std::max(1U, desc.height >> mip);
                const uint32_t blocksX = width / storageFormat->blockWidth + (width % storageFormat->blockWidth != 0U);
                const uint32_t rows = height / storageFormat->blockHeight + (height % storageFormat->blockHeight != 0U);
                const uint64_t tightRow64 = static_cast<uint64_t>(blocksX) * storageFormat->bytesPerBlock;
                if (!sub.data || tightRow64 == 0 || tightRow64 > UINT32_MAX) { destroyAllocation(a); return false; }
                const uint32_t tightRow = static_cast<uint32_t>(tightRow64);
                const uint32_t sourceRow = sub.rowPitch ? sub.rowPitch : tightRow;
                const uint64_t minSlice = static_cast<uint64_t>(sourceRow) * rows;
                const uint64_t sourceSlice = sub.slicePitch ? sub.slicePitch : minSlice;
                if (sourceRow < tightRow || minSlice > sourceSlice ||
                    static_cast<uint64_t>(sourceRow) * (rows - 1U) + tightRow > sourceSlice) { destroyAllocation(a); return false; }
                const VkDeviceSize mask = alignment - 1;
                if ((alignment & mask) != 0 || stagingSize > std::numeric_limits<VkDeviceSize>::max() - mask) { destroyAllocation(a); return false; }
                stagingSize = (stagingSize + mask) & ~mask;
                const VkDeviceSize bytes = static_cast<VkDeviceSize>(tightRow) * rows;
                if (bytes > std::numeric_limits<VkDeviceSize>::max() - stagingSize) { destroyAllocation(a); return false; }
                Upload upload{}; upload.data = static_cast<const uint8_t*>(sub.data); upload.rowPitch = sourceRow; upload.rows = rows; upload.offset = stagingSize;
                upload.region.bufferOffset = stagingSize;
                upload.region.bufferRowLength = 0; upload.region.bufferImageHeight = 0;
                upload.region.imageSubresource = {a.aspect, mip, layer, 1};
                upload.region.imageOffset = {0, 0, 0}; upload.region.imageExtent = {width, height, 1};
                uploads.push_back(upload); stagingSize += bytes;
            }
        }
        Allocation staging{};
        VkBufferCreateInfo stagingInfo{}; stagingInfo.sType = VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO;
        stagingInfo.size = stagingSize; stagingInfo.usage = VK_BUFFER_USAGE_TRANSFER_SRC_BIT; stagingInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
        if (vkCreateBuffer(device_, &stagingInfo, nullptr, &staging.buffer) != VK_SUCCESS) { destroyAllocation(a); return false; }
        VkMemoryRequirements stagingReq{}; vkGetBufferMemoryRequirements(device_, staging.buffer, &stagingReq);
        uint32_t stagingType = memoryType(stagingReq.memoryTypeBits, VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT);
        if (stagingType == UINT32_MAX) { destroyAllocation(staging); destroyAllocation(a); return false; }
        VkMemoryAllocateInfo stagingMem{}; stagingMem.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
        stagingMem.allocationSize = stagingReq.size; stagingMem.memoryTypeIndex = stagingType;
        if (vkAllocateMemory(device_, &stagingMem, nullptr, &staging.memory) != VK_SUCCESS ||
            vkBindBufferMemory(device_, staging.buffer, staging.memory, 0) != VK_SUCCESS) { destroyAllocation(staging); destroyAllocation(a); return false; }
        void* mapped = nullptr;
        if (vkMapMemory(device_, staging.memory, 0, stagingSize, 0, &mapped) != VK_SUCCESS) { destroyAllocation(staging); destroyAllocation(a); return false; }
        for (const Upload& upload : uploads) {
            uint8_t* dst = static_cast<uint8_t*>(mapped) + upload.offset;
            for (uint32_t row = 0; row < upload.rows; ++row)
                std::memcpy(dst + static_cast<size_t>(row) * (upload.region.imageExtent.width / storageFormat->blockWidth + (upload.region.imageExtent.width % storageFormat->blockWidth != 0U)) * storageFormat->bytesPerBlock,
                            upload.data + static_cast<size_t>(row) * upload.rowPitch,
                            static_cast<size_t>(upload.region.imageExtent.width / storageFormat->blockWidth + (upload.region.imageExtent.width % storageFormat->blockWidth != 0U)) * storageFormat->bytesPerBlock);
        }
        vkUnmapMemory(device_, staging.memory);
        VkCommandBuffer command = VK_NULL_HANDLE;
        if (!beginCommands(command)) { destroyAllocation(staging); destroyAllocation(a); return false; }
        VkImageMemoryBarrier toTransfer{}; toTransfer.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toTransfer.srcAccessMask = 0; toTransfer.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toTransfer.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED; toTransfer.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toTransfer.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; toTransfer.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toTransfer.image = a.image; toTransfer.subresourceRange = {a.aspect, 0, desc.mipLevels, 0, desc.arraySize};
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT, 0, 0, nullptr, 0, nullptr, 1, &toTransfer);
        std::vector<VkBufferImageCopy> regions; regions.reserve(uploads.size());
        for (const Upload& upload : uploads) regions.push_back(upload.region);
        vkCmdCopyBufferToImage(command, staging.buffer, a.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, static_cast<uint32_t>(regions.size()), regions.data());
        VkImageMemoryBarrier toRead{}; toRead.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
        toRead.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
        toRead.dstAccessMask = (desc.bindFlags & BindShaderResource) ? VK_ACCESS_SHADER_READ_BIT : VK_ACCESS_MEMORY_READ_BIT;
        toRead.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        toRead.newLayout = (desc.bindFlags & BindShaderResource) ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL : VK_IMAGE_LAYOUT_GENERAL;
        toRead.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; toRead.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        toRead.image = a.image; toRead.subresourceRange = {a.aspect, 0, desc.mipLevels, 0, desc.arraySize};
        vkCmdPipelineBarrier(command, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, 0, 0, nullptr, 0, nullptr, 1, &toRead);
        if (!endCommands(command)) { destroyAllocation(staging); destroyAllocation(a); return false; }
        destroyAllocation(staging);
        std::fill(a.subresourceLayouts.begin(), a.subresourceLayouts.end(), toRead.newLayout);
    }

    handle = nextHandle_++; allocations_.emplace(handle, a); return true;
}
void VulkanBackend::destroyResource(uint64_t handle) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = allocations_.find(handle); if (it == allocations_.end()) return;
    vkDeviceWaitIdle(device_); destroyAllocation(it->second); allocations_.erase(it);
}
bool VulkanBackend::uploadBuffer(uint64_t handle, uint32_t offset, const void* data, uint32_t size) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = allocations_.find(handle);
    if (it == allocations_.end() || it->second.kind != ResourceKind::Buffer || !data ||
        offset > it->second.size || size > it->second.size - offset) return false;
    void* mapped = nullptr;
    if (vkMapMemory(device_, it->second.memory, 0, it->second.size, 0, &mapped) != VK_SUCCESS) return false;
    std::memcpy(static_cast<uint8_t*>(mapped) + offset, data, size); vkUnmapMemory(device_, it->second.memory); return true;
}
bool VulkanBackend::copyResource(uint64_t dst, uint64_t src) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto d = allocations_.find(dst), s = allocations_.find(src);
    if (d == allocations_.end() || s == allocations_.end() || d->second.kind != s->second.kind) return false;
    if (d->second.kind == ResourceKind::Buffer) {
        if (d->second.size != s->second.size) return false;
        VkCommandBuffer cmd = VK_NULL_HANDLE; if (!beginCommands(cmd)) return false;
        VkBufferCopy region{0, 0, d->second.size};
        vkCmdCopyBuffer(cmd, s->second.buffer, d->second.buffer, 1, &region);
        return endCommands(cmd);
    }
    Allocation& dstImage = d->second;
    Allocation& srcImage = s->second;
    if (dstImage.width != srcImage.width || dstImage.height != srcImage.height ||
        dstImage.mipLevels != srcImage.mipLevels || dstImage.arraySize != srcImage.arraySize ||
        dstImage.format != srcImage.format || dstImage.samples != srcImage.samples ||
        dstImage.subresourceLayouts.size() != srcImage.subresourceLayouts.size()) return false;

    const uint32_t count = dstImage.mipLevels * dstImage.arraySize;
    std::vector<VkImageMemoryBarrier> toTransfer;
    std::vector<VkImageMemoryBarrier> restore;
    std::vector<VkImageCopy> regions;
    toTransfer.reserve(static_cast<size_t>(count) * 2U);
    restore.reserve(static_cast<size_t>(count) * 2U);
    regions.reserve(count);
    std::vector<VkImageLayout> dstFinal(dstImage.subresourceLayouts.size());
    for (uint32_t layer = 0; layer < dstImage.arraySize; ++layer) {
        for (uint32_t mip = 0; mip < dstImage.mipLevels; ++mip) {
            const size_t index = static_cast<size_t>(layer) * dstImage.mipLevels + mip;
            const VkImageLayout srcOld = srcImage.subresourceLayouts[index];
            const VkImageLayout dstOld = dstImage.subresourceLayouts[index];
            if (srcOld == VK_IMAGE_LAYOUT_UNDEFINED) return false;
            const VkImageLayout finalDst = dstOld == VK_IMAGE_LAYOUT_UNDEFINED
                ? readableLayout(dstImage.bindFlags) : dstOld;
            dstFinal[index] = finalDst;

            VkImageMemoryBarrier srcBarrier{}; srcBarrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            srcBarrier.srcAccessMask = accessForLayout(srcOld); srcBarrier.dstAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
            srcBarrier.oldLayout = srcOld; srcBarrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
            srcBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; srcBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            srcBarrier.image = srcImage.image; srcBarrier.subresourceRange = {srcImage.aspect, mip, 1, layer, 1};
            if (srcOld != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) toTransfer.push_back(srcBarrier);

            VkImageMemoryBarrier dstBarrier{}; dstBarrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            dstBarrier.srcAccessMask = accessForLayout(dstOld); dstBarrier.dstAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
            dstBarrier.oldLayout = dstOld; dstBarrier.newLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
            dstBarrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; dstBarrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            dstBarrier.image = dstImage.image; dstBarrier.subresourceRange = {dstImage.aspect, mip, 1, layer, 1};
            if (dstOld != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) toTransfer.push_back(dstBarrier);

            VkImageCopy region{};
            region.srcSubresource = {srcImage.aspect, mip, layer, 1};
            region.dstSubresource = {dstImage.aspect, mip, layer, 1};
            region.extent = {std::max(1U, srcImage.width >> mip), std::max(1U, srcImage.height >> mip), 1};
            // Vulkan copy regions select exactly one aspect for depth/stencil images.
            if ((srcImage.aspect & VK_IMAGE_ASPECT_DEPTH_BIT) != 0)
                { region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT; region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_DEPTH_BIT; regions.push_back(region); }
            if ((srcImage.aspect & VK_IMAGE_ASPECT_STENCIL_BIT) != 0)
                { region.srcSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT; region.dstSubresource.aspectMask = VK_IMAGE_ASPECT_STENCIL_BIT; regions.push_back(region); }
            if ((srcImage.aspect & (VK_IMAGE_ASPECT_DEPTH_BIT | VK_IMAGE_ASPECT_STENCIL_BIT)) == 0)
                regions.push_back(region);

            if (srcOld != VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL) {
                srcBarrier.srcAccessMask = VK_ACCESS_TRANSFER_READ_BIT;
                srcBarrier.dstAccessMask = accessForLayout(srcOld);
                srcBarrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL;
                srcBarrier.newLayout = srcOld;
                restore.push_back(srcBarrier);
            }
            if (finalDst != VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL) {
                dstBarrier.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                dstBarrier.dstAccessMask = accessForLayout(finalDst);
                dstBarrier.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
                dstBarrier.newLayout = finalDst;
                restore.push_back(dstBarrier);
            }
        }
    }

    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (!beginCommands(cmd)) return false;
    if (!toTransfer.empty())
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_TRANSFER_BIT,
                             0, 0, nullptr, 0, nullptr, static_cast<uint32_t>(toTransfer.size()), toTransfer.data());
    vkCmdCopyImage(cmd, srcImage.image, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                   dstImage.image, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,
                   static_cast<uint32_t>(regions.size()), regions.data());
    if (!restore.empty())
        vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                             0, 0, nullptr, 0, nullptr, static_cast<uint32_t>(restore.size()), restore.data());
    if (!endCommands(cmd)) return false;
    dstImage.subresourceLayouts = std::move(dstFinal);
    return true;
}

bool VulkanBackend::transitionTexture(uint64_t handle, VkImageLayout target) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = allocations_.find(handle);
    if (it == allocations_.end() || it->second.kind != ResourceKind::Texture2D ||
        target == VK_IMAGE_LAYOUT_UNDEFINED || target == VK_IMAGE_LAYOUT_PREINITIALIZED) return false;
    Allocation& image = it->second;
    std::vector<VkImageMemoryBarrier> barriers;
    barriers.reserve(image.subresourceLayouts.size());
    for (uint32_t layer = 0; layer < image.arraySize; ++layer) {
        for (uint32_t mip = 0; mip < image.mipLevels; ++mip) {
            const size_t index = static_cast<size_t>(layer) * image.mipLevels + mip;
            const VkImageLayout old = image.subresourceLayouts[index];
            if (old == target) continue;
            VkImageMemoryBarrier barrier{}; barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
            barrier.srcAccessMask = accessForLayout(old); barrier.dstAccessMask = accessForLayout(target);
            barrier.oldLayout = old; barrier.newLayout = target;
            barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED; barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
            barrier.image = image.image; barrier.subresourceRange = {image.aspect, mip, 1, layer, 1};
            barriers.push_back(barrier);
        }
    }
    if (barriers.empty()) return true;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (!beginCommands(cmd)) return false;
    vkCmdPipelineBarrier(cmd, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT, VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                         0, 0, nullptr, 0, nullptr, static_cast<uint32_t>(barriers.size()), barriers.data());
    if (!endCommands(cmd)) return false;
    std::fill(image.subresourceLayouts.begin(), image.subresourceLayouts.end(), target);
    return true;
}
VkShaderModule VulkanBackend::createShaderModule(const uint32_t* words, size_t wordCount) {
    if (!words || wordCount < 5U || words[0] != 0x07230203U ||
        wordCount > std::numeric_limits<size_t>::max() / sizeof(uint32_t)) return VK_NULL_HANDLE;
    std::lock_guard<std::mutex> lock(mutex_);
    VkShaderModuleCreateInfo info{}; info.sType = VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO;
    info.codeSize = wordCount * sizeof(uint32_t); info.pCode = words;
    VkShaderModule module = VK_NULL_HANDLE;
    if (vkCreateShaderModule(device_, &info, nullptr, &module) != VK_SUCCESS) return VK_NULL_HANDLE;
    return module;
}

void VulkanBackend::destroyShaderModule(VkShaderModule module) {
    if (module == VK_NULL_HANDLE) return;
    std::lock_guard<std::mutex> lock(mutex_);
    vkDestroyShaderModule(device_, module, nullptr);
}

VkPipeline VulkanBackend::createGraphicsPipeline(const VkGraphicsPipelineCreateInfo& createInfo) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!valid() || createInfo.sType != VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO ||
        createInfo.stageCount < 2U || !createInfo.pStages ||
        createInfo.layout == VK_NULL_HANDLE || createInfo.renderPass == VK_NULL_HANDLE)
        return VK_NULL_HANDLE;
    bool hasVertex = false, hasFragment = false;
    for (uint32_t i = 0; i < createInfo.stageCount; ++i) {
        const VkPipelineShaderStageCreateInfo& stage = createInfo.pStages[i];
        if (stage.sType != VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO ||
            stage.module == VK_NULL_HANDLE || !stage.pName) return VK_NULL_HANDLE;
        if (stage.stage == VK_SHADER_STAGE_VERTEX_BIT) {
            if (hasVertex) return VK_NULL_HANDLE;
            hasVertex = true;
        } else if (stage.stage == VK_SHADER_STAGE_FRAGMENT_BIT) {
            if (hasFragment) return VK_NULL_HANDLE;
            hasFragment = true;
        } else if ((stage.stage & (VK_SHADER_STAGE_GEOMETRY_BIT |
                                   VK_SHADER_STAGE_TESSELLATION_CONTROL_BIT |
                                   VK_SHADER_STAGE_TESSELLATION_EVALUATION_BIT |
                                   VK_SHADER_STAGE_COMPUTE_BIT)) != 0U) {
            return VK_NULL_HANDLE;
        }
    }
    if (!hasVertex || !hasFragment) return VK_NULL_HANDLE;
    VkPipeline pipeline = VK_NULL_HANDLE;
    const auto t0 = std::chrono::steady_clock::now();
    const VkResult cr = vkCreateGraphicsPipelines(device_, pipelineCache_, 1U, &createInfo, nullptr, &pipeline);
    const auto t1 = std::chrono::steady_clock::now();
    const double ms = std::chrono::duration<double, std::milli>(t1 - t0).count();
    std::fprintf(stderr, "[rottr.vk] pipeline compile %.2f ms (cache %s)\n", ms,
                 pipelineCache_ != VK_NULL_HANDLE ? "on" : "off");
    if (cr != VK_SUCCESS)
        return VK_NULL_HANDLE;
    try { pipelines_.push_back(pipeline); }
    catch (...) { vkDestroyPipeline(device_, pipeline, nullptr); return VK_NULL_HANDLE; }
    return pipeline;
}

uint64_t VulkanBackend::pipelineId(VkPipeline pipeline) {
    static_assert(sizeof(pipeline) <= sizeof(uint64_t), "Vulkan pipeline handle is too large");
    uint64_t value = 0;
    std::memcpy(&value, &pipeline, sizeof(pipeline));
    return value;
}

void VulkanBackend::destroyGraphicsPipeline(VkPipeline pipeline) {
    if (pipeline == VK_NULL_HANDLE) return;
    std::lock_guard<std::mutex> lock(mutex_);
    if (renderPassActive_) return;
    const auto it = std::find(pipelines_.begin(), pipelines_.end(), pipeline);
    if (it == pipelines_.end()) return;
    vkDestroyPipeline(device_, pipeline, nullptr);
    pipelines_.erase(it);
}

bool VulkanBackend::beginRenderPass(VkRenderPass renderPass, VkFramebuffer framebuffer,
                                    uint32_t width, uint32_t height, const VkClearValue* clear) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!valid() || renderPassActive_ || renderPass == VK_NULL_HANDLE || framebuffer == VK_NULL_HANDLE ||
        width == 0 || height == 0 || boundPipeline_ == VK_NULL_HANDLE) return false;
    if (!beginCommands(drawCommand_)) return false;
    VkClearValue defaultClear{}; defaultClear.color = {{0.f, 0.f, 0.f, 1.f}};
    VkRenderPassBeginInfo begin{}; begin.sType = VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO;
    begin.renderPass = renderPass; begin.framebuffer = framebuffer; begin.renderArea.extent = {width, height};
    begin.clearValueCount = 1; begin.pClearValues = clear ? clear : &defaultClear;
    vkCmdBeginRenderPass(drawCommand_, &begin, VK_SUBPASS_CONTENTS_INLINE);
    vkCmdBindPipeline(drawCommand_, VK_PIPELINE_BIND_POINT_GRAPHICS, boundPipeline_);
    VkViewport viewport{0.f, 0.f, static_cast<float>(width), static_cast<float>(height), 0.f, 1.f};
    VkRect2D scissor{{0, 0}, {width, height}};
    vkCmdSetViewport(drawCommand_, 0, 1, &viewport); vkCmdSetScissor(drawCommand_, 0, 1, &scissor);
    renderPassActive_ = true; vertexBufferBound_ = false; indexBufferBound_ = false; return true;
}

bool VulkanBackend::endRenderPass() {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!renderPassActive_ || drawCommand_ == VK_NULL_HANDLE) return false;
    vkCmdEndRenderPass(drawCommand_);
    const VkCommandBuffer command = drawCommand_; drawCommand_ = VK_NULL_HANDLE;
    renderPassActive_ = false; vertexBufferBound_ = false; indexBufferBound_ = false;
    return endCommands(command);
}

bool VulkanBackend::bindGraphicsPipeline(uint64_t pipeline) {
    std::lock_guard<std::mutex> lock(mutex_);
    VkPipeline candidate = VK_NULL_HANDLE;
    static_assert(sizeof(candidate) <= sizeof(pipeline), "Vulkan pipeline handle is too large");
    std::memcpy(&candidate, &pipeline, sizeof(candidate));
    if (candidate == VK_NULL_HANDLE || std::find(pipelines_.begin(), pipelines_.end(), candidate) == pipelines_.end()) return false;
    boundPipeline_ = candidate;
    if (renderPassActive_) vkCmdBindPipeline(drawCommand_, VK_PIPELINE_BIND_POINT_GRAPHICS, candidate);
    return true;
}

bool VulkanBackend::bindVertexBuffer(uint32_t slot, uint64_t handle, uint32_t, uint32_t offset) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = allocations_.find(handle);
    if (!renderPassActive_ || it == allocations_.end() || it->second.kind != ResourceKind::Buffer || offset >= it->second.size) return false;
    const VkBuffer buffer = it->second.buffer; const VkDeviceSize vkOffset = offset;
    vkCmdBindVertexBuffers(drawCommand_, slot, 1, &buffer, &vkOffset); vertexBufferBound_ = true; return true;
}

bool VulkanBackend::bindIndexBuffer(uint64_t handle, IndexFormat format, uint32_t offset) {
    std::lock_guard<std::mutex> lock(mutex_);
    auto it = allocations_.find(handle);
    if (!renderPassActive_ || it == allocations_.end() || it->second.kind != ResourceKind::Buffer || offset >= it->second.size) return false;
    vkCmdBindIndexBuffer(drawCommand_, it->second.buffer, offset, format == IndexFormat::UInt16 ? VK_INDEX_TYPE_UINT16 : VK_INDEX_TYPE_UINT32);
    indexBufferBound_ = true; return true;
}

bool VulkanBackend::draw(uint32_t count, uint32_t start, uint32_t instances, uint32_t firstInstance) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!renderPassActive_ || boundPipeline_ == VK_NULL_HANDLE || !vertexBufferBound_ || count == 0 || instances == 0) return false;
    vkCmdDraw(drawCommand_, count, instances, start, firstInstance); return true;
}

bool VulkanBackend::drawIndexed(uint32_t count, uint32_t start, int32_t base, uint32_t instances) {
    std::lock_guard<std::mutex> lock(mutex_);
    if (!renderPassActive_ || boundPipeline_ == VK_NULL_HANDLE || !vertexBufferBound_ || !indexBufferBound_ || count == 0 || instances == 0) return false;
    vkCmdDrawIndexed(drawCommand_, count, instances, start, base, 0); return true;
}

} // namespace rottr::gfx::d3d11
