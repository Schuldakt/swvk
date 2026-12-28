/// @file context_shaders.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Small shaders for tests that draw with a context, bound the way the frontend does
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TESTS_SUPPORT_CONTEXT_SHADERS_HXX
#define SWVK_TESTS_SUPPORT_CONTEXT_SHADERS_HXX

#include <core/config>
#include <core/flags>

#include <functional>
#include <map>
#include <string>
#include <string_view>
#include <utility>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <rc/rc_ptr.hxx>
#include <swtor-vk/device.hxx>
#include <swtor-vk/shader.hxx>
#include <swtor-vk/shader_builtin.hxx>
#include <swtor-vk/shader_ir.hxx>
#include <vulkan/loader.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

/// The shaders are built in the IR of the translator and go through the same class as those of the
/// frontend, so they have its push data blocks, sampler indices and specialization constants.
namespace test::draws {

namespace ir = dxbc_spv::ir;

/// @brief What the shaders of a pipeline do. All colors are added up.
enum class Feature : uint32t {
  // Vertex shader
  kVsConstants  = 1U << 0U, ///< Moves the position by a vector in a uniform buffer
  kVsPushData   = 1U << 1U, ///< Adds a color in the push data of the vertex shader
  kInstanced    = 1U << 2U, ///< Moves the position and adds a color, both attributes per instance
  kNoPosition   = 1U << 3U, ///< Writes no position, so nothing is rasterized
  // Pixel shader
  kPsConstants  = 1U << 4U,  ///< Adds the second color in a uniform buffer
  kPsPushData   = 1U << 5U,  ///< Adds a color in the push data of all stages
  kSpecConstant = 1U << 6U,  ///< Adds a specialization constant to red, in steps of 1/255
  kTexture      = 1U << 7U,  ///< Adds the texel at the position of the pixel
  kCompare      = 1U << 8U,  ///< Adds the result of a depth comparison to all components
  kCube         = 1U << 9U,  ///< Adds a texel of a cube map, with the color as the direction
  kVolume       = 1U << 10U, ///< Adds a texel of a volume texture, with the color as coordinates
  kArray        = 1U << 11U, ///< Adds the texel of the second layer of an array texture
  kMultisampled = 1U << 12U, ///< Adds the third sample of a multisampled texture
  kSecondTarget = 1U << 13U, ///< Writes the color with red and green swapped to another target
  kSampleRate   = 1U << 14U, ///< Runs once per sample, and adds the sample index in steps of 1/255
  kDualSource   = 1U << 15U, ///< Has a second blend source, which is the inverse color
  kSampleMask   = 1U << 16U, ///< Writes only the first sample
  kDepthOnly    = 1U << 17U, ///< There is no pixel shader
};

using Features                            = dakt::Flags<Feature>;

// Binding slots. Buffers and views have separate ones.
inline constexpr uint32t kVsConstantSlot  = 2U;
inline constexpr uint32t kPsConstantSlot  = 5U;
inline constexpr uint32t kTextureSlot     = 4U;
inline constexpr uint32t kCompareSlot     = 7U;
inline constexpr uint32t kCubeSlot        = 8U;
inline constexpr uint32t kVolumeSlot      = 9U;
inline constexpr uint32t kArraySlot       = 10U;
inline constexpr uint32t kMultisampleSlot = 11U;

/// Index of the specialization constant
inline constexpr uint32t kSpecConstantId  = 3U;

/// Vertex attributes
inline constexpr uint32t kPositionInput   = 0U;
inline constexpr uint32t kColorInput      = 1U;
inline constexpr uint32t kOffsetInput     = 2U;
inline constexpr uint32t kTintInput       = 3U;

/// Size of the textures that are read at the position of the pixel
inline constexpr VkExtent2D kTextureSize  = {.width = 32U, .height = 16U};
/// The reference value of depth comparisons
inline constexpr float kCompareReference  = 0.5F;
inline constexpr float kColorSteps        = 255.0F;

/// @brief Builds a shader when it is needed
class ShaderSource final : public SwvkIrShaderConverter {

  public:
    using BuildFn = dakt::function<void(ir::Builder&)>;

    ShaderSource(dakt::string name, BuildFn build)
        : m_name(dakt::move(name))
        , m_build(dakt::move(build)) {}

    void               convertShader(ir::Builder& builder) override { m_build(builder); }

    [[nodiscard]] auto determineResourceIndex(ir::ShaderStage /*stage*/,
                                              ir::ScalarType /*type*/,
                                              uint32t /*regSpace*/,
                                              uint32t regIndex) const -> uint32t override {
      return regIndex;
    }

    void               dumpSource(const dakt::string& /*path*/) const override {}

    [[nodiscard]] auto getDebugName() const -> dakt::string override { return m_name; }

  private:
    dakt::string m_name;
    BuildFn      m_build;
};

/// @brief Adds the instructions of the shaders of @ref Feature
class ShaderWriter {

  public:
    ShaderWriter(ir::Builder& builder, ir::ShaderStage stage)
        : m_builder(&builder)
        , m_stage(stage) {
      const ir::SsaDef Function = add(ir::Op::makeFunction(ir::Type()));
      add(ir::Op::makeReturn());
      add(ir::Op::makeFunctionEnd());

      m_entry_point = add(ir::Op::makeEntryPoint(Function, stage));
      add(ir::Op::makeSetFpMode(m_entry_point,
                                ir::ScalarType::kF32,
                                {},
                                ir::RoundMode::kNearestEven,
                                ir::DenormMode::kFlush));

      // The translator adds the blocks
      builder.setCursor(Function);
    }

    void writeVertexShader(Features features) {
      ir::SsaDef position = input(kPositionInput, "position");
      ir::SsaDef color    = input(kColorInput, "color");

      if (features.test(Feature::kVsConstants)) {
        position = sum(position, constant(kVsConstantSlot, 0U));
      }

      if (features.test(Feature::kVsPushData)) {
        color = sum(color, pushData(m_stage));
      }

      if (features.test(Feature::kInstanced)) {
        position = sum(position, input(kOffsetInput, "offset"));
        color    = sum(color, input(kTintInput, "tint"));
      }

      Shader::exportOutput(*m_builder, 0U, color, "color");

      if (!features.test(Feature::kNoPosition)) {
        Shader::exportBuiltIn(*m_builder, ir::BuiltIn::kPosition, position);
      }
    }

    void writePixelShader(Features features) {
      // The backend only knows about sample rate shading from the interpolation
      ir::SsaDef color = Shader::declareInput(
        *m_builder,
        m_color.getBaseType(0U),
        0U,
        "color",
        features.test(Feature::kSampleRate) ? ir::InterpolationModes(ir::InterpolationMode::kSample)
                                            : ir::InterpolationModes());

      if (features.test(Feature::kCube)) {
        color = sample(kCubeSlot, ir::ResourceKind::kImageCube, color, ir::SsaDef());
      } else if (features.test(Feature::kVolume)) {
        color = sample(kVolumeSlot, ir::ResourceKind::kImage3D, color, ir::SsaDef());
      }

      color = addTextures(features, color);

      if (features.test(Feature::kPsConstants)) {
        color = sum(color, constant(kPsConstantSlot, 1U));
      }

      if (features.test(Feature::kPsPushData)) {
        color = sum(color, pushData(ir::ShaderStageMask()));
      }

      if (features.test(Feature::kSpecConstant)) {
        const ir::SsaDef Declaration =
          add(ir::Op::makeDclSpecConstant(m_uint, m_entry_point, kSpecConstantId, 0U));
        color = sum(color, red(Declaration));
      }

      if (features.test(Feature::kSampleRate)) {
        color = sum(color,
                    red(Shader::declareBuiltInInput(
                      *m_builder, m_uint.getBaseType(0U), ir::BuiltIn::kSampleId)));
      }

      exportColors(features, color);
    }

  private:
    using Shader                         = SwvkBuiltInShader;

    static constexpr uint32t kComponents = 4U;

    ir::Builder*             m_builder;
    ir::Type                 m_float = ir::Type(ir::ScalarType::kF32);
    ir::Type                 m_uint  = ir::Type(ir::ScalarType::kU32);
    ir::Type                 m_color = ir::Type(ir::ScalarType::kF32, kComponents);
    ir::ShaderStage          m_stage;
    ir::SsaDef               m_entry_point;

    auto                     add(ir::Op op) -> ir::SsaDef { return m_builder->add(dakt::move(op)); }

    auto                     sum(ir::SsaDef a, ir::SsaDef b) -> ir::SsaDef {
      return add(ir::Op::makeFAdd(m_color, a, b));
    }

    [[nodiscard]] auto component(ir::SsaDef vector, uint32t index) const -> ir::SsaDef {
      return Shader::emitExtractVector(*m_builder, vector, index, 1U);
    }

    [[nodiscard]] auto input(uint32t location, dakt::string_view name) const -> ir::SsaDef {
      return Shader::declareInput(*m_builder, m_color.getBaseType(0U), location, name);
    }

    /// @returns A color that only has red, from a number of steps
    auto red(ir::SsaDef value) -> ir::SsaDef {
      const ir::SsaDef Zero   = m_builder->makeConstant(0.0F);
      const ir::SsaDef Number = add(ir::Op::makeConvertItoF(m_float, value));
      const ir::SsaDef Scaled =
        add(ir::Op::makeFDiv(m_float, Number, m_builder->makeConstant(kColorSteps)));
      return add(ir::Op::makeCompositeConstruct(m_color, Scaled, Zero, Zero, Zero));
    }

    /// @returns A vector in a uniform buffer
    auto constant(uint32t slot, uint32t index) -> ir::SsaDef {
      constexpr uint32t kAlignment = 16U;

      ir::Op            declaration =
        ir::Op::makeDclCbv(ir::Type(ir::ScalarType::kF32, kComponents).addArrayDimension(2U),
                           m_entry_point,
                           0U,
                           slot,
                           1U);
      declaration.setFlags(ir::OpFlag::kInBounds);

      const ir::SsaDef Descriptor = add(ir::Op::makeDescriptorLoad(
        ir::Type(ir::ScalarType::kCbv), add(dakt::move(declaration)), m_builder->makeConstant(0U)));

      ir::Op           load =
        ir::Op::makeBufferLoad(m_color, Descriptor, m_builder->makeConstant(index), kAlignment);
      load.setFlags(ir::OpFlag::kInBounds);
      return add(dakt::move(load));
    }

    /// @returns A color in the push data of the given stages, or of all stages if there are none
    auto pushData(ir::ShaderStageMask stages) -> ir::SsaDef {
      const ir::SsaDef Block = add(ir::Op::makeDclPushData(m_color, m_entry_point, 0U, stages));
      ir::Op           color(ir::OpCode::kCompositeConstruct, m_color);

      for (uint32t i = 0U; i < kComponents; i++) {
        color.addOperand(add(ir::Op::makePushDataLoad(m_float, Block, m_builder->makeConstant(i))));
      }

      return add(dakt::move(color));
    }

    auto declareTexture(uint32t slot, ir::ResourceKind kind) -> ir::SsaDef {
      const ir::SsaDef Declaration =
        add(ir::Op::makeDclSrv(m_float, m_entry_point, 0U, slot, 1U, kind));
      return add(ir::Op::makeDescriptorLoad(
        ir::Type(ir::ScalarType::kSrv), Declaration, m_builder->makeConstant(0U)));
    }

    /// @returns Position of the pixel, starting at 0
    [[nodiscard]] auto pixelPosition() const -> ir::SsaDef {
      return Shader::declareBuiltInInput(
        *m_builder, m_color.getBaseType(0U), ir::BuiltIn::kPosition);
    }

    /// @returns Normalized coordinates of the pixel
    auto pixelCoord() -> ir::SsaDef {
      const ir::SsaDef Position = pixelPosition();
      const auto       Scale    = [this, Position](uint32t index, uint32t size) -> ir::SsaDef {
        const ir::SsaDef Size = m_builder->makeConstant(static_cast<float>(size));
        return add(ir::Op::makeFDiv(m_float, component(Position, index), Size));
      };

      const ir::SsaDef X = Scale(0U, kTextureSize.width);
      const ir::SsaDef Y = Scale(1U, kTextureSize.height);
      return add(ir::Op::makeCompositeConstruct(ir::Type(ir::ScalarType::kF32, 2U), X, Y));
    }

    /// @brief Samples the first mip level
    /// @param slot Slot of the texture and of the sampler
    /// @param kind Type of the texture
    /// @param coord Coordinates, of which only as many are used as the texture has
    /// @param reference Value to compare with, if any
    auto sample(uint32t slot, ir::ResourceKind kind, ir::SsaDef coord, ir::SsaDef reference)
      -> ir::SsaDef {
      const ir::SsaDef Texture = declareTexture(slot, kind);
      const ir::SsaDef Sampler =
        add(ir::Op::makeDescriptorLoad(ir::Type(ir::ScalarType::kSampler),
                                       add(ir::Op::makeDclSampler(m_entry_point, 0U, slot, 1U)),
                                       m_builder->makeConstant(0U)));

      const uint32t Size = ir::resourceCoordComponentCount(kind);
      coord              = Shader::emitExtractVector(*m_builder, coord, 0U, Size);

      return add(ir::Op::makeImageSample(reference ? m_float : m_color,
                                         Texture,
                                         Sampler,
                                         ir::SsaDef(),
                                         coord,
                                         ir::SsaDef(),
                                         m_builder->makeConstant(0.0F),
                                         ir::SsaDef(),
                                         ir::SsaDef(),
                                         ir::SsaDef(),
                                         ir::SsaDef(),
                                         reference));
    }

    /// @brief Loads the texel at the position of the pixel
    auto load(uint32t slot, ir::ResourceKind kind) -> ir::SsaDef {
      const ir::SsaDef Texture = declareTexture(slot, kind);
      const bool       bMulti  = ir::resourceIsMultisampled(kind);

      return add(ir::Op::makeImageLoad(m_color,
                                       Texture,
                                       bMulti ? ir::SsaDef() : m_builder->makeConstant(0U),
                                       bMulti ? ir::SsaDef() : m_builder->makeConstant(1U),
                                       integerPosition(),
                                       bMulti ? m_builder->makeConstant(2U) : ir::SsaDef(),
                                       ir::SsaDef()));
    }

    auto integerPosition() -> ir::SsaDef {
      const ir::Type Coord(ir::ScalarType::kU32, 2U);
      return add(ir::Op::makeConvertFtoI(
        Coord, Shader::emitExtractVector(*m_builder, pixelPosition(), 0U, 2U)));
    }

    auto addTextures(Features features, ir::SsaDef color) -> ir::SsaDef {
      if (features.test(Feature::kTexture)) {
        color =
          sum(color, sample(kTextureSlot, ir::ResourceKind::kImage2D, pixelCoord(), ir::SsaDef()));
      }

      if (features.test(Feature::kCompare)) {
        const ir::SsaDef Result = sample(kCompareSlot,
                                         ir::ResourceKind::kImage2D,
                                         pixelCoord(),
                                         m_builder->makeConstant(kCompareReference));
        color =
          sum(color, Shader::emitReplicateScalar(*m_builder, m_color.getBaseType(0U), Result));
      }

      if (features.test(Feature::kArray)) {
        color = sum(color, load(kArraySlot, ir::ResourceKind::kImage2DArray));
      }

      if (features.test(Feature::kMultisampled)) {
        color = sum(color, load(kMultisampleSlot, ir::ResourceKind::kImage2DMS));
      }

      return color;
    }

    void exportColors(Features features, ir::SsaDef color) {
      Shader::exportOutput(*m_builder, 0U, color, "color");

      if (features.test(Feature::kSecondTarget)) {
        const ir::SsaDef Swapped = add(ir::Op::makeCompositeConstruct(m_color,
                                                                      component(color, 1U),
                                                                      component(color, 0U),
                                                                      component(color, 2U),
                                                                      component(color, 3U)));
        Shader::exportOutput(*m_builder, 1U, Swapped, "swapped");
      }

      if (features.test(Feature::kDualSource)) {
        const ir::SsaDef One = Shader::emitReplicateScalar(
          *m_builder, m_color.getBaseType(0U), m_builder->makeConstant(1.0F));
        Shader::exportOutput(*m_builder, 1U, add(ir::Op::makeFSub(m_color, One, color)), "inverse");
      }

      if (features.test(Feature::kSampleMask)) {
        Shader::exportBuiltIn(*m_builder, ir::BuiltIn::kSampleMask, add(ir::Op::makeConstant(1U)));
      }
    }
};

/// @brief The shaders of a pipeline
struct Program {
    Rc<SwvkShader> vs;
    Rc<SwvkShader> fs;
};

/// @brief Creates shaders for combinations of features, each one once
class Programs {

  public:
    explicit Programs(Rc<SwvkDevice> device)
        : m_device(dakt::move(device)) {}

    [[nodiscard]] auto get(Features features) -> const Program& {
      const auto [Entry, New] = m_programs.try_emplace(features.raw());

      if (New) {
        Entry->second = {
         .vs = getShader(features & kVertexFeatures, ir::ShaderStage::kVertex),
         .fs = features.test(Feature::kDepthOnly)
                 ? nullptr
                 : getShader(features & kPixelFeatures, ir::ShaderStage::kPixel),
        };
      }

      return Entry->second;
    }

  private:
    static constexpr Features kVertexFeatures = Features(
      Feature::kVsConstants, Feature::kVsPushData, Feature::kInstanced, Feature::kNoPosition);
    static constexpr Features   kPixelFeatures = Features(Feature::kPsConstants,
                                                          Feature::kPsPushData,
                                                          Feature::kSpecConstant,
                                                          Feature::kTexture,
                                                          Feature::kCompare,
                                                          Feature::kCube,
                                                          Feature::kVolume,
                                                          Feature::kArray,
                                                          Feature::kMultisampled,
                                                          Feature::kSecondTarget,
                                                          Feature::kSampleRate,
                                                          Feature::kDualSource,
                                                          Feature::kSampleMask);

    Rc<SwvkDevice>              m_device;
    dakt::map<uint32t, Program> m_programs;
    /// By stage and features
    dakt::map<dakt::pair<ir::ShaderStage, uint32t>, Rc<SwvkShader>> m_shaders;

    [[nodiscard]] auto getShader(Features features, ir::ShaderStage stage) -> Rc<SwvkShader> {
      Rc<SwvkShader>& shader = m_shaders[{stage, features.raw()}];

      if (shader == nullptr) {
        const bool             bVertex = stage == ir::ShaderStage::kVertex;

        SwvkIrShaderCreateInfo info;
        info.options = m_device->getShaderCompileOptions();

        shader       = makeRc<SwvkIrShader>(
          info,
          makeRc<ShaderSource>((bVertex ? "test_vs_" : "test_ps_")
                                 + dakt::to_string(features.raw()),
                               [features, stage, bVertex](ir::Builder& builder) -> void {
                                 ShaderWriter writer(builder, stage);

                                 if (bVertex) {
                                   writer.writeVertexShader(features);
                                 } else {
                                   writer.writePixelShader(features);
                                 }
                               }));

        // As the frontend does when a shader is created
        m_device->registerShader(shader);
      }

      return shader;
    }
};

} // namespace test::draws

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_TESTS_SUPPORT_CONTEXT_SHADERS_HXX
