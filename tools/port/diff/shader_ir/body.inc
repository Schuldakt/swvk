// The same steps on both halves. The names that differ are macros, see up.cpp and port.cpp.
namespace {

// Resources that Direct3D 9 shaders do not declare, but that the pass handles: arrays of samplers with
// a dynamic index, buffers, push data of all small types, and system values.
void buildShader(ir::Builder& b, Rng g, bool isPs) {
  using S = ir::ScalarType;
  auto fn = b.add(OP(Function)(ir::Type()));
  b.add(OP(FunctionEnd)()); // No labels: the shader has scoped control flow until it is legalized
  auto entry = b.add(OP(EntryPoint)(fn, isPs ? ir::ShaderStage::E(Pixel) : ir::ShaderStage::E(Vertex)));
  b.setCursor(fn);
  const S kinds32[] = {S::E(U8), S::E(I8), S::E(U16), S::E(I16), S::E(F16), S::E(U32), S::E(F32), S::E(I32)};
  std::vector<ir::SsaDef> values;
  auto use = [&](ir::SsaDef v, S t) {
    if (t == S::E(F16)) v = b.add(OP(ConvertFtoF)(T(S::E(F32)), v));
    else if (t != S::E(F32)) v = b.add(OP(ConvertItoF)(T(S::E(F32)), v));
    values.push_back(v);
  };
  auto uintInput = isPs ? b.add(OP(DclInput)(T(S::E(U32)), entry, 0u, 0u, ir::InterpolationModes(ir::InterpolationMode::E(Flat)))) : b.add(OP(DclInput)(T(S::E(U32)), entry, 0u, 0u));
  auto index = b.add(OP(InputLoad)(T(S::E(U32)), uintInput, ir::SsaDef()));
  for (uint32_t block = 0; block < 2; block++) {
    ir::Type type;
    uint32_t count = 1 + g(6);
    std::vector<ir::BasicType> members;
    uint32_t bytes = 0;
    // The last dword must not end within the block
    while (members.size() < count || bytes % 4) {
      S s = members.size() < count ? kinds32[g(8)] : bytes % 2 ? S::E(U8) : S::E(U16);
      uint32_t size = byteSize(s);
      if (bytes % size) { s = S::E(U8); size = 1; }
      uint32_t n = 1 + g(4);
      if ((block ? 40u : 32u) < bytes + n * size + 4) n = 1;
      members.push_back(ir::BasicType(s, n));
      type.addStructMember(s, n);
      bytes += n * size;
      if (bytes > 24) count = 0;
    }
    ir::ShaderStageMask stages = block ? ir::ShaderStageMask(isPs ? ir::ShaderStage::E(Pixel) : ir::ShaderStage::E(Vertex)) : ir::ShaderStageMask();
    auto push = b.add(OP(DclPushData)(type, entry, 0u, stages));
    b.add(OP(DebugName)(push, block ? "local" : "shared"));
    if (type.isStructType())
      for (uint32_t i = 0; i < members.size(); i++)
        if (g.chance(80)) b.add(OP(DebugMemberName)(push, i, ("m" + std::to_string(i)).c_str()));
    uint32_t used = 1 + g(uint32_t(members.size()));
    for (uint32_t i = 0; i < used; i++) {
      if (g.chance(25)) continue;
      auto m = members[i];
      bool component = m.isVector() && g.chance(50);
      uint32_t c = component ? g(m.getVectorSize()) : 0;
      ir::SsaDef address;
      if (type.isStructType()) address = component ? b.makeConstant(i, c) : b.makeConstant(i);
      else if (component) address = b.makeConstant(c);
      auto t = component ? ir::BasicType(m.getBaseType()) : m;
      auto v = b.add(OP(PushDataLoad)(T(t), push, address));
      if (t.isVector())
        for (uint32_t k = 0; k < t.getVectorSize(); k++)
          use(b.add(OP(CompositeExtract)(T(t.getBaseType()), v, b.makeConstant(k))), t.getBaseType());
      else use(v, t.getBaseType());
    }
  }
  auto coord = b.add(OP(CompositeConstruct)(ir::Type(S::E(F32), 2u), b.makeConstant(0.25f), b.makeConstant(0.5f)));
  auto lod = b.makeConstant(0.0f);
  for (uint32_t i = 1 + g(3); i; i--) {
    uint32_t count = 1 + g(4), reg = 4 * i;
    auto sampler = b.add(OP(DclSampler)(entry, 0u, reg, count));
    if (g.chance(70)) b.add(OP(DebugName)(sampler, ("s" + std::to_string(reg)).c_str()));
    auto srv = b.add(OP(DclSrv)(T(S::E(F32)), entry, 0u, reg, 1u, ir::ResourceKind::E(Image2D)));
    for (uint32_t k = 1 + g(2); k; k--) {
      auto s = b.add(OP(DescriptorLoad)(T(S::E(Sampler)), sampler, count > 1 && g.chance(60) ? index : b.makeConstant(g(count))));
      auto t = b.add(OP(DescriptorLoad)(T(S::E(Srv)), srv, b.makeConstant(0u)));
      auto v = b.add(OP(ImageSample)(ir::Type(S::E(F32), 4u), t, s, ir::SsaDef(), coord, ir::SsaDef(), lod, ir::SsaDef(), ir::SsaDef(), ir::SsaDef(), ir::SsaDef(), ir::SsaDef()));
      values.push_back(b.add(OP(CompositeExtract)(T(S::E(F32)), v, b.makeConstant(g(4)))));
    }
  }
  const ir::ResourceKind kinds[] = {ir::ResourceKind::E(BufferTyped), ir::ResourceKind::E(BufferRaw), ir::ResourceKind::E(BufferStructured)};
  for (uint32_t i = 0; i < 3; i++) {
    if (g.chance(40)) continue;
    ir::Type type = T(S::E(F32));
    if (i) type.addArrayDimension(0u);
    if (i == 2) { type = T(S::E(F32)); type.addArrayDimension(4u).addArrayDimension(0u); }
    auto srv = b.add(OP(DclSrv)(type, entry, 0u, 20u + i, 1u, kinds[i]));
    auto d = b.add(OP(DescriptorLoad)(T(S::E(Srv)), srv, b.makeConstant(0u)));
    if (!i) values.push_back(b.add(OP(CompositeExtract)(T(S::E(F32)), b.add(OP(BufferLoad)(ir::Type(S::E(F32), 4u), d, index, 0u)), b.makeConstant(0u))));
    else {
      auto address = i == 1 ? index : b.add(OP(CompositeConstruct)(ir::Type(S::E(U32), 2u), index, b.makeConstant(1u)));
      values.push_back(b.add(OP(BufferLoad)(T(S::E(F32)), d, address, 4u)));
    }
  }
  auto builtIn = [&](ir::BuiltIn v, S s) {
    auto t = T(s);
    auto dcl = isPs ? b.add(OP(DclInputBuiltIn)(t, entry, v, s == S::E(U32) ? ir::InterpolationModes(ir::InterpolationMode::E(Flat)) : ir::InterpolationModes())) : b.add(OP(DclInputBuiltIn)(t, entry, v));
    return b.add(OP(InputLoad)(t, dcl, ir::SsaDef()));
  };
  if (!isPs) {
    if (g.chance(50)) use(builtIn(ir::BuiltIn::E(VertexId), S::E(U32)), S::E(U32));
    if (g.chance(50)) use(builtIn(ir::BuiltIn::E(InstanceId), S::E(U32)), S::E(U32));
  } else {
    if (g.chance(30)) use(builtIn(ir::BuiltIn::E(SampleMask), S::E(U32)), S::E(U32));
    if (g.chance(30)) use(builtIn(ir::BuiltIn::E(PrimitiveId), S::E(U32)), S::E(U32));
    if (g.chance(20)) values.push_back(b.add(OP(Select)(T(S::E(F32)), builtIn(ir::BuiltIn::E(IsFullyCovered), S::E(Bool)), lod, b.makeConstant(1.0f))));
    if (g.chance(30)) {
      auto in = b.add(OP(DclInput)(T(S::E(F32)), entry, 3u, 1u, ir::InterpolationModes(ir::InterpolationMode::E(Sample))));
      values.push_back(b.add(OP(InputLoad)(T(S::E(F32)), in, ir::SsaDef())));
    }
  }
  if (values.empty()) values.push_back(lod);
  auto sum = values[0];
  for (size_t i = 1; i < values.size(); i++) sum = b.add(OP(FAdd)(T(S::E(F32)), sum, values[i]));
  auto store = [&](ir::SsaDef out, uint32_t n) { for (uint32_t i = 0; i < n; i++) b.add(OP(OutputStore)(out, b.makeConstant(i), sum)); };
  if (isPs) {
    for (uint32_t i = 0; i < 1 + g(3); i++) { auto out = b.add(OP(DclOutput)(ir::Type(S::E(F32), 4u), entry, i, 0u)); store(out, 1 + g(4)); }
    if (g.chance(30)) b.add(OP(OutputStore)(b.add(OP(DclOutputBuiltIn)(T(S::E(F32)), entry, ir::BuiltIn::E(Depth))), ir::SsaDef(), sum));
    if (g.chance(20)) b.add(OP(OutputStore)(b.add(OP(DclOutputBuiltIn)(T(S::E(U32)), entry, ir::BuiltIn::E(StencilRef))), ir::SsaDef(), index));
    if (g.chance(20)) b.add(OP(OutputStore)(b.add(OP(DclOutputBuiltIn)(T(S::E(U32)), entry, ir::BuiltIn::E(SampleMask))), ir::SsaDef(), index));
  } else {
    store(b.add(OP(DclOutputBuiltIn)(ir::Type(S::E(F32), 4u), entry, ir::BuiltIn::E(Position))), 4);
    if (g.chance(30)) b.add(OP(OutputStore)(b.add(OP(DclOutputBuiltIn)(T(S::E(U32)), entry, ir::BuiltIn::E(LayerIndex))), ir::SsaDef(), index));
    if (g.chance(30)) b.add(OP(OutputStore)(b.add(OP(DclOutputBuiltIn)(T(S::E(U32)), entry, ir::BuiltIn::E(ViewportIndex))), ir::SsaDef(), index));
    if (g.chance(30)) { auto t = T(S::E(F32)); t.addArrayDimension(2u); store(b.add(OP(DclOutputBuiltIn)(t, entry, ir::BuiltIn::E(CullDistance))), 2); }
    for (uint32_t i = 0; i < g(4); i++) { auto out = b.add(OP(DclOutput)(ir::Type(S::E(F32), 4u), entry, i, 0u)); store(out, 4); }
  }
}

void putBinding(Result& r, const ShaderBinding& b) { r.info.insert(r.info.end(), {b.getStageMask(), b.getSet(), b.getBinding()}); }

void putIo(Result& r, const ShaderIo& io) {
  r.info.push_back(io.getVarCount());
  for (uint32_t i = 0; i < io.getVarCount(); i++) {
    const auto& v = io.getVar(i);
    r.info.insert(r.info.end(), {uint64_t(v.builtIn), v.location, v.componentIndex, v.componentCount, v.isPatchConstant, v.semanticIndex});
    r.names += v.semanticName + "|";
  }
}

void putBlock(Result& r, const PushDataBlock& b) { r.info.insert(r.info.end(), {b.getStageMask(), b.getOffset(), b.getSize(), b.getAlignment(), b.getResourceDwordMask()}); }

void runShader(IrShader& shader, const Case& c, Result& r) {
  const auto meta = shader.getShaderMetadata();
  auto layout = shader.getLayout();
  r.names = shader.debugName() + "|";
  r.info = {uint64_t(meta.stage), uint64_t(meta.flags.raw()), meta.specConstantMask, uint64_t(meta.inputTopology), uint64_t(meta.outputTopology), meta.flatShadingInputs, meta.patchVertexCount};
  putIo(r, meta.inputs);
  putIo(r, meta.outputs);
  for (uint32_t i = 0; i < meta.outputs.getVarCount(); i++) { const auto& v = meta.outputs.getVar(i); r.outputs.push_back({uint32_t(v.builtIn), v.location, v.componentIndex, v.componentCount, v.semanticIndex, v.semanticName}); }
  r.info.insert(r.info.end(), {layout.getStageMask(), layout.getPushDataMask()});
  for (uint32_t i = 0; i < PushDataBlock::kBlocks; i++) if (layout.getPushDataMask() >> i & 1) putBlock(r, layout.getPushDataBlock(i));
  r.info.push_back(bindingCount(layout));
  for (size_t i = 0; i < bindingCount(layout); i++) {
    const auto& b = bindingAt(layout, i);
    r.info.insert(r.info.end(), {uint64_t(b.getDescriptorType()), b.getDescriptorCount(), b.getStageMask(), b.getResourceIndex(), uint64_t(b.getViewType()), b.isMultisampled(), b.isUniformBuffer(), b.usesDescriptor(), b.getAccess(), uint64_t(uint16_t(b.getAccessOp())), b.getSet(), b.getBinding(), b.getBlockOffset(), b.getArrayIndex()});
  }
  for (uint32_t i = 0; i < layout.getSamplerHeapBindingCount(); i++) putBinding(r, layout.getSamplerHeapBinding(i));
  for (uint32_t i = 0; i < layout.getSpecDataBindingCount(); i++) putBinding(r, layout.getSpecDataBinding(i));

  auto addCode = [&](const SpirvCodeBuffer& code) { r.modules.emplace_back(code.data(), code.data() + code.dwords()); };
  addCode(shader.getCode(nullptr, nullptr));
  std::ostringstream dump;
  shader.dump(dump);
  std::string text = dump.str();
  r.modules.emplace_back(text.size() / 4);
  std::memcpy(r.modules.back().data(), text.data(), r.modules.back().size() * 4);

  // After the vertex shaders of the game
  for (const auto& outputs : c.previous) {
    Linkage l;
    l.semanticIo = true;
    l.prevStage = VK_SHADER_STAGE_VERTEX_BIT;
    for (const auto& o : outputs) {
      IoVar v = {};
      v.builtIn = spv::BuiltIn(o.builtIn); v.location = o.location; v.componentIndex = o.component; v.componentCount = o.count;
      v.semanticIndex = o.semanticIndex; v.semanticName = o.semantic;
      l.prevStageOutputs.add(v);
    }
    addCode(shader.getCode(nullptr, &l));
  }

  Rng g{c.seed ^ 0x5bd1e995u};
  for (uint32_t n = 0; n < c.variants; n++) {
    // Layout of the pipeline
    BindingMap map;
    for (size_t i = 0; i < bindingCount(layout); i++) {
      const auto& b = bindingAt(layout, i);
      ShaderBinding dst(meta.stage, g(4), g(32));
      if (b.usesDescriptor() && g.chance(95)) map.addBinding(ShaderBinding(meta.stage, b.getSet(), b.getBinding()), dst);
    }
    for (uint32_t i = 0; i < layout.getSamplerHeapBindingCount(); i++) map.addBinding(layout.getSamplerHeapBinding(i), ShaderBinding(meta.stage, 15u, 0u));
    for (uint32_t i = 0; i < layout.getSpecDataBindingCount(); i++) map.addBinding(layout.getSpecDataBinding(i), ShaderBinding(meta.stage, 1u + g(3), g(3)));
    for (uint32_t i = 0; i < PushDataBlock::kBlocks; i++) if (layout.getPushDataMask() >> i & 1) map.addPushData(layout.getPushDataBlock(i), i ? 32u + 8u * g(20) : 0u);
    const bool withMap = g.chance(80);

    // State of the pipeline
    Linkage l;
    l.fsDualSrcBlend = c.isPs && g.chance(20);
    l.fsFlatShading = g.chance(30);
    l.sampleLocations = g.chance(20);
    l.semanticIo = g.chance(50);
    if (c.isPs) {
      l.prevStage = VK_SHADER_STAGE_VERTEX_BIT;
      const uint32_t missing = g.chance(50) ? 0 : 25;
      for (uint32_t i = 0; i < meta.inputs.getVarCount(); i++) {
        auto v = meta.inputs.getVar(i);
        if (v.builtIn != spv::BuiltInMax || g.chance(missing)) continue;
        if (g.chance(missing)) v.componentCount = 1 + g(4 - v.componentIndex);
        if (g.chance(10)) { v.componentIndex = 0; v.componentCount = 4; }
        if (l.semanticIo && g.chance(20)) v.location = (v.location + 7) % 32;
        l.prevStageOutputs.add(v);
      }
      for (auto builtIn : {spv::BuiltInPosition, spv::BuiltInPointSize, spv::BuiltInClipDistance, spv::BuiltInCullDistance, spv::BuiltInLayer, spv::BuiltInViewportIndex, spv::BuiltInPrimitiveId, spv::BuiltInFrontFacing}) {
        IoVar v = {};
        v.builtIn = builtIn;
        v.componentCount = builtIn == spv::BuiltInPosition ? 4 : builtIn == spv::BuiltInClipDistance ? 6 : 1;
        if (builtIn == spv::BuiltInPosition || g.chance(30)) l.prevStageOutputs.add(v);
      }
      const VkComponentSwizzle swizzles[] = {VK_COMPONENT_SWIZZLE_IDENTITY, VK_COMPONENT_SWIZZLE_R, VK_COMPONENT_SWIZZLE_G, VK_COMPONENT_SWIZZLE_B, VK_COMPONENT_SWIZZLE_A, VK_COMPONENT_SWIZZLE_ZERO, VK_COMPONENT_SWIZZLE_ONE};
      if (g.chance(50)) for (auto& s : l.rtSwizzles) s = {swizzles[g(7)], swizzles[g(7)], swizzles[g(7)], swizzles[g(7)]};
    } else {
      uint32_t used = meta.inputs.computeMask();
      l.prevStageOutputs = ShaderIo::forVertexBindings(g.chance(50) ? used : used & uint32_t(g.next()));
    }
    const bool withState = g.chance(90);
    try {
      addCode(shader.getCode(withMap ? &map : nullptr, withState ? &l : nullptr));
    } catch (const std::out_of_range&) {
      r.modules.push_back({0xdeadu});
    }
  }
}

}
