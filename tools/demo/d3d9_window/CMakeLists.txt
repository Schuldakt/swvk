# A window with an animated scene, drawn with the built d3d9.dll. See "Visible window demo" in
# docs/D3D9_HANDOFF.md. It is run by hand and is no test.

add_executable(swvk_d3d9_demo bitmap.cxx main.cxx mesh.cxx options.cxx scene.cxx shaders.cxx
                              texture.cxx window.cxx)

# Only for its headers, the matrix and the compile definitions. The demo does not link against any
# d3d9.dll; it loads the one that was built by its path.
target_link_libraries(swvk_d3d9_demo PRIVATE Swtor-Vk)
target_include_directories(swvk_d3d9_demo PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/..)
add_dependencies(swvk_d3d9_demo d3d9)
target_compile_definitions(swvk_d3d9_demo PRIVATE SWVK_DEMO_D3D9_DLL="$<TARGET_FILE:d3d9>")
target_compile_options(
  swvk_d3d9_demo PRIVATE -Wall -Wextra $<$<BOOL:${SWVK_WARNINGS_AS_ERRORS}>:-Werror>)
