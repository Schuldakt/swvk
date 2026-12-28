target_sources(
  Swtor-Vk
  PRIVATE
  FILE_SET com_sources
    TYPE SOURCES
    FILES com/guid.cxx com/private_data.cxx
  FILE_SET config_sources
    TYPE SOURCES
    FILES config/config.cxx
  FILE_SET log_sources
    TYPE SOURCES
    FILES log/log.cxx
  FILE_SET sha1_sources
    TYPE SOURCES
    FILES sha1/util.cxx
  FILE_SET sync_sources
    TYPE SOURCES
    FILES sync/scoped.cxx
  FILE_SET util_sources
    TYPE SOURCES
    FILES
      dialogs.cxx
      env.cxx
      file.cxx
      flush.cxx
      gdi.cxx
      luid.cxx
      matrix.cxx
      sleep.cxx
      string.cxx
      thread.cxx
  PUBLIC
  FILE_SET config_headers
    TYPE HEADERS
    BASE_DIRS config/include
    FILES config/include/config/config.hxx
  FILE_SET com_headers
    TYPE HEADERS
    BASE_DIRS com/include
    FILES com/include/com/guid.hxx com/include/com/include.hxx
          com/include/com/object.hxx com/include/com/pointer.hxx
          com/include/com/private_data.hxx
  FILE_SET log_headers
    TYPE HEADERS
    BASE_DIRS log/include
    FILES log/include/log/log.hxx
  FILE_SET sha1_headers
    TYPE HEADERS
    BASE_DIRS sha1/include
    FILES sha1/include/sha1/sha1.hxx sha1/include/sha1/util.hxx
  FILE_SET sync_headers
    TYPE HEADERS
    BASE_DIRS sync/include
    FILES sync/include/sync/scoped.hxx sync/include/sync/signal.hxx
          sync/include/sync/spinlock.hxx sync/include/sync/ticketlock.hxx
  FILE_SET rc_headers
    TYPE HEADERS
    BASE_DIRS rc/include
    FILES rc/include/rc/rc.hxx rc/include/rc/rc_ptr.hxx
  FILE_SET util_headers
    TYPE HEADERS
    BASE_DIRS include
    FILES
      include/util/bit.hxx
      include/util/dialogs.hxx
      include/util/env.hxx
      include/util/error.hxx
      include/util/file.hxx
      include/util/flush.hxx
      include/util/gdi.hxx
      include/util/lazy.hxx
      include/util/library.hxx
      include/util/lru.hxx
      include/util/luid.hxx
      include/util/math.hxx
      include/util/matrix.hxx
      include/util/ratio.hxx
      include/util/singleton.hxx
      include/util/sleep.hxx
      include/util/small_vector.hxx
      include/util/string.hxx
      include/util/thread.hxx
      include/util/time.hxx
      include/util/unmap.hxx
      include/util/vector.hxx
      include/util/version.hxx)

set_target_properties(Swtor-Vk PROPERTIES VERIFY_INTERFACE_HEADER_SETS ON)
