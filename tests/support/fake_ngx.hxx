/// @file fake_ngx.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Stands in for NVIDIA's runtime, and for the folder with its DLL
/// @version 0.1
/// @date 2026-12-27

#ifndef SWVK_TESTS_SUPPORT_FAKE_NGX_HXX
#define SWVK_TESTS_SUPPORT_FAKE_NGX_HXX

#include <core/config>

#include <array>
#include <exception>
#include <expected>
#include <filesystem>
#include <format>
#include <fstream>
#include <functional>
#include <optional>
#include <string>
#include <system_error>
#include <utility>
#include <vector>

#include <com/include.hxx>
#include <swtor-vk/ngx_api.hxx>
#include <swtor-vk/ngx_library.hxx>
#include <swtor-vk/options.hxx>
#include <util/string.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace test::fake::ngx {

using Names                       = dakt::vector<dakt::string>;

/// What NGX needs by name
inline constexpr auto kExtensions = dakt::to_array<const char*>({
 VK_NVX_BINARY_IMPORT_EXTENSION_NAME,
 VK_NVX_IMAGE_VIEW_HANDLE_EXTENSION_NAME,
 VK_KHR_BUFFER_DEVICE_ADDRESS_EXTENSION_NAME,
 VK_KHR_PUSH_DESCRIPTOR_EXTENSION_NAME,
});

/// @brief A folder with a file that has the name of the DLL
class LibraryFolder {

  public:
    LibraryFolder()
        : m_path(dakt::filesystem::temp_directory_path()
                 / dakt::format("swvk ngx test {}", ::GetCurrentProcessId())) {
      dakt::filesystem::create_directories(m_path);
      dakt::ofstream(m_path / kNgxLibraryName) << "not a DLL";
    }

    ~LibraryFolder() {
      try {
        dakt::error_code error;
        dakt::filesystem::remove_all(m_path, error);
      } catch (...) {
        dakt::terminate();
      }
    }

    LibraryFolder(const LibraryFolder&)                                  = delete;
    LibraryFolder(LibraryFolder&&)                                       = delete;
    auto               operator=(const LibraryFolder&) -> LibraryFolder& = delete;
    auto               operator=(LibraryFolder&&) -> LibraryFolder&      = delete;

    [[nodiscard]] auto path() const noexcept -> const dakt::filesystem::path& { return m_path; }

    /// @returns A configuration that finds it and does not say whether there is to be DLAA
    [[nodiscard]] auto pathConfig() const -> dakt::string {
      return dakt::format("swvk.ngxPath = \"{}\"", str::fromWs(m_path.native()));
    }

    /// @returns A configuration that finds it and turns DLAA on
    [[nodiscard]] auto config() const -> dakt::string { return "d3d9.dlaa = True;" + pathConfig(); }

  private:
    dakt::filesystem::path m_path;
};

/// @brief What the stand-in for NGX does, and what it was asked to do
struct Script {
    Names                        calls;
    dakt::optional<SwvkNgxError> initError;
    dakt::optional<SwvkNgxError> queryError;
    SwvkNgxCapabilities          capabilities = {.isAvailable = true};
    dakt::optional<SwvkNgxError> createError;
    dakt::optional<SwvkNgxError> evaluateError;
    dakt::optional<SwvkNgxError> releaseError;
    /// A model that cannot be created
    dakt::optional<SwvkNgxPreset> brokenPreset;
    /// The model of each feature that was asked for
    dakt::vector<SwvkNgxPreset> presets;
    SwvkNgxFrame                frame;
    SwvkNgxInitInfo             info;
    /// Called with the command buffer when a feature is created
    dakt::function<void(VkCommandBuffer)> onCreate;
    /// Called with the command buffer for each frame, to do something in the place of NGX
    dakt::function<void(VkCommandBuffer, const SwvkNgxFrame&)> onEvaluate;
};

class FakeApi final : public SwvkNgxApi {

  public:
    explicit FakeApi(Script& script) noexcept
        : m_script(&script) {}

    [[nodiscard]] auto init(const SwvkNgxInitInfo& info) -> SwvkNgxResult<void> override {
      m_script->info = info;
      return answer("init", m_script->initError);
    }

    [[nodiscard]] auto getCapabilities() -> SwvkNgxResult<SwvkNgxCapabilities> override {
      return answer("query", m_script->queryError).transform([this] -> SwvkNgxCapabilities {
        return m_script->capabilities;
      });
    }

    [[nodiscard]] auto
    createFeature(VkDevice /*device*/, VkCommandBuffer commands, const SwvkNgxFeatureInfo& info)
      -> SwvkNgxResult<void> override {
      if (m_script->onCreate) {
        m_script->onCreate(commands);
      }

      m_script->presets.push_back(info.preset);
      return answer(dakt::format("create {}x{}", info.extent.width, info.extent.height),
                    info.preset == m_script->brokenPreset
                      ? dakt::optional(SwvkNgxError::kInvalidParameter)
                      : m_script->createError);
    }

    [[nodiscard]] auto evaluate(VkCommandBuffer commands, const SwvkNgxFrame& frame)
      -> SwvkNgxResult<void> override {
      if (m_script->onEvaluate) {
        m_script->onEvaluate(commands, frame);
      }

      m_script->frame = frame;
      return answer("evaluate", m_script->evaluateError);
    }

    [[nodiscard]] auto releaseFeature() -> SwvkNgxResult<void> override {
      return answer("release", m_script->releaseError);
    }

    [[nodiscard]] auto shutdown(VkDevice /*device*/) -> SwvkNgxResult<void> override {
      return answer("shutdown", dakt::nullopt);
    }

  private:
    Script*            m_script;

    [[nodiscard]] auto answer(dakt::string call, dakt::optional<SwvkNgxError> error) const
      -> SwvkNgxResult<void> {
      m_script->calls.push_back(dakt::move(call));
      return error ? SwvkNgxResult<void>(dakt::unexpected(*error)) : SwvkNgxResult<void>();
    }
};

} // namespace test::fake::ngx

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_FAKE_NGX_HXX
