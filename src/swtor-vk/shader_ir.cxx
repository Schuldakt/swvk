/// @file shader_ir.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Shader object that holds translator IR and lowers it to SPIR-V for each pipeline
/// @version 0.1
/// @date 2026-12-25

#include <core/config>

#include <algorithm>
#include <array>
#include <cassert>
#include <fstream>
#include <ios>
#include <optional>
#include <ostream>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <core/flags>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/legalize.hxx>
#include <dxbc-spirv/ir/passes/lower_io.hxx>
#include <dxbc-spirv/ir/serialize.hxx>
#include <dxbc-spirv/spirv/builder.hxx>
#include <dxbc-spirv/spirv/mapping.hxx>
#include <dxbc-spirv/util/flags.hxx>
#include <dxbc-spirv/util/log.hxx>
#include <log/log.hxx>
#include <rc/rc_ptr.hxx>
#include <spirv/code_buffer.hxx>
#include <spirv/include.hxx>
#include <swtor-vk/hash.hxx>
#include <swtor-vk/limits.hxx>
#include <swtor-vk/pipelayout.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_io.hxx>
#include <swtor-vk/shader_ir.hxx>
#include <util/bit.hxx>
#include <util/error.hxx>
#include <util/math.hxx>
#include <util/string.hxx>
#include <util/thread.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace ir    = dxbc_spv::ir;
namespace spirv = dxbc_spv::spirv;

namespace {

/// Largest number of components of a vector
constexpr uint32t kMaxVectorSize   = 4U;

/// Mask with all components of a vector
constexpr uint32t kAllComponents   = 0xFU;

/// Push data is laid out in units of this size
constexpr uint32t kDwordSize       = sizeof(uint32t);

/// Size of a buffer address in push data
constexpr uint32t kAddressSize     = sizeof(uint64t);

/// Where per-stage push data starts before it is mapped
constexpr auto kLocalPushDataStart = static_cast<uint32t>(kMaxSharedPushDataSize);

// Indices of the operands that all resource declarations have
constexpr uint32t kResourceSpace   = 1U;
constexpr uint32t kResourceIndex   = 2U;
constexpr uint32t kResourceCount   = 3U;
constexpr uint32t kResourceKind    = 4U;

/// @returns Descriptor set that a shader uses for a type of resource, before bindings are mapped
constexpr auto setIndexForType(ir::ScalarType type) noexcept -> uint32t {
  switch (type) {
    case ir::ScalarType::kSampler: return 0U;
    case ir::ScalarType::kCbv    : return 1U;
    case ir::ScalarType::kSrv    : return 2U;
    default                      : return ~0U;
  }
}

/// @returns Vulkan stage, or @c VK_SHADER_STAGE_FLAG_BITS_MAX_ENUM if it is not supported
constexpr auto convertShaderStage(ir::ShaderStage stage) noexcept -> VkShaderStageFlagBits {
  switch (stage) {
    case ir::ShaderStage::kVertex: return VK_SHADER_STAGE_VERTEX_BIT;
    case ir::ShaderStage::kPixel : return VK_SHADER_STAGE_FRAGMENT_BIT;
    default                      : return VK_SHADER_STAGE_FLAG_BITS_MAX_ENUM;
  }
}

/// @returns Stage in the IR. A vertex shader has no previous stage, which gives @c kNone.
constexpr auto convertShaderStage(VkShaderStageFlagBits stage) noexcept -> ir::ShaderStage {
  switch (stage) {
    case VK_SHADER_STAGE_VERTEX_BIT  : return ir::ShaderStage::kVertex;
    case VK_SHADER_STAGE_FRAGMENT_BIT: return ir::ShaderStage::kPixel;
    default                          : return ir::ShaderStage::kNone;
  }
}

/// @returns Built-in of a vertex or pixel shader, if it has a counterpart in SPIR-V
constexpr auto convertBuiltIn(ir::BuiltIn builtIn, ir::ShaderStage stage) noexcept
  -> dakt::optional<spv::BuiltIn> {
  switch (builtIn) {
    case ir::BuiltIn::kPosition:
      return stage == ir::ShaderStage::kPixel ? spv::BuiltInFragCoord : spv::BuiltInPosition;
    case ir::BuiltIn::kClipDistance  : return spv::BuiltInClipDistance;
    case ir::BuiltIn::kCullDistance  : return spv::BuiltInCullDistance;
    case ir::BuiltIn::kVertexId      : return spv::BuiltInVertexIndex;
    case ir::BuiltIn::kInstanceId    : return spv::BuiltInInstanceIndex;
    case ir::BuiltIn::kPrimitiveId   : return spv::BuiltInPrimitiveId;
    case ir::BuiltIn::kLayerIndex    : return spv::BuiltInLayer;
    case ir::BuiltIn::kViewportIndex : return spv::BuiltInViewportIndex;
    case ir::BuiltIn::kSampleId      : return spv::BuiltInSampleId;
    case ir::BuiltIn::kSamplePosition: return spv::BuiltInSamplePosition;
    case ir::BuiltIn::kSampleMask    : return spv::BuiltInSampleMask;
    case ir::BuiltIn::kIsFrontFace   : return spv::BuiltInFrontFacing;
    case ir::BuiltIn::kDepth         : return spv::BuiltInFragDepth;
    case ir::BuiltIn::kStencilRef    : return spv::BuiltInFragStencilRefEXT;
    case ir::BuiltIn::kIsFullyCovered: return spv::BuiltInFullyCoveredEXT;
    case ir::BuiltIn::kPointSize     : return spv::BuiltInPointSize;
    case ir::BuiltIn::kPointCoord    : return spv::BuiltInPointCoord;
    default                          : return dakt::nullopt;
  }
}

/// @returns Built-in for an output of a vertex shader, if there is one
constexpr auto convertBuiltIn(spv::BuiltIn builtIn) noexcept -> dakt::optional<ir::BuiltIn> {
  switch (builtIn) {
    case spv::BuiltInPosition     : return ir::BuiltIn::kPosition;
    case spv::BuiltInClipDistance : return ir::BuiltIn::kClipDistance;
    case spv::BuiltInCullDistance : return ir::BuiltIn::kCullDistance;
    case spv::BuiltInPrimitiveId  : return ir::BuiltIn::kPrimitiveId;
    case spv::BuiltInLayer        : return ir::BuiltIn::kLayerIndex;
    case spv::BuiltInViewportIndex: return ir::BuiltIn::kViewportIndex;
    case spv::BuiltInPointSize    : return ir::BuiltIn::kPointSize;
    default                       : return dakt::nullopt;
  }
}

constexpr auto determineViewType(ir::ResourceKind kind) noexcept -> VkImageViewType {
  switch (kind) {
    case ir::ResourceKind::kImage1D       : return VK_IMAGE_VIEW_TYPE_1D;
    case ir::ResourceKind::kImage1DArray  : return VK_IMAGE_VIEW_TYPE_1D_ARRAY;
    case ir::ResourceKind::kImage2D       :
    case ir::ResourceKind::kImage2DMS     : return VK_IMAGE_VIEW_TYPE_2D;
    case ir::ResourceKind::kImage2DArray  :
    case ir::ResourceKind::kImage2DMSArray: return VK_IMAGE_VIEW_TYPE_2D_ARRAY;
    case ir::ResourceKind::kImageCube     : return VK_IMAGE_VIEW_TYPE_CUBE;
    case ir::ResourceKind::kImageCubeArray: return VK_IMAGE_VIEW_TYPE_CUBE_ARRAY;
    case ir::ResourceKind::kImage3D       : return VK_IMAGE_VIEW_TYPE_3D;
    default                               : return VK_IMAGE_VIEW_TYPE_MAX_ENUM;
  }
}

constexpr auto determineDescriptorType(ir::ResourceKind kind) noexcept -> VkDescriptorType {
  if (!ir::resourceIsBuffer(kind)) {
    return VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE;
  }

  return ir::resourceIsTyped(kind) ? VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER
                                   : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
}

/// @returns The first literal operand of an instruction
template <typename T> auto firstLiteral(const ir::Op& op) -> T {
  return op.getOperand(op.getFirstLiteralOperandIndex()).as<T>();
}

/// @returns Whether an integer or float has less than 32 bits
constexpr auto isSubDword(ir::BasicType type) noexcept -> bool {
  return ir::byteSize(type.getBaseType()) < kDwordSize;
}

/// @brief SWVK-specific resource mapping for the SPIR-V back end
///
/// Uses the pre-computed pipeline layout to map bindings.
class ShaderResourceMapping final : public spirv::ResourceMapping {

  public:
    /// @param stage Shader stage
    /// @param bindings Binding map, or null to keep the bindings of the shader
    ShaderResourceMapping(VkShaderStageFlagBits       stage,
                          const SwvkShaderBindingMap* bindings) noexcept
        : m_stage(stage)
        , m_bindings(bindings) {}

    [[nodiscard]] auto mapDescriptor(ir::ScalarType type, uint32t regSpace, uint32t regIndex)
      -> spirv::DescriptorBinding override {
      const uint32t Set = regSpace == SwvkIrShader::kSpecDataSet ? regSpace : setIndexForType(type);

      SwvkShaderBinding binding(m_stage, Set, regIndex);

      if (m_bindings != nullptr) {
        if (const SwvkShaderBinding* pMapped = m_bindings->mapBinding(binding);
            pMapped != nullptr) {
          binding = *pMapped;
        }
      }

      return {.set = binding.getSet(), .binding = binding.getBinding()};
    }

    [[nodiscard]] auto mapPushData(ir::ShaderStageMask stages) -> uint32t override {
      // Must be consistent with the lowering pass
      const bool bLocal =
        !stages.isClear() && stages == ir::ShaderStageMask(dxbc_spv::util::firstFlag(stages));
      const uint32t Offset = bLocal ? kLocalPushDataStart : 0U;

      return m_bindings != nullptr ? m_bindings->mapPushData(m_stage, Offset) : Offset;
    }

  private:
    VkShaderStageFlagBits       m_stage;
    const SwvkShaderBindingMap* m_bindings;
};

/// @returns All push data blocks that a shader declares
auto gatherPushData(const ir::Builder& builder) -> dakt::vector<ir::SsaDef> {
  dakt::vector<ir::SsaDef> result;

  for (const ir::Op& op : builder.getDeclarations()) {
    if (op.getOpCode() == ir::OpCode::kDclPushData) {
      result.push_back(op.getDef());
    }
  }

  return result;
}

/// @returns Copy of the list of users of an instruction, for when the shader is edited
auto gatherUses(const ir::Builder& builder, ir::SsaDef def) -> dakt::vector<ir::SsaDef> {
  dakt::vector<ir::SsaDef> result;
  builder.getUses(def, result);
  return result;
}

/// @brief Pass to replace small types in push data with dwords
///
/// Needed if the driver does not support 8-bit and 16-bit types there. Loads extract the bits.
class LowerSubDwordPushDataPass {

  public:
    /// @param builder The shader
    /// @param pushData Declaration of the push data block
    LowerSubDwordPushDataPass(ir::Builder& builder, ir::SsaDef pushData)
        : m_builder(&builder)
        , m_push_data(pushData)
        , m_old_type(builder.getOp(pushData).getType()) {}

    void run() {
      if (!hasSubDwordMember()) {
        return;
      }

      for (uint32t i = 0U; i < m_old_type.getStructMemberCount(); i++) {
        mapMember(i);
      }

      // Rewrite loads and collect debug names since we'll need to re-emit those with appropriately
      // remapped member indices and packing
      for (const ir::SsaDef Use : gatherUses(*m_builder, m_push_data)) {
        handleUse(Use);
      }

      emitDebugNames();

      // Rewrite declaration with new type
      m_builder->setOpType(m_push_data, m_new_type);
    }

  private:
    /// @brief Where a component of a member went
    struct Component {
        /// Member index in the new type
        uint32t member   = 0U;
        /// Position within the dword. Only used for small types.
        uint32t bitIndex = 0U;
        uint32t bitCount = 0U;
    };

    /// @brief Where a member of the old type went
    struct Member {
        dakt::string                           debugName;
        dakt::array<Component, kMaxVectorSize> components = {};
    };

    ir::Builder*         m_builder;
    ir::SsaDef           m_push_data;

    ir::Type             m_old_type;
    ir::Type             m_new_type;

    dakt::vector<Member> m_members;

    [[nodiscard]] auto   hasSubDwordMember() const -> bool {
      for (uint32t i = 0U; i < m_old_type.getStructMemberCount(); i++) {
        if (isSubDword(m_old_type.getBaseType(i))) {
          return true;
        }
      }

      return false;
    }

    /// @brief Adds a member to the new type and to the look-up table
    void mapMember(uint32t index) {
      const ir::BasicType Type       = m_old_type.getBaseType(index);
      const uint32t       ScalarSize = ir::byteSize(Type.getBaseType());

      Member&             member     = m_members.emplace_back();

      if (!isSubDword(Type)) {
        // Add member as-is, but we still need to re-map the index
        const uint32t NewIndex = m_new_type.getStructMemberCount();
        m_new_type.addStructMember(Type);

        for (uint32t i = 0U; i < Type.getVectorSize(); i++) {
          member.components[i].member = NewIndex;
        }

        return;
      }

      // We enforce scalar alignment everywhere, so remapping sub-dword members is simple: If the
      // offset is divisible by 4, we need to add a new dword, otherwise map it to bits of an
      // existing one.
      for (uint32t i = 0U; i < Type.getVectorSize(); i++) {
        const uint32t Offset = m_old_type.byteOffset(index) + (i * ScalarSize);

        if (Offset % kDwordSize == 0U) {
          m_new_type.addStructMember(ir::ScalarType::kU32);
        }

        member.components[i] = {
         .member   = m_new_type.getStructMemberCount() - 1U,
         .bitIndex = bit::kBitsPerByte * (Offset % kDwordSize),
         .bitCount = bit::kBitsPerByte * ScalarSize,
        };
      }
    }

    void handleUse(ir::SsaDef use) {
      const ir::Op& useOp = m_builder->getOp(use);

      switch (useOp.getOpCode()) {
        case ir::OpCode::kPushDataLoad: rewriteLoad(use); break;

        case ir::OpCode::kDebugName:
          if (!m_old_type.isStructType() && !m_members.empty()) {
            m_members[0].debugName = useOp.getLiteralString(1U);
          }

          if (!m_new_type.isStructType()) {
            m_builder->remove(use);
          }
          break;

        case ir::OpCode::kDebugMemberName:
          {
            const auto Index = useOp.getOperand(1U).as<uint32t>();

            if (Index < m_members.size()) {
              m_members[Index].debugName = useOp.getLiteralString(2U);
            }

            m_builder->remove(use);
          }
          break;

        default: assert(false); break;
      }
    }

    void rewriteLoad(ir::SsaDef use) {
      // Copies, since adding instructions changes the lists they are in
      ir::Op load = m_builder->getOp(use);
      assert(load.getType().isBasicType());

      const ir::BasicType Type      = load.getType().getBaseType(0U);
      ir::Op              addressOp = m_builder->getOpForOperand(load, 1U);
      assert(!addressOp || addressOp.isConstant());

      uint32t addressComponent = 0U;
      uint32t memberIndex      = 0U;

      if (m_old_type.isStructType() && addressOp.getOperandCount() != 0U) {
        memberIndex = addressOp.getOperand(addressComponent).as<uint32t>();
        addressComponent++;
      }

      assert(memberIndex < m_members.size());
      const Member& member = m_members[memberIndex];

      if (!isSubDword(Type)) {
        // We forward any non-subdword member as-is, so the struct-ness of the push data block
        // cannot have changed if we have at least one of these.
        assert(m_new_type.isStructType() == m_old_type.isStructType());

        if (m_new_type.isStructType()) {
          addressOp.setOperand(0U, member.components[0].member);
        }

        const ir::SsaDef Address = m_builder->add(dakt::move(addressOp));
        m_builder->rewriteOp(use, dakt::move(load.setOperand(1U, Address)));
        return;
      }

      // Work out which component(s) to load
      const uint32t First = addressComponent < addressOp.getOperandCount()
                              ? addressOp.getOperand(addressComponent).as<uint32t>()
                              : 0U;

      // Process vectors one component at a time since components may straddle multiple different
      // dwords
      ir::Op     compositeOp(ir::OpCode::kCompositeConstruct, ir::Type(Type));
      ir::SsaDef result;

      for (uint32t i = 0U; i < Type.getVectorSize(); i++) {
        result = loadComponent(use, member.components[First + i], Type.getBaseType());
        compositeOp.addOperand(result);
      }

      if (Type.isVector()) {
        result = m_builder->addBefore(use, dakt::move(compositeOp));
      }

      // Replace the original push data load with the new sequence of instructions
      m_builder->rewriteDef(use, result);
    }

    /// @brief Loads a dword and extracts a small value
    [[nodiscard]] auto loadComponent(ir::SsaDef       ref,
                                     const Component& component,
                                     ir::ScalarType   type) const -> ir::SsaDef {
      const ir::Type Dword(ir::ScalarType::kU32);
      ir::SsaDef     address;

      if (m_new_type.isStructType()) {
        address = m_builder->makeConstant(component.member);
      }

      assert(m_new_type.getBaseType(component.member) == ir::ScalarType::kU32);

      ir::SsaDef value =
        m_builder->addBefore(ref, ir::Op::makePushDataLoad(Dword, m_push_data, address));

      // Upstream has the constants in one argument list, which is evaluated from right to left
      const ir::SsaDef BitCount = m_builder->makeConstant(component.bitCount);
      const ir::SsaDef BitIndex = m_builder->makeConstant(component.bitIndex);
      value = m_builder->addBefore(ref, ir::Op::makeUBitExtract(Dword, value, BitIndex, BitCount));

      const ir::ScalarType SmallType =
        ir::byteSize(type) > 1U ? ir::ScalarType::kU16 : ir::ScalarType::kU8;
      value = m_builder->addBefore(ref, ir::Op::makeConvertItoI(ir::Type(SmallType), value));

      if (type != SmallType) {
        value = m_builder->addBefore(ref, ir::Op::makeCast(ir::Type(type), value));
      }

      return value;
    }

    /// @brief Fuses debug names of merged members
    void emitDebugNames() {
      dakt::vector<dakt::string> debugNames(m_new_type.getStructMemberCount());

      for (uint32t i = 0U; i < m_members.size(); i++) {
        if (!m_members[i].debugName.empty()) {
          appendDebugName(debugNames, m_members[i], m_old_type.getBaseType(i).getVectorSize());
        }
      }

      for (uint32t i = 0U; i < debugNames.size(); i++) {
        if (debugNames[i].empty()) {
          continue;
        }

        if (m_new_type.isStructType()) {
          m_builder->add(ir::Op::makeDebugMemberName(m_push_data, i, debugNames[i]));
        } else {
          m_builder->add(ir::Op::makeDebugName(m_push_data, debugNames[i]));
        }
      }
    }

    static void appendDebugName(dakt::span<dakt::string> debugNames,
                                const Member&            member,
                                uint32t                  componentCount) {
      constexpr dakt::string_view kSwizzle = "xyzw";

      const bool                  bStraddles =
        member.components[0].member != member.components[componentCount - 1U].member;

      for (uint32t i = 0U; i < componentCount; i++) {
        const uint32t Index = member.components[i].member;
        dakt::string& name  = debugNames[Index];

        if (i == 0U || member.components[i - 1U].member != Index) {
          if (!name.empty()) {
            name += '_';
          }

          name += member.debugName;

          if (bStraddles) {
            name += '.';
          }
        }

        if (bStraddles) {
          name += kSwizzle[i];
        }
      }
    }
};

/// @brief SWVK-specific pass to lower resource bindings
///
/// Maps individual sampler bindings to the global sampler heap, and passes the address of small
/// constant buffers as push data if there is room.
///
/// Also generates pipeline layout information from lowered resources, and the shader metadata.
class LowerBindingModelPass {

  public:
    /// @param builder The shader, which has been legalized
    /// @param shader Maps registers to binding slots
    /// @param info Shader properties
    LowerBindingModelPass(ir::Builder&                  builder,
                          const SwvkIrShaderConverter&  shader,
                          const SwvkIrShaderCreateInfo& info)
        : m_builder(&builder)
        , m_shader(&shader)
        , m_info(info) {
      if (m_info.options.flags.test(SwvkShaderCompileFlag::kEnableSampleRateShading)) {
        m_metadata.flags.set(SwvkShaderFlag::kHasSampleRateShading);
      }
    }

    /// @brief Runs lowering pass
    /// @throws SwvkError if the shader uses something that Direct3D 9 shaders do not have
    void run() {
      for (const ir::SsaDef PushData : gatherPushData(*m_builder)) {
        removeUnusedPushDataMembers(PushData);
      }

      gatherSrvs();

      for (const ir::Op& op : m_builder->getDeclarations()) {
        handleDeclaration(op);
      }

      rewriteSamplers();

      for (const ir::SsaDef Cbv : m_cbvs) {
        rewriteConstantBuffer(Cbv);
      }

      // Don't need to do anything if the driver supports small types properly
      if (!m_info.options.flags.test(SwvkShaderCompileFlag::kSupportsSubDwordPushData)) {
        for (const ir::SsaDef PushData : gatherPushData(*m_builder)) {
          LowerSubDwordPushDataPass(*m_builder, PushData).run();
        }
      }

      if (m_shared_push_data_size != 0U) {
        m_layout.addPushData(SwvkPushDataBlock(
          VK_SHADER_STAGE_ALL_GRAPHICS, 0U, m_shared_push_data_size, kDwordSize, 0U));
      }

      if (m_local_push_data_size != 0U) {
        m_layout.addPushData(SwvkPushDataBlock(m_metadata.stage,
                                               kLocalPushDataStart,
                                               m_local_push_data_size,
                                               m_local_push_data_align,
                                               m_local_push_data_resource_mask));
      }

      m_metadata.inputs  = convertIoMap(ir::IoMap::forInputs(*m_builder));
      m_metadata.outputs = convertIoMap(ir::IoMap::forOutputs(*m_builder, 0U));

      if (m_info.options.flags.test(SwvkShaderCompileFlag::kSemanticIo)) {
        m_metadata.flags.set(SwvkShaderFlag::kSemanticIo);
      }
    }

    /// @brief Extracts layout info
    /// @returns Binding layout
    [[nodiscard]] auto getLayout() const noexcept -> const SwvkPipelineLayoutBuilder& {
      return m_layout;
    }

    /// @brief Queries shader metadata
    /// @returns Shader metadata
    [[nodiscard]] auto getMetadata() const noexcept -> const SwvkShaderMetadata& {
      return m_metadata;
    }

  private:
    struct SamplerInfo {
        ir::SsaDef sampler;
        /// Function that loads the index of an array element, if the shader needs it
        ir::SsaDef indexFn;
        uint32t    samplerIndex = 0U;
        uint32t    samplerCount = 0U;
    };

    /// @brief SRV declarations that share a binding
    ///
    /// Happens if the type of a texture is only known when the pipeline is created.
    struct SrvInfo {
        uint32t          registerSpace  = 0U;
        uint32t          registerIndex  = 0U;
        VkDescriptorType descriptorType = VK_DESCRIPTOR_TYPE_MAX_ENUM;
        bool             hasAlias       = false;
        bool             hasBinding     = false;
    };

    ir::Builder*                 m_builder;
    const SwvkIrShaderConverter* m_shader;
    SwvkIrShaderCreateInfo       m_info;

    SwvkShaderMetadata           m_metadata;
    SwvkPipelineLayoutBuilder    m_layout;

    ir::SsaDef                   m_entry_point;
    ir::ShaderStage              m_stage                         = ir::ShaderStage::kNone;

    uint32t                      m_local_push_data_align         = kDwordSize;
    uint32t                      m_local_push_data_size          = 0U;
    uint64t                      m_local_push_data_resource_mask = 0U;

    uint32t                      m_shared_push_data_size         = 0U;

    dakt::vector<ir::SsaDef>     m_cbvs;
    dakt::vector<SamplerInfo>    m_samplers;
    dakt::vector<SrvInfo>        m_srvs;

    /// @brief Drops members at the end of a push data block that are not used
    void removeUnusedPushDataMembers(ir::SsaDef def) {
      const ir::Type Type = m_builder->getOp(def).getType();

      if (!Type.isStructType()) {
        return;
      }

      const dakt::vector<ir::SsaDef> Uses = gatherUses(*m_builder, def);

      // Find the index of the highest accessed struct member
      uint32t maxAccessedMember           = 0U;

      for (const ir::SsaDef Use : Uses) {
        const ir::Op& useOp = m_builder->getOp(Use);

        if (useOp.getOpCode() == ir::OpCode::kPushDataLoad) {
          const ir::Op& addressOp = m_builder->getOpForOperand(useOp, 1U);
          assert(addressOp.isConstant());

          maxAccessedMember = dakt::max(maxAccessedMember, addressOp.getOperand(0U).as<uint32t>());
        }
      }

      // Build new type, adding enough members to keep it aligned to a multiple of four bytes since
      // we require dword alignment
      ir::Type newType;

      for (uint32t i = 0U; i < Type.getStructMemberCount(); i++) {
        if (i <= maxAccessedMember || newType.byteSize() % kDwordSize != 0U) {
          newType.addStructMember(Type.getBaseType(i));
        }
      }

      if (newType == Type) {
        return;
      }

      for (const ir::SsaDef Use : Uses) {
        shrinkPushDataUse(Use, newType);
      }

      m_builder->setOpType(def, newType);
    }

    void shrinkPushDataUse(ir::SsaDef use, const ir::Type& newType) {
      ir::Op useOp = m_builder->getOp(use);

      if (useOp.getOpCode() == ir::OpCode::kDebugMemberName) {
        // Remove any member debug names that are now out of bounds
        if (firstLiteral<uint32t>(useOp) >= newType.getStructMemberCount()) {
          m_builder->remove(use);
        }
      } else if (useOp.getOpCode() == ir::OpCode::kPushDataLoad && !newType.isStructType()) {
        // If the new type is no longer a struct of multiple members, we have to remove the outer
        // index from any loads
        const ir::Op& addressOp = m_builder->getOpForOperand(useOp, 1U);
        assert(addressOp.getOperandCount() <= 2U);

        ir::SsaDef newAddress;

        if (addressOp.getOperandCount() > 1U) {
          newAddress = m_builder->makeConstant(addressOp.getOperand(1U).as<uint32t>());
        }

        m_builder->rewriteOp(use, dakt::move(useOp.setOperand(1U, newAddress)));
      }
    }

    [[nodiscard]] auto findSrv(const ir::Op& op) -> SrvInfo* {
      const auto             RegSpace = op.getOperand(kResourceSpace).as<uint32t>();
      const auto             RegIndex = op.getOperand(kResourceIndex).as<uint32t>();
      const VkDescriptorType Type =
        determineDescriptorType(op.getOperand(kResourceKind).as<ir::ResourceKind>());

      for (SrvInfo& srv : m_srvs) {
        if (srv.registerSpace
            == RegSpace
            && srv.registerIndex
            == RegIndex
            && srv.descriptorType
            == Type) {
          return &srv;
        }
      }

      return nullptr;
    }

    /// @brief Finds SRV declarations that share a binding
    void gatherSrvs() {
      for (const ir::Op& op : m_builder->getDeclarations()) {
        if (op.getOpCode() != ir::OpCode::kDclSrv) {
          continue;
        }

        if (SrvInfo* pSrv = findSrv(op); pSrv != nullptr) {
          pSrv->hasAlias = true;
        } else {
          m_srvs.push_back({
           .registerSpace = op.getOperand(kResourceSpace).as<uint32t>(),
           .registerIndex = op.getOperand(kResourceIndex).as<uint32t>(),
           .descriptorType =
             determineDescriptorType(op.getOperand(kResourceKind).as<ir::ResourceKind>()),
          });
        }
      }
    }

    void handleDeclaration(const ir::Op& op) {
      switch (op.getOpCode()) {
        case ir::OpCode::kEntryPoint: handleEntryPoint(op); break;
        // Emit global sampler heap later, we can't do much here yet
        case ir::OpCode::kDclSampler:
          m_samplers.push_back({.sampler = op.getDef(), .indexFn = {}});
          break;
        case ir::OpCode::kDclSrv          : handleSrv(op); break;
        case ir::OpCode::kDclCbv          : m_cbvs.push_back(op.getDef()); break;
        case ir::OpCode::kDclInput        : handleUserInput(op); break;
        case ir::OpCode::kDclInputBuiltIn : handleBuiltInInput(op); break;
        case ir::OpCode::kDclOutputBuiltIn: handleBuiltInOutput(op); break;
        case ir::OpCode::kDclPushData     : handlePushData(op); break;
        case ir::OpCode::kDclSpecConstant:
          m_metadata.specConstantMask |= 1U << firstLiteral<uint32t>(op);
          break;

        // Resources that would have no binding. Direct3D 9 shaders cannot declare them.
        case ir::OpCode::kDclUav:
        case ir::OpCode::kDclUavCounter:
        case ir::OpCode::kDclXfb:
          throw SwvkError(str::format("Unhandled resource declaration: ", op.getOpCode()));

        default: break;
      }
    }

    void handleEntryPoint(const ir::Op& op) {
      m_entry_point    = op.getDef();
      m_stage          = firstLiteral<ir::ShaderStage>(op);
      m_metadata.stage = convertShaderStage(m_stage);

      if (m_metadata.stage == VK_SHADER_STAGE_FLAG_BITS_MAX_ENUM) {
        throw SwvkError(str::format("Unhandled shader stage: ", m_stage));
      }

      m_layout = SwvkPipelineLayoutBuilder(m_metadata.stage);
    }

    void handleSrv(const ir::Op& op) {
      const auto      Kind    = op.getOperand(kResourceKind).as<ir::ResourceKind>();

      SwvkBindingInfo binding = makeBinding(op, ir::ScalarType::kSrv);
      binding.descriptorType  = determineDescriptorType(Kind);
      binding.access          = VK_ACCESS_SHADER_READ_BIT;

      if (ir::resourceIsMultisampled(Kind)) {
        binding.flags.set(SwvkDescriptorFlag::kMultisampled);
      }

      SrvInfo* pSrv = findSrv(op);
      assert(pSrv != nullptr);

      if (!pSrv->hasAlias) {
        binding.viewType = determineViewType(Kind);
      }

      if (!dakt::exchange(pSrv->hasBinding, true)) {
        addBinding(binding);
      }
    }

    void handleUserInput(const ir::Op& op) {
      if (m_stage == ir::ShaderStage::kPixel) {
        handleInputInterpolation(op);
        m_metadata.flatShadingInputs |=
          m_info.flatShadingInputs & (1U << firstLiteral<uint32t>(op));
      }
    }

    void handleBuiltInInput(const ir::Op& op) {
      if (m_stage == ir::ShaderStage::kPixel) {
        handleInputInterpolation(op);
      }

      switch (firstLiteral<ir::BuiltIn>(op)) {
        case ir::BuiltIn::kIsFullyCovered:
          m_metadata.flags.set(SwvkShaderFlag::kUsesFragmentCoverage);
          break;
        case ir::BuiltIn::kSampleMask: m_metadata.flags.set(SwvkShaderFlag::kUsesSampleMask); break;
        default                      : break;
      }
    }

    void handleBuiltInOutput(const ir::Op& op) {
      switch (firstLiteral<ir::BuiltIn>(op)) {
        case ir::BuiltIn::kPosition  : m_metadata.flags.set(SwvkShaderFlag::kExportsPosition); break;
        case ir::BuiltIn::kLayerIndex: m_metadata.flags.set(SwvkShaderFlag::kExportsLayer); break;
        case ir::BuiltIn::kViewportIndex:
          m_metadata.flags.set(SwvkShaderFlag::kExportsViewport);
          break;
        case ir::BuiltIn::kSampleMask:
          m_metadata.flags.set(SwvkShaderFlag::kExportsSampleMask);
          break;
        case ir::BuiltIn::kStencilRef:
          m_metadata.flags.set(SwvkShaderFlag::kExportsStencilRef);
          break;
        default: break;
      }
    }

    void handlePushData(const ir::Op& op) {
      const uint32t First  = op.getFirstLiteralOperandIndex();
      const uint32t End    = op.getOperand(First).as<uint32t>() + op.getType().byteSize();
      const auto    Stages = op.getOperand(First + 1U).as<ir::ShaderStageMask>();

      // Adjust local offset if this is a local declaration
      uint32t& size =
        Stages == ir::ShaderStageMask(m_stage) ? m_local_push_data_size : m_shared_push_data_size;
      size = dakt::max(size, End);
    }

    void handleInputInterpolation(const ir::Op& op) {
      const auto Modes = op.getOperand(op.getOperandCount() - 1U).as<ir::InterpolationModes>();

      if (Modes.test(ir::InterpolationMode::kSample)) {
        m_metadata.flags.set(SwvkShaderFlag::kHasSampleRateShading);
      }
    }

    /// @returns What a binding gets from the declaration of the resource
    [[nodiscard]] auto makeBinding(const ir::Op& op, ir::ScalarType type) const -> SwvkBindingInfo {
      const auto      RegSpace = op.getOperand(kResourceSpace).as<uint32t>();
      const auto      RegIndex = op.getOperand(kResourceIndex).as<uint32t>();

      SwvkBindingInfo binding;
      binding.set             = setIndexForType(type);
      binding.binding         = RegIndex;
      binding.resourceIndex   = m_shader->determineResourceIndex(m_stage, type, RegSpace, RegIndex);
      binding.descriptorCount = op.getOperand(kResourceCount).as<uint32t>();
      return binding;
    }

    void addBinding(const SwvkBindingInfo& binding) {
      const SwvkShaderDescriptor Descriptor(binding, m_metadata.stage);
      m_layout.addBindings(dakt::span(&Descriptor, 1U));
    }

    [[nodiscard]] auto getDebugName(ir::SsaDef def) const -> dakt::string {
      for (const ir::Op& use : m_builder->getUses(def)) {
        if (use.getOpCode() == ir::OpCode::kDebugName) {
          return use.getLiteralString(use.getFirstLiteralOperandIndex());
        }
      }

      return dakt::to_string(def.getId());
    }

    void rewriteSamplers() {
      if (m_samplers.empty()) {
        return;
      }

      // Sort samplers by binding index for consistency
      dakt::ranges::stable_sort(m_samplers, {}, [this](const SamplerInfo& info) -> uint32t {
        return m_builder->getOp(info.sampler).getOperand(kResourceIndex).as<uint32t>();
      });

      const ir::SsaDef PushData = declareSamplerPushData();
      const ir::SsaDef Heap     = declareSamplerHeap();

      // The order of declarations determines the order of bindings
      for (auto iter = m_builder->begin(); iter != m_builder->getDeclarations().end();) {
        if (iter->getOpCode() == ir::OpCode::kDclSampler && iter->getDef() != Heap) {
          iter = rewriteSampler(iter->getDef(), Heap, PushData);
        } else {
          ++iter;
        }
      }
    }

    /// @brief Declares a push data block with a 16-bit heap index for every sampler
    auto declareSamplerPushData() -> ir::SsaDef {
      // Align to dword boundary, we need it for push data processing
      m_local_push_data_size = align(m_local_push_data_size, kDwordSize);

      // Compute index offsets for each sampler
      uint32t wordCount      = 0U;

      for (SamplerInfo& info : m_samplers) {
        info.samplerIndex = wordCount;
        info.samplerCount = m_builder->getOp(info.sampler).getOperand(kResourceCount).as<uint32t>();

        wordCount += info.samplerCount;
      }

      // Mark corresponding dwords as resources
      const uint32t DwordIndex         = m_local_push_data_size / kDwordSize;
      const uint32t DwordCount         = (wordCount + 1U) / 2U;
      const bool    bPadded            = wordCount % 2U != 0U;

      m_local_push_data_resource_mask |= ((1ULL << DwordCount) - 1ULL) << DwordIndex;

      // Add each word separately and pad with a dummy entry if unaligned
      ir::Type type;

      for (uint32t i = 0U; i < 2U * DwordCount; i++) {
        type.addStructMember(ir::ScalarType::kU16);
      }

      // Declare actual push data structure
      const ir::SsaDef Def = m_builder->add(
        ir::Op::makeDclPushData(type, m_entry_point, m_local_push_data_size, m_stage));

      m_local_push_data_size += type.byteSize();

      // Add debug names for sampler indices
      for (const SamplerInfo& info : m_samplers) {
        if (const dakt::string Name = getDebugName(info.sampler); !Name.empty()) {
          m_builder->add(ir::Op::makeDebugMemberName(Def, info.samplerIndex, Name));
        }
      }

      if (bPadded) {
        m_builder->add(ir::Op::makeDebugMemberName(Def, wordCount, "sPad"));
      }

      return Def;
    }

    /// @brief Declares the sampler heap with unknown size since it may vary by device
    auto declareSamplerHeap() -> ir::SsaDef {
      constexpr uint32t kSet = setIndexForType(ir::ScalarType::kSampler);

      m_layout.addSamplerHeap(SwvkShaderBinding(m_metadata.stage, kSet, 0U));

      const ir::SsaDef Heap = m_builder->add(ir::Op::makeDclSampler(m_entry_point, 0U, 0U, 0U));
      m_builder->add(ir::Op::makeDebugName(Heap, "sampler_heap"));
      return Heap;
    }

    /// @brief Replaces a sampler with an element of the heap
    /// @returns The declaration after it
    auto rewriteSampler(ir::SsaDef sampler, ir::SsaDef heap, ir::SsaDef pushData)
      -> ir::Builder::Iterator {
      const auto Entry = dakt::ranges::find(m_samplers, sampler, &SamplerInfo::sampler);
      assert(Entry != m_samplers.end());

      SamplerInfo& info = *Entry;

      // Rewrite descriptor load to fetch the index from the push data block, and the sampler
      // descriptor itself from the sampler heap
      for (const ir::SsaDef Use : gatherUses(*m_builder, sampler)) {
        const ir::Op& op = m_builder->getOp(Use);

        if (op.getOpCode() == ir::OpCode::kDescriptorLoad) {
          const ir::Type   Type  = op.getType();
          const ir::SsaDef Index = loadSamplerIndex(Use, pushData, info);
          m_builder->rewriteOp(Use, ir::Op::makeDescriptorLoad(Type, heap, Index));
        } else if (op.isDeclarative()) {
          m_builder->remove(Use);
        }
      }

      // Infer push data offset from member index and word index
      const uint32t PushDataOffset =
        m_local_push_data_size - m_builder->getOp(pushData).getType().byteSize();

      // Add sampler info to the descriptor layout
      const ir::Op& samplerOp = m_builder->getOp(sampler);
      const auto    RegSpace  = samplerOp.getOperand(kResourceSpace).as<uint32t>();
      const auto    RegIndex  = samplerOp.getOperand(kResourceIndex).as<uint32t>();

      for (uint32t i = 0U; i < info.samplerCount; i++) {
        SwvkBindingInfo binding;
        binding.resourceIndex = m_shader->determineResourceIndex(
          m_stage, ir::ScalarType::kSampler, RegSpace, RegIndex + i);
        binding.descriptorType = VK_DESCRIPTOR_TYPE_SAMPLER;
        binding.blockOffset = kLocalPushDataStart
                              + PushDataOffset
                              + (static_cast<uint32t>(sizeof(uint16t)) * (info.samplerIndex + i));
        binding.flags.set(SwvkDescriptorFlag::kPushData);

        addBinding(binding);
      }

      return m_builder->iter(m_builder->remove(sampler));
    }

    /// @brief Loads the heap index of the sampler that a descriptor load refers to
    auto loadSamplerIndex(ir::SsaDef load, ir::SsaDef pushData, SamplerInfo& info) -> ir::SsaDef {
      const ir::Op& index = m_builder->getOpForOperand(load, 1U);

      if (index.isConstant()) {
        return loadConstantSamplerIndex(load, pushData, info, index.getOperand(0U).as<uint32t>());
      }

      const ir::SsaDef Index = index.getDef();

      if (!info.indexFn) {
        info.indexFn = buildSamplerIndexFn(info, pushData);
      }

      return m_builder->addBefore(
        load,
        dakt::move(
          ir::Op::makeFunctionCall(ir::Type(ir::ScalarType::kU32), info.indexFn).addParam(Index)));
    }

    auto loadConstantSamplerIndex(ir::SsaDef         ref,
                                  ir::SsaDef         pushData,
                                  const SamplerInfo& info,
                                  uint32t            index) -> ir::SsaDef {
      // The block always has at least two members, so it is a struct
      const ir::SsaDef Member = m_builder->makeConstant(info.samplerIndex + index);
      const ir::SsaDef Word   = m_builder->addBefore(
        ref, ir::Op::makePushDataLoad(ir::Type(ir::ScalarType::kU16), pushData, Member));
      return m_builder->addBefore(ref,
                                  ir::Op::makeConvertItoI(ir::Type(ir::ScalarType::kU32), Word));
    }

    /// @brief Builds a function that loads the heap index of any element of a sampler array
    auto buildSamplerIndexFn(const SamplerInfo& info, ir::SsaDef pushData) -> ir::SsaDef {
      const ir::Type Uint(ir::ScalarType::kU32);

      // Declare function parameter and function
      const ir::SsaDef Param = m_builder->add(ir::Op::makeDclParam(Uint));
      m_builder->add(ir::Op::makeDebugName(Param, "index"));

      const ir::SsaDef Function =
        m_builder->addBefore(m_builder->getCode().begin()->getDef(),
                             dakt::move(ir::Op::makeFunction(Uint).addParam(Param)));
      m_builder->add(ir::Op::makeDebugName(Function, getDebugName(info.sampler) + "_load"));

      const ir::SsaDef End = m_builder->addAfter(Function, ir::Op::makeFunctionEnd());
      m_builder->addBefore(End, ir::Op::makeLabel());

      // Load each sampler index and pick the correct one for the requested index
      const ir::SsaDef Index =
        m_builder->addBefore(End, ir::Op::makeParamLoad(Uint, Function, Param));
      ir::SsaDef result = m_builder->makeConstant(0U);

      for (uint32t i = 0U; i < info.samplerCount; i++) {
        const ir::SsaDef Sampler = loadConstantSamplerIndex(End, pushData, info, i);
        const ir::SsaDef Element = m_builder->makeConstant(i);
        const ir::SsaDef Cond    = m_builder->addBefore(
          End, ir::Op::makeIEq(ir::Type(ir::ScalarType::kBool), Index, Element));

        result = m_builder->addBefore(End, ir::Op::makeSelect(Uint, Cond, Sampler, result));
      }

      m_builder->addBefore(End, ir::Op::makeReturn(Uint, result));
      return Function;
    }

    void rewriteConstantBuffer(ir::SsaDef cbv) {
      const ir::Op&   op       = m_builder->getOp(cbv);
      const bool      bUniform = op.getType().byteSize() <= m_info.options.maxUniformBufferSize;

      SwvkBindingInfo binding  = makeBinding(op, ir::ScalarType::kCbv);
      binding.descriptorType =
        bUniform ? VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER : VK_DESCRIPTOR_TYPE_STORAGE_BUFFER;
      binding.access = bUniform ? VK_ACCESS_UNIFORM_READ_BIT : VK_ACCESS_SHADER_READ_BIT;
      binding.flags.set(SwvkDescriptorFlag::kUniformBuffer);

      // If we can use BDA or push address mapping with at least the same level of performance as a
      // constant buffer, rewrite the binding
      const uint32t MaxSize = SwvkPushDataBlock::computeBlockSizeForStage(m_metadata.stage);

      const bool bUseHeap = m_info.options.spirv.test(SwvkShaderSpirvFlag::kSupportsDescriptorHeap);
      const bool bUseBda = m_info.options.flags.test(SwvkShaderCompileFlag::kLowerInBoundsCbvToBda);

      if ((bUseHeap || bUseBda)
          && op.getFlags().test(ir::OpFlag::kInBounds)
          && m_local_push_data_size
          + kAddressSize
          <= MaxSize) {
        m_local_push_data_align = dakt::max(m_local_push_data_align, kAddressSize);
        m_local_push_data_size  = align(m_local_push_data_size, m_local_push_data_align);

        binding.blockOffset     = kLocalPushDataStart + m_local_push_data_size;
        binding.flags.set(SwvkDescriptorFlag::kPushData);

        if (!bUseHeap) {
          rewriteCbvAsBda(cbv, m_local_push_data_size);
        }

        m_local_push_data_resource_mask |= 0x3ULL << (m_local_push_data_size / kDwordSize);
        m_local_push_data_size          += kAddressSize;
      }

      addBinding(binding);
    }

    /// @brief Replaces a constant buffer with an address in push data
    ///
    /// Replaces all descriptor loads with a push data load and conversion to pointer, and in turn
    /// replaces all buffer loads with raw memory loads.
    void rewriteCbvAsBda(ir::SsaDef cbv, uint32t pushDataOffset) {
      const dakt::vector<ir::SsaDef> Uses = gatherUses(*m_builder, cbv);
      const ir::Type                 Type = m_builder->getOp(cbv).getType();
      const auto EntryPoint               = m_builder->getOp(cbv).getOperand(0U).as<ir::SsaDef>();

      // Rewrite CBV declaration as a 64-bit push data declaration. Keeps the debug name intact.
      m_builder->rewriteOp(cbv,
                           ir::Op::makeDclPushData(
                             ir::Type(ir::ScalarType::kU64), EntryPoint, pushDataOffset, m_stage));

      for (const ir::SsaDef Use : Uses) {
        switch (m_builder->getOp(Use).getOpCode()) {
          case ir::OpCode::kDescriptorLoad : rewriteCbvUseAsBda(cbv, Type, Use); break;
          case ir::OpCode::kDebugName      : break;
          // Can't do much with member names here
          case ir::OpCode::kDebugMemberName: m_builder->remove(Use); break;
          default                          : assert(false); break;
        }
      }
    }

    void rewriteCbvUseAsBda(ir::SsaDef cbv, const ir::Type& type, ir::SsaDef use) {
      // Replace descriptor load with push data load and pointer instruction
      const ir::SsaDef Address = m_builder->addBefore(
        use, ir::Op::makePushDataLoad(ir::Type(ir::ScalarType::kU64), cbv, ir::SsaDef()));

      m_builder->rewriteOp(use, ir::Op::makePointer(type, Address, ir::UavFlag::kReadOnly));

      // Replace all buffer loads with memory loads, which have the same operands
      for (const ir::SsaDef Load : gatherUses(*m_builder, use)) {
        ir::Op loadOp = m_builder->getOp(Load);

        if (loadOp.getOpCode() == ir::OpCode::kBufferLoad) {
          m_builder->rewriteOp(Load, dakt::move(loadOp.setOpCode(ir::OpCode::kMemoryLoad)));
        }
      }
    }

    [[nodiscard]] auto convertIoMap(const ir::IoMap& io) const -> SwvkShaderIo {
      SwvkShaderIo map;

      for (const ir::IoLocation& entry : io) {
        SwvkShaderIoVar var;
        var.componentCount = static_cast<uint8t>(entry.computeComponentCount());

        if (entry.getType() == ir::IoEntryType::kBuiltIn) {
          const dakt::optional<spv::BuiltIn> BuiltIn = convertBuiltIn(entry.getBuiltIn(), m_stage);

          if (!BuiltIn) {
            continue;
          }

          var.builtIn = *BuiltIn;
        } else {
          var.location       = static_cast<uint8t>(entry.getLocationIndex());
          var.componentIndex = static_cast<uint8t>(entry.getFirstComponentIndex());

          if (m_info.options.flags.test(SwvkShaderCompileFlag::kSemanticIo)) {
            ir::IoSemantic semantic = io.getSemanticForEntry(entry);
            var.semanticName        = dakt::move(semantic.name);
            var.semanticIndex       = semantic.index;
          }
        }

        map.add(dakt::move(var));
      }

      return map;
    }
};

/// @brief Converts the outputs of a vertex shader for the pass that lowers inputs
auto convertIoMap(const SwvkShaderIo& io) -> ir::IoMap {
  ir::IoMap map;

  for (uint32t i = 0U; i < io.getVarCount(); i++) {
    const SwvkShaderIoVar& var  = io.getVar(i);
    const uint32t          Mask = (1U << var.componentCount) - 1U;

    if (var.builtIn == spv::BuiltInMax) {
      map.add(ir::IoLocation(ir::IoEntryType::kPerVertex, var.location, Mask << var.componentIndex),
              {.name = var.semanticName, .index = var.semanticIndex});
    } else if (const auto BuiltIn = convertBuiltIn(var.builtIn); BuiltIn) {
      map.add(ir::IoLocation(*BuiltIn, Mask), {});
    }
  }

  return map;
}

auto convertOutputComponent(VkComponentSwizzle swizzle, ir::IoOutputComponent identity) noexcept
  -> ir::IoOutputComponent {
  switch (swizzle) {
    case VK_COMPONENT_SWIZZLE_R: return ir::IoOutputComponent::kX;
    case VK_COMPONENT_SWIZZLE_G: return ir::IoOutputComponent::kY;
    case VK_COMPONENT_SWIZZLE_B: return ir::IoOutputComponent::kZ;
    case VK_COMPONENT_SWIZZLE_A: return ir::IoOutputComponent::kW;
    default                    : return identity;
  }
}

auto convertOutputSwizzle(const VkComponentMapping& mapping) noexcept -> ir::IoOutputSwizzle {
  return {
   .x = convertOutputComponent(mapping.r, ir::IoOutputComponent::kX),
   .y = convertOutputComponent(mapping.g, ir::IoOutputComponent::kY),
   .z = convertOutputComponent(mapping.b, ir::IoOutputComponent::kZ),
   .w = convertOutputComponent(mapping.a, ir::IoOutputComponent::kW),
  };
}

/// @brief Applies the pipeline state that only affects pixel shaders
void lowerPixelShaderIo(ir::LowerIoPass&          pass,
                        const SwvkShaderMetadata& metadata,
                        const SwvkShaderLinkage&  linkage) {
  if (linkage.fsFlatShading && metadata.flatShadingInputs != 0U) {
    pass.enableFlatInterpolation(metadata.flatShadingInputs);
  }

  if (linkage.fsDualSrcBlend) {
    ir::IoMap io;
    io.add(ir::IoLocation(ir::IoEntryType::kPerVertex, 0U, kAllComponents), {});
    io.add(ir::IoLocation(ir::IoEntryType::kPerVertex, 1U, kAllComponents), {});

    pass.resolveUnusedOutputs(io);
  }

  dakt::array<ir::IoOutputSwizzle, kMaxNumRenderTargets> swizzles = {};

  for (const uint32t Index : bit::BitMask(metadata.outputs.computeMask())) {
    swizzles.at(Index) = convertOutputSwizzle(linkage.rtSwizzles.at(Index));
  }

  pass.swizzleOutputs(swizzles);
}

/// @returns Options of the passes that turn the output of a front end into lowered IR
auto makeCompileOptions(const SwvkShaderOptions& options) -> ir::CompileOptions {
  /// Storage buffers with this alignment can hold structures of any size
  constexpr uint32t kStructuredAlignment     = 4U;
  /// The same for raw buffers
  constexpr uint32t            kRawAlignment = 16U;

  const SwvkShaderCompileFlags Flags         = options.flags;
  const uint32t                Alignment     = options.minStorageBufferAlignment;

  ir::CompileOptions           result;

  auto&                        arithmetic = result.arithmeticOptions;
  arithmetic.lowerDot                     = true;
  arithmetic.lowerSinCos                  = Flags.test(SwvkShaderCompileFlag::kLowerSinCos);
  arithmetic.lowerMsad                    = true;
  arithmetic.lowerUdiv                    = true;
  arithmetic.lowerF32toF16                = Flags.test(SwvkShaderCompileFlag::kLowerF32toF16);
  arithmetic.lowerConvertFtoI             = Flags.test(SwvkShaderCompileFlag::kLowerFtoI);
  arithmetic.lowerGsVertexCountIn         = false;
  arithmetic.hasNvUnsignedItoFBug         = Flags.test(SwvkShaderCompileFlag::kLowerItoF);

  result.min16Options.enableFloat16   = Flags.test(SwvkShaderCompileFlag::kSupports16BitArithmetic);
  result.min16Options.enableInt16     = Flags.test(SwvkShaderCompileFlag::kSupports16BitArithmetic);

  auto& resource                      = result.resourceOptions;
  resource.allowSubDwordScratchAndLds = true;
  resource.flattenLds                 = false;
  resource.flattenScratch             = false;
  resource.structuredCbv              = true;
  resource.structuredSrvUav           = true;

  auto& buffer                        = result.bufferOptions;
  buffer.useTypedForRaw               = Alignment > kRawAlignment;
  buffer.useTypedForStructured        = Alignment > kStructuredAlignment;
  buffer.useTypedForSparseFeedback    = true;
  buffer.useRawForTypedAtomic         = Alignment <= kStructuredAlignment;
  buffer.forceFormatForTypedUavRead =
    Flags.test(SwvkShaderCompileFlag::kTypedR32LoadRequiresFormat);
  buffer.minStructureAlignment            = Alignment;

  result.scalarizeOptions.subDwordVectors = true;

  result.syncOptions.insertRovLocks       = true;
  result.syncOptions.insertLdsBarriers =
    Flags.test(SwvkShaderCompileFlag::kInsertSharedMemoryBarriers);
  result.syncOptions.insertUavBarriers = Flags.test(SwvkShaderCompileFlag::kInsertResourceBarriers);

  result.derivativeOptions.hoistNontrivialDerivativeOps  = true;
  result.derivativeOptions.hoistNontrivialImplicitLodOps = false;
  result.derivativeOptions.hoistDescriptorLoads          = true;

  result.cseOptions.relocateDescriptorLoad               = true;
  result.cseOptions.resolveOverlappingLoads              = true;

  result.bufferIndexing.allowDynamicIndexing             = true;
  result.descriptorIndexing.optimizeDescriptorIndexing =
    options.spirv.test(SwvkShaderSpirvFlag::kSupportsResourceIndexing);

  return result;
}

/// @returns Options of the SPIR-V back end
auto makeSpirvOptions(const SwvkShaderOptions& options, bool dualSourceBlending)
  -> spirv::SpirvBuilder::Options {
  using Flag                         = SwvkShaderSpirvFlag;

  const SwvkShaderSpirvFlags   Flags = options.spirv;

  spirv::SpirvBuilder::Options result;
  result.includeDebugNames     = true;
  result.nvRawAccessChains     = Flags.test(Flag::kSupportsNvRawAccessChains);
  result.dualSourceBlending    = dualSourceBlending;
  result.zeroInitializeScratch = Flags.test(Flag::kZeroScratchMemory);

  // Only enable float controls if a sufficient subset of features is supported; this avoids
  // running into performance issues on Nvidia where just enabling RTE on FP32 causes a ~20%
  // performance drop
  if (Flags.all(Flag::kIndependentDenormMode, Flag::kSupportsRte32, Flag::kSupportsDenormFlush32)) {
    const auto Enable = [Flags](auto& modes, Flag flag, auto mode) -> void {
      if (Flags.test(flag)) {
        modes.set(mode);
      }
    };

    Enable(result.supportedRoundModesF16, Flag::kSupportsRte16, ir::RoundMode::kNearestEven);
    Enable(result.supportedRoundModesF32, Flag::kSupportsRte32, ir::RoundMode::kNearestEven);
    Enable(result.supportedRoundModesF64, Flag::kSupportsRte64, ir::RoundMode::kNearestEven);

    Enable(result.supportedRoundModesF16, Flag::kSupportsRtz16, ir::RoundMode::kZero);
    Enable(result.supportedRoundModesF32, Flag::kSupportsRtz32, ir::RoundMode::kZero);
    Enable(result.supportedRoundModesF64, Flag::kSupportsRtz64, ir::RoundMode::kZero);

    Enable(result.supportedDenormModesF16, Flag::kSupportsDenormFlush16, ir::DenormMode::kFlush);
    Enable(result.supportedDenormModesF32, Flag::kSupportsDenormFlush32, ir::DenormMode::kFlush);
    Enable(result.supportedDenormModesF64, Flag::kSupportsDenormFlush64, ir::DenormMode::kFlush);

    Enable(
      result.supportedDenormModesF16, Flag::kSupportsDenormPreserve16, ir::DenormMode::kPreserve);
    Enable(
      result.supportedDenormModesF32, Flag::kSupportsDenormPreserve32, ir::DenormMode::kPreserve);
    Enable(
      result.supportedDenormModesF64, Flag::kSupportsDenormPreserve64, ir::DenormMode::kPreserve);

    result.floatControls2 =
      Flags.all(Flag::kSupportsSzInfNanPreserve32, Flag::kSupportsFloatControls2);
  }

  result.supportsZeroInfNanPreserveF16 = Flags.test(Flag::kSupportsSzInfNanPreserve16);
  result.supportsZeroInfNanPreserveF32 = Flags.test(Flag::kSupportsSzInfNanPreserve32);
  result.supportsZeroInfNanPreserveF64 = Flags.test(Flag::kSupportsSzInfNanPreserve64);

  result.maxCbvSize                    = options.maxUniformBufferSize;
  result.maxCbvCount                   = options.maxUniformBufferCount;
  return result;
}

} // namespace

auto SwvkIrShaderCreateInfo::hash() const noexcept -> usize {
  // Member by member, since the options have padding
  SwvkHashState state;
  state.add(options.flags.raw());
  state.add(options.spirv.raw());
  state.add(options.maxUniformBufferSize);
  state.add(static_cast<uint32t>(options.maxUniformBufferCount));
  state.add(options.builtInPushDataOffset);
  state.add(options.minStorageBufferAlignment);
  state.add(flatShadingInputs);
  return state.value();
}

auto SwvkIrShaderCreateInfo::eq(const SwvkIrShaderCreateInfo& other) const noexcept -> bool {
  return options.flags
         == other.options.flags
         && options.spirv
         == other.options.spirv
         && options.maxUniformBufferSize
         == other.options.maxUniformBufferSize
         && options.maxUniformBufferCount
         == other.options.maxUniformBufferCount
         && options.builtInPushDataOffset
         == other.options.builtInPushDataOffset
         && options.minStorageBufferAlignment
         == other.options.minStorageBufferAlignment
         && flatShadingInputs
         == other.flatShadingInputs;
}

SwvkIrShader::SwvkIrShader(const SwvkIrShaderCreateInfo& info, Rc<SwvkIrShaderConverter> converter)
    : m_base_ir(dakt::move(converter))
    , m_debug_name(m_base_ir->getDebugName())
    , m_info(info) {
}

SwvkIrShader::SwvkIrShader(dakt::string                  name,
                           const SwvkIrShaderCreateInfo& info,
                           SwvkShaderMetadata            metadata,
                           SwvkPipelineLayoutBuilder     layout,
                           dakt::vector<uint8t>          ir)
    : m_debug_name(dakt::move(name))
    , m_info(info)
    , m_layout(dakt::move(layout))
    , m_ir(dakt::move(ir))
    , m_converted_ir(true)
    , m_ir_metadata(dakt::move(metadata)) {
}

auto SwvkIrShader::getShaderMetadata() -> SwvkShaderMetadata {
  convertIr("getShaderMetadata()");
  return m_ir_metadata;
}

void SwvkIrShader::compile() {
  convertIr(nullptr);
}

auto SwvkIrShader::getCode(const SwvkShaderBindingMap* bindings, const SwvkShaderLinkage* linkage)
  -> SpirvCodeBuffer {
  convertIr("getCode()");

  const dxbc_spv::util::LogContext Context(m_debug_name);

  ir::Builder                      builder;
  deserializeIr(builder);
  lowerIo(builder, linkage);

  // Build final SPIR-V binary
  ShaderResourceMapping mapping(m_ir_metadata.stage, bindings);

  spirv::SpirvBuilder   spirvBuilder(
    builder,
    mapping,
    makeSpirvOptions(m_info.options, linkage != nullptr && linkage->fsDualSrcBlend));
  spirvBuilder.buildSpirvBinary();

  return SpirvCodeBuffer(spirvBuilder.getSpirvBinary());
}

auto SwvkIrShader::getLayout() -> SwvkPipelineLayoutBuilder {
  convertIr("getLayout()");
  return m_layout;
}

void SwvkIrShader::dump(dakt::ostream& outputStream) {
  getCode(nullptr, nullptr).store(outputStream);
}

auto SwvkIrShader::getSerializedIr() -> dakt::span<const uint8t> {
  convertIr("getSerializedIr()");
  return m_ir;
}

auto SwvkIrShader::debugName() -> dakt::string {
  return m_debug_name;
}

void SwvkIrShader::convertIr(const char* reason) {
  if (m_converted_ir.load()) {
    return;
  }

  const auto Lock = lockAndHurry(m_mutex, m_priority);

  if (m_converted_ir.load()) {
    return;
  }

  const BackgroundWork Work(m_priority);

  if (reason != nullptr && Logger::logLevel() <= LogLevel::kDebug) {
    Logger::debug(str::format(m_debug_name, ": Early compile: ", reason));
  }

  const dakt::string& dumpPath = getShaderDumpPath();

  if (!dumpPath.empty()) {
    m_base_ir->dumpSource(dumpPath);
  }

  {
    const LowPriorityScope Low;
    convertShader();
  }

  // Destroy original converter, we no longer need it
  m_base_ir = nullptr;

  m_converted_ir.store(true);

  // Need to do this *after* marking the conversion as done since lowering to SPIR-V itself will
  // otherwise call into this method again
  if (!dumpPath.empty()) {
    dumpSpv(dumpPath);
  }
}

void SwvkIrShader::convertShader() {
  const dxbc_spv::util::LogContext Context(m_debug_name);

  ir::Builder                      builder;
  m_base_ir->convertShader(builder);

  if (m_info.options.flags.test(SwvkShaderCompileFlag::kDisableMsaa)) {
    ir::LowerIoPass(builder).demoteMultisampledSrv();
  }

  ir::legalizeIr(builder, makeCompileOptions(m_info.options));

  // Generate shader metadata based on the final code
  LowerBindingModelPass pass(builder, *m_base_ir, m_info);
  pass.run();

  m_ir_metadata = pass.getMetadata();
  m_layout      = pass.getLayout();
  m_layout.addSpecDataBuffer(SwvkShaderBinding(m_ir_metadata.stage, kSpecDataSet, 0U));

  serializeIr(builder);
}

void SwvkIrShader::serializeIr(const ir::Builder& builder) {
  const ir::Serializer Serializer(builder);

  dakt::vector<uint8t> data(Serializer.computeSerializedSize());

  if (!Serializer.serialize(data)) {
    throw SwvkError("Failed to serialize shader");
  }

  m_ir = dakt::move(data);
}

void SwvkIrShader::deserializeIr(ir::Builder& builder) const {
  if (!ir::Deserializer(m_ir).deserialize(builder)) {
    throw SwvkError("Failed to deserialize shader");
  }
}

void SwvkIrShader::lowerIo(ir::Builder& builder, const SwvkShaderLinkage* linkage) const {
  const bool      bPixel = m_ir_metadata.stage == VK_SHADER_STAGE_FRAGMENT_BIT;

  ir::LowerIoPass pass(builder);

  if (bPixel) {
    pass.resolveUnwrittenPsOutputs();
  }

  if (linkage != nullptr) {
    if (bPixel) {
      lowerPixelShaderIo(pass, m_ir_metadata, *linkage);
    }

    const bool bMatchSemantics =
      linkage->semanticIo && m_ir_metadata.flags.test(SwvkShaderFlag::kSemanticIo);

    if (!SwvkShaderIo::checkStageCompatibility(m_ir_metadata.stage,
                                               m_ir_metadata.inputs,
                                               linkage->prevStage,
                                               linkage->prevStageOutputs,
                                               bMatchSemantics)) {
      const ir::IoMap PrevStageOutputs = convertIoMap(linkage->prevStageOutputs);

      if (bMatchSemantics) {
        pass.resolveSemanticIo(PrevStageOutputs);
      }

      pass.resolveMismatchedIo(convertShaderStage(linkage->prevStage), PrevStageOutputs);
    }
  } else {
    pass.lowerSpecConstantsToCbv(kSpecDataSet, 0U);
  }

  if (bPixel
      && m_info.options.flags.test(SwvkShaderCompileFlag::kEnableSampleRateShading)
      && (linkage == nullptr || !linkage->sampleLocations)) {
    pass.enableSampleInterpolation();
  }
}

void SwvkIrShader::dumpSpv(const dakt::string& path) {
  dakt::ofstream file(str::toPath(str::format(path, "/", m_debug_name, ".spv")),
                      dakt::ios_base::trunc | dakt::ios_base::binary);
  dump(file);
}

DAKTLIB_END_NAMESPACE_SWVK
