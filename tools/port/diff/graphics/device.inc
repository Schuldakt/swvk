// The stub device of both halves: only what the sources under test use. N(x) is the type x of this
// half. Included inside the namespace of each half.
struct StubHints { bool preferDescriptorByteOffsets; };
struct StubInfo { struct { VkPhysicalDeviceProperties properties; } core; VkPhysicalDeviceConservativeRasterizationPropertiesEXT extConservativeRasterization; };
struct StubSet { VkDescriptorSetLayout layout; };
struct StubHeap { VkDeviceSize reservedSize; };
struct StubAdapter { VkDriverId driver = VK_DRIVER_ID_NVIDIA_PROPRIETARY; bool matchesDriver(VkDriverId d) const { return d == driver; } };
struct StubConfig { Tristate enableGraphicsPipelineLibrary; int32_t numCompilerThreads; };
class N(Device) { public:
  PipeVk vk; StubHints hints; StubInfo info = {}; N(DeviceFeatures) feat = {}; StubAdapter adap; StubConfig conf; bool heap, buffer, gpl, locations, track, mixed; VkPipelineStageFlags stages;
  VkDescriptorSetLayout samplerSet; VkDeviceSize reserved; N(PipelineManager)* manager = nullptr; uint32_t formatSeed;
  uint32_t getCurrentFrameId() const { return 0; }
  PipeVk* vkd() const { return const_cast<PipeVk*>(&vk); }
  const StubAdapter* adapter() const { return &adap; }
  const StubConfig& config() const { return conf; }
  bool canUseDescriptorHeap() const { return heap; }
  bool canUseDescriptorBuffer() const { return buffer; }
  bool canUseGraphicsPipelineLibrary() const { return gpl; }
  bool canUseSampleLocations(VkSampleCountFlags n) const { return locations && !n; }
  bool canUseMixedSamples(const Rc<N(Shader)>& s) const;
  bool mustTrackPipelineLifetime() const { return track; }
  const N(DeviceFeatures)& features() const { return feat; }
  StubHints perfHints() const { return hints; }
  const StubInfo& properties() const { return info; }
  VkPipelineStageFlags getShaderPipelineStages() const { return stages; }
  StubSet getSamplerDescriptorSet() const { return { samplerSet }; }
  VkDescriptorSetLayout getSpecDataSetLayout() const;
  StubHeap getSamplerDescriptorHeap() const { return { reserved }; }
  N(FormatFeatures) getFormatFeatures(VkFormat f) const { uint32_t h = (uint32_t(f) + 1) * 2654435761u ^ formatSeed; N(FormatFeatures) r; bool ok = (h >> 13) % 16 != 0;
    r.optimal = ok ? VK_FORMAT_FEATURE_2_COLOR_ATTACHMENT_BIT | VK_FORMAT_FEATURE_2_DEPTH_STENCIL_ATTACHMENT_BIT : 0; r.linear = 0; r.buffer = (h >> 19) % 16 ? VK_FORMAT_FEATURE_2_VERTEX_BUFFER_BIT : 0; return r; }
