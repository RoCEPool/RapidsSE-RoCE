#include "../../src/store/BatchSelect.hpp"
#include <vector>
#include <cassert>
#include <cstdio>
#include <random>
int main(){
  ScaleCost::Model m;
  m.on=true;
  m.budget=1024*1024;
  assert(!m.walk(1000000,0,1000000,24));
  assert(m.step(1,1,100,1)==101);
  assert(m.step(1e8,50,100,20)>m.step(100,50,100,20));
  std::mt19937 g(123);
  BatchSelect::Config c;
  std::printf("AVX2 dispatch %d\n",c.mask!=nullptr);
  for(unsigned b: {256,512,1024,2048,4096,8192}){
    c.batch=b;
    for(unsigned n: {0u,1u,31u,32u,33u,b-1,b,b+1,65535u,65536u})
      for(unsigned pct: {0,1,5,50,99,100}){
        std::vector<unsigned char> in(n);
        std::vector<unsigned> out(n+1,~0u),want;
        for(unsigned k=0;k<n;k++) if(g()%100<pct){in[k]=1;want.push_back(k);}
        unsigned len=BatchSelect::selectRows(in.data(),n,out.data(),c);
        assert(len==want.size() && out[n]==~0u);
        for(unsigned i=0;i<len;i++) assert(out[i]==want[i]);
      }
  }
  puts("360 mask/batch cases and 3 cost assertions PASS");
}
