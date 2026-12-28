# Tests of the shader translator in src/dxbc-spirv, one executable per source file:
#
# swvk_add_test(dxbc_spirv_<name>_test <name>_test.cxx)

# swvk_add_test() adds the directory of the caller, which is not where <support/check.hxx> is
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/..)

swvk_add_test(dxbc_spirv_bit_test bit_test.cxx)
swvk_add_test(dxbc_spirv_builder_test builder_test.cxx)
swvk_add_test(dxbc_spirv_byte_reader_test byte_reader_test.cxx)
swvk_add_test(dxbc_spirv_disasm_test disasm_test.cxx)
swvk_add_test(dxbc_spirv_divergence_test divergence_test.cxx)
swvk_add_test(dxbc_spirv_dominance_test dominance_test.cxx)
swvk_add_test(dxbc_spirv_float16_test float16_test.cxx)
swvk_add_test(dxbc_spirv_ir_test ir_test.cxx)
swvk_add_test(dxbc_spirv_log_test log_test.cxx)
swvk_add_test(dxbc_spirv_serialize_test serialize_test.cxx)
swvk_add_test(dxbc_spirv_swizzle_test swizzle_test.cxx)
swvk_add_test(dxbc_spirv_utils_test utils_test.cxx)
swvk_add_test(dxbc_spirv_vle_test vle_test.cxx)
swvk_add_test(dxbc_spirv_sm3_condition_test sm3_condition_test.cxx)
swvk_add_test(dxbc_spirv_sm3_converter_test sm3_converter_test.cxx)
swvk_add_test(dxbc_spirv_sm3_disasm_test sm3_disasm_test.cxx)
swvk_add_test(dxbc_spirv_sm3_io_map_test sm3_io_map_test.cxx)
swvk_add_test(dxbc_spirv_sm3_parser_test sm3_parser_test.cxx)
swvk_add_test(dxbc_spirv_sm3_registers_test sm3_registers_test.cxx)
swvk_add_test(dxbc_spirv_sm3_resources_test sm3_resources_test.cxx)
swvk_add_test(dxbc_spirv_sm3_types_test sm3_types_test.cxx)
swvk_add_test(dxbc_spirv_pass_eval_test pass_eval_test.cxx)
swvk_add_test(dxbc_spirv_pass_arithmetic_test pass_arithmetic_test.cxx)
swvk_add_test(dxbc_spirv_pass_conditions_test pass_conditions_test.cxx)
swvk_add_test(dxbc_spirv_pass_cse_test pass_cse_test.cxx)

# Passes that legalizeIr runs up to the first removal of unused code
swvk_add_test(dxbc_spirv_pass_cfg_convert_test pass_cfg_convert_test.cxx)
swvk_add_test(dxbc_spirv_pass_cfg_cleanup_test pass_cfg_cleanup_test.cxx)
swvk_add_test(dxbc_spirv_pass_function_test pass_function_test.cxx)
swvk_add_test(dxbc_spirv_pass_ssa_test pass_ssa_test.cxx)
swvk_add_test(dxbc_spirv_pass_lower_min16_test pass_lower_min16_test.cxx)
swvk_add_test(dxbc_spirv_pass_scalarize_test pass_scalarize_test.cxx)
swvk_add_test(dxbc_spirv_pass_lower_consume_test pass_lower_consume_test.cxx)
swvk_add_test(dxbc_spirv_pass_scratch_test pass_scratch_test.cxx)
swvk_add_test(dxbc_spirv_pass_propagate_types_test pass_propagate_types_test.cxx)
swvk_add_test(dxbc_spirv_pass_propagate_resource_types_test pass_propagate_resource_types_test.cxx)
swvk_add_test(dxbc_spirv_pass_buffer_kind_test pass_buffer_kind_test.cxx)
swvk_add_test(dxbc_spirv_pass_remove_unused_test pass_remove_unused_test.cxx)

# Passes that make a shader fit its pipeline (lower_io), index arrays and add synchronization
swvk_add_test(dxbc_spirv_pass_buffer_indexing_test pass_buffer_indexing_test.cxx)
swvk_add_test(dxbc_spirv_pass_derivative_test pass_derivative_test.cxx)
swvk_add_test(dxbc_spirv_pass_descriptor_indexing_test pass_descriptor_indexing_test.cxx)
swvk_add_test(dxbc_spirv_pass_lower_io_test pass_lower_io_test.cxx)
swvk_add_test(dxbc_spirv_pass_sync_test pass_sync_test.cxx)

# SPIR-V back end
swvk_add_test(dxbc_spirv_spirv_arithmetic_test spirv_arithmetic_test.cxx)
swvk_add_test(dxbc_spirv_spirv_builder_test spirv_builder_test.cxx)
swvk_add_test(dxbc_spirv_spirv_control_flow_test spirv_control_flow_test.cxx)
swvk_add_test(dxbc_spirv_spirv_declare_test spirv_declare_test.cxx)
swvk_add_test(dxbc_spirv_spirv_image_test spirv_image_test.cxx)
swvk_add_test(dxbc_spirv_spirv_mapping_test spirv_mapping_test.cxx)
swvk_add_test(dxbc_spirv_spirv_memory_test spirv_memory_test.cxx)
swvk_add_test(dxbc_spirv_spirv_type_test spirv_type_test.cxx)

# legalizeIr, and the back end after it
swvk_add_test(dxbc_spirv_legalize_test legalize_test.cxx)

# Adds a test that translates the shaders of SWTOR, which are not part of the repository. It has the
# label "corpus", and counts as skipped when it exits with code 77 because they are not there.
#
# swvk_add_corpus_test(<name> <source>)
function(swvk_add_corpus_test name source)
  swvk_add_test(${name} ${source})
  target_compile_definitions(
    ${name} PRIVATE SWVK_SHADER_CORPUS_DIR="${PROJECT_SOURCE_DIR}/swtor_shader_dump")
  set_tests_properties(${name} PROPERTIES SKIP_RETURN_CODE 77 LABELS corpus
                                          RUN_SERIAL TRUE)
endfunction()

swvk_add_corpus_test(dxbc_spirv_swtor_condition_test swtor_condition_test.cxx)
swvk_add_corpus_test(dxbc_spirv_swtor_corpus_test swtor_corpus_test.cxx)
