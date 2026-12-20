#pragma once
#include "ScaleCost.hpp"
#include <cstring>
#if defined(__x86_64__) && defined(__GNUC__)
#include <immintrin.h>
#endif

namespace BatchSelect {
using Byte = unsigned char;
using Mask = unsigned (*)(const Byte*);
#if defined(__x86_64__) && defined(__GNUC__)
__attribute__((target("avx2"))) inline unsigned mask32(const Byte* p) {
  auto x = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
  return ~unsigned(_mm256_movemask_epi8(_mm256_cmpeq_epi8(x,_mm256_setzero_si256())));
}
#endif
struct Config {
  bool on = ScaleCost::setting("SE_TOP2",0,0,1)==1;
  unsigned batch = unsigned(ScaleCost::setting("SE_BATCH",2048,256,8192));
  unsigned ahead = unsigned(ScaleCost::setting("SE_PREFETCH",8,0,16));
  double load = ScaleCost::setting("SE_HASH_LOAD",0.5,0.5,0.85);
  unsigned filter = unsigned(ScaleCost::setting("SE_FILTER",2,0,2));
  Mask mask = nullptr;
  Config() {
#if defined(__x86_64__) && defined(__GNUC__)
    if (on && filter == 2 && ScaleCost::setting("SE_SIMD",1,0,1)==1 && __builtin_cpu_supports("avx2"))
      mask = mask32;
#endif
  }
};
inline const Config& config() { static const Config c; return c; }

// Compact in ascending order. Zero blocks need no writes, dense blocks
// avoid bit extraction. Never read across the end of a batch.
inline unsigned selectRows(const Byte* p, unsigned n, unsigned* dst, const Config& c) {
  unsigned count = 0;
  for (unsigned base=0; base<n;) {
    unsigned end = n-base > c.batch ? base+c.batch : n;
    unsigned k = base;
    if (c.mask) for (; end-k >= 32; k+=32) {
      unsigned bits = c.mask(p+k);
      if (bits == ~0u) {
        for (unsigned b=0; b<32; ++b) dst[count+b]=k+b;
        count+=32;
      } else while (bits) {
        dst[count++]=k+unsigned(__builtin_ctz(bits));
        bits &= bits-1;
      }
    }
    for (;k<end;k++) {
      dst[count]=k;
      count+=p[k]!=0;
    }
    base=end;
  }
  return count;
}
}
