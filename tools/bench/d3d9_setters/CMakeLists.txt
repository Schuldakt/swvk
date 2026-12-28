# Measures the calls of the Direct3D 9 device that take an object of the application. See "Objects from
# interface pointers" in docs/D3D9_HANDOFF.md. It is built and run by hand and is no test:
#
# cmake --build <release folder> --target swvk_bench_d3d9_setters

add_executable(swvk_bench_d3d9_setters EXCLUDE_FROM_ALL main.cxx)
target_link_libraries(swvk_bench_d3d9_setters PRIVATE Swtor-Vk)
# For the fake driver and the set-up of the device
target_include_directories(swvk_bench_d3d9_setters PRIVATE ${PROJECT_SOURCE_DIR}/tests)
target_compile_options(
  swvk_bench_d3d9_setters
  PRIVATE -Wall -Wextra $<$<BOOL:${SWVK_WARNINGS_AS_ERRORS}>:-Werror>)
