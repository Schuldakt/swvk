/// @file legalize.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Runs all passes that turn the output of a front end into input for the SPIR-V back end
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_DXBC_SPIRV_IR_LEGALIZE_HXX
#define SWVK_DXBC_SPIRV_IR_LEGALIZE_HXX

#include <core/config>

#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/passes/arithmetic.hxx>
#include <dxbc-spirv/ir/passes/buffer_indexing.hxx>
#include <dxbc-spirv/ir/passes/buffer_kind.hxx>
#include <dxbc-spirv/ir/passes/cse.hxx>
#include <dxbc-spirv/ir/passes/derivative.hxx>
#include <dxbc-spirv/ir/passes/descriptor_indexing.hxx>
#include <dxbc-spirv/ir/passes/lower_min16.hxx>
#include <dxbc-spirv/ir/passes/propagate_resource_types.hxx>
#include <dxbc-spirv/ir/passes/scalarize.hxx>
#include <dxbc-spirv/ir/passes/scratch.hxx>
#include <dxbc-spirv/ir/passes/sync.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

namespace dxbc_spv::ir {

/// @brief Compilation and lowering options
struct CompileOptions {
    /// Clean-up of scratch arrays
    CleanupScratchPass::Options scratchOptions;
    /// Lowering of certain instructions, and some basic code transforms
    ArithmeticPass::Options arithmeticOptions;
    /// Whether minimum precision integer or float types become native 16-bit types or 32-bit types
    LowerMin16Pass::Options min16Options;
    /// Propagation of resource types. Affects the final layout of raw and structured buffers,
    /// constant buffers, LDS variables, scratch variables, and the immediate constant buffer.
    PropagateResourceTypesPass::Options resourceOptions;
    /// When to use typed buffers, and when raw and structured buffers
    ConvertBufferKindPass::Options bufferOptions;
    /// Whether to scalarize everything or to keep vectors of two components for 16-bit code
    ScalarizePass::Options scalarizeOptions;
    /// Synchronization
    SyncPass::Options syncOptions;
    /// Movement of derivatives
    DerivativePass::Options derivativeOptions;
    /// Elimination of common subexpressions
    CsePass::Options cseOptions;
    /// Descriptor indexing
    DescriptorIndexingPass::Options descriptorIndexing;
    /// Buffer indexing
    BufferIndexingPass::Options bufferIndexing;
};

/// @brief Runs all required lowering passes on a shader
void legalizeIr(Builder& builder, const CompileOptions& options);

} // namespace dxbc_spv::ir

DAKTLIB_END_NAMESPACE_SWVK

#endif // SWVK_DXBC_SPIRV_IR_LEGALIZE_HXX
