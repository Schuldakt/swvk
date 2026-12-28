# The shader translator, ported from DXVK's dxbc-spirv subproject: the intermediate
# representation and its passes, the Shader Model 3 front end and the SPIR-V back end. Only
# ported files are listed.
#
# Headers are included as <dxbc-spirv/ir/ir.hxx>.
target_sources(
  Swtor-Vk
  PRIVATE
  FILE_SET swvk_dxbc_spirv_sources
    TYPE SOURCES
    FILES ir/builder.cxx ir/disasm.cxx ir/divergence.cxx ir/dominance.cxx ir/ir.cxx ir/serialize.cxx ir/utils.cxx util/log.cxx util/swizzle.cxx
  PUBLIC
  FILE_SET swvk_dxbc_spirv_headers
    TYPE HEADERS
    BASE_DIRS include
    FILES include/dxbc-spirv/ir/builder.hxx include/dxbc-spirv/ir/container.hxx include/dxbc-spirv/ir/disasm.hxx include/dxbc-spirv/ir/divergence.hxx include/dxbc-spirv/ir/dominance.hxx include/dxbc-spirv/ir/ir.hxx include/dxbc-spirv/ir/serialize.hxx include/dxbc-spirv/ir/utils.hxx include/dxbc-spirv/util/bit.hxx include/dxbc-spirv/util/byte_reader.hxx
          include/dxbc-spirv/util/flags.hxx include/dxbc-spirv/util/float16.hxx
          include/dxbc-spirv/util/hash.hxx include/dxbc-spirv/util/log.hxx
          include/dxbc-spirv/util/swizzle.hxx include/dxbc-spirv/util/vle.hxx)

# Passes that legalizeIr runs up to the first removal of unused code
target_sources(
  Swtor-Vk
  PRIVATE
  FILE_SET swvk_dxbc_spirv_passes_a_sources
    TYPE SOURCES
    FILES ir/passes/buffer_kind.cxx ir/passes/cfg_cleanup.cxx ir/passes/cfg_convert.cxx ir/passes/function.cxx ir/passes/lower_consume.cxx ir/passes/lower_min16.cxx ir/passes/propagate_resource_types.cxx ir/passes/propagate_types.cxx ir/passes/remove_unused.cxx ir/passes/scalarize.cxx ir/passes/scratch.cxx ir/passes/ssa.cxx
  PUBLIC
  FILE_SET swvk_dxbc_spirv_passes_a_headers
    TYPE HEADERS
    BASE_DIRS include
    FILES include/dxbc-spirv/ir/passes/buffer_kind.hxx
          include/dxbc-spirv/ir/passes/cfg_cleanup.hxx
          include/dxbc-spirv/ir/passes/cfg_convert.hxx
          include/dxbc-spirv/ir/passes/function.hxx
          include/dxbc-spirv/ir/passes/lower_consume.hxx
          include/dxbc-spirv/ir/passes/lower_min16.hxx
          include/dxbc-spirv/ir/passes/propagate_resource_types.hxx
          include/dxbc-spirv/ir/passes/propagate_types.hxx
          include/dxbc-spirv/ir/passes/remove_unused.hxx
          include/dxbc-spirv/ir/passes/scalarize.hxx
          include/dxbc-spirv/ir/passes/scratch.hxx
          include/dxbc-spirv/ir/passes/ssa.hxx)

# Direct3D 9 shader front end
target_sources(
  Swtor-Vk
  PRIVATE
  FILE_SET swvk_dxbc_spirv_sm3_sources
    TYPE SOURCES
    FILES sm3/context.cxx sm3/converter.cxx sm3/converter_arithmetic.cxx sm3/converter_control_flow.cxx sm3/converter_output.cxx sm3/converter_texture.cxx sm3/disasm.cxx sm3/io_map.cxx sm3/parser.cxx sm3/registers.cxx sm3/resources.cxx sm3/types.cxx
  PUBLIC
  FILE_SET swvk_dxbc_spirv_sm3_headers
    TYPE HEADERS
    BASE_DIRS include
    FILES include/dxbc-spirv/sm3/context.hxx include/dxbc-spirv/sm3/control_flow.hxx include/dxbc-spirv/sm3/converter.hxx include/dxbc-spirv/sm3/disasm.hxx include/dxbc-spirv/sm3/io_map.hxx include/dxbc-spirv/sm3/parser.hxx include/dxbc-spirv/sm3/registers.hxx include/dxbc-spirv/sm3/resources.hxx include/dxbc-spirv/sm3/types.hxx)

# Passes that legalizeIr runs in a loop until nothing changes
target_sources(
  Swtor-Vk
  PRIVATE
  FILE_SET swvk_dxbc_spirv_passes_b_sources
    TYPE SOURCES
    FILES ir/passes/arithmetic.cxx
          ir/passes/arithmetic_context.cxx
          ir/passes/arithmetic_fold.cxx
          ir/passes/arithmetic_functions.cxx
          ir/passes/arithmetic_identity.cxx
          ir/passes/arithmetic_identity_bool.cxx
          ir/passes/arithmetic_identity_select.cxx
          ir/passes/arithmetic_lowering.cxx
          ir/passes/arithmetic_normalize.cxx
          ir/passes/arithmetic_select.cxx
          ir/passes/conditions.cxx
          ir/passes/cse.cxx
          ir/passes/eval.cxx
  PUBLIC
  FILE_SET swvk_dxbc_spirv_passes_b_headers
    TYPE HEADERS
    BASE_DIRS include
    FILES include/dxbc-spirv/ir/passes/arithmetic.hxx
          include/dxbc-spirv/ir/passes/arithmetic_context.hxx
          include/dxbc-spirv/ir/passes/arithmetic_lowering.hxx
          include/dxbc-spirv/ir/passes/conditions.hxx
          include/dxbc-spirv/ir/passes/cse.hxx
          include/dxbc-spirv/ir/passes/eval.hxx)

# SPIR-V back end
target_sources(
  Swtor-Vk
  PRIVATE
  FILE_SET swvk_dxbc_spirv_spirv_sources
    TYPE SOURCES
    FILES spirv/builder.cxx spirv/builder_arithmetic.cxx spirv/builder_control_flow.cxx spirv/builder_declare.cxx spirv/builder_image.cxx spirv/builder_memory.cxx spirv/builder_type.cxx spirv/mapping.cxx
  PUBLIC
  FILE_SET swvk_dxbc_spirv_spirv_headers
    TYPE HEADERS
    BASE_DIRS include
    FILES include/dxbc-spirv/spirv/builder.hxx include/dxbc-spirv/spirv/mapping.hxx include/dxbc-spirv/spirv/types.hxx)

# Passes that make a shader fit its pipeline (lower_io), index arrays and add synchronization
target_sources(
  Swtor-Vk
  PRIVATE
  FILE_SET swvk_dxbc_spirv_passes_c_sources
    TYPE SOURCES
    FILES ir/passes/buffer_indexing.cxx ir/passes/derivative.cxx ir/passes/descriptor_indexing.cxx ir/passes/lower_io.cxx ir/passes/sync.cxx
  PUBLIC
  FILE_SET swvk_dxbc_spirv_passes_c_headers
    TYPE HEADERS
    BASE_DIRS include
    FILES include/dxbc-spirv/ir/passes/buffer_indexing.hxx
          include/dxbc-spirv/ir/passes/derivative.hxx
          include/dxbc-spirv/ir/passes/descriptor_indexing.hxx
          include/dxbc-spirv/ir/passes/lower_io.hxx
          include/dxbc-spirv/ir/passes/sync.hxx)

# legalizeIr, which runs the passes
target_sources(
  Swtor-Vk
  PRIVATE
  FILE_SET swvk_dxbc_spirv_legalize_sources
    TYPE SOURCES
    FILES ir/legalize.cxx
  PUBLIC
  FILE_SET swvk_dxbc_spirv_legalize_headers
    TYPE HEADERS
    BASE_DIRS include
    FILES include/dxbc-spirv/ir/legalize.hxx)
