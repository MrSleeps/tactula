#include "deck_extension_verify.h"
#include "psram_json.h"
#include <LittleFS.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>
#include <cstring>
namespace deck {
namespace {
// Official Tactula Extensions publisher trust anchor.
// SHA256(SPKI DER): e33aacee2896d93954bbebf1d68049a3326d36426d563170e9caeecd652f6e3f
constexpr char EXTENSION_PUBLIC_KEY[] =
    "-----BEGIN PUBLIC KEY-----\n"
    "MFkwEwYHKoZIzj0CAQYIKoZIzj0DAQcDQgAE206Jz9OnO35MHP0YNTkO0jYJou5w\n"
    "2gjrqlpVXTH2ozvGAscUja2bk+r3pUcSlRox3DxylNb6xcKpmWpxd3mZ1A==\n"
    "-----END PUBLIC KEY-----\n";
int nibble(char c){return c>='0'&&c<='9'?c-'0':c>='a'&&c<='f'?c-'a'+10:c>='A'&&c<='F'?c-'A'+10:-1;}
bool unhex(const char* s,uint8_t* out,size_t n){
 if(!s||strlen(s)!=n*2)return false;
 for(size_t i=0;i<n;++i){int a=nibble(s[2*i]),b=nibble(s[2*i+1]);if(a<0||b<0)return false;out[i]=(a<<4)|b;}return true;
}
}
bool verifyExtensionEnvelope(const String& envelope,const char* publicPem,JsonDocument& payload,String& error){
 payload.clear();
 if(!publicPem||!*publicPem){error="Extension trust key not provisioned";return false;}
 if(envelope.length()>32768){error="Signed envelope too large";return false;}
 // Signed catalogue envelopes can approach 32 KiB. Keep their parsed
 // payload strings out of the internal heap used by networking and LVGL.
 JsonDocument doc(psramJson());
 const auto parsed=deserializeJson(doc,envelope);
 if(parsed==DeserializationError::NoMemory||doc.overflowed()){error="Insufficient memory for signed envelope";return false;}
 if(parsed||!doc["payload"].is<const char*>()||!doc["signature"].is<const char*>()){error="Invalid signed envelope";return false;}
 const char* raw=doc["payload"];const char* hex=doc["signature"];
 size_t n=strlen(hex)/2;uint8_t sig[80],hash[32];
 if(n<8||n>sizeof(sig)||!unhex(hex,sig,n)){error="Invalid signature encoding";return false;}
 mbedtls_pk_context pk;mbedtls_pk_init(&pk);
 int rc=mbedtls_pk_parse_public_key(&pk,reinterpret_cast<const unsigned char*>(publicPem),strlen(publicPem)+1);
 if(!rc&&(!mbedtls_pk_can_do(&pk,MBEDTLS_PK_ECDSA)||mbedtls_pk_get_bitlen(&pk)!=256))rc=-1;
 if(!rc)rc=mbedtls_sha256(reinterpret_cast<const unsigned char*>(raw),strlen(raw),hash,0);
 if(!rc)rc=mbedtls_pk_verify(&pk,MBEDTLS_MD_SHA256,hash,sizeof(hash),sig,n);
 mbedtls_pk_free(&pk);
 if(rc){error="Extension signature verification failed";return false;}
 const auto decoded=deserializeJson(payload,raw);
 if(decoded==DeserializationError::NoMemory||payload.overflowed()){payload.clear();error="Insufficient memory for signed payload";return false;}
 if(decoded||!payload.is<JsonObject>()||payload["schema"].as<int>()!=1){payload.clear();error="Unsupported signed payload";return false;}
 return true;
}
bool verifyOfficialExtensionEnvelope(const String& envelope,JsonDocument& payload,String& error){
 return verifyExtensionEnvelope(envelope,EXTENSION_PUBLIC_KEY,payload,error);
}
bool verifyExtensionFile(const char* path,size_t expectedSize,const char* expectedSha256,String& error){
 uint8_t expected[32],actual[32],buf[1024];
 if(!expectedSize||expectedSize>512u*1024u||!unhex(expectedSha256,expected,32)){error="Invalid signed file metadata";return false;}
 File f=LittleFS.open(path,"r");
 if(!f||f.size()!=expectedSize){error="Extension file size mismatch";return false;}
 mbedtls_sha256_context ctx;mbedtls_sha256_init(&ctx);
 int rc=mbedtls_sha256_starts(&ctx,0);size_t total=0;
 while(!rc&&total<expectedSize){size_t want=expectedSize-total;if(want>sizeof(buf))want=sizeof(buf);size_t n=f.read(buf,want);if(n!=want){rc=-1;break;}rc=mbedtls_sha256_update(&ctx,buf,n);total+=n;}
 if(!rc)rc=mbedtls_sha256_finish(&ctx,actual);
 mbedtls_sha256_free(&ctx);f.close();
 if(rc||total!=expectedSize||memcmp(expected,actual,32)){error="Extension SHA-256 verification failed";return false;}
 return true;
}
}
