target_sources(
  Swtor-Vk
  PRIVATE
  FILE_SET swvk_wsi_sources
    TYPE SOURCES
    FILES monitor.cxx platform.cxx window.cxx
  PUBLIC
  FILE_SET swvk_wsi_headers
    TYPE HEADERS
    BASE_DIRS include
    FILES include/wsi/monitor.hxx include/wsi/platform.hxx
          include/wsi/window.hxx)
