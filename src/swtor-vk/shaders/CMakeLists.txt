# The built-in shaders of the backend and the HUD, as SPIR-V in checked-in headers. They are
# written by tools/port/shaders/gen_shaders.py; the GLSL sources are not part of the build. See
# cmake/SwvkShaders.cmake for the targets that regenerate and check them.
target_sources(
  Swtor-Vk
  PUBLIC
  FILE_SET swvk_shader_headers
    TYPE HEADERS
    BASE_DIRS generated ../hud/shaders/generated
    FILES
      generated/swtor-vk/shaders/cursor_frag.hxx
      generated/swtor-vk/shaders/cursor_vert.hxx
      generated/swtor-vk/shaders/dummy_frag.hxx
      generated/swtor-vk/shaders/mipgen_comp.hxx
      generated/swtor-vk/shaders/motion_vectors_comp.hxx
      generated/swtor-vk/shaders/object_motion_frag.hxx
      generated/swtor-vk/shaders/object_motion_vert.hxx
      generated/swtor-vk/shaders/present_blit_frag.hxx
      generated/swtor-vk/shaders/present_frag.hxx
      generated/swtor-vk/shaders/present_ms_blit_frag.hxx
      generated/swtor-vk/shaders/present_ms_frag.hxx
      generated/swtor-vk/shaders/present_vert.hxx
      ../hud/shaders/generated/hud/shaders/chunk_background_frag.hxx
      ../hud/shaders/generated/hud/shaders/chunk_background_vert.hxx
      ../hud/shaders/generated/hud/shaders/chunk_visualize_frag.hxx
      ../hud/shaders/generated/hud/shaders/chunk_visualize_vert.hxx
      ../hud/shaders/generated/hud/shaders/graph_frag.hxx
      ../hud/shaders/generated/hud/shaders/graph_vert.hxx
      ../hud/shaders/generated/hud/shaders/text_frag.hxx
      ../hud/shaders/generated/hud/shaders/text_vert.hxx
      ../hud/shaders/generated/hud/shaders/time_eval_comp.hxx)
