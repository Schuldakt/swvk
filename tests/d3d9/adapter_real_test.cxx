/// @file adapter_real_test.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Checks the adapter and the fixed-function shaders on the Vulkan driver of the machine
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <cstdlib>
#include <iostream>
#include <sstream>
#include <string_view>

#include <com/include.hxx>
#include <d3d9/adapter.hxx>
#include <d3d9/fixed_function.hxx>
#include <d3d9/format.hxx>
#include <d3d9/include.hxx>
#include <d3d9/options.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/code_buffer.hxx>
#include <support/check.hxx>
#include <support/real_vulkan.hxx>
#include <swtor-vk/device.hxx>
#include <vulkan/loader.hxx>
#include <vulkan/util.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

// The logger of this test: no log file
Logger Logger::instance(dakt::string_view{});

namespace {

using enum D3D9Format;
using test::real::RealDevice;

void checkAdapter(test::Checker& checker, const RealDevice& real) {
  const D3D9Options     Options(real.adapter().ptr(), real.instance()->config());
  const Rc<D3D9Adapter> Adapter =
    makeRc<D3D9Adapter>(*real.instance(), real.adapter(), Options, false, 0U);

  const auto Supports = [&Adapter](DWORD usage, D3DRESOURCETYPE type, D3D9Format format) -> bool {
    return Adapter->checkDeviceFormat(kX8R8G8B8, usage, type, format) == D3D_OK;
  };

  // What every game relies on
  for (const D3D9Format Format : {kA8R8G8B8, kX8R8G8B8, kDXT1, kDXT3, kDXT5, kL8, kA8L8, kV8U8}) {
    checker.check(Supports(0U, D3DRTYPE_TEXTURE, Format)
                    && Supports(0U, D3DRTYPE_CUBETEXTURE, Format),
                  "texture format");
  }

  for (const D3D9Format Format : {kA8R8G8B8, kX8R8G8B8, kA16B16G16R16F, kR32F, kG16R16F}) {
    checker.check(Supports(D3DUSAGE_RENDERTARGET, D3DRTYPE_TEXTURE, Format), "render target");
  }

  checker.check(Supports(D3DUSAGE_RENDERTARGET
                           | D3DUSAGE_QUERY_POSTPIXELSHADER_BLENDING
                           | D3DUSAGE_QUERY_SRGBWRITE,
                         D3DRTYPE_TEXTURE,
                         kA8R8G8B8),
                "blending in sRGB");

  for (const D3D9Format Format : {kD16, kD24S8, kD24X8, kINTZ}) {
    checker.check(Supports(D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_TEXTURE, Format), "depth format");
    checker.check(Adapter->checkDepthStencilMatch(kA8R8G8B8, Format) == D3D_OK, "depth match");
  }

  DWORD dwQuality = 0U;
  checker.check(Adapter->checkDeviceMultiSampleType(kA8R8G8B8, D3DMULTISAMPLE_4_SAMPLES, &dwQuality)
                  == D3D_OK
                  && Adapter->checkDeviceMultiSampleType(kD24S8, D3DMULTISAMPLE_4_SAMPLES, nullptr)
                  == D3D_OK,
                "4 samples, which Vulkan requires");

  LUID luid = {};
  checker.check(
    Adapter->getAdapterLuid(&luid) == D3D_OK && (luid.LowPart != 0U || luid.HighPart != 0), "LUID");

  D3DADAPTER_IDENTIFIER9 identifier = {};
  checker.check(Adapter->getAdapterIdentifier(&identifier) == D3D_OK, "identifier");
  dakt::cout << "reported as " << vk::fixedString(identifier.Description) << '\n';
}

/// @brief Creates modules from the fixed-function shaders, which validates their code
void checkShaders(test::Checker& checker, const RealDevice& real) {
  const vk::DeviceFn& vkd = *real.device()->vkd();

  for (const bool bPerSample : {false, true}) {
    const D3D9FfShaderModuleSet Modules(bPerSample);

    for (const D3D9ShaderType Stage :
         {D3D9ShaderType::kVertexShader, D3D9ShaderType::kPixelShader}) {
      // The code as it is before a pipeline layout is known
      dakt::stringstream stream;
      Modules.getShader(Stage)->dump(stream);
      const SpirvCodeBuffer Code(stream);

      auto                  info =
        vk::makeStruct<VkShaderModuleCreateInfo>(VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO);
      info.codeSize         = Code.size();
      info.pCode            = Code.data();

      VkShaderModule Module = VK_NULL_HANDLE;
      checker.check(vkd.vkCreateShaderModule(vkd.device(), &info, nullptr, &Module) == VK_SUCCESS,
                    "fixed-function shader");
      vkd.vkDestroyShaderModule(vkd.device(), Module, nullptr);
    }
  }
}

void run(test::Checker& checker) {
  test::real::forEachModel(checker, [&checker](const RealDevice& real) -> void {
    checkAdapter(checker, real);
    checkShaders(checker, real);
  });
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main() -> int {
  try {
    return dakt::swvk::test::real::runTest(dakt::swvk::run);
  } catch (...) {
    return EXIT_FAILURE;
  }
}
