#include "../std.h"
#include "../api.h"
#define private public
#include <swtor-vk/device.hxx>
#undef private
#include <log/log.hxx>
#include <random>
extern std::string g_up_log; namespace dxvk { void up_run(const In&,Out&,char*); }
DAKTLIB_BEGIN_NAMESPACE_SWVK
std::string g_port_log; Logger::Logger(dakt::string_view) noexcept {} void Logger::info(const dakt::string& s){ g_port_log=s; } Logger Logger::instance(dakt::string_view{});
#define DESC SwvkDescriptor
#define INFO SwvkDescriptorUpdateInfo
#define FN port_run
#define LIST_MAKE SwvkDescriptorUpdateList list(&dev,in.setSize,dakt::span<const SwvkDescriptorUpdateInfo>(infos,in.n));
#define LIST_RUN list.update(dakt::as_writable_bytes(dakt::span(dst,16384)),dakt::span<const SwvkDescriptor* const>(ps,16));
#include "../body.inc"
DAKTLIB_END_NAMESPACE_SWVK
static LONG CALLBACK veh(EXCEPTION_POINTERS* e){ printf("fault %08lx\n",e->ExceptionRecord->ExceptionCode); fflush(stdout); _exit(3); }
int main(int argc,char**argv){
  std::mt19937 r(5); const uint32_t T[8]={0,2,3,4,5,6,7,10}; const uint32_t S[18]={4,8,12,16,20,24,32,40,48,64,80,96,128,160,192,224,240,256};
  alignas(64) static char a[16384],b[16384]; static char src[4096]; static Out oa,ob;
  if(argc>1){ AddVectoredExceptionHandler(1,veh); In in{}; in.mode=1; for(auto&s:in.sizes)s=24; in.n=2; in.types[0]=in.types[1]=2; in.offs[1]=24; in.setSize=64; in.src=src;
    printf("two 24-byte descriptors, upstream=%d: ",argv[1][0]=='u'); fflush(stdout); if(argv[1][0]=='u') dxvk::up_run(in,oa,a); else dakt::swvk::port_run(in,ob,b); puts("no fault"); return 0; }
  uint64_t n=0,bad=0,wide=0,skipped=0;
  for(int it=0;it<500000;it++){ In in{}; in.mode=it%50==0?0:1+r()%2; for(auto&s:in.sizes) s=S[r()%18]; for(auto&x:in.al) x=4ull<<(r()%4); for(char&c:src) c=char(1+r()%255); in.src=src;
    in.n=r()%13; bool gaps=r()%2; uint32_t off=r()%4?0:4*(r()%16), t=0,prev=~0u,po=0,ps=0; bool ok=true; uint32_t ty[16],of[16];
    for(uint32_t i=0;i<in.n;i++){ if(!i||r()%3==0) t=T[r()%8]; if(gaps&&r()%2) off+=4*(r()%20); if(i&&prev==t&&off-po==24) ok=false; if(i&&prev==t&&off-po>256) ok=false;
      uint32_t sz=uint32_t(in.sizes[t]); if(in.mode==2){ uint32_t al=uint32_t(t==0?in.al[0]:(t==6||t==7)?in.al[1]:in.al[2]); sz=(sz+al-1)&~(al-1);} if(in.mode==0) sz=0; ty[i]=t; of[i]=off; prev=t; po=off; ps=sz; off+=sz; }
    (void)ps; if(!ok){skipped++;continue;} in.setSize=(off+63)&~63u; std::vector<uint32_t> p(in.n); for(uint32_t i=0;i<in.n;i++)p[i]=i; if(r()%3==0) std::shuffle(p.begin(),p.end(),r);
    // equal offsets (zero-size descriptors, legacy) have no defined order: only sorted input there
    if(in.mode==0) for(uint32_t i=0;i<in.n;i++){p[i]=i; of[i]=4*i;}
    for(uint32_t i=0;i<in.n;i++){in.types[p[i]]=ty[i];in.offs[p[i]]=of[i];}
    memset(a,0x5a,sizeof a);memset(b,0x5a,sizeof b);memset(&oa,0,sizeof oa);memset(&ob,0,sizeof ob);
    dxvk::up_run(in,oa,a); dakt::swvk::port_run(in,ob,b); n++; wide+=oa.nEntries>1; if(memcmp(a,b,sizeof a)||memcmp(&oa,&ob,sizeof oa)||g_up_log!=dakt::swvk::g_port_log) bad++; }
  printf("%llu layouts, %llu mismatches (%llu with more than one entry, %llu skipped)\n",n,bad,wide,skipped); return bad!=0; }
