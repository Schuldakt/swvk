target_sources(
  Swtor-Vk
  PRIVATE
  FILE_SET swvk_spirv_sources
    TYPE SOURCES
    FILES code_buffer.cxx
  PUBLIC
  FILE_SET swvk_spirv_headers
    TYPE HEADERS
    BASE_DIRS include
    FILES include/spirv/code_buffer.hxx include/spirv/include.hxx
          include/spirv/instruction.hxx)
