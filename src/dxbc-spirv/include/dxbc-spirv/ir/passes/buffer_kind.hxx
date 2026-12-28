/// @file buffer_kind.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Converts between raw, structured and typed buffers
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_BUFFER_KIND_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_BUFFER_KIND_HXX

#include <core/config>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Pass to convert between raw or structured and typed buffers
///
/// This is necessary to ensure raw and structured alignment requirements, and to support sparse
/// feedback on raw and structured buffers in SPIR-V environments.
class ConvertBufferKindPass {
  public:
    struct Options {
        /// Demote all raw buffers to typed
        bool useTypedForRaw             = false;
        /// Demote all structured buffers to typed whose struct size is not a multiple of the given
        /// minimum alignment
        bool useTypedForStructured      = false;
        /// Demote buffers with sparse feedback loads to typed
        bool useTypedForSparseFeedback  = false;
        /// Use raw buffers for typed buffers used with 32-bit atomics. This works because client
        /// APIs require the buffer to use a 32-bit integer format.
        bool useRawForTypedAtomic       = false;
        /// Force R32 formats for typed UAVs that are read
        bool forceFormatForTypedUavRead = false;
        /// Minimum structure alignment for structured buffers. Any structured buffer with a struct
        /// size that is a multiple of the given alignment will be kept as a structured buffer
        /// regardless of the option.
        uint32t minStructureAlignment   = 0U;
    };

    ConvertBufferKindPass(Builder& builder DAKTLIB_LIFETIMEBOUND, const Options& options)
        : m_builder(&builder)
        , m_options(options) {}

    ~ConvertBufferKindPass()                                               = default;

    ConvertBufferKindPass(const ConvertBufferKindPass&)                    = delete;
    ConvertBufferKindPass(ConvertBufferKindPass&&)                         = delete;
    auto operator=(const ConvertBufferKindPass&) -> ConvertBufferKindPass& = delete;
    auto operator=(ConvertBufferKindPass&&) -> ConvertBufferKindPass&      = delete;

    /// @brief Runs the pass with the given options
    ///
    /// This expects that the resource type propagation pass has already run and raw buffers are
    /// typed.
    void run();

    /// @brief Initializes and runs the pass
    static void runPass(Builder& builder, const Options& options);

  private:
    Builder* m_builder = nullptr;
    Options  m_options;

    void     forceFormatForTypedUavLoad(SsaDef def);

    void     convertTypedToRaw(SsaDef def);
    void     convertTypedBufferLoadToRaw(SsaDef use);
    void     convertTypedBufferStoreToRaw(SsaDef use);

    void     convertRawStructuredToTyped(SsaDef def);
    void     convertRawStructuredBufferLoadToTyped(SsaDef use, const Type& resourceType);
    void     convertRawStructuredBufferStoreToTyped(SsaDef use, const Type& resourceType);
    void     convertRawStructuredBufferAtomicToTyped(SsaDef use, const Type& resourceType);
    void     convertRawStructuredBufferQueryToTyped(SsaDef use, const Type& resourceType);

    /// @brief Computes the dword index for an address into a raw or structured buffer
    /// @param ref Instruction to insert new ones before
    auto flattenAddress(Type type, SsaDef ref, SsaDef address) -> SsaDef;

    /// @brief Calls a function with every instruction that uses a descriptor of a resource
    template <typename Fn> void forEachResourceUse(SsaDef def, const Fn& fn) const;

    [[nodiscard]] auto          shouldConvertToTypedBuffer(SsaDef def) const -> bool;
    [[nodiscard]] auto          shouldConvertToRawBuffer(SsaDef def) const -> bool;
    [[nodiscard]] auto          resourceHasSparseFeedbackLoads(SsaDef def) const -> bool;

    [[nodiscard]] auto getConstantAddress(SsaDef address, uint32t component) const -> uint32t;

    /// @brief Reads a component of a vector
    /// @param ref Instruction to insert new ones before
    auto extractFromVector(SsaDef ref, SsaDef vector, uint32t component) -> SsaDef;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_BUFFER_KIND_HXX
