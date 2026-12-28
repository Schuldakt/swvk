static void traceDesc(Trace& t, const Desc& d) {
  uint64_t w[2]; static_assert(sizeof(d)==16); memcpy(w,&d,16); t.push_back(w[0]); t.push_back(w[1]);
  t.insert(t.end(), {uint64_t(d.getDescriptorType()), d.getDescriptorCount(), d.getStageMask(), d.getResourceIndex(), uint64_t(d.getViewType()),
    d.isMultisampled(), d.isUniformBuffer(), d.usesDescriptor(), d.getAccess(), uint64_t(d.getAccessOp().op), d.getSet(), d.getBinding(), d.getBlockOffset(), d.getArrayIndex(), d.getBlockEntrySize()});
}
static void traceBlock(Trace& t, const Block& b) {
  uint64_t w[2]; static_assert(sizeof(b)==16); memcpy(w,&b,16); t.push_back(w[0]); t.push_back(w[1]);
  t.insert(t.end(), {b.getStageMask(), b.isShared(), b.isEmpty(), b.getSize(), b.getAlignment(), b.getOffset(), b.getResourceDwordMask(), b.hash()});
}
static Desc rndDesc(Rng& r) {
  Info i; i.set=r(); i.binding=r(); i.resourceIndex=r();
  static const VkDescriptorType ty[]={VK_DESCRIPTOR_TYPE_SAMPLER,VK_DESCRIPTOR_TYPE_SAMPLED_IMAGE,VK_DESCRIPTOR_TYPE_STORAGE_IMAGE,VK_DESCRIPTOR_TYPE_UNIFORM_TEXEL_BUFFER,VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER,VK_DESCRIPTOR_TYPE_STORAGE_BUFFER,VK_DESCRIPTOR_TYPE_MAX_ENUM};
  i.descriptorType=ty[r(7)]; i.descriptorCount=r(9); i.viewType=r(4)?VkImageViewType(r(7)):VK_IMAGE_VIEW_TYPE_MAX_ENUM;
  i.access=r(); i.flags=mkFlags(r(8)); i.accessOp=mkOp(r(10),r()); i.blockOffset=r();
  return Desc(i, r());
}
static Block rndBlock(Rng& r, uint32_t stages) { uint32_t a=4u<<r(2); return Block(stages, 4*r(24), 4*r(12), a, (uint64_t(r())<<32|r()) & 0xfff); }
template<class R> static void traceRange(Trace& t, const R& x) { t.push_back(rsize(x)); for (size_t i=0;i<rsize(x);i++) traceDesc(t, rdata(x)[i]); }

static Trace run() {
  Trace t; Rng r{0x9E3779B97F4A7C15ull};
  for (int n=0;n<60000;n++) {
    { State s; for(int i=0;i<6;i++){ uint32_t m=r(64); switch(r(5)){case 0:s.dirtyBuffers(m);break;case 1:s.dirtyViews(m);break;case 2:s.dirtySamplers(m);break;case 3:s.dirtyStages(m);break;case 4:s.clearStages(m);}
        uint32_t q=r(64); t.insert(t.end(),{s.hasDirtyResources(q),s.hasDirtySamplers(q),s.hasDirtyVas(q),s.getDirtyStageMask(0x01010101u&r()),s.testDirtyMask(r())}); } }
    { Desc a=rndDesc(r), b=rndDesc(r); traceDesc(t,a); t.push_back(a.lt(b)); t.push_back(b.lt(a));
      Desc e=a.getArrayElement(r(300)); traceDesc(t,e); traceDesc(t,e.getArrayElement(r(300))); traceDesc(t,a.remapBinding(r(),r())); a.setBlockOffset(r()); traceDesc(t,a);
      SLB x(a), y(VkDescriptorType(r(12)),r(),r()); t.insert(t.end(),{x.hash(),y.hash(),x.eq(y),x.eq(x),uint64_t(y.getDescriptorType()),y.getDescriptorCount(),y.getStageMask()}); }
    { Block a=rndBlock(r,r(64)), b=rndBlock(r,r(64)); Block c=a; c.merge(b); traceBlock(t,c); Block d; d.merge(a); d.merge(c); traceBlock(t,d); t.push_back(a.eq(b)); t.push_back(a.eq(a));
      if (a.getOffset()<64){Block e=a;e.makeAbsolute();traceBlock(t,e);} a.rebase(r(),r()); traceBlock(t,a);
      uint32_t m=r(64); t.insert(t.end(),{Block::computeIndex(m),Block::computeBlockOffsetForIndex(m%6),Block::computeBlockOffsetForStage(m),Block::computeBlockSizeForStage(m)}); }
    { Bind a(r(),r(),r()), b(a.getStageMask(),r(2)?a.getSet():r(),a.getBinding()); t.insert(t.end(),{a.hash(),a.eq(b),a.getStageMask(),a.getSet(),a.getBinding()}); }
    { Key prev; for(int k=0;k<3;k++){ std::vector<Block> bl; std::vector<Desc> va; std::vector<const SetLay*> sl; 
        for(uint32_t i=r(4);i;i--) bl.push_back(rndBlock(r,r(3)?(1u<<r(6)):r(64))); for(uint32_t i=r(5);i;i--) va.push_back(rndDesc(r)); for(uint32_t i=r(3);i;i--) sl.push_back((const SetLay*)uintptr_t(r(3)*4096));
        Key key=mkKey(r(3),r(2),r(64),bl,sl,va); key.addStages(r(64)); if(r(2)) setSampler(key);
        Key same=key; t.insert(t.end(),{key.hash(),key.eq(same),key.eq(prev),prev.eq(key),key.getStageMask(),key.getPushDataMask(),key.getDescriptorSetCount(),key.computeDescriptorSetMask(),key.getVaBindingCount(),uint64_t(key.getType()),uint64_t(key.getFlags().raw())});
        for(int i=0;i<6;i++) traceBlock(t,key.getPushDataBlock(i)); for(int i=0;i<2;i++) t.push_back(uintptr_t(key.getDescriptorSetLayout(i))); for(uint32_t i=0;i<key.getVaBindingCount();i++) t.push_back(key.getVaBinding(i).hash());
        prev=key; } }
    if (n%20==0) { Bindings b(nullptr,nullptr,Builder()); State s; s.dirtyStages(r(64)); if(r(2)) s.clearStages(r(64)); if(r(2)) s.dirtyViews(r(64));
      for(int l=0;l<2;l++){ auto& L=b.m_layouts[l]; for(int k=0;k<2;k++){ L.setStateMasks[k]=State::computeMask(r(64),1u<<(8*r(4)));
          Bindings::appendDescriptors(L.setDescriptors[k],rndDesc(r),Bind(r(),r(),r())); Bindings::appendDescriptors(L.setResources[k],rndDesc(r),Bind(r(),r(),r())); Bindings::appendDescriptors(L.setUniformBuffers[k],rndDesc(r),Bind(r(),r(),r())); }
        Bindings::appendDescriptors(L.samplers,rndDesc(r),Bind(r(),r(),r())); Bindings::appendDescriptors(L.vaBindings,rndDesc(r),Bind(r(),r(),r())); L.layout=(const PLayout*)uintptr_t(4096*(l+1)); }
      fill(b,r);
      for(uint32_t l=0;l<2;l++){ auto y=LType(l); t.push_back(b.getDirtySetMask(y,s)); t.push_back(uintptr_t(b.getLayout(y))); t.push_back((const void*)b.getBindingMap(y)==(const void*)&b.m_layouts[l].bindingMap);
        for(uint32_t k=0;k<2;k++){ traceRange(t,b.getAllDescriptorsInSet(y,k)); traceRange(t,b.getResourcesInSet(y,k)); traceRange(t,b.getUniformBuffersInSet(y,k)); } traceRange(t,b.getSamplers(y)); traceRange(t,b.getVaBindings(y)); }
      for(int i=0;i<6;i++) traceRange(t,b.getReadOnlyResourcesForStage(VkShaderStageFlagBits(1u<<i))); traceRange(t,b.getReadWriteResources());
      t.insert(t.end(),{b.getNonemptyStageMask(),b.getHazardousStageMask(),b.getDescriptorCount(),b.getGlobalBarrier().stages,b.getGlobalBarrier().access}); }
  }
  return t;
}
