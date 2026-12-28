/// @file fake_vulkan_image.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Records how images and image views of the fake Vulkan driver are created
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_FAKE_VULKAN_IMAGE_HXX
#define SWVK_TESTS_SUPPORT_FAKE_VULKAN_IMAGE_HXX

#include <core/config>

#include <array>
#include <span>
#include <string>
#include <vector>

#include <support/fake_vulkan.hxx>
#include <support/fake_vulkan_memory.hxx>
#include <util/library.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// Usage: as `fake_vulkan_memory.hxx`, but call the @ref install of this namespace instead. The
/// objects themselves are still those of the memory fakes; this only adds a record of the create
/// infos and debug names.
namespace test::fake::image {

/// @brief A call to @c vkCreateImage that succeeded
struct CreatedImage {
    VkImage handle         = VK_NULL_HANDLE;
    /// Without its @c pNext pointer
    VkImageCreateInfo info = vk::makeStruct<VkImageCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO);
    /// Types of the structures in the @c pNext chain
    dakt::vector<VkStructureType> chain;
    /// From @c VkImageFormatListCreateInfo
    dakt::vector<VkFormat> viewFormats;
};

/// @brief A call to @c vkCreateImageView that succeeded
struct CreatedView {
    VkImageView handle = VK_NULL_HANDLE;
    /// Without its @c pNext pointer
    VkImageViewCreateInfo info =
      vk::makeStruct<VkImageViewCreateInfo>(VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO);
    /// From @c VkImageViewUsageCreateInfo
    VkImageUsageFlags usage = 0U;
};

/// @brief A call to @c vkSetDebugUtilsObjectNameEXT for an image
struct AssignedName {
    uint64t      handle = 0U;
    dakt::string name;
};

/// @brief What the fake driver was asked to do, in order
struct State {
    dakt::vector<CreatedImage> images;
    dakt::vector<CreatedView>  views;
    dakt::vector<AssignedName> names;
};

/// @returns The one state of the test. Assign a new object to it to start over.
inline auto state() -> State& {
  static State instance;
  return instance;
}

namespace detail {

VKAPI_ATTR inline auto VKAPI_CALL createImage(VkDevice                     device,
                                              const VkImageCreateInfo*     info,
                                              const VkAllocationCallbacks* allocator,
                                              VkImage*                     out) -> VkResult {
  const VkResult Status = memory::detail::createImage(device, info, allocator, out);

  if (Status != VK_SUCCESS) {
    return Status;
  }

  CreatedImage& created = state().images.emplace_back();
  created.handle        = *out;
  created.info          = *info;
  created.info.pNext    = nullptr;

  vk::iterChain(info->pNext, [&created](const VkBaseInStructure* item) -> void {
    created.chain.push_back(item->sType);
  });

  if (const void* pItem =
        vk::scanChain(info->pNext, VK_STRUCTURE_TYPE_IMAGE_FORMAT_LIST_CREATE_INFO);
      pItem != nullptr) {
    const auto*      pList = static_cast<const VkImageFormatListCreateInfo*>(pItem);
    const dakt::span Formats(pList->pViewFormats, pList->viewFormatCount);
    created.viewFormats.assign(Formats.begin(), Formats.end());
  }

  return Status;
}

VKAPI_ATTR inline auto VKAPI_CALL createImageView(VkDevice                     device,
                                                  const VkImageViewCreateInfo* info,
                                                  const VkAllocationCallbacks* allocator,
                                                  VkImageView*                 out) -> VkResult {
  const VkResult Status = memory::detail::createImageView(device, info, allocator, out);

  if (Status != VK_SUCCESS) {
    return Status;
  }

  CreatedView& created = state().views.emplace_back();
  created.handle       = *out;
  created.info         = *info;
  created.info.pNext   = nullptr;

  if (const void* pUsage =
        vk::scanChain(info->pNext, VK_STRUCTURE_TYPE_IMAGE_VIEW_USAGE_CREATE_INFO);
      pUsage != nullptr) {
    created.usage = static_cast<const VkImageViewUsageCreateInfo*>(pUsage)->usage;
  }

  return Status;
}

VKAPI_ATTR inline auto VKAPI_CALL setDebugUtilsObjectName(VkDevice device,
                                                          const VkDebugUtilsObjectNameInfoEXT* info)
  -> VkResult {
  if (info->objectType == VK_OBJECT_TYPE_IMAGE) {
    state().names.push_back({.handle = info->objectHandle, .name = info->pObjectName});
  }

  return memory::detail::setDebugUtilsObjectName(device, info);
}

} // namespace detail

/// @brief Adds the device-level functions to the fake driver. Call once per test program.
///
/// Installs the functions of @c fake_vulkan_memory.hxx as well, so do not do that again.
inline void install() {
  using util::functionCast;

  // The first function of a name is the one that is found, so these come before those they wrap
  // clang-format off
  addDeviceFunctions(dakt::to_array<FunctionEntry>({
    {"vkCreateImage", functionCast<PFN_vkVoidFunction>(&detail::createImage)},
    {"vkCreateImageView", functionCast<PFN_vkVoidFunction>(&detail::createImageView)},
    {"vkSetDebugUtilsObjectNameEXT", functionCast<PFN_vkVoidFunction>(&detail::setDebugUtilsObjectName)},
  }));
  // clang-format on

  memory::install();
}

} // namespace test::fake::image

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_FAKE_VULKAN_IMAGE_HXX
