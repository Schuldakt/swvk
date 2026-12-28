// The stub device of both halves. N(x) is the type x of this half.
class N(Device) { public:
  StubVk vk; bool heap = false, buffer = false, cuda = false; N(DeviceFeatures) feat = {}; N(DeviceInfo) info = {}; N(DescriptorProperties)* props = nullptr;
  StubVk* vkd() { return &vk; }
  bool canUseDescriptorHeap() const { return heap; }
  bool canUseDescriptorBuffer() const { return buffer; }
  bool hasCudaInterop() const { return cuda; }
  const N(DeviceFeatures)& features() const { return feat; }
  const N(DeviceInfo)& properties() const { return info; }
  const N(DescriptorProperties)& getDescriptorProperties() const { return *props; }
  void addStatCtr(N(StatCounter) c, uint64_t v) { vk.add({ 18, uint64_t(c), v }); }
  Rc<N(Buffer)> createBuffer(const N(BufferCreateInfo)& i, VkMemoryPropertyFlags m);
};
