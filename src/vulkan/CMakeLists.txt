target_sources(
  Swtor-Vk
  PRIVATE
  FILE_SET swvk_vk_sources
    TYPE SOURCES
    FILES loader.cxx names.cxx
  PUBLIC
  FILE_SET swvk_vk_headers
    TYPE HEADERS
    BASE_DIRS include
    FILES include/vulkan/loader.hxx include/vulkan/names.hxx
          include/vulkan/util.hxx)
