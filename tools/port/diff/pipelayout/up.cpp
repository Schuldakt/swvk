#include <windows.h>
#include <sstream>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <functional>
#include <memory>
#include <string>
#include <array>
#include <optional>
#include <unordered_map>
#include <map>
#include <queue>
#include <atomic>
#include <fstream>
#include <iostream>
#include <algorithm>
#include <cstring>
#include "common.inc"
#define private public
#include "dxvk/dxvk_pipelayout.h"
#undef private
using namespace dxvk;
using Desc=DxvkShaderDescriptor; using Info=DxvkBindingInfo; using Block=DxvkPushDataBlock; using State=DxvkDescriptorState; using SLB=DxvkDescriptorSetLayoutBinding; using Bind=DxvkShaderBinding; using Key=DxvkPipelineLayoutKey; using SetLay=DxvkDescriptorSetLayout; using Bindings=DxvkPipelineBindings; using Builder=DxvkPipelineLayoutBuilder; using PLayout=DxvkPipelineLayout; using LType=DxvkPipelineLayoutType;
namespace dxvk { DxvkShaderBindingMap::DxvkShaderBindingMap(){} DxvkShaderBindingMap::~DxvkShaderBindingMap(){} DxvkPipelineLayoutBuilder::DxvkPipelineLayoutBuilder(){} DxvkPipelineLayoutBuilder::~DxvkPipelineLayoutBuilder(){} DxvkPipelineBindings::DxvkPipelineBindings(DxvkDevice*,DxvkPipelineManager*,const DxvkPipelineLayoutBuilder&){} DxvkPipelineBindings::~DxvkPipelineBindings(){} }
static DxvkDescriptorFlags mkFlags(uint32_t b){ DxvkDescriptorFlags f; for(int i=0;i<3;i++) if(b>>i&1) f.set(DxvkDescriptorFlag(i)); return f; }
static DxvkAccessOp mkOp(uint32_t k,uint32_t c){ return k<9?DxvkAccessOp(DxvkAccessOp::OpType(k)):DxvkAccessOp(DxvkAccessOp::StoreUi,uint16_t(c)); }
static Key mkKey(uint32_t ty,uint32_t f,uint32_t st,std::vector<Block>& b,std::vector<const SetLay*>& s,std::vector<Desc>& v){ DxvkPipelineLayoutFlags fl; if(f) fl.set(DxvkPipelineLayoutFlag::UsesSamplerHeap); return Key(LType(ty),fl,st,b.size(),b.data(),s.size(),s.data(),v.size(),v.data()); }
static void setSampler(Key& k){ k.setFlags(DxvkPipelineLayoutFlag::UsesSamplerHeap); }
static size_t rsize(const DxvkPipelineBindingRange& r){return r.bindingCount;} static const Desc* rdata(const DxvkPipelineBindingRange& r){return r.bindings;}
static Desc rndDesc(Rng&);
static void fill(Bindings& b, Rng& r){ for(auto& l:b.m_readOnlyResources) Bindings::appendDescriptors(l,rndDesc(r),Bind(r(),r(),r())); Bindings::appendDescriptors(b.m_readWriteResources,rndDesc(r),Bind(r(),r(),r())); b.m_nonemptyStageMask=r(); b.m_hazardousStageMask=r(); b.m_descriptorCount=r(); b.m_barrier.stages=r(); b.m_barrier.access=r(); }
#include "body.inc"
Trace trace_up(){ return run(); }
