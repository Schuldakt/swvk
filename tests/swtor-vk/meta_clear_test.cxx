/// @file meta_clear_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the pipelines that clear storage images on a fake driver
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <array>
#include <cstdlib>
#include <span>
#include <string_view>
#include <vector>

#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/include.hxx>
#include <support/check.hxx>
#include <support/fake_vulkan_descriptor.hxx>
#include <support/fake_vulkan_meta.hxx>
#include <support/fake_vulkan_pipeline.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/meta_clear.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

namespace meta = test::fake::meta;
using Model    = test::fake::descriptor::Model;
using Key      = SwvkMetaClear::Key;

/// @brief A view type and what follows from it
struct ViewCase {
    VkImageViewType viewType  = VK_IMAGE_VIEW_TYPE_MAX_ENUM;
    VkExtent3D      groupSize = {};
};

constexpr VkExtent3D kLinear  = {.width = 64U, .height = 1U, .depth = 1U};
constexpr VkExtent3D kPlane   = {.width = 8U, .height = 8U, .depth = 1U};
constexpr VkExtent3D kVolume  = {.width = 4U, .height = 4U, .depth = 4U};

constexpr auto       kViews   = dakt::to_array<ViewCase>({
 {      .viewType = VK_IMAGE_VIEW_TYPE_1D, .groupSize = kLinear},
 {.viewType = VK_IMAGE_VIEW_TYPE_1D_ARRAY, .groupSize = kLinear},
 {      .viewType = VK_IMAGE_VIEW_TYPE_2D,  .groupSize = kPlane},
 {.viewType = VK_IMAGE_VIEW_TYPE_2D_ARRAY,  .groupSize = kPlane},
 {      .viewType = VK_IMAGE_VIEW_TYPE_3D, .groupSize = kVolume},
});

constexpr auto       kFormats = dakt::to_array<VkFormat>({
 VK_FORMAT_R8G8B8A8_UNORM,
 VK_FORMAT_R16G16_SFLOAT,
 VK_FORMAT_R32_UINT,
 VK_FORMAT_R16G16B16A16_SINT,
});

void                 checkPipelines(test::Checker& checker, Model model) {
  constexpr uint32t    kPushSize = 40U;

  const Rc<SwvkDevice> Device    = meta::makeDevice(model);
  SwvkMetaClearObjects objects(Device.ptr());

  for (const ViewCase& view : kViews) {
    for (const VkFormat Format : kFormats) {
      const SwvkMetaClear Meta = objects.getPipeline({.viewType = view.viewType, .format = Format});
      const auto&         record = test::fake::pipeline::recordOf(Meta.pipeline);
      const auto          Code   = meta::codeOf(Meta.pipeline, VK_SHADER_STAGE_COMPUTE_BIT);

      checker.check(record.bindPoint
                      == VK_PIPELINE_BIND_POINT_COMPUTE
                      && record.layout
                      == Meta.layout->getPipelineLayout()
                      && record.stages.size()
                      == 1U
                      && record.stages[0U].second.empty(),
                    "a compute pipeline");
      checker.check(Meta.workgroupSize == view.groupSize, "workgroup size of a view type");
      checker.check(meta::workgroupSizeOf(Code) == view.groupSize, "workgroup size of the shader");
      checker.check(meta::countOps(Code, spv::OpImageWrite) == 1U, "the shader writes the image");

      if (model == Model::kLegacy) {
        meta::checkLayout(checker,
                          Meta.layout,
                          false,
                          kPushSize,
                          VK_SHADER_STAGE_COMPUTE_BIT,
                          dakt::array{SwvkDescriptorSetLayoutBinding(
                            VK_DESCRIPTOR_TYPE_STORAGE_IMAGE, 1U, VK_SHADER_STAGE_COMPUTE_BIT)});
      }
    }
  }
}

void run(test::Checker& checker) {
  meta::install();
  const meta::ShaderDump Dump("swvk_meta_clear_test");

  for (const Model Used : {Model::kLegacy, Model::kBuffer, Model::kHeap}) {
    checkPipelines(checker, Used);
  }

  checker.check(Dump.has("meta_cs_clear_image_2d_array_r32_uint")
                  && Dump.has("meta_cs_clear_image_3d_r16g16_sfloat"),
                "names of the shaders");

  dakt::vector<Key> keys;

  for (const ViewCase& view : kViews) {
    for (const VkFormat Format : kFormats) {
      keys.push_back({.viewType = view.viewType, .format = Format});
    }
  }

  meta::checkCache<SwvkMetaClearObjects, Key>(checker, keys);
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    dakt::swvk::test::Checker checker;
    dakt::swvk::run(checker);
    return checker.exitCode();
  } catch (...) {
    return EXIT_FAILURE;
  }
}
