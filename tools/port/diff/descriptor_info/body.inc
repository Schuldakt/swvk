void FN(const In& in, Out& o, char* dst) {
  DEV dev; dev.mode=in.mode; memcpy(dev.a.i.s,in.sizes,sizeof(in.sizes));
  auto& h=dev.p.extDescriptorHeap; h.samplerDescriptorAlignment=in.al[0]; h.bufferDescriptorAlignment=in.al[1]; h.imageDescriptorAlignment=in.al[2];
  auto& b=dev.p.extDescriptorBuffer; b.descriptorBufferOffsetAlignment=in.al[3];
  b.samplerDescriptorSize=in.sizes[0]; b.sampledImageDescriptorSize=in.sizes[2]; b.storageImageDescriptorSize=in.sizes[3];
  b.robustUniformTexelBufferDescriptorSize=in.sizes[4]; b.robustStorageTexelBufferDescriptorSize=in.sizes[5];
  b.robustUniformBufferDescriptorSize=in.sizes[6]; b.robustStorageBufferDescriptorSize=in.sizes[7]; b.inputAttachmentDescriptorSize=in.sizes[10];
  PROPS props(&dev); dev.d=&props;
  o.setAlign=props.getDescriptorSetAlignment(); o.maxSize=props.getMaxDescriptorSize();
  for(int t=0;t<11;t++){ auto i=props.getDescriptorTypeInfo(VkDescriptorType(t)); o.info[t]=i.size|(i.alignment<<16); memcpy(o.nulls[t],props.getNullDescriptor(VkDescriptorType(t))->descriptor.data(),256); }
  static DESC ds[16]; const DESC* ps[16]; for(int i=0;i<16;i++){ memcpy(ds[i].descriptor.data(),in.src+256*i,256); ps[i]=&ds[i]; }
  INFO infos[16]; for(uint32_t i=0;i<in.n;i++){ infos[i].descriptorType=VkDescriptorType(in.types[i]); infos[i].offset=in.offs[i]; }
  LIST_MAKE
  o.nEntries=uint32_t(list.m_entries.size()); for(uint32_t i=0;i<o.nEntries&&i<64;i++) memcpy(&o.ranges[i],&list.m_entries[i].range,8);
  LIST_RUN
}
