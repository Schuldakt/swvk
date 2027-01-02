# The rendering backend, ported from DXVK's dxvk directory. Only ported files are listed; the
# other files in this directory are placeholders.
target_sources(
  Swtor-Vk
  PRIVATE
  FILE_SET swvk_core_sources
    TYPE SOURCES
    FILES access.cxx adapter.cxx allocator.cxx barrier.cxx buffer.cxx cmdlist.cxx compute.cxx constant_state.cxx context.cxx context_blit.cxx context_clear.cxx context_copy_buffer.cxx context_copy_image.cxx context_draw.cxx context_motion.cxx context_pipeline.cxx context_renderpass.cxx context_resolve.cxx context_resources.cxx context_storage.cxx cs.cxx descriptor_heap.cxx descriptor_info.cxx descriptor_pool.cxx descriptor_worker.cxx device.cxx
          device_filter.cxx device_info.cxx
          driver_cache.cxx
          fence.cxx
          format.cxx frame_diagnostics.cxx frame_log.cxx framebuffer.cxx gpu_event.cxx gpu_query.cxx graphics.cxx hang.cxx image.cxx implicit_resolve.cxx instance.cxx library_queue.cxx memory.cxx memory_report.cxx motion_vectors.cxx ngx.cxx ngx_library.cxx options.cxx pipelayout.cxx pipeline_database.cxx pipemanager.cxx presenter.cxx queue.cxx sampler.cxx shader.cxx shader_io.cxx shader_key.cxx shader_spirv.cxx signal.cxx staging.cxx stall_sampler.cxx unbound.cxx util.cxx
          swapchain_blitter.cxx
          hud/hud.cxx hud/hud_font.cxx hud/hud_frame_time.cxx hud/hud_item.cxx hud/hud_memory_details.cxx hud/hud_renderer.cxx
  # Only for the sources in this directory
  FILE_SET swvk_core_private_headers
    TYPE HEADERS
    BASE_DIRS internal
    FILES internal/swtor-vk/cache_file.hxx internal/swtor-vk/context_helpers.hxx
  PUBLIC
  FILE_SET swvk_core_headers
    TYPE HEADERS
    BASE_DIRS include hud/include
    FILES
      hud/include/hud/hud.hxx
      hud/include/hud/hud_font.hxx
      hud/include/hud/hud_frame_time.hxx
      hud/include/hud/hud_item.hxx
      hud/include/hud/hud_memory_details.hxx
      hud/include/hud/hud_renderer.hxx
      include/swtor-vk/access.hxx
      include/swtor-vk/adapter.hxx
            include/swtor-vk/allocator.hxx
      include/swtor-vk/barrier.hxx
      include/swtor-vk/bind_mask.hxx
      include/swtor-vk/buffer.hxx
            include/swtor-vk/descriptor.hxx
      include/swtor-vk/cmdlist.hxx
      include/swtor-vk/compute.hxx
      include/swtor-vk/constant_state.hxx
      include/swtor-vk/context.hxx
      include/swtor-vk/context_state.hxx
      include/swtor-vk/cs.hxx
      include/swtor-vk/descriptor_heap.hxx
      include/swtor-vk/descriptor_info.hxx
      include/swtor-vk/descriptor_pool.hxx
      include/swtor-vk/descriptor_worker.hxx
      include/swtor-vk/device.hxx
      include/swtor-vk/device_filter.hxx
      include/swtor-vk/device_info.hxx
      include/swtor-vk/driver_cache.hxx
      include/swtor-vk/fence.hxx
      include/swtor-vk/format.hxx
      include/swtor-vk/frame_calls.hxx
      include/swtor-vk/frame_diagnostics.hxx
      include/swtor-vk/frame_log.hxx
      include/swtor-vk/framebuffer.hxx
      include/swtor-vk/gpu_event.hxx
      include/swtor-vk/gpu_query.hxx
      include/swtor-vk/graphics.hxx
      include/swtor-vk/graphics_state.hxx
      include/swtor-vk/hang.hxx
      include/swtor-vk/hash.hxx
      include/swtor-vk/image.hxx
      include/swtor-vk/implicit_resolve.hxx
      include/swtor-vk/instance.hxx
      include/swtor-vk/library_queue.hxx
            include/swtor-vk/limits.hxx
      include/swtor-vk/memory.hxx
      include/swtor-vk/memory_report.hxx
      include/swtor-vk/motion_vectors.hxx
      include/swtor-vk/ngx.hxx
      include/swtor-vk/ngx_api.hxx
      include/swtor-vk/ngx_library.hxx
      include/swtor-vk/object_motion.hxx
      include/swtor-vk/objects.hxx
            include/swtor-vk/options.hxx
      include/swtor-vk/paged_resource.hxx
      include/swtor-vk/pipelayout.hxx
      include/swtor-vk/pipeline_database.hxx
      include/swtor-vk/pipeline_store.hxx
      include/swtor-vk/pipemanager.hxx
      include/swtor-vk/presenter.hxx
      include/swtor-vk/queue.hxx
      include/swtor-vk/recycler.hxx
      include/swtor-vk/renderpass.hxx
      include/swtor-vk/sampler.hxx
      include/swtor-vk/shader.hxx
      include/swtor-vk/shader_io.hxx
      include/swtor-vk/shader_key.hxx
      include/swtor-vk/shader_spirv.hxx
      include/swtor-vk/signal.hxx
      include/swtor-vk/staging.hxx
      include/swtor-vk/stall_sampler.hxx
      include/swtor-vk/stats.hxx
      include/swtor-vk/swapchain_blitter.hxx
      include/swtor-vk/unbound.hxx
      include/swtor-vk/util.hxx)

# Built on the shader translator
target_sources(
  Swtor-Vk
  PRIVATE
  FILE_SET swvk_core_builtin_sources
    TYPE SOURCES
    FILES meta_blit.cxx meta_clear.cxx meta_copy.cxx meta_mipgen.cxx meta_motion.cxx meta_resolve.cxx pipeline_store.cxx shader_builtin.cxx shader_cache.cxx shader_ir.cxx
  PUBLIC
  FILE_SET swvk_core_builtin_headers
    TYPE HEADERS
    BASE_DIRS include
    FILES include/swtor-vk/meta_blit.hxx include/swtor-vk/meta_clear.hxx include/swtor-vk/meta_copy.hxx include/swtor-vk/meta_mipgen.hxx include/swtor-vk/meta_motion.hxx include/swtor-vk/meta_resolve.hxx include/swtor-vk/shader_builtin.hxx include/swtor-vk/shader_cache.hxx include/swtor-vk/shader_ir.hxx)

# DLAA. The first file is the only one that knows NVIDIA's SDK, the other one stands in for it.
if(SWVK_HAVE_NGX)
  target_sources(Swtor-Vk PRIVATE FILE_SET swvk_core_ngx_sources TYPE SOURCES FILES ngx_api.cxx)
  target_link_libraries(Swtor-Vk PRIVATE swvk-ngx)
else()
  target_sources(Swtor-Vk PRIVATE FILE_SET swvk_core_ngx_sources TYPE SOURCES
                                                                 FILES ngx_api_none.cxx)
endif()

add_subdirectory(shaders)

# The version the instance writes to the log
target_compile_definitions(Swtor-Vk PRIVATE SWVK_VERSION="${PROJECT_VERSION}")
