/// @file ngx_api.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Calls NVIDIA's NGX. The only file that includes headers of NVIDIA's SDK.
/// @version 0.1
/// @date 2026-12-28

#include <core/config>

#include <expected>
#include <filesystem>
#include <format>
#include <memory>
#include <string>
#include <string_view>
#include <utility>

#include <log/log.hxx>
#include <swtor-vk/ngx_api.hxx>
#include <swtor-vk/options.hxx>
#include <vulkan/loader.hxx>

// These need the types of Vulkan
#include <nvsdk_ngx_defs.h>
#include <nvsdk_ngx_defs_vk.h>
#include <nvsdk_ngx_params.h>
#include <nvsdk_ngx_vk.h>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace {

/// Identifies this project to NGX. Never change it.
constexpr const char* kProjectId = "563342b8-ae3d-4ad8-b8a5-0d68aa3250ac";

constexpr auto        toCode(NVSDK_NGX_Result result) noexcept -> uint32t {
  return static_cast<uint32t>(result);
}

/// @param result A result as a number, since NGX also reports some as such
auto toError(uint32t result) noexcept -> SwvkNgxError {
  switch (result) {
    case toCode(NVSDK_NGX_Result_FAIL_FeatureNotSupported):
    case toCode(NVSDK_NGX_Result_FAIL_NotImplemented)     : return SwvkNgxError::kNotSupported;
    case toCode(NVSDK_NGX_Result_FAIL_PlatformError)      : return SwvkNgxError::kPlatformError;
    case toCode(NVSDK_NGX_Result_FAIL_FeatureNotFound):
    case toCode(NVSDK_NGX_Result_FAIL_UnableToInitializeFeature):
      return SwvkNgxError::kLibraryNotLoaded;
    case toCode(NVSDK_NGX_Result_FAIL_InvalidParameter):
    case toCode(NVSDK_NGX_Result_FAIL_UnsupportedParameter):
    case toCode(NVSDK_NGX_Result_FAIL_MissingInput)          : return SwvkNgxError::kInvalidParameter;
    case toCode(NVSDK_NGX_Result_FAIL_NotInitialized)        : return SwvkNgxError::kNotReady;
    case toCode(NVSDK_NGX_Result_FAIL_UnsupportedInputFormat):
    case toCode(NVSDK_NGX_Result_FAIL_UnsupportedFormat)     :
    case toCode(NVSDK_NGX_Result_FAIL_RWFlagMissing)         : return SwvkNgxError::kUnsupportedFormat;
    case toCode(NVSDK_NGX_Result_FAIL_OutOfDate)             : return SwvkNgxError::kDriverTooOld;
    case toCode(NVSDK_NGX_Result_FAIL_OutOfGPUMemory)        : return SwvkNgxError::kOutOfMemory;
    case toCode(NVSDK_NGX_Result_FAIL_UnableToWriteToAppDataPath):
      return SwvkNgxError::kDataPathUnwritable;
    case toCode(NVSDK_NGX_Result_FAIL_Denied): return SwvkNgxError::kDenied;
    default                                  : return SwvkNgxError::kFailed;
  }
}

/// @brief Turns the answer of NGX into ours, and writes the original to the log if it is an error
auto check(NVSDK_NGX_Result result, dakt::string_view call) -> SwvkNgxResult<void> {
  if (result == NVSDK_NGX_Result_Success) [[likely]] {
    return {};
  }

  Logger::warn(dakt::format("NGX: {} failed: 0x{:08x}", call, toCode(result)));
  return dakt::unexpected(toError(toCode(result)));
}

/// @brief Takes the messages of NGX, from any thread
void NVSDK_CONV onMessage(const char* message,
                          NVSDK_NGX_Logging_Level /*level*/,
                          NVSDK_NGX_Feature /*feature*/) {
  if (Logger::logLevel() > LogLevel::kDebug || message == nullptr) {
    return;
  }

  dakt::string text(message);

  while (text.ends_with('\n') || text.ends_with('\r')) {
    text.pop_back();
  }

  Logger::debug("NGX: " + text);
}

auto toHint(SwvkNgxPreset preset) noexcept -> NVSDK_NGX_DLSS_Hint_Render_Preset {
  switch (preset) {
    case SwvkNgxPreset::kJ: return NVSDK_NGX_DLSS_Hint_Render_Preset_J;
    case SwvkNgxPreset::kK: return NVSDK_NGX_DLSS_Hint_Render_Preset_K;
    case SwvkNgxPreset::kL: return NVSDK_NGX_DLSS_Hint_Render_Preset_L;
    case SwvkNgxPreset::kM: return NVSDK_NGX_DLSS_Hint_Render_Preset_M;
    default               : return NVSDK_NGX_DLSS_Hint_Render_Preset_Default;
  }
}

auto toResource(const SwvkNgxImage& image, VkExtent2D extent, bool isWritable) noexcept
  -> NVSDK_NGX_Resource_VK {
  return {
   .Resource  = {.ImageViewInfo = {.ImageView        = image.view,
                                   .Image            = image.image,
                                   .SubresourceRange = {.aspectMask     = image.aspect,
                                                        .baseMipLevel   = 0U,
                                                        .levelCount     = 1U,
                                                        .baseArrayLayer = 0U,
                                                        .layerCount     = 1U},
                                   .Format           = image.format,
                                   .Width            = extent.width,
                                   .Height           = extent.height}},
   .Type      = NVSDK_NGX_RESOURCE_VK_TYPE_VK_IMAGEVIEW,
   .ReadWrite = isWritable,
  };
}

/// @returns A number that NGX has reported, or 0
auto getNumber(NVSDK_NGX_Parameter* parameters, const char* name) noexcept -> int {
  int value = 0;
  return NVSDK_NGX_Parameter_GetI(parameters, name, &value) == NVSDK_NGX_Result_Success ? value : 0;
}

class NgxApi final : public SwvkNgxApi {

  public:
    auto init(const SwvkNgxInitInfo& info) -> SwvkNgxResult<void> override {
      const wchar_t*              wszLibraryPath  = info.libraryPath.c_str();

      NVSDK_NGX_FeatureCommonInfo common          = {};
      common.PathListInfo.Path                    = &wszLibraryPath;
      common.PathListInfo.Length                  = 1U;
      common.LoggingInfo.LoggingCallback          = &onMessage;
      common.LoggingInfo.MinimumLoggingLevel      = NVSDK_NGX_LOGGING_LEVEL_ON;
      // Otherwise it writes files to the data path
      common.LoggingInfo.DisableOtherLoggingSinks = true;

      return check(NVSDK_NGX_VULKAN_Init_with_ProjectID(kProjectId,
                                                        NVSDK_NGX_ENGINE_TYPE_CUSTOM,
                                                        SWVK_VERSION,
                                                        info.dataPath.c_str(),
                                                        info.instance,
                                                        info.adapter,
                                                        info.device,
                                                        info.getInstanceProcAddr,
                                                        info.getDeviceProcAddr,
                                                        &common,
                                                        NVSDK_NGX_Version_API),
                   "Init");
    }

    auto getCapabilities() -> SwvkNgxResult<SwvkNgxCapabilities> override {
      NVSDK_NGX_Parameter* pParameters = nullptr;

      if (const auto Status = check(NVSDK_NGX_VULKAN_GetCapabilityParameters(&pParameters),
                                    "GetCapabilityParameters");
          !Status) {
        return dakt::unexpected(Status.error());
      }

      const auto Number = [pParameters](const char* name) -> int {
        return getNumber(pParameters, name);
      };

      const SwvkNgxCapabilities Result = {
       .isAvailable        = Number(NVSDK_NGX_Parameter_SuperSampling_Available) != 0,
       .needsUpdatedDriver = Number(NVSDK_NGX_Parameter_SuperSampling_NeedsUpdatedDriver) != 0,
       .minDriverMajor =
         static_cast<uint32t>(Number(NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMajor)),
       .minDriverMinor =
         static_cast<uint32t>(Number(NVSDK_NGX_Parameter_SuperSampling_MinDriverVersionMinor)),
       .reason =
         toError(static_cast<uint32t>(Number(NVSDK_NGX_Parameter_SuperSampling_FeatureInitResult))),
      };

      if (const auto Status =
            check(NVSDK_NGX_VULKAN_DestroyParameters(pParameters), "DestroyParameters");
          !Status) {
        return dakt::unexpected(Status.error());
      }

      return Result;
    }

    auto createFeature(VkDevice device, VkCommandBuffer commands, const SwvkNgxFeatureInfo& info)
      -> SwvkNgxResult<void> override {
      if (m_parameters == nullptr) {
        if (const auto Status =
              check(NVSDK_NGX_VULKAN_AllocateParameters(&m_parameters), "AllocateParameters");
            !Status) {
          return Status;
        }
      }

      m_extent = info.extent;

      setNumber(NVSDK_NGX_Parameter_CreationNodeMask, 1U);
      setNumber(NVSDK_NGX_Parameter_VisibilityNodeMask, 1U);
      setNumber(NVSDK_NGX_Parameter_Width, info.extent.width);
      setNumber(NVSDK_NGX_Parameter_Height, info.extent.height);
      setNumber(NVSDK_NGX_Parameter_OutWidth, info.extent.width);
      setNumber(NVSDK_NGX_Parameter_OutHeight, info.extent.height);
      setNumber(NVSDK_NGX_Parameter_DLSS_Hint_Render_Preset_DLAA, toHint(info.preset));

      NVSDK_NGX_Parameter_SetI(
        m_parameters, NVSDK_NGX_Parameter_PerfQualityValue, NVSDK_NGX_PerfQuality_Value_DLAA);
      // The vectors are those of the pixels they are at, not of the nearest object around them
      NVSDK_NGX_Parameter_SetI(m_parameters,
                               NVSDK_NGX_Parameter_DLSS_Feature_Create_Flags,
                               NVSDK_NGX_DLSS_Feature_Flags_MVLowRes);
      NVSDK_NGX_Parameter_SetI(m_parameters, NVSDK_NGX_Parameter_DLSS_Enable_Output_Subrects, 0);
      // Otherwise the memory for one size stays when the game changes to another
      NVSDK_NGX_Parameter_SetI(m_parameters, NVSDK_NGX_Parameter_FreeMemOnReleaseFeature, 1);

      return check(NVSDK_NGX_VULKAN_CreateFeature1(
                     device, commands, NVSDK_NGX_Feature_SuperSampling, m_parameters, &m_feature),
                   "CreateFeature");
    }

    auto evaluate(VkCommandBuffer commands, const SwvkNgxFrame& frame)
      -> SwvkNgxResult<void> override {
      if (m_feature == nullptr) {
        return dakt::unexpected(SwvkNgxError::kNotReady);
      }

      NVSDK_NGX_Resource_VK color  = toResource(frame.color, m_extent, false);
      NVSDK_NGX_Resource_VK depth  = toResource(frame.depth, m_extent, false);
      NVSDK_NGX_Resource_VK motion = toResource(frame.motionVectors, m_extent, false);
      NVSDK_NGX_Resource_VK output = toResource(frame.output, m_extent, true);

      NVSDK_NGX_Parameter_SetVoidPointer(m_parameters, NVSDK_NGX_Parameter_Color, &color);
      NVSDK_NGX_Parameter_SetVoidPointer(m_parameters, NVSDK_NGX_Parameter_Depth, &depth);
      NVSDK_NGX_Parameter_SetVoidPointer(m_parameters, NVSDK_NGX_Parameter_MotionVectors, &motion);
      NVSDK_NGX_Parameter_SetVoidPointer(m_parameters, NVSDK_NGX_Parameter_Output, &output);

      setNumber(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Width, m_extent.width);
      setNumber(NVSDK_NGX_Parameter_DLSS_Render_Subrect_Dimensions_Height, m_extent.height);
      NVSDK_NGX_Parameter_SetI(m_parameters, NVSDK_NGX_Parameter_Reset, frame.reset ? 1 : 0);

      setFactor(NVSDK_NGX_Parameter_Jitter_Offset_X, frame.jitterX);
      setFactor(NVSDK_NGX_Parameter_Jitter_Offset_Y, frame.jitterY);
      setFactor(NVSDK_NGX_Parameter_MV_Scale_X, frame.motionScaleX);
      setFactor(NVSDK_NGX_Parameter_MV_Scale_Y, frame.motionScaleY);
      setFactor(NVSDK_NGX_Parameter_DLSS_Pre_Exposure, 1.0F);
      setFactor(NVSDK_NGX_Parameter_DLSS_Exposure_Scale, 1.0F);

      return check(NVSDK_NGX_VULKAN_EvaluateFeature_C(commands, m_feature, m_parameters, nullptr),
                   "EvaluateFeature");
    }

    auto releaseFeature() -> SwvkNgxResult<void> override {
      if (m_feature == nullptr) {
        return {};
      }

      return check(NVSDK_NGX_VULKAN_ReleaseFeature(dakt::exchange(m_feature, nullptr)),
                   "ReleaseFeature");
    }

    auto shutdown(VkDevice device) -> SwvkNgxResult<void> override {
      if (m_parameters != nullptr) {
        const auto Status =
          check(NVSDK_NGX_VULKAN_DestroyParameters(dakt::exchange(m_parameters, nullptr)),
                "DestroyParameters");
        const auto Ended = check(NVSDK_NGX_VULKAN_Shutdown1(device), "Shutdown");
        return Status ? Ended : Status;
      }

      return check(NVSDK_NGX_VULKAN_Shutdown1(device), "Shutdown");
    }

  private:
    NVSDK_NGX_Parameter* m_parameters = nullptr;
    NVSDK_NGX_Handle*    m_feature    = nullptr;
    VkExtent2D           m_extent     = {};

    void                 setNumber(const char* name, uint32t value) noexcept {
      NVSDK_NGX_Parameter_SetUI(m_parameters, name, value);
    }

    void setFactor(const char* name, float value) noexcept {
      NVSDK_NGX_Parameter_SetF(m_parameters, name, value);
    }
};

} // namespace

auto hasNgxApi() noexcept -> bool {
  return true;
}

auto createNgxApi() -> dakt::unique_ptr<SwvkNgxApi> {
  return dakt::make_unique<NgxApi>();
}

DAKTLIB_END_NAMESPACE_SWVK
