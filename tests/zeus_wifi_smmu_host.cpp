#include <cstdio>
#include <map>
#include "SmmuBypass.h"
std::map<unsigned,uint32_t> m; bool dropBank13=false;
uint32_t r(void*,unsigned o){return m[o];}
void w(void*,unsigned o,uint32_t v){ if(dropBank13&&o==(2+13)*4096u+0u) return; if(dropBank13&&o==0x1000+4*13) return; m[o]=v; }
int main(){ int bad=0; auto reset=[&]{m.clear();m[0x20]=1u<<30|128;m[0x24]=16;m[0x28]=1u<<12|0x555;}; smmu_io io={0,r,w};
 auto run=[&](uint16_t s,int&bank){for(unsigned d=0;d<8;++d){auto p=smmu_plan_bypass_at(&io,s,0xd0c00000,80<<20,d,0x1c00);auto e=smmu_configure_bypass(&io,&p,s);if(!e){bank=p.bank;return true;}}return false;};
 int a=-1,b=-1; reset(); // UFS stream 0x300 on the top bank, clean bypass; USB on bank 6
 m[0x800]=0x80000300u;m[0xc00]=15;m[(2+15)*4096]=0;m[0x1000+60]=0x10000;m[0x1800+60]=1; m[0x804]=0x80000140u;m[0xc04]=6;
 bad+=!run(0x1c01,a);bad+=!run(0x1c00,b);bad+=!(a==14&&b==14&&m[0xc00]==15&&m[0x800]==0x80000300u&&m[0xc04]==6);
 int c=-1;bad+=!run(0x1c01,c);bad+=c!=14; printf("ufs kept, banks %d %d again %d\n",a,b,c);
 reset(); m[(2+15)*4096]=0xe0|1; m[(2+14)*4096]=1; dropBank13=true; a=-1; bad+=!run(0x1c01,a); bad+=a!=12; printf("busy and secure banks skipped: %d\n",a);
 printf(bad?"FAIL %d\n":"SMMU_OK\n",bad); return bad; }
