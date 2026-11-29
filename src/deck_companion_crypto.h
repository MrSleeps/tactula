// Pairing protocol v2. Interoperates with Companion secure_pairing.py.
#pragma once
#include <Arduino.h>
#include <esp_random.h>
#include <mbedtls/ecdh.h>
#include <mbedtls/md.h>
#include <mbedtls/platform_util.h>
namespace companionCrypto {
inline int rng(void*, unsigned char* out, size_t n) { esp_fill_random(out,n); return 0; }
inline String hex(const uint8_t* bytes,size_t n) {
  static const char digits[]="0123456789abcdef";
  String out; if (!out.reserve(n*2)) return "";
  for(size_t i=0;i<n;i++){out+=digits[bytes[i]>>4];out+=digits[bytes[i]&15];}
  return out;
}
inline int nibble(char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:-1;}
inline bool decode(const String& s,uint8_t* out,size_t n){
  if(s.length()!=n*2)return false;
  for(size_t i=0;i<n;i++){int a=nibble(s[2*i]),b=nibble(s[2*i+1]);if(a<0||b<0)return false;out[i]=(a<<4)|b;}
  return true;
}
inline String proof(const String& key,const char* label){
  uint8_t raw[32]={},out[32]={};
  String result;
  const auto* md=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
  if(md&&decode(key,raw,32)&&!mbedtls_md_hmac(md,raw,32,(const uint8_t*)label,strlen(label),out))result=hex(out,32);
  mbedtls_platform_zeroize(raw,sizeof(raw));mbedtls_platform_zeroize(out,sizeof(out));return result;
}
inline bool verify(const String& key,const char* label,const String& received){
  String expected=proof(key,label);
  if(expected.length()!=64||received.length()!=64)return false;
  unsigned diff=0;for(size_t i=0;i<64;i++)diff|=(uint8_t)expected[i]^(uint8_t)received[i];return diff==0;
}
inline bool exchange(const String& app,const String& device,const String& request,String& pub,String& key,String& code){
  uint8_t peer[65]={},local[65]={},shared[32]={},hash[32]={};
  if(!decode(app,peer,65)||peer[0]!=4)return false;
  mbedtls_ecp_group grp;mbedtls_ecp_group_init(&grp);
  mbedtls_ecp_point remote,own;mbedtls_ecp_point_init(&remote);mbedtls_ecp_point_init(&own);
  mbedtls_mpi priv,z;mbedtls_mpi_init(&priv);mbedtls_mpi_init(&z);
  size_t used=0;
  bool ok=!mbedtls_ecp_group_load(&grp,MBEDTLS_ECP_DP_SECP256R1)&&
    !mbedtls_ecp_point_read_binary(&grp,&remote,peer,sizeof(peer))&&
    !mbedtls_ecp_check_pubkey(&grp,&remote)&&
    !mbedtls_ecdh_gen_public(&grp,&priv,&own,rng,nullptr)&&
    !mbedtls_ecp_point_write_binary(&grp,&own,MBEDTLS_ECP_PF_UNCOMPRESSED,&used,local,sizeof(local))&&used==65&&
    !mbedtls_ecdh_compute_shared(&grp,&z,&remote,&priv,rng,nullptr)&&
    !mbedtls_mpi_write_binary(&z,shared,sizeof(shared));
  if(ok){
    pub=hex(local,65);
    String transcript=String("tactula-pair-v2|")+device+"|"+request+"|"+app+"|"+pub;
    mbedtls_md_context_t ctx;mbedtls_md_init(&ctx);
    const auto* md=mbedtls_md_info_from_type(MBEDTLS_MD_SHA256);
    ok=pub.length()==130&&md&&!mbedtls_md_setup(&ctx,md,0)&&!mbedtls_md_starts(&ctx)&&
      !mbedtls_md_update(&ctx,shared,sizeof(shared))&&!mbedtls_md_update(&ctx,(const uint8_t*)transcript.c_str(),transcript.length())&&!mbedtls_md_finish(&ctx,hash);
    mbedtls_md_free(&ctx);
    if(ok){key=hex(hash,32);String mac=proof(key,"code");ok=mac.length()==64;
      if(ok){
        // 12 decimal digits (about 40 bits), grouped for visual comparison.
        const unsigned long long number=strtoull(mac.substring(0,12).c_str(),nullptr,16)%1000000000000ULL;
        char text[13];snprintf(text,sizeof(text),"%012llu",number);
        String raw(text);code=raw.substring(0,4)+"-"+raw.substring(4,8)+"-"+raw.substring(8);
      }
    }
  }
  mbedtls_mpi_free(&z);mbedtls_mpi_free(&priv);mbedtls_ecp_point_free(&own);mbedtls_ecp_point_free(&remote);mbedtls_ecp_group_free(&grp);
  mbedtls_platform_zeroize(shared,sizeof(shared));mbedtls_platform_zeroize(hash,sizeof(hash));
  return ok;
}
}
