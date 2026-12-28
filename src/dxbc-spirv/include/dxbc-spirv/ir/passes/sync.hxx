/// @file sync.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Fixes up the synchronization of resources and shared memory
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_PASSES_SYNC_HXX
#define SWVK_DXBC_SPIRV_IR_PASSES_SYNC_HXX

#include <core/config>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/ir.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Pass to optimize or fix up synchronization for resources, and for shared memory in
///        compute shaders
class SyncPass {
  public:
    struct Options {
        /// Whether to allow workgroup-coherent semantics. If false, memory barriers that affect
        /// storage resources are always global.
        bool allowWorkgroupCoherence = false;
        /// Whether to insert scoped locks for rasterizer-ordered resources, if there are any
        bool insertRovLocks          = true;
        /// Whether to insert barriers for potentially unsynchronized accesses to shared memory. May
        /// negatively impact performance.
        bool insertLdsBarriers       = false;
        /// Whether to insert barriers for potentially unsynchronized accesses to storage resources.
        /// May negatively impact performance.
        bool insertUavBarriers       = false;
    };

    explicit SyncPass(Builder& builder DAKTLIB_LIFETIMEBOUND, const Options& options);
    ~SyncPass()                                         = default;

    SyncPass(const SyncPass&)                           = delete;
    SyncPass(SyncPass&&)                                = delete;
    auto        operator=(const SyncPass&) -> SyncPass& = delete;
    auto        operator=(SyncPass&&) -> SyncPass&      = delete;

    void        run();

    static void runPass(Builder& builder, const Options& options);

  private:
    Builder*    m_builder;
    Options     m_options;

    SsaDef      m_entry_function;
    ShaderStage m_stage = ShaderStage::kNone;

    void        processAtomicsAndBarriers();
    /// @brief Replaces atomics that only load or only store
    /// @returns The next instruction to look at, which can be the same one
    auto               handleAtomic(Builder::Iterator op) -> Builder::Iterator;
    void               handleBarrier(const Op& op, Scope uavScope);

    void               insertRovLocks();
    void               insertBarriers();

    [[nodiscard]] auto hasSharedVariables() const -> bool;
    [[nodiscard]] auto hasRovResources() const -> bool;
    [[nodiscard]] auto getUavMemoryScope() const -> Scope;
};

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_PASSES_SYNC_HXX
