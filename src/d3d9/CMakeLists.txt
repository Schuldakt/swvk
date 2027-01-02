# The Direct3D 9 frontend, ported from DXVK's d3d9 directory. Only ported files are listed; the
# other files in this directory are placeholders.

target_sources(
  Swtor-Vk
  PRIVATE
  FILE_SET swvk_d3d9_sources
    TYPE SOURCES
    FILES adapter.cxx annotation.cxx buffer.cxx common_buffer.cxx constant_buffer.cxx constant_copy.cxx
          constant_set.cxx cursor.cxx
          common_texture.cxx device.cxx device_bind.cxx device_draw.cxx device_fixed_function.cxx device_misc.cxx device_state.cxx device_swapchain.cxx device_texture.cxx fixed_function.cxx
          dlaa.cxx dlaa_camera.cxx dlaa_dump.cxx dlaa_frame.cxx dlaa_jitter.cxx dlaa_log.cxx dlaa_motion.cxx dlaa_objects.cxx dlaa_pass.cxx dlaa_preset.cxx dlaa_renderer.cxx dlaa_view.cxx
          format_helpers.cxx initializer.cxx input_layout.cxx surface.cxx texture.cxx volume.cxx
          fixed_function_state.cxx format.cxx
          interface.cxx known_pipelines.cxx monitor.cxx names.cxx options.cxx query.cxx shader.cxx shader_analysis.cxx
          shader_converter.cxx shader_lowering.cxx shader_validator.cxx
          spec_data.cxx state.cxx stateblock.cxx swapchain.cxx util.cxx vertex_declaration.cxx
          window.cxx
  PUBLIC
  FILE_SET swvk_d3d9_headers
    TYPE HEADERS
    BASE_DIRS include
    FILES
      include/d3d9/adapter.hxx
      include/d3d9/annotation.hxx
      include/d3d9/buffer.hxx
      include/d3d9/caps.hxx
      include/d3d9/common_buffer.hxx
      include/d3d9/common_texture.hxx
      include/d3d9/constant_buffer.hxx
      include/d3d9/constant_copy.hxx
      include/d3d9/constant_layout.hxx
      include/d3d9/constant_set.hxx
      include/d3d9/cursor.hxx
      include/d3d9/device.hxx
      include/d3d9/device_child.hxx
      include/d3d9/dlaa.hxx
      include/d3d9/dlaa_camera.hxx
      include/d3d9/dlaa_dump.hxx
      include/d3d9/dlaa_frame.hxx
      include/d3d9/dlaa_jitter.hxx
      include/d3d9/dlaa_log.hxx
      include/d3d9/dlaa_motion.hxx
      include/d3d9/dlaa_objects.hxx
      include/d3d9/dlaa_pass.hxx
      include/d3d9/dlaa_preset.hxx
      include/d3d9/dlaa_renderer.hxx
      include/d3d9/dlaa_view.hxx
      include/d3d9/fixed_function.hxx
      include/d3d9/fixed_function_state.hxx
      include/d3d9/format.hxx
      include/d3d9/format_helpers.hxx
      include/d3d9/include.hxx
      include/d3d9/initializer.hxx
      include/d3d9/input_layout.hxx
      include/d3d9/interface.hxx
      include/d3d9/known_pipelines.hxx
      include/d3d9/monitor.hxx
      include/d3d9/names.hxx
      include/d3d9/object_lookup.hxx
      include/d3d9/options.hxx
      include/d3d9/query.hxx
      include/d3d9/resource.hxx
      include/d3d9/shader.hxx
      include/d3d9/shader_analysis.hxx
      include/d3d9/shader_converter.hxx
      include/d3d9/shader_lowering.hxx
      include/d3d9/shader_resource_mapping.hxx
      include/d3d9/shader_validator.hxx
      include/d3d9/spec_data.hxx
      include/d3d9/state.hxx
      include/d3d9/stateblock.hxx
      include/d3d9/stencil_bits.hxx
      include/d3d9/subresource.hxx
      include/d3d9/surface.hxx
      include/d3d9/swapchain.hxx
      include/d3d9/texture.hxx
      include/d3d9/texture_object.hxx
      include/d3d9/timed_device.hxx
      include/d3d9/util.hxx
      include/d3d9/vertex_declaration.hxx
      include/d3d9/volume.hxx
      include/d3d9/window.hxx
  FILE_SET swvk_d3d9_shader_headers
    TYPE HEADERS
    BASE_DIRS shaders/generated
    FILES
      shaders/generated/d3d9/shaders/convert_a2w10v10u10_comp.hxx
      shaders/generated/d3d9/shaders/convert_l6v5u5_comp.hxx
      shaders/generated/d3d9/shaders/convert_nv12_comp.hxx
      shaders/generated/d3d9/shaders/convert_w11v11u10_comp.hxx
      shaders/generated/d3d9/shaders/convert_x8l8v8u8_comp.hxx
      shaders/generated/d3d9/shaders/convert_yuy2_uyvy_comp.hxx
      shaders/generated/d3d9/shaders/convert_yv12_comp.hxx
      shaders/generated/d3d9/shaders/dlaa_compose_comp.hxx
      shaders/generated/d3d9/shaders/dlaa_view_comp.hxx
      shaders/generated/d3d9/shaders/fixed_function_frag.hxx
      shaders/generated/d3d9/shaders/fixed_function_sample_frag.hxx
      shaders/generated/d3d9/shaders/fixed_function_vert.hxx)

# The interfaces in d3d9.h are declared with STDMETHOD, which the Windows SDK marks as never
# throwing unless told otherwise. The classes that implement them make no such promise.
target_compile_definitions(Swtor-Vk PUBLIC COM_STDMETHOD_CAN_THROW)

# The DLL that the game loads. Everything but the exported functions is in the library. It has to be
# called d3d9.dll, whatever prefix or postfix the build adds to others.
enable_language(RC)
add_library(d3d9 SHARED main.cxx d3d9.def version.rc)
target_link_libraries(d3d9 PRIVATE Swtor-Vk)
# A resource of the DLL, see known_pipelines.hxx
set_source_files_properties(
  version.rc PROPERTIES OBJECT_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/known_pipelines.txt"
                        INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}")
set_target_properties(d3d9 PROPERTIES PREFIX "" OUTPUT_NAME d3d9 DEBUG_POSTFIX "")
swvk_optimize(d3d9)
target_compile_options(
  d3d9
  PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-Wall -Wextra
          $<$<BOOL:${SWVK_WARNINGS_AS_ERRORS}>:-Werror>>)
