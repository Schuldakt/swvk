/// @file mapping.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Mapping of D3D resource registers to Vulkan descriptors and push constants
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_SPIRV_MAPPING_HXX
#define SWVK_DXBC_SPIRV_SPIRV_MAPPING_HXX

#include <core/config>

#include <dxbc-spirv/ir/ir.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::spirv {

/// @brief Descriptor set and binding
struct DescriptorBinding {
    uint32t set     = 0U;
    uint32t binding = 0U;
};

/// @brief Descriptor and push constant mapping for the SPIR-V back end
///
/// Users of @ref SpirvBuilder implement this interface in order to map D3D descriptor bindings to
/// Vulkan descriptor set and binding indices.
class ResourceMapping {
  public:
    ResourceMapping()                                          = default;
    virtual ~ResourceMapping()                                 = default;

    ResourceMapping(const ResourceMapping&)                    = delete;
    ResourceMapping(ResourceMapping&&)                         = delete;
    auto operator=(const ResourceMapping&) -> ResourceMapping& = delete;
    auto operator=(ResourceMapping&&) -> ResourceMapping&      = delete;

    /// @returns Set and binding for a resource descriptor
    /// @param type Descriptor type, such as @c ScalarType::kSrv
    /// @param regSpace Register space
    /// @param regIndex Register index within the space
    [[nodiscard]] virtual auto
    mapDescriptor(ir::ScalarType type, uint32t regSpace, uint32t regIndex) -> DescriptorBinding = 0;

    /// @returns Base offset in bytes for a push constant block
    /// @param stages Shader stages that are declared to access the block
    [[nodiscard]] virtual auto mapPushData(ir::ShaderStageMask stages) -> uint32t               = 0;
};

/// @brief Basic resource mapping, for tests and tools
///
/// Numbers all descriptors in the order in which they are declared.
class BasicResourceMapping final : public ResourceMapping {
  public:
    [[nodiscard]] auto mapDescriptor(ir::ScalarType type, uint32t regSpace, uint32t regIndex)
      -> DescriptorBinding override;

    [[nodiscard]] auto mapPushData(ir::ShaderStageMask stages) -> uint32t override;

  private:
    uint32t m_descriptor_index = 0U;
};

} // namespace dxbc_spv::spirv

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_SPIRV_MAPPING_HXX
