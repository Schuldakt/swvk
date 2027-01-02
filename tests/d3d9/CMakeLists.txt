# Tests of the Direct3D 9 frontend

# swvk_add_test() adds the directory it is called from. The support headers are one level up.
include_directories(${CMAKE_CURRENT_SOURCE_DIR}/..)

swvk_add_test(d3d9_buffer_test buffer_test.cxx)
swvk_add_test(d3d9_common_buffer_test common_buffer_test.cxx)
swvk_add_test(d3d9_common_texture_test common_texture_test.cxx)
swvk_add_test(d3d9_constant_buffer_test constant_buffer_test.cxx)
swvk_add_test(d3d9_constant_copy_test constant_copy_test.cxx)
swvk_add_test(d3d9_constant_layout_test constant_layout_test.cxx)
swvk_add_test(d3d9_cursor_test cursor_test.cxx)
swvk_add_test(d3d9_device_draw_test device_draw_test.cxx)
swvk_add_test(d3d9_device_misc_test device_misc_test.cxx)
swvk_add_test(d3d9_device_resolve_test device_resolve_test.cxx)
swvk_add_test(d3d9_device_state_test device_state_test.cxx)
swvk_add_test(d3d9_device_swapchain_test device_swapchain_test.cxx)
swvk_add_test(d3d9_device_texture_test device_texture_test.cxx)
swvk_add_test(d3d9_display_state_test display_state_test.cxx)
swvk_add_test(d3d9_dlaa_test dlaa_test.cxx)
swvk_add_test(d3d9_dlaa_active_test dlaa_active_test.cxx)
swvk_add_test(d3d9_dlaa_activity_test dlaa_activity_test.cxx)
swvk_add_test(d3d9_dlaa_camera_test dlaa_camera_test.cxx)
swvk_add_test(d3d9_dlaa_frame_test dlaa_frame_test.cxx)
swvk_add_test(d3d9_dlaa_jitter_test dlaa_jitter_test.cxx)
swvk_add_test(d3d9_dlaa_log_test dlaa_log_test.cxx)
swvk_add_test(d3d9_dlaa_preset_test dlaa_preset_test.cxx)
swvk_add_test(d3d9_dlaa_motion_test dlaa_motion_test.cxx)
swvk_add_test(d3d9_dlaa_objects_test dlaa_objects_test.cxx)
swvk_add_test(d3d9_dlaa_viewport_test dlaa_viewport_test.cxx)
swvk_add_test(d3d9_format_test format_test.cxx)
swvk_add_test(d3d9_input_layout_test input_layout_test.cxx)
swvk_add_test(d3d9_interface_test interface_test.cxx)
swvk_add_test(d3d9_monitor_test monitor_test.cxx)
swvk_add_test(d3d9_names_test names_test.cxx)
swvk_add_test(d3d9_options_test options_test.cxx)
swvk_add_test(d3d9_query_test query_test.cxx)
swvk_add_test(d3d9_resource_test resource_test.cxx)
swvk_add_test(d3d9_sample_count_test sample_count_test.cxx)
swvk_add_test(d3d9_state_test state_test.cxx)
swvk_add_test(d3d9_stateblock_test stateblock_test.cxx)
swvk_add_test(d3d9_stencil_bits_test stencil_bits_test.cxx)
swvk_add_test(d3d9_swapchain_test swapchain_test.cxx)
swvk_add_test(d3d9_texture_test texture_test.cxx)
swvk_add_test(d3d9_timed_device_test timed_device_test.cxx)
swvk_add_test(d3d9_util_test util_test.cxx)
swvk_add_test(d3d9_vertex_declaration_test vertex_declaration_test.cxx)
swvk_add_test(d3d9_window_test window_test.cxx)
swvk_add_test(d3d9_fixed_function_state_test fixed_function_state_test.cxx)
swvk_add_test(d3d9_spec_data_test spec_data_test.cxx)
swvk_add_test(d3d9_shader_analysis_test shader_analysis_test.cxx)
swvk_add_test(d3d9_shader_test shader_test.cxx)
swvk_add_test(d3d9_shader_object_test shader_object_test.cxx)
swvk_add_test(d3d9_shader_validator_test shader_validator_test.cxx)
swvk_add_test(d3d9_fixed_function_test fixed_function_test.cxx)
swvk_add_test(d3d9_adapter_test adapter_test.cxx)

# Reads the file of the DLL that was built
swvk_add_test(d3d9_dll_dialogs_test dll_dialogs_test.cxx)
add_dependencies(d3d9_dll_dialogs_test d3d9)
target_compile_definitions(d3d9_dll_dialogs_test
                           PRIVATE SWVK_TESTS_D3D9_DLL="$<TARGET_FILE:d3d9>")

swvk_add_test(d3d9_dll_imports_test dll_imports_test.cxx)
add_dependencies(d3d9_dll_imports_test d3d9)
target_compile_definitions(d3d9_dll_imports_test
                           PRIVATE SWVK_TESTS_D3D9_DLL="$<TARGET_FILE:d3d9>")

# The list of pipelines in the source folder, and in the DLL
swvk_add_test(d3d9_known_pipelines_test known_pipelines_test.cxx)
add_dependencies(d3d9_known_pipelines_test d3d9)
target_compile_definitions(
  d3d9_known_pipelines_test
  PRIVATE SWVK_D3D9_DLL="$<TARGET_FILE:d3d9>"
          SWVK_KNOWN_PIPELINES="${PROJECT_SOURCE_DIR}/src/d3d9/known_pipelines.txt")

# On the real driver
swvk_add_gpu_test(real_d3d9_adapter_test adapter_real_test.cxx)
swvk_add_gpu_test(real_d3d9_anisotropy_test anisotropy_real_test.cxx)
swvk_add_gpu_test(real_d3d9_buffer_test buffer_real_test.cxx)
swvk_add_gpu_test(real_d3d9_condition_test condition_real_test.cxx)
swvk_add_gpu_test(real_d3d9_dlaa_test dlaa_real_test.cxx)
# A part of it uses shaders of the game, see real_d3d9_shader_test
swvk_add_gpu_test(real_d3d9_dlaa_fxaa_test dlaa_fxaa_real_test.cxx)
target_compile_definitions(
  real_d3d9_dlaa_fxaa_test
  PRIVATE SWVK_SHADER_CORPUS_DIR="${PROJECT_SOURCE_DIR}/swtor_shader_dump")
swvk_add_gpu_test(real_d3d9_dlaa_jitter_test dlaa_jitter_real_test.cxx)
# The part with NVIDIA's runtime needs SWVK_TEST_NGX=1
swvk_add_gpu_test(real_d3d9_dlaa_join_test dlaa_join_real_test.cxx)
target_compile_definitions(real_d3d9_dlaa_join_test
                           PRIVATE SWVK_TESTS_NGX_DLL_DIR="${SWVK_NGX_DLL_DIR}")
# A part of it uses a shader of the game, see real_d3d9_shader_test
swvk_add_gpu_test(real_d3d9_dlaa_objects_test dlaa_objects_real_test.cxx)
target_compile_definitions(
  real_d3d9_dlaa_objects_test
  PRIVATE SWVK_SHADER_CORPUS_DIR="${PROJECT_SOURCE_DIR}/swtor_shader_dump")
swvk_add_gpu_test(real_d3d9_draw_test draw_real_test.cxx)
# With shaders of the game, see real_d3d9_shader_test
swvk_add_gpu_test(real_d3d9_draw_game_test draw_game_real_test.cxx)
target_compile_definitions(
  real_d3d9_draw_game_test
  PRIVATE SWVK_SHADER_CORPUS_DIR="${PROJECT_SOURCE_DIR}/swtor_shader_dump")
swvk_add_gpu_test(real_d3d9_interface_test interface_real_test.cxx)
# Loads the DLL that was built, by its path
swvk_add_gpu_test(real_d3d9_dll_test dll_real_test.cxx)
add_dependencies(real_d3d9_dll_test d3d9)
target_compile_definitions(
  real_d3d9_dll_test
  PRIVATE SWVK_TESTS_D3D9_DLL="$<TARGET_FILE:d3d9>"
          SWVK_TESTS_LOG_DIR="${CMAKE_CURRENT_BINARY_DIR}")
# Unloads the DLL, and ends processes that have used it
swvk_add_gpu_test(real_d3d9_dll_exit_test dll_exit_real_test.cxx)
add_dependencies(real_d3d9_dll_exit_test d3d9)
target_compile_definitions(
  real_d3d9_dll_exit_test
  PRIVATE SWVK_TESTS_D3D9_DLL="$<TARGET_FILE:d3d9>"
          SWVK_TESTS_NGX_DLL_DIR="${SWVK_NGX_DLL_DIR}"
          SWVK_TESTS_LOG_DIR="${CMAKE_CURRENT_BINARY_DIR}")
swvk_add_gpu_test(real_d3d9_resolve_test resolve_real_test.cxx)
swvk_add_gpu_test(real_d3d9_sample_count_test sample_count_real_test.cxx)
swvk_add_gpu_test(real_d3d9_session_test session_real_test.cxx)
swvk_add_gpu_test(real_d3d9_state_test state_real_test.cxx)
swvk_add_gpu_test(real_d3d9_swapchain_test swapchain_real_test.cxx)
swvk_add_gpu_test(real_d3d9_texture_test texture_real_test.cxx)
# With shaders of the game. Skipped if they are not there. The argument 1 takes all of them.
swvk_add_gpu_test(real_d3d9_shader_test d3d9_shader_real_test.cxx)
target_compile_definitions(
  real_d3d9_shader_test
  PRIVATE SWVK_SHADER_CORPUS_DIR="${PROJECT_SOURCE_DIR}/swtor_shader_dump")

# The shaders of the game. They are not part of the repository, and the test is skipped without
# them. The environment variable SWVK_SHADER_CORPUS names another folder.
swvk_add_test(d3d9_shader_corpus_test shader_corpus_test.cxx)
target_compile_definitions(
  d3d9_shader_corpus_test
  PRIVATE SWVK_TESTS_SHADER_CORPUS="${PROJECT_SOURCE_DIR}/swtor_shader_dump/shaders")
set_tests_properties(d3d9_shader_corpus_test PROPERTIES SKIP_RETURN_CODE 77)

# Replays the captured session of the game with the built d3d9.dll and compares pictures with those of
# Microsoft's. Skipped without the trace or without SWVK_APITRACE_BIN, the folder of d3dretrace.exe. It
# takes minutes, so it also has the label "corpus", which default runs leave out. "gpu" is for everything that
# needs the graphics card.
find_package(Python3 COMPONENTS Interpreter)
if(Python3_FOUND)
  add_test(NAME d3d9_trace_replay_test
           COMMAND Python3::Interpreter -I ${PROJECT_SOURCE_DIR}/tools/swtor/replay_trace.py --dll
                   $<TARGET_FILE:d3d9> --work ${CMAKE_CURRENT_BINARY_DIR}/trace_replay)
  set_tests_properties(d3d9_trace_replay_test PROPERTIES SKIP_RETURN_CODE 77 LABELS "corpus;trace;gpu"
                                                         RUN_SERIAL TRUE TIMEOUT 3600)
  swvk_no_dialogs(d3d9_trace_replay_test)
endif()
