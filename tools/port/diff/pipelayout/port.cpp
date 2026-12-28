#include <array>
#include <algorithm>
#include <atomic>
#include <bit>
#include <cmath>
#include <concepts>
#include <cstring>
#include <functional>
#include <iterator>
#include <limits>
#include <memory>
#include <memory_resource>
#include <mutex>
#include <ostream>
#include <span>
#include <string>
#include <unordered_map>
#include <cstdio>
#include "common.inc"
#define private public
#include <swtor-vk/pipelayout.hxx>
#undef private
using namespace dakt::swvk;
using Desc=SwvkShaderDescriptor; using Info=SwvkBindingInfo; using Block=SwvkPushDataBlock; using State=SwvkDescriptorState; using SLB=SwvkDescriptorSetLayoutBinding; using Bind=SwvkShaderBinding; using Key=SwvkPipelineLayoutKey; using SetLay=SwvkDescriptorSetLayout; using Bindings=SwvkPipelineBindings; using Builder=SwvkPipelineLayoutBuilder; using PLayout=SwvkPipelineLayout; using LType=SwvkPipelineLayoutType;
namespace dakt::swvk { SwvkPipelineBindings::SwvkPipelineBindings(SwvkDevice*,SwvkPipelineLayoutFactory*,const SwvkPipelineLayoutBuilder&){} }
static SwvkDescriptorFlags mkFlags(uint32_t b){ SwvkDescriptorFlags f; if(b&1) f.set(SwvkDescriptorFlag::kUniformBuffer); if(b&2) f.set(SwvkDescriptorFlag::kMultisampled); if(b&4) f.set(SwvkDescriptorFlag::kPushData); return f; }
static SwvkAccessOp mkOp(uint32_t k,uint32_t c){ return k<9?SwvkAccessOp(SwvkAccessOpType(k)):SwvkAccessOp(SwvkAccessOpType::kStoreUi,uint16_t(c)); }
static Key mkKey(uint32_t ty,uint32_t f,uint32_t st,std::vector<Block>& b,std::vector<const SetLay*>& s,std::vector<Desc>& v){ SwvkPipelineLayoutFlags fl; if(f) fl.set(SwvkPipelineLayoutFlag::kUsesSamplerHeap); return Key(LType(ty),fl,st,b,s,v); }
static void setSampler(Key& k){ k.setFlags(SwvkPipelineLayoutFlag::kUsesSamplerHeap); }
static size_t rsize(const SwvkPipelineBindingRange& r){return r.size();} static const Desc* rdata(const SwvkPipelineBindingRange& r){return r.data();}
static Desc rndDesc(Rng&);
static void fill(Bindings& b, Rng& r){ for(auto& l:b.m_read_only_resources) Bindings::appendDescriptors(l,rndDesc(r),Bind(r(),r(),r())); Bindings::appendDescriptors(b.m_read_write_resources,rndDesc(r),Bind(r(),r(),r())); b.m_nonempty_stage_mask=r(); b.m_hazardous_stage_mask=r(); b.m_descriptor_count=r(); b.m_barrier.stages=r(); b.m_barrier.access=r(); }
#include "body.inc"
Trace trace_up();
int main(){ auto a=trace_up(), b=run(); size_t bad=0; if(a.size()!=b.size()){printf("size %zu %zu\n",a.size(),b.size());} for(size_t i=0;i<a.size()&&i<b.size();i++) if(a[i]!=b[i] && bad++<5) printf("at %zu: %llx %llx\n",i,a[i],b[i]); printf("%zu checks, %zu mismatches\n",a.size(),bad); return bad||a.size()!=b.size(); }
