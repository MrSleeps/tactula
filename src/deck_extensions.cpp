#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
#include "deck_extensions.h"
#include "deck_extension_policy.h"
#include "deck_extension_verify.h"
#include "crash_log.h"
#include "deck_native.h"
#include "deck_config.h"
#include "deck_panel.h"
#include "debug_log.h"
#include "config.h"
#include "firmware_mirror_ca.h"
#include "psram_json.h"
#include <LittleFS.h>
#include <HTTPClient.h>
#include <WiFiClientSecure.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>
#include <atomic>
#include <esp_heap_caps.h>
#include <mbedtls/sha256.h>
#include <cstring>
#include <time.h>
#include <utility>
#include <vector>
namespace deck {
namespace {
#if defined(BOARD_IS_JC8012P4A1C)
constexpr char URL[]="https://raw.githubusercontent.com/MrSleeps/tactula-Extensions/main/catalogue-esp32p4.json";
#else
constexpr char URL[]="https://raw.githubusercontent.com/MrSleeps/tactula-Extensions/main/catalogue.json";
#endif
#if defined(BOARD_IS_JC8012P4A1C)
constexpr char CACHE[]="/extensions-catalogue-p4.json";
#else
constexpr char CACHE[]="/extensions-catalogue.json";
#endif
constexpr char DOWNLOAD[]="/extensions-download.tmp";
constexpr char STAGE[]="/native-module.tmp";
constexpr size_t MAX_ENVELOPE=32768;
std::atomic<int> state{0}; // 0 idle, 1 network worker, 2 ready, 3 failed
String action,id,detail,jobCatalogue,jobManifest;
// Worker-owned until state publishes completion; only the owner consumes these.
JsonDocument jobDecoded(psramJson());
std::vector<String> jobInvalidInstalled;
// The local index is a derived presentation cache, never a trust anchor.
constexpr char INVENTORY[]="/extensions-inventory.json";
JsonDocument statusCatalogue(psramJson()), indexedInstalled(psramJson());
bool statusCatalogueValid=false, catalogueLoaded=false, indexReady=false;
uint32_t inventoryRevision=1, indexedRevision=0, indexedNativeRevision=0, statusEpoch=1;
std::atomic<int> indexState{0}; // 0 idle, 1 worker, 2 ready, 3 failed
uint32_t indexJobRevision=0,indexJobNativeRevision=0,indexRetryAt=0;
bool indexLoadCatalogue=false,indexJobCatalogueValid=false;
JsonDocument indexJobNative(psramJson()),indexJobInstalled(psramJson()),indexJobCatalogue(psramJson());
String indexJobStored,indexJobSerialized,indexJobCatalogueRaw;
// Exact signed bytes are retained for the owner-task start/rollback trust cache.
// Never trust the derived inventory JSON for authorization.
String trustedCatalogueRaw;
String statusResponse;
uint32_t responseEpoch=0,responseMenuRevision=0;
bool responseBusy=false,responseReady=false;
void pollInventory();
#if defined(BOARD_IS_WAVESHARE_7B)
// The network worker stages binary bytes in PSRAM; only the owner task
// writes the verified extension to LittleFS. The state release/acquire
// handoff transfers ownership of this buffer to extensionPoll().
String scanoutTrace;
uint8_t* jobBinary=nullptr;
size_t jobBinarySize=0;
void clearJobBinary(){heap_caps_free(jobBinary);jobBinary=nullptr;jobBinarySize=0;}
#endif
bool lastSuccess=false;
bool installAction(){return action=="install"||action=="migrate";}
bool transitioning=false;
bool catalogueReady=false;
String activating;
String base(const String& key){return "/native-modules/"+key+".elf";}
String meta(const String& key){return "/extension-"+key+".json";}
String pending(const String& key){return "/extension-"+key+".pending";}
String previous(const String& key){return base(key)+".previous";}
String previousMeta(const String& key){return meta(key)+".previous";}
bool validId(const String& s){if(!s.length()||s.length()>31||s=="legacy")return false;for(size_t i=0;i<s.length();++i){char c=s[i];if(!((c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='-'||c=='_'))return false;}return true;}
bool fail(String& e,const char* s){e=s;return false;}
#if defined(BOARD_IS_WAVESHARE_7B)
// Keep the last completed frame scanning while flash is being modified.
// Do not turn off the backlight or suspend the DSI refresh interrupt.
struct ExtensionScanoutHold {
 const char* phase;
 uint32_t started;
 explicit ExtensionScanoutHold(const char* p):phase(p),started(millis()){
   scanoutTrace=String(phase)+": hold requested at "+String(started);
   panelBeginScanoutHold(ScanoutHold::Static);
   scanoutTrace+="; hold active at "+String(millis());
   debugSerial.printf("Extension flash begin: %s at %lu ms\n",phase,(unsigned long)started);
 }
 ~ExtensionScanoutHold(){
   panelEndScanoutHold();
   scanoutTrace+="; released at "+String(millis())+"; duration "+String(millis()-started)+" ms";
   debugSerial.printf("Extension flash end: %s after %lu ms\n",phase,(unsigned long)(millis()-started));
 }
};
#endif
enum class TextReadError { None, Open, Size, Memory, ShortRead, EmbeddedNul };
bool readText(const String& path,String& out,TextReadError* error=nullptr){
 out="";
 if(error)*error=TextReadError::None;
 const auto failed=[&](TextReadError reason){
   out="";
   if(error)*error=reason;
   return false;
 };
 File f=LittleFS.open(path,"r");
 if(!f||f.isDirectory())return failed(TextReadError::Open);
 const size_t n=f.size();
 if(!n||n>MAX_ENVELOPE)return failed(TextReadError::Size);
 // Reserve once and read blocks, not Stream::readString()'s timed
 // byte-at-a-time reads. Never pass an incomplete envelope to verification.
 if(!out.reserve(n))return failed(TextReadError::Memory);
 char chunk[513];
 size_t left=n;
 while(left){
   const size_t want=left<sizeof(chunk)-1?left:sizeof(chunk)-1;
   if(f.read(reinterpret_cast<uint8_t*>(chunk),want)!=want)return failed(TextReadError::ShortRead);
   if(memchr(chunk,0,want))return failed(TextReadError::EmbeddedNul);
   chunk[want]=0;
   if(!out.concat(chunk))return failed(TextReadError::Memory);
   left-=want;
 }
 if(out.length()!=n)return failed(TextReadError::ShortRead);
 return true;
}
bool writeText(const String& path,const String& data){
 String tmp=path+".tmp";File f=LittleFS.open(tmp,"w");if(!f)return false;
 size_t n=f.print(data);f.close();if(n!=data.length()||!LittleFS.rename(tmp,path)){LittleFS.remove(tmp);return false;}return true;
}
bool copyFile(const String& from,const String& to){
 File a=LittleFS.open(from,"r");if(!a||!a.size()||a.size()>NATIVE_MAX_ELF_BYTES)return false;
 File b=LittleFS.open(to,"w");if(!b)return false;
 uint8_t buf[1024];size_t remaining=a.size();bool ok=true;
 while(remaining){size_t want=remaining>sizeof(buf)?sizeof(buf):remaining;size_t n=a.read(buf,want);if(n!=want||b.write(buf,n)!=n){ok=false;break;}remaining-=n;}
 a.close();b.close();if(!ok)LittleFS.remove(to);return ok;
}
// The publisher embeds signed release envelopes, not bare release objects.
bool decodeCatalogue(const String& raw,JsonDocument& d,String& e){
 if(!verifyOfficialExtensionEnvelope(raw,d,e))return false;
 if(!d["extensions"].is<JsonArray>()||d["extensions"].size()>64)return fail(e,"Invalid catalogue extension list");
 for(JsonVariant item:d["extensions"].as<JsonArray>()){
   String envelope;
   const size_t size=measureJson(item);
   if(!size||size>MAX_ENVELOPE||!envelope.reserve(size)||serializeJson(item,envelope)!=size)return fail(e,"Insufficient memory for release envelope");
   JsonDocument release(psramJson());
   if(!verifyOfficialExtensionEnvelope(envelope,release,e))return false;
   if(!item.set(release.as<JsonVariantConst>())||d.overflowed())return fail(e,"Cannot decode signed release");
   vTaskDelay(1);
 }
 return true;
}
bool cached(JsonDocument& d,String& raw){
 String e;
 if(!readText(CACHE,raw))return false;
 if(statusCatalogueValid&&trustedCatalogueRaw.length()&&raw==trustedCatalogueRaw)
   return d.set(statusCatalogue.as<JsonVariantConst>())&&!d.overflowed();
 // First boot use (if the index worker has not finished), or changed bytes:
 // verify the complete signed catalogue before caching any trust decision.
 if(!decodeCatalogue(raw,d,e)||d.overflowed())return false;
 if(statusCatalogue.set(d.as<JsonVariantConst>())&&!statusCatalogue.overflowed()){
   trustedCatalogueRaw=raw;
   statusCatalogueValid=true;catalogueLoaded=true;++statusEpoch;
 }else{trustedCatalogueRaw="";statusCatalogueValid=false;catalogueLoaded=false;++statusEpoch;}
 return true;
}
bool accepted(const String& raw,JsonDocument& d,String& e){
 if(!decodeCatalogue(raw,d,e))return false;
 String prior;uint64_t floor=0;
 if(LittleFS.exists(CACHE)){
   if(!readText(CACHE,prior))return fail(e,"Stored catalogue invalid");
   // Identical bytes have already passed full signature verification above.
   if(prior==raw)floor=d["sequence"].as<uint64_t>();
   else{
     // Only the signed outer payload is needed to recover the durable
     // anti-rollback floor. The previous nested releases need not be decoded
     // again: the outer signature authenticates their bytes and sequence.
     JsonDocument old(psramJson());
     if(!verifyOfficialExtensionEnvelope(prior,old,e)||old.overflowed()||
        strcmp(old["kind"]|"","tactula-catalogue")||!old["sequence"].is<uint64_t>()||!old["sequence"].as<uint64_t>())return fail(e,"Stored catalogue invalid");
     floor=old["sequence"].as<uint64_t>();
   }
 }
 if(!extensionCataloguePolicy(d.as<JsonVariantConst>(),time(nullptr),floor,e))return false;
 if(floor&&d["sequence"].as<uint64_t>()==floor&&raw!=prior)return fail(e,"Conflicting catalogue sequence");
 return true;
}
JsonVariantConst entry(const JsonDocument& d,const String& key){for(JsonVariantConst r:d["extensions"].as<JsonArrayConst>())if(key==r["id"].as<const char*>())return r;return JsonVariantConst();}
bool manifest(const String& path,const String& key,JsonDocument& d,String& raw,String& e){
 TextReadError readError=TextReadError::None;
 if(!readText(path,raw,&readError)){
   switch(readError){
     case TextReadError::Open:return fail(e,"Missing or unreadable installed manifest (open failed)");
     case TextReadError::Size:return fail(e,"Missing or unreadable installed manifest (empty or oversized)");
     case TextReadError::Memory:return fail(e,"Insufficient memory for installed manifest");
     case TextReadError::ShortRead:return fail(e,"Missing or unreadable installed manifest (short read)");
     case TextReadError::EmbeddedNul:return fail(e,"Missing or unreadable installed manifest (embedded NUL)");
     default:return fail(e,"Missing or unreadable installed manifest");
   }
 }
 if(!verifyOfficialExtensionEnvelope(raw,d,e))return false;
 if(!extensionReleasePolicy(d.as<JsonVariantConst>(),FW_VERSION,e))return false;
 if(key!=d["id"].as<const char*>())return fail(e,"Installed manifest ID mismatch");
 return true;
}
bool permitted(const String& key,const String& m,const String& bin,String& e){
 JsonDocument r(psramJson()),c(psramJson());String raw,cat;
 extensionCrashTrace("verify manifest",key.c_str());
 if(!manifest(m,key,r,raw,e))return false;
 extensionCrashTrace("verify catalogue",key.c_str());
 if(!cached(c,cat))return fail(e,"Verified catalogue unavailable");
 if(extensionRevoked(c.as<JsonVariantConst>(),r["sha256"].as<const char*>()))return fail(e,"Extension revoked");
 extensionCrashTrace("verify ELF",key.c_str());
 const bool ok=verifyExtensionFile(bin.c_str(),r["size"].as<size_t>(),r["sha256"].as<const char*>(),e);
 extensionCrashTrace(ok?"verified ELF":"ELF rejected",key.c_str());
 return ok;
}
// Managed ELF/manifest writes are serialized by extensionBusy() and the
// native manager's signed-release guard. Read all installed managed releases,
// including stopped ones, so a start during refresh cannot evade revocation.
// Never call the native runtime from this worker.
bool collectInvalidInstalled(JsonVariantConst catalogue,String& e){
 jobInvalidInstalled.clear();
 if(!LittleFS.exists("/native-modules"))return true;
 File dir=LittleFS.open("/native-modules","r");
 if(!dir||!dir.isDirectory())return fail(e,"Cannot read installed extensions");
 for(File f=dir.openNextFile();f;f=dir.openNextFile()){
   String key=f.name();const bool directory=f.isDirectory();f.close();
   int slash=key.lastIndexOf('/');if(slash>=0)key=key.substring(slash+1);
   if(directory||!key.endsWith(".elf"))continue;
   key.remove(key.length()-4);
   if(!validId(key)||!extensionManaged(key))continue;
   JsonDocument release(psramJson());String raw,why;
   const bool recovery=LittleFS.exists(pending(key));
   const bool validManifest=!recovery&&manifest(meta(key),key,release,raw,why);
   if(!validManifest&&!recovery&&why.startsWith("Insufficient memory"))return fail(e,"Insufficient memory to check installed extensions");
   if(recovery||!validManifest||
      extensionRevoked(catalogue,release["sha256"].as<const char*>())||
      !verifyExtensionFile(base(key).c_str(),release["size"].as<size_t>(),release["sha256"].as<const char*>(),why)){
     jobInvalidInstalled.push_back(key);
     if(jobInvalidInstalled.back()!=key)return fail(e,"Insufficient revocation result memory");
   }
   vTaskDelay(1);
 }
 return true;
}
bool fetch(const String& url,size_t limit,String* out,const char* file,String& e,uint8_t* binary=nullptr){
 WiFiClientSecure tls;tls.setCACert(FIRMWARE_MIRROR_CA);tls.setHandshakeTimeout(8);
 HTTPClient http;http.setConnectTimeout(5000);http.setTimeout(10000);http.setFollowRedirects(HTTPC_DISABLE_FOLLOW_REDIRECTS);
 if(!http.begin(tls,url))return fail(e,"Cannot open HTTPS connection");
 int code=http.GET(),size=http.getSize();
 if(code!=200||size<=0||static_cast<size_t>(size)>limit||((file||binary)&&static_cast<size_t>(size)!=limit)){http.end();return fail(e,"HTTPS response or length rejected");}
 File f;if(file){f=LittleFS.open(file,"w");if(!f){http.end();return fail(e,"Cannot stage download");}}
 if(out){*out="";if(!out->reserve(size)){http.end();return fail(e,"Insufficient download memory");}}
 auto* stream=http.getStreamPtr();uint8_t buf[1024];size_t remaining=size;uint32_t last=millis(),start=last;bool ok=true;
 while(remaining){
   if(millis()-last>10000||millis()-start>90000){ok=false;break;}
   int avail=stream->available();if(avail<=0){if(!http.connected()){ok=false;break;}vTaskDelay(pdMS_TO_TICKS(10));continue;}
   size_t n=remaining;if(n>sizeof(buf))n=sizeof(buf);if(n>static_cast<size_t>(avail))n=avail;
   int got=stream->read(buf,n);if(got<=0){ok=false;break;}
   if(file&&f.write(buf,got)!=static_cast<size_t>(got)){ok=false;break;}
   if(binary)memcpy(binary+static_cast<size_t>(size)-remaining,buf,got);
   if(out&&!out->concat(reinterpret_cast<const char*>(buf),got)){ok=false;break;}
   remaining-=got;last=millis();
 }
 if(f)f.close();http.end();
 if(!ok||remaining){if(file)LittleFS.remove(file);return fail(e,"Incomplete HTTPS download");}return true;
}
void refreshCheckpoint(const char* phase){
 debugSerial.printf("Extensions: %s; internal=%u largest=%u PSRAM=%u stack=%u\n",phase,
   (unsigned)heap_caps_get_free_size(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
   (unsigned)heap_caps_get_largest_free_block(MALLOC_CAP_INTERNAL|MALLOC_CAP_8BIT),
   (unsigned)heap_caps_get_free_size(MALLOC_CAP_SPIRAM),
   (unsigned)uxTaskGetStackHighWaterMark(nullptr));
}
void worker(void*){
 bool ok=false;
 {
 String e;JsonDocument c(psramJson()),r(psramJson());
 refreshCheckpoint("download catalogue");
 ok=fetch(URL,MAX_ENVELOPE,&jobCatalogue,nullptr,e);
 if(ok){refreshCheckpoint("verify catalogue");ok=accepted(jobCatalogue,c,e);}
 if(ok){refreshCheckpoint("verify installed extensions");ok=collectInvalidInstalled(c.as<JsonVariantConst>(),e);}
 refreshCheckpoint(ok?"catalogue verified":"catalogue check failed");
 catalogueReady=ok;
 if(ok&&installAction()){
   auto a=entry(c,id);
   if(a.isNull())ok=fail(e,"Extension not listed");
   if(ok)ok=extensionReleasePolicy(a,FW_VERSION,e);
   if(ok&&extensionRevoked(c.as<JsonVariantConst>(),a["sha256"].as<const char*>()))ok=fail(e,"Extension revoked");
   if(ok){String url=a["url"].as<const char*>();url=url.substring(0,url.lastIndexOf('/')+1)+"manifest.json";
     ok=fetch(url,MAX_ENVELOPE,&jobManifest,nullptr,e)&&verifyOfficialExtensionEnvelope(jobManifest,r,e)&&extensionReleaseMatches(a,r.as<JsonVariantConst>(),e);}
   if(ok){
     size_t n=r["size"].as<size_t>();
#if defined(BOARD_IS_WAVESHARE_7B)
     jobBinary=static_cast<uint8_t*>(heap_caps_malloc(n,MALLOC_CAP_SPIRAM|MALLOC_CAP_8BIT));
     if(!jobBinary)ok=fail(e,"Insufficient PSRAM to stage extension");
     else{
       jobBinarySize=n;
       ok=fetch(r["url"].as<const char*>(),n,nullptr,nullptr,e,jobBinary);
       if(ok){
         uint8_t digest[32];char hex[65]={};
         if(extensionSha256(jobBinary,n,digest))ok=fail(e,"Extension SHA-256 calculation failed");
         else{
           for(size_t i=0;i<32;++i)snprintf(hex+i*2,3,"%02x",(unsigned)digest[i]);
           if(strcmp(hex,r["sha256"].as<const char*>()))ok=fail(e,"Extension SHA-256 verification failed");
         }
       }
     }
#else
     ok=fetch(r["url"].as<const char*>(),n,nullptr,DOWNLOAD,e)&&verifyExtensionFile(DOWNLOAD,n,r["sha256"].as<const char*>(),e);
#endif
   }
 }
 if(catalogueReady)jobDecoded=std::move(c);
 detail=std::move(e);
 } // Destroy worker-local documents/strings before deleting the FreeRTOS task.
 state.store(ok?2:3,std::memory_order_release);vTaskDelete(nullptr);
}
bool running(const String& key){return nativeIsRunning(key);}
void enforceRevocations(){
 // Verification used the accepted catalogue in the worker. Only the owner
 // may stop/unload native modules; stopping an already stopped module is harmless.
 for(const String& key:jobInvalidInstalled){
   debugSerial.printf("Extensions: stopping invalid or revoked module %s\n",key.c_str());
   String ignored;nativeStop(key,ignored);
 }
}
static void extensionPhase(const char* phase){
#if defined(BOARD_IS_WAVESHARE_7B)
 debugSerial.printf("Extension transaction: %s at %lu ms\n",phase,(unsigned long)millis());
#endif
}
bool restore(const String& key,String& e){
 if(!permitted(key,previousMeta(key),previous(key),e))return false;
 String raw;if(!readText(previousMeta(key),raw)||!copyFile(previous(key),STAGE))return fail(e,"Cannot stage previous version");
 String ignored;if(running(key)&&!nativeStop(key,e))return false;
 if(!writeText(pending(key),"rollback")||!writeText(meta(key),raw))return fail(e,"Cannot write rollback journal");
 extensionPhase("replace ELF");
 transitioning=true;bool ok=nativeInstall(key,e);transitioning=false;
 if(!ok)return false;
 if(!LittleFS.remove(pending(key)))return fail(e,"Cannot clear rollback journal");
 return true;
}
bool install(String& e){
 extensionPhase("validate release");
 JsonDocument r(psramJson());if(!verifyOfficialExtensionEnvelope(jobManifest,r,e))return false;
 String key=id;bool existing=LittleFS.exists(base(key)),managed=extensionManaged(key);
 if(key!=r["id"].as<const char*>())return fail(e,"Signed manifest ID mismatch");
 const bool migration=existing&&!managed&&action=="migrate";
 const String manualBackup=base(key)+".manual-backup";
 if(action=="migrate"&&(!existing||managed))return fail(e,"Manual installation no longer available; refresh");
 if(existing&&!managed){
   // Identical bytes need only a verified manifest; never overwrite silently.
   if(verifyExtensionFile(base(key).c_str(),r["size"].as<size_t>(),r["sha256"].as<const char*>(),e)){
     if(!writeText(meta(key),jobManifest))return fail(e,"Cannot persist verified manifest");
     if(!extensionManaged(key)||!permitted(key,meta(key),base(key),e))
       return fail(e,"Verified manifest could not be read back");
     return true;
   }
   if(!migration)return fail(e,"Manual binary differs; choose Switch to repository version");
   if(LittleFS.exists(manualBackup))return fail(e,"Manual backup already exists; recovery required");
   if(!copyFile(base(key),manualBackup))return fail(e,"Cannot back up manual module");
 }
 if(LittleFS.exists(pending(key)))return fail(e,"Interrupted installation; use rollback or uninstall");
 if(existing&&!migration){
   JsonDocument old(psramJson());String raw;
   if(!manifest(meta(key),key,old,raw,e))return false;
   if(r["sequence"].as<uint64_t>()<=old["sequence"].as<uint64_t>())return fail(e,"Release is not newer than installed version");
   if(!verifyExtensionFile(base(key).c_str(),old["size"].as<size_t>(),old["sha256"].as<const char*>(),e))return false;
   extensionPhase("write rollback backup");
   if(!copyFile(base(key),previous(key)+".tmp")||!writeText(previousMeta(key)+".next",raw))return fail(e,"Cannot stage previous version");
   extensionPhase("commit rollback backup");
   if(!LittleFS.rename(previous(key)+".tmp",previous(key))||!LittleFS.rename(previousMeta(key)+".next",previousMeta(key)))return fail(e,"Cannot retain previous version");
 }
#if defined(BOARD_IS_WAVESHARE_7B)
 if(!LittleFS.rename(DOWNLOAD,STAGE)){if(migration)LittleFS.remove(manualBackup);return fail(e,"Cannot stage verified binary");}
#else
 if(!copyFile(DOWNLOAD,STAGE)){if(migration)LittleFS.remove(manualBackup);return fail(e,"Cannot stage verified binary");}
#endif
 String savedConfig;{JsonDocument inventory(psramJson());deserializeJson(inventory,nativeStatus());for(JsonVariantConst m:inventory["modules"].as<JsonArrayConst>())if(key==m["installed_id"].as<const char*>())savedConfig=m["saved_config"]|"";}
 bool wasRunning=running(key);
#if defined(BOARD_IS_WAVESHARE_7B)
 scanoutTrace+="; stop at "+String(millis());
 debugSerial.printf("Extension phase: stop %s at %lu ms\n",key.c_str(),(unsigned long)millis());
#endif
 if(wasRunning&&!nativeStop(key,e)){if(migration)LittleFS.remove(manualBackup);return false;}
 extensionPhase("write journal and manifest");
 if(!writeText(pending(key),migration?"migration":"install")||!writeText(meta(key),jobManifest)){
   if(migration){
     LittleFS.remove(meta(key));
     if(!LittleFS.exists(pending(key))||LittleFS.remove(pending(key))){
       LittleFS.remove(manualBackup);
       if(wasRunning){String ignored;nativeStart(ignored,savedConfig,key);}
     }
   }
   return fail(e,"Cannot persist installation journal");
 }
 transitioning=true;bool ok=nativeInstall(key,e);transitioning=false;
 if(ok){
 #if defined(BOARD_IS_WAVESHARE_7B)
   scanoutTrace+="; start at "+String(millis());
   debugSerial.printf("Extension phase: start %s at %lu ms\n",key.c_str(),(unsigned long)millis());
 #endif
   activating=key;ok=extensionMayStart(key,e)&&nativeStart(e,savedConfig,key);activating="";
   if(ok&&!existing)ok=nativeConfigure(key,true,savedConfig,e);
   extensionPhase("verify installed release and clear journal");
   if(ok&&extensionManaged(key)&&permitted(key,meta(key),base(key),e)&&LittleFS.remove(pending(key))){
     if(migration)LittleFS.remove(manualBackup);
     return true;
   }
   if(running(key)){String ignored;nativeStop(key,ignored);}
   if(ok)e="Cannot clear installation journal";
 }
 String original=e,why;
 if(migration){
   // The explicitly authorised switch failed. Restore the original manual
   // bytes without deleting settings; never expose them as verified.
   if(copyFile(manualBackup,STAGE)){
     transitioning=true;bool restored=nativeInstall(key,why);transitioning=false;
     if(restored&&(!LittleFS.exists(meta(key))||LittleFS.remove(meta(key)))&&LittleFS.remove(pending(key))){
       LittleFS.remove(manualBackup);
       if(wasRunning&&!nativeStart(why,savedConfig,key))original+="; manual module restored but restart failed: "+why;
       else original+="; original manual module restored";
       e=original;return false;
     }
   }
   writeText(pending(key),"migration failed");e=original+"; disabled, manual backup retained";return false;
 }
 if(existing&&restore(key,why)){if(wasRunning)nativeStart(why,savedConfig,key);e=original+"; previous release restored";}else{writeText(pending(key),"failed");e=original+"; extension disabled";}
 return false;
}
}
bool extensionTransitioning(){return transitioning;}
bool extensionBusy(){return state.load()!=0||indexState.load()!=0;}
bool extensionManaged(const String& key){return validId(key)&&(LittleFS.exists(meta(key))||LittleFS.exists(pending(key)));}
bool extensionMayStart(const String& key,String& e){
 if(!extensionManaged(key))return true;
 if(LittleFS.exists(pending(key))&&activating!=key)return fail(e,"Extension installation recovery required");
 return permitted(key,meta(key),base(key),e);
}
bool extensionRequest(const String& op,const String& key,String& e){
 if(!deckFsReady())return fail(e,"Storage unavailable");
 if(extensionBusy())return fail(e,"Extension operation already running");
 if(op!="refresh"&&!validId(key))return fail(e,"Invalid extension ID");
 if(op=="rollback"){
   ++inventoryRevision;++statusEpoch;
#if defined(BOARD_IS_WAVESHARE_7B)
   ExtensionScanoutHold hold("rollback");
#endif
   JsonDocument c(psramJson());String raw;
   if(!cached(c,raw)||!extensionCataloguePolicy(c.as<JsonVariantConst>(),time(nullptr),0,e))return fail(e,"Refresh verified catalogue before rollback");
   if(!restore(key,e))return false;detail="Previous version restored; start explicitly";return true;
 }
 if(op=="remove"){
   ++inventoryRevision;++statusEpoch;
#if defined(BOARD_IS_WAVESHARE_7B)
   ExtensionScanoutHold hold("remove");
#endif
   if(!extensionManaged(key))return fail(e,"Not a catalogue-managed extension");
   if(running(key)&&!nativeStop(key,e))return false;
   if(LittleFS.exists(base(key))&&!nativeRemove(key,e))return false;
   for(const String& p:{previous(key),previousMeta(key),String(base(key)+".manual-backup"),meta(key),pending(key)})if(LittleFS.exists(p)&&!LittleFS.remove(p))return fail(e,"Cannot remove extension metadata");
   detail="Extension uninstalled";return true;
 }
 if(op!="refresh"&&op!="install"&&op!="migrate")return fail(e,"Unknown extension operation");
 // Refuse a new extension before download or manifest/journal writes.
 // nativeInstall rechecks the same capacity at commit.
 if(op!="refresh"&&!nativeCanInstall(key,e))return false;
#if defined(BOARD_IS_WAVESHARE_7B)
 scanoutTrace="No scanout hold requested";
#endif
 ++statusEpoch;
 action=op;id=key;lastSuccess=false;detail="";jobCatalogue="";jobManifest="";jobDecoded.clear();jobInvalidInstalled.clear();catalogueReady=false;state.store(1);
 if(xTaskCreatePinnedToCore(worker,"extension_dl",8192,nullptr,1,nullptr,0)!=pdPASS){state.store(0);return fail(e,"Cannot start download worker");}
 return true;
}
namespace {
bool commitCatalogue(){
 String stored;
 if(readText(CACHE,stored)&&stored==jobCatalogue)return true;
#if defined(BOARD_IS_WAVESHARE_7B)
 ExtensionScanoutHold hold("catalogue flash write");
#endif
 return writeText(CACHE,jobCatalogue);
}
void finishInstall(String& e){
#if defined(BOARD_IS_WAVESHARE_7B)
 ExtensionScanoutHold hold("extension install commit");
 JsonDocument manifestDoc(psramJson());
 bool staged=jobBinary&&jobBinarySize&&verifyOfficialExtensionEnvelope(jobManifest,manifestDoc,e);
 if(staged){
   extensionPhase("write downloaded ELF");
   File f=LittleFS.open(DOWNLOAD,"w");
   if(!f)staged=fail(e,"Cannot stage verified download");
   else{
     size_t written=f.write(jobBinary,jobBinarySize);f.close();
     if(written!=jobBinarySize)staged=fail(e,"Incomplete extension flash write");
     else staged=verifyExtensionFile(DOWNLOAD,jobBinarySize,manifestDoc["sha256"].as<const char*>(),e);
   }
 }else if(!e.length())e="Verified download unavailable";
 extensionPhase("download staging complete");
 clearJobBinary();
 lastSuccess=staged&&install(e);
#else
 lastSuccess=install(e);
#endif
 if(LittleFS.exists(DOWNLOAD))LittleFS.remove(DOWNLOAD);
 if(LittleFS.exists(STAGE))LittleFS.remove(STAGE);
}
void cleanupFailedInstall(){
 if(!LittleFS.exists(DOWNLOAD)&&!LittleFS.exists(STAGE))return;
#if defined(BOARD_IS_WAVESHARE_7B)
 ExtensionScanoutHold hold("extension staging cleanup");
#endif
 if(LittleFS.exists(DOWNLOAD))LittleFS.remove(DOWNLOAD);
 if(LittleFS.exists(STAGE))LittleFS.remove(STAGE);
}
}
void extensionPoll(){
 // Keep checks user-initiated until the refresh crash is resolved on hardware.
 int s=state.load(std::memory_order_acquire);if(s==0){pollInventory();return;}if(s<2)return;
 const bool installing=installAction();
 const uint32_t commitStarted=millis();
 bool finishedInstall=false;
 if(catalogueReady){
   refreshCheckpoint("commit catalogue");
   if(!commitCatalogue())detail="Cannot persist verified catalogue";
   else{
     // The worker verified these exact bytes before the durable commit.
     statusCatalogue=std::move(jobDecoded);
     statusCatalogueValid=!statusCatalogue.overflowed();
     trustedCatalogueRaw=std::move(jobCatalogue);
     catalogueLoaded=true;
     refreshCheckpoint("apply revocations");
     enforceRevocations();
     refreshCheckpoint("revocations applied");
     if(s==2&&installing){
       String e;finishInstall(e);finishedInstall=true;
       detail=id+": "+(lastSuccess?String("Verified repository installation complete"):e);
     }else if(s==2){lastSuccess=true;detail="Catalogue verified";}
   }
 }
#if defined(BOARD_IS_WAVESHARE_7B)
 clearJobBinary();
#endif
 if(installing&&!finishedInstall)cleanupFailedInstall();
 if(installing)++inventoryRevision;
 ++statusEpoch;
 jobCatalogue="";jobManifest="";jobDecoded.clear();jobInvalidInstalled.clear();
 if(!installing)debugSerial.printf("Extension refresh: main-loop completion %lu ms\n",(unsigned long)(millis()-commitStarted));
 state.store(0,std::memory_order_release);
}
// Disk scans and manifest verification run only in the local index worker,
// at boot and after a storage mutation. The main task owns runtime state.
namespace {
bool buildInstalledIndex(){
 indexJobNative.clear();indexJobInstalled.clear();
 if(!nativeReadInstalledInventory(indexJobNative.to<JsonArray>())||indexJobNative.overflowed())return false;
 auto installed=indexJobInstalled.to<JsonArray>();
 for(JsonObjectConst item:indexJobNative.as<JsonArrayConst>()){
   String key=item["installed_id"]|"";
   JsonObject o=installed.add<JsonObject>();if(o.isNull())return false;
   o["id"]=key;o["managed"]=extensionManaged(key);
   o["bytes"]=item["bytes"];o["autostart"]=item["autostart"];
   if(validId(key)){
     JsonDocument r(psramJson());String raw,why;
     if(manifest(meta(key),key,r,raw,why)){
       o["version"]=r["version"];o["sequence"]=r["sequence"];o["sha256"]=r["sha256"];
     }
     o["rollback"]=LittleFS.exists(previousMeta(key));o["recovery"]=LittleFS.exists(pending(key));
   }else{o["rollback"]=false;o["recovery"]=false;}
   vTaskDelay(1);
 }
 File root=LittleFS.open("/","r");if(!root||!root.isDirectory())return false;
 for(File f=root.openNextFile();f;f=root.openNextFile()){
   String name=f.name();f.close();
   int slash=name.lastIndexOf('/');if(slash>=0)name=name.substring(slash+1);
   if(!name.startsWith("extension-")||!name.endsWith(".pending"))continue;
   String key=name.substring(10,name.length()-8);if(!validId(key))continue;
   bool found=false;for(JsonObjectConst item:installed)if(key==item["id"].as<const char*>())found=true;
   if(!found){JsonObject o=installed.add<JsonObject>();if(o.isNull())return false;o["id"]=key;o["managed"]=true;o["recovery"]=true;o["rollback"]=LittleFS.exists(previousMeta(key));}
 }
 root.close();
 if(indexJobInstalled.overflowed())return false;
 // Persist only static metadata, not running state or private module settings.
 JsonDocument db(psramJson());db["schema"]=1;
 if(!db["extensions"].set(installed)||db.overflowed())return false;
 indexJobSerialized="";
 const size_t len=measureJson(db);
 if(len>MAX_ENVELOPE||!indexJobSerialized.reserve(len)||serializeJson(db,indexJobSerialized)!=len)return false;
 indexJobStored="";readText(INVENTORY,indexJobStored);
 return true;
}
void indexWorker(void*){
 bool ok=false;
 {
   ok=buildInstalledIndex();
   if(ok&&indexLoadCatalogue){
     indexJobCatalogue.clear();
     String e;indexJobCatalogueRaw="";
     indexJobCatalogueValid=readText(CACHE,indexJobCatalogueRaw)&&decodeCatalogue(indexJobCatalogueRaw,indexJobCatalogue,e)&&!indexJobCatalogue.overflowed();
     if(!indexJobCatalogueValid)indexJobCatalogue.clear();
   }
 }
 indexState.store(ok?2:3,std::memory_order_release);vTaskDelete(nullptr);
}
void clearIndexJob(){
 indexJobNative.clear();indexJobInstalled.clear();indexJobCatalogue.clear();
 indexJobStored=String();indexJobSerialized=String();indexJobCatalogueRaw=String();
}
void pollInventory(){
 const int s=indexState.load(std::memory_order_acquire);
 if(s==1)return;
 if(s>=2){
   if(s==2&&indexJobRevision==inventoryRevision&&indexJobNativeRevision==nativeStorageRevision()&&deckFsReady()){
     // The persisted JSON is only a recoverable index. Always reconcile it
     // against the real files at boot, including interrupted transactions.
     if(indexJobStored!=indexJobSerialized){
#if defined(BOARD_IS_WAVESHARE_7B)
       ExtensionScanoutHold hold("inventory flash write");
#endif
       if(!writeText(INVENTORY,indexJobSerialized))debugSerial.println("Extensions: inventory persistence failed; using RAM index");
     }
     nativeCacheInstalledInventory(indexJobNative.as<JsonArrayConst>(),indexJobNativeRevision);
     indexedInstalled=std::move(indexJobInstalled);
     indexedRevision=indexJobRevision;indexedNativeRevision=indexJobNativeRevision;indexReady=true;
     if(indexLoadCatalogue){
       statusCatalogue=std::move(indexJobCatalogue);statusCatalogueValid=indexJobCatalogueValid;catalogueLoaded=true;
       trustedCatalogueRaw=indexJobCatalogueValid?std::move(indexJobCatalogueRaw):String();
     }
     debugSerial.printf("Extensions: local inventory ready (%u entries)\n",(unsigned)indexedInstalled.size());
   }else if(s==3){
     debugSerial.println("Extensions: local inventory rebuild failed");
     indexRetryAt=millis()+3000;
   }
   clearIndexJob();++statusEpoch;indexState.store(0,std::memory_order_release);
   return;
 }
 if(!deckFsReady()){
   if(indexReady||catalogueLoaded){indexReady=false;catalogueLoaded=false;statusCatalogueValid=false;indexedInstalled.clear();statusCatalogue.clear();trustedCatalogueRaw="";++statusEpoch;}
   return;
 }
 if(indexReady&&catalogueLoaded&&indexedRevision==inventoryRevision&&indexedNativeRevision==nativeStorageRevision())return;
 if(indexRetryAt&&(int32_t)(millis()-indexRetryAt)<0)return;
 indexRetryAt=0;
 indexJobRevision=inventoryRevision;indexJobNativeRevision=nativeStorageRevision();
 indexLoadCatalogue=!catalogueLoaded;indexJobCatalogueValid=false;
 indexState.store(1,std::memory_order_release);++statusEpoch;
 if(xTaskCreatePinnedToCore(indexWorker,"extension_index",8192,nullptr,1,nullptr,0)!=pdPASS){
   indexState.store(0,std::memory_order_release);indexRetryAt=millis()+3000;++statusEpoch;
   debugSerial.println("Extensions: cannot start local inventory worker");
 }
}
}
String extensionStatus(){
 // A regular page request only reads RAM. Module lifecycle and catalogue
 // revisions invalidate the serialized view; elapsed time does not.
 const bool ready=indexReady&&indexedRevision==inventoryRevision&&indexedNativeRevision==nativeStorageRevision();
 // Keep the portal polling during the brief handoff between a completed
 // install and dispatch of its local index rebuild.
 const bool busy=extensionBusy()||(!ready&&deckFsReady()&&!indexRetryAt);
 const time_t now=time(nullptr);
 const uint32_t menuRevision=nativeMenuRevision();
 if(statusResponse.length()&&responseEpoch==statusEpoch&&responseMenuRevision==menuRevision&&
    responseBusy==busy&&responseReady==ready)return statusResponse;
 JsonDocument out(psramJson());String e;
 const bool valid=statusCatalogueValid;
 const bool fresh=valid&&extensionCataloguePolicy(statusCatalogue.as<JsonVariantConst>(),now,0,e);
#if defined(BOARD_IS_WAVESHARE_7B)
 out["scanout_trace"]=scanoutTrace;
 out["scanout_guard_revision"]=4;
#endif
 out["busy"]=busy;
 if(state.load(std::memory_order_acquire)!=0)out["message"]="Downloading and verifying";
 else if(!ready)out["message"]=busy?"Loading local inventory":"Local inventory not ready";
 else out["message"]=detail;
 out["verified"]=valid;out["fresh"]=fresh&&ready;out["error"]=e;out["operation"]=action;out["operation_id"]=id;out["operation_success"]=lastSuccess;
 out["inventory_ready"]=ready;out["inventory_revision"]=indexedRevision;
 out["capacity"]=NATIVE_MODULE_CAPACITY;
 // Recovery-only metadata records have no binary and occupy no native slot.
 size_t installedCount=0;
 for(JsonObjectConst m:indexedInstalled.as<JsonArrayConst>())if(m["bytes"].is<size_t>())++installedCount;
 if(ready)out["installed_count"]=installedCount;
 auto list=out["extensions"].to<JsonArray>();
 if(valid)for(JsonVariantConst r:statusCatalogue["extensions"].as<JsonArrayConst>()){
    if(!extensionBoardCompatible(r))continue;
   JsonObject item=list.add<JsonObject>();item.set(r);String why;item["compatible"]=extensionReleasePolicy(r,FW_VERSION,why);item["reason"]=why;
 }
 auto installed=out["installed"].to<JsonArray>();
 for(JsonObjectConst m:indexedInstalled.as<JsonArrayConst>()){
   JsonObject o=installed.add<JsonObject>();o.set(m);
   String key=m["id"]|"";
   o["running"]=nativeIsRunning(key);
   const char* hash=m["sha256"].as<const char*>();
   if(hash)o["revoked"]=valid&&extensionRevoked(statusCatalogue.as<JsonVariantConst>(),hash);
   o.remove("sha256");
 }
 String result;const size_t len=measureJson(out);
 if(out.overflowed()||!result.reserve(len)||serializeJson(out,result)!=len)return String();
 statusResponse=std::move(result);
 responseEpoch=statusEpoch;responseMenuRevision=menuRevision;responseBusy=busy;responseReady=ready;
 return statusResponse;
}
}
#endif
