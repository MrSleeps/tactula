#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

// FIPS 180-4 SHA-256. Deliberately independent of the ESP SHA peripheral.
// Fixed-size state, streaming input; no heap, no SDK-specific context layout.
namespace extension_crypto {
class SoftwareSha256 {
  uint32_t h[8] = {0x6a09e667U,0xbb67ae85U,0x3c6ef372U,0xa54ff53aU,
                   0x510e527fU,0x9b05688cU,0x1f83d9abU,0x5be0cd19U};
  uint8_t block[64]{};
  size_t used = 0;
  uint64_t bytes = 0;
  static uint32_t rr(uint32_t x, unsigned n) { return (x >> n) | (x << (32-n)); }
  void compress(const uint8_t* p) {
    static constexpr uint32_t k[64] = {
      0x428a2f98U,0x71374491U,0xb5c0fbcfU,0xe9b5dba5U,0x3956c25bU,0x59f111f1U,0x923f82a4U,0xab1c5ed5U,
      0xd807aa98U,0x12835b01U,0x243185beU,0x550c7dc3U,0x72be5d74U,0x80deb1feU,0x9bdc06a7U,0xc19bf174U,
      0xe49b69c1U,0xefbe4786U,0x0fc19dc6U,0x240ca1ccU,0x2de92c6fU,0x4a7484aaU,0x5cb0a9dcU,0x76f988daU,
      0x983e5152U,0xa831c66dU,0xb00327c8U,0xbf597fc7U,0xc6e00bf3U,0xd5a79147U,0x06ca6351U,0x14292967U,
      0x27b70a85U,0x2e1b2138U,0x4d2c6dfcU,0x53380d13U,0x650a7354U,0x766a0abbU,0x81c2c92eU,0x92722c85U,
      0xa2bfe8a1U,0xa81a664bU,0xc24b8b70U,0xc76c51a3U,0xd192e819U,0xd6990624U,0xf40e3585U,0x106aa070U,
      0x19a4c116U,0x1e376c08U,0x2748774cU,0x34b0bcb5U,0x391c0cb3U,0x4ed8aa4aU,0x5b9cca4fU,0x682e6ff3U,
      0x748f82eeU,0x78a5636fU,0x84c87814U,0x8cc70208U,0x90befffaU,0xa4506cebU,0xbef9a3f7U,0xc67178f2U};
    uint32_t w[16];
    for(unsigned i=0;i<16;++i) {
      w[i]=(uint32_t(p[4*i])<<24)|(uint32_t(p[4*i+1])<<16)|(uint32_t(p[4*i+2])<<8)|p[4*i+3];
    }
    uint32_t a=h[0],b=h[1],c=h[2],d=h[3],e=h[4],f=h[5],g=h[6],hh=h[7];
    for(unsigned i=0;i<64;++i) {
      if(i>=16) {
        const uint32_t x=w[(i-15)&15],y=w[(i-2)&15];
        w[i&15]+=(rr(x,7)^rr(x,18)^(x>>3))+w[(i-7)&15]+(rr(y,17)^rr(y,19)^(y>>10));
      }
      const uint32_t t1=hh+(rr(e,6)^rr(e,11)^rr(e,25))+((e&f)^((~e)&g))+k[i]+w[i&15];
      const uint32_t t2=(rr(a,2)^rr(a,13)^rr(a,22))+((a&b)^(a&c)^(b&c));
      hh=g;g=f;f=e;e=d+t1;d=c;c=b;b=a;a=t1+t2;
    }
    h[0]+=a;h[1]+=b;h[2]+=c;h[3]+=d;h[4]+=e;h[5]+=f;h[6]+=g;h[7]+=hh;
  }
public:
  void update(const uint8_t* p,size_t n) {
    bytes+=n;
    while(n) {
      const size_t take=n<64-used?n:64-used;
      memcpy(block+used,p,take);used+=take;p+=take;n-=take;
      if(used==64){compress(block);used=0;}
    }
  }
  void finish(uint8_t out[32]) {
    const uint64_t bits=bytes*8;
    block[used++]=0x80;
    if(used>56){memset(block+used,0,64-used);compress(block);used=0;}
    memset(block+used,0,56-used);
    for(unsigned i=0;i<8;++i)block[63-i]=uint8_t(bits>>(8*i));
    compress(block);
    for(unsigned i=0;i<8;++i)for(unsigned j=0;j<4;++j)out[4*i+j]=uint8_t(h[i]>>(24-8*j));
  }
};
inline bool softwareSha256SelfTest(){
  static constexpr uint8_t expected[32]={0xba,0x78,0x16,0xbf,0x8f,0x01,0xcf,0xea,0x41,0x41,0x40,0xde,0x5d,0xae,0x22,0x23,
    0xb0,0x03,0x61,0xa3,0x96,0x17,0x7a,0x9c,0xb4,0x10,0xff,0x61,0xf2,0x00,0x15,0xad};
  SoftwareSha256 sha;uint8_t out[32];sha.update(reinterpret_cast<const uint8_t*>("abc"),3);sha.finish(out);
  return memcmp(out,expected,sizeof(out))==0;
}
}
