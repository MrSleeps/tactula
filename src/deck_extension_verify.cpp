#include "deck_extension_verify.h"
#include "psram_json.h"
#include <LittleFS.h>
#include <mbedtls/pk.h>
#include <mbedtls/sha256.h>
#include <cstring>
#include "crash_log.h"
#if defined(BOARD_IS_JC8012P4A1C) && !defined(BOARD_IS_WAVESHARE_7B)
#include "extension_sha256_software.h"
#include <atomic>
#endif
namespace deck {
namespace {
#if defined(BOARD_IS_JC8012P4A1C) && !defined(BOARD_IS_WAVESHARE_7B)
std::atomic<bool> softwareSha{true};
#endif
class ExtensionHasher {
#if defined(BOARD_IS_JC8012P4A1C) && !defined(BOARD_IS_WAVESHARE_7B)
  const bool software=softwareSha.load();
  extension_crypto::SoftwareSha256 sw;
#endif
  mbedtls_sha256_context hw;
public:
  ExtensionHasher(){mbedtls_sha256_init(&hw);}
  ~ExtensionHasher(){mbedtls_sha256_free(&hw);}
  const char* mode() const {
#if defined(BOARD_IS_JC8012P4A1C) && !defined(BOARD_IS_WAVESHARE_7B)
    if(software)return "software";
#endif
    return "hardware";
  }
  int start(){
#if defined(BOARD_IS_JC8012P4A1C) && !defined(BOARD_IS_WAVESHARE_7B)
    if(software)return extension_crypto::softwareSha256SelfTest()?0:-1;
#endif
    return mbedtls_sha256_starts(&hw,0);
  }
  int update(const uint8_t* p,size_t n){
#if defined(BOARD_IS_JC8012P4A1C) && !defined(BOARD_IS_WAVESHARE_7B)
    if(software){sw.update(p,n);return 0;}
#endif
    return mbedtls_sha256_update(&hw,p,n);
  }
  int finish(uint8_t out[32]){
#if defined(BOARD_IS_JC8012P4A1C) && !defined(BOARD_IS_WAVESHARE_7B)
    if(software){sw.finish(out);return 0;}
#endif
    return mbedtls_sha256_finish(&hw,out);
  }
};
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
#if defined(BOARD_IS_JC8012P4A1C) && !defined(BOARD_IS_WAVESHARE_7B)
bool extensionSoftwareSha(){return softwareSha.load();}
void extensionSetSoftwareSha(bool software){softwareSha.store(software);}
#endif
int extensionSha256(const uint8_t* data,size_t length,uint8_t digest[32]){
  ExtensionHasher hash;
  extensionCrashTrace("buffer hash begin",hash.mode(),length);
  int rc=hash.start();
  if(!rc)rc=hash.update(data,length);
  if(!rc)rc=hash.finish(digest);
  extensionCrashTrace(rc?"buffer hash failed":"buffer hash OK",hash.mode(),length);
  return rc;
}
bool verifyExtensionEnvelope(const String& envelope,const char* publicPem,JsonDocument& payload,String& error){
 payload.clear();
 if(!publicPem||!*publicPem){error="Extension trust key not provisioned";return false;}
 if(envelope.length()>32768){error="Signed envelope too large";return false;}
 // Guition-only diagnostic: move the temporary signed envelope (the
 // exact bytes passed to crypto) back into internal RAM. Leave decoded
 // catalogue/inventory caches and other boards' allocators unchanged.
 JsonDocument doc(extensionEnvelopeJson());
#if defined(BOARD_IS_JC8012P4A1C) && !defined(BOARD_IS_WAVESHARE_7B)
 extensionCrashTrace("envelope internal RAM","",envelope.length());
#endif
 const auto parsed=deserializeJson(doc,envelope);
 if(parsed==DeserializationError::NoMemory||doc.overflowed()){
   extensionCrashTrace("envelope allocation failed","",envelope.length());
   error="Insufficient memory for signed envelope";return false;
 }
 if(parsed||!doc["payload"].is<const char*>()||!doc["signature"].is<const char*>()){error="Invalid signed envelope";return false;}
 const char* raw=doc["payload"];const char* hex=doc["signature"];
 size_t n=strlen(hex)/2;uint8_t sig[80],hash[32];
 if(n<8||n>sizeof(sig)||!unhex(hex,sig,n)){error="Invalid signature encoding";return false;}
 mbedtls_pk_context pk;mbedtls_pk_init(&pk);
 int rc=mbedtls_pk_parse_public_key(&pk,reinterpret_cast<const unsigned char*>(publicPem),strlen(publicPem)+1);
 if(!rc&&(!mbedtls_pk_can_do(&pk,MBEDTLS_PK_ECDSA)||mbedtls_pk_get_bitlen(&pk)!=256))rc=-1;
 if(!rc){
   extensionCrashTrace("manifest hash begin","",strlen(raw));
   rc=extensionSha256(reinterpret_cast<const uint8_t*>(raw),strlen(raw),hash);
 }
 if(!rc){
   extensionCrashTrace("ECDSA verify begin");
   rc=mbedtls_pk_verify(&pk,MBEDTLS_MD_SHA256,hash,sizeof(hash),sig,n);
   extensionCrashTrace(rc?"ECDSA verify failed":"ECDSA verify OK");
 }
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
 ExtensionHasher ctx;
 const char* fileId=strrchr(path,'/');fileId=fileId?fileId+1:path;
 const bool software=strcmp(ctx.mode(),"software")==0;
 extensionCrashTrace(software?"ELF SW hash begin":"ELF HW hash begin",fileId,expectedSize);
 int rc=ctx.start();size_t total=0;
 while(!rc&&total<expectedSize){
   size_t want=expectedSize-total;if(want>sizeof(buf))want=sizeof(buf);
   size_t n=f.read(buf,want);if(n!=want){rc=-1;break;}
   extensionCrashTrace(software?"ELF SW hash update":"ELF HW hash update",fileId,total);
   rc=ctx.update(buf,n);total+=n;
 }
 if(!rc){extensionCrashTrace(software?"ELF SW hash finish":"ELF HW hash finish",fileId,total);rc=ctx.finish(actual);}
 f.close();
 extensionCrashTrace(rc?"ELF hash failed":"ELF hash calculated",fileId,total);
 if(rc||total!=expectedSize||memcmp(expected,actual,32)){error="Extension SHA-256 verification failed";return false;}
 return true;
}
}
