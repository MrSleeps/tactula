#include "deck_extension_policy.h"
#include <cstring>
#include <stdint.h>
namespace deck {
namespace {
constexpr char releasePrefix[]="https://raw.githubusercontent.com/MrSleeps/tactula-Extensions/main/releases/";
// Retain verification of already installed, signed legacy manifests during migration.
constexpr char legacyReleasePrefix[]="https://git.trufflemonkey.co.uk/sleeps/tactula-extensions/releases/download/";
bool fail(String& error,const char* why){error=why;return false;}
bool str(JsonVariantConst v,const char* expected){return v.is<const char*>()&&!strcmp(v.as<const char*>(),expected);}
bool slug(const char* s){
 if(!s||!*s||strlen(s)>31||!strcmp(s,"legacy"))return false;
 for(;*s;++s)if(!((*s>='a'&&*s<='z')||(*s>='0'&&*s<='9')||*s=='-'||*s=='_'))return false;
 return true;
}
bool hash(const char* s){
 if(!s||strlen(s)!=64)return false;
 for(;*s;++s)if(!((*s>='0'&&*s<='9')||(*s>='a'&&*s<='f')))return false;
 return true;
}
bool version(const char* s,uint32_t (&v)[3],bool allowBeta=false){
 if(!s||!*s)return false;
 for(unsigned i=0;i<3;++i){
   if(*s<'0'||*s>'9')return false;
   if(*s=='0'&&s[1]>='0'&&s[1]<='9')return false;
   uint32_t n=0;
   while(*s>='0'&&*s<='9'){
     uint32_t digit=*s++-'0';if(n>(UINT32_MAX-digit)/10)return false;n=n*10+digit;
   }
   v[i]=n;
   if(i<2){if(*s!='.')return false;++s;}
 }
 if(!*s)return true;
 if(!allowBeta||*s++!='-')return false;
 // Firmware Builder supports -beta, -beta.N and -bN. Release/minimum
 // versions remain strict numeric triples; only firmware may be prerelease.
 if(!strncmp(s,"beta",4)){
   s+=4;if(!*s)return true;if(*s++!='.')return false;
 }else if(*s=='b')++s;
 else return false;
 if(*s<'1'||*s>'9')return false;
 while(*s>='0'&&*s<='9')++s;
 return !*s;
}
bool displayShape(JsonVariantConst d){
 if(d.isNull())return true;
 if(!d.is<JsonObjectConst>())return false;
 for(const char* key:{"name","description","author","category","license","icon"}){
   if(d[key].isNull())continue;
   if(!d[key].is<const char*>())return false;
   const char* v=d[key].as<const char*>();size_t limit=!strcmp(key,"description")?240:!strcmp(key,"category")?32:64;
   if(!*v||strlen(v)>limit)return false;
 }
 if(!d["icon_png"].isNull()){
   if(!d["icon_png"].is<const char*>()||!hash(d["icon_sha256"].as<const char*>()))return false;
   const char* v=d["icon_png"].as<const char*>();size_t n=strlen(v);
   if(n<44||n>5464||n%4||strncmp(v,"iVBORw0KGgo",11))return false;
   for(size_t i=0;i<n;++i){char c=v[i];if(!((c>='A'&&c<='Z')||(c>='a'&&c<='z')||(c>='0'&&c<='9')||c=='+'||c=='/'||(c=='='&&i>=n-2)))return false;}
 }else if(!d["icon_sha256"].isNull())return false;
 return true;
}
const char* boardArchitecture(const char* board){
 if(!board)return nullptr;
 if(!strcmp(board,"jc3248w535"))return "esp32s3";
 if(!strcmp(board,"jc8012p4a1c")||!strcmp(board,"waveshare_7b"))return "esp32p4";
 return nullptr;
}
const char* currentBoard(){
#if defined(BOARD_IS_WAVESHARE_7B)
 return "waveshare_7b";
#elif defined(BOARD_IS_JC8012P4A1C)
 return "jc8012p4a1c";
#else
 return "jc3248w535";
#endif
}
bool boardShape(JsonVariantConst r,String& error){
 if(!r.as<JsonObjectConst>().containsKey("boards"))return true; // legacy signed manifests
 auto boards=r["boards"].as<JsonArrayConst>();
 if(boards.isNull()||!boards.size()||boards.size()>3)return fail(error,"Invalid release boards");
 size_t i=0;
 for(JsonVariantConst b:boards){
   const char* name=b.as<const char*>();const char* arch=boardArchitecture(name);
   if(!arch||!str(r["architecture"],arch))return fail(error,"Invalid release board or architecture");
   if(str(r["id"],"voice-assist")&&strcmp(name,"waveshare_7b"))return fail(error,"Invalid Voice Assist board");
   for(size_t j=0;j<i;++j)if(str(boards[j],name))return fail(error,"Duplicate release board");
   ++i;
 }
 return true;
}
bool releaseShape(JsonVariantConst r,String& error){
 if(!r.is<JsonObjectConst>()||!r["schema"].is<unsigned>()||r["schema"].as<unsigned>()!=1||!str(r["kind"],"tactula-extension"))return fail(error,"Invalid release schema");
 if(!displayShape(r["display"]))return fail(error,"Invalid extension display metadata");
 if(!slug(r["id"].as<const char*>())||!hash(r["sha256"].as<const char*>()))return fail(error,"Invalid release identity or hash");
 if(!r["sequence"].is<uint64_t>()||!r["sequence"].as<uint64_t>()||!r["size"].is<size_t>()||!r["size"].as<size_t>()||r["size"].as<size_t>()>512u*1024u)return fail(error,"Invalid release sequence or size");
 uint32_t v[3],min[3];if(!version(r["version"].as<const char*>(),v)||!version(r["min_firmware"].as<const char*>(),min))return fail(error,"Invalid release version");
 if(!r["architecture"].is<const char*>()||!r["abi"].is<unsigned>())return fail(error,"Invalid release target");
 if(!boardShape(r,error))return false;
 const char* raw=r["url"].as<const char*>();
 if(!raw||strlen(raw)>512)return fail(error,"Untrusted download origin");
 const char* tail=nullptr;
 if(!strncmp(raw,releasePrefix,sizeof(releasePrefix)-1))tail=raw+sizeof(releasePrefix)-1;
 else if(!strncmp(raw,legacyReleasePrefix,sizeof(legacyReleasePrefix)-1))tail=raw+sizeof(legacyReleasePrefix)-1;
 else return fail(error,"Untrusted download origin");
 unsigned slashes=0;
 for(const char* p=tail;*p;++p){
   char c=*p;
   if(c=='/'){++slashes;if(p==tail||p[1]=='/'||!p[1])return fail(error,"Invalid release path");}
   else if(!((c>='a'&&c<='z')||(c>='A'&&c<='Z')||(c>='0'&&c<='9')||c=='-'||c=='_'||c=='.'))return fail(error,"Invalid release path");
 }
 if(slashes!=1||strstr(tail,"..")||strlen(tail)<5||strcmp(tail+strlen(tail)-4,".elf"))return fail(error,"Invalid release path");
 return true;
}
}
bool extensionBoardCompatible(JsonVariantConst r){
 if(!str(r["architecture"],boardArchitecture(currentBoard())))return false;
 // Older signed Voice Assist manifests lacked boards. Never permit them on Big Boy.
 if(str(r["id"],"voice-assist")&&strcmp(currentBoard(),"waveshare_7b"))return false;
 if(!r.as<JsonObjectConst>().containsKey("boards"))return true;
 String error;if(!boardShape(r,error))return false;
 for(JsonVariantConst b:r["boards"].as<JsonArrayConst>())if(str(b,currentBoard()))return true;
 return false;
}
bool extensionRevoked(JsonVariantConst catalogue,const char* sha256){
 if(!sha256)return true;
 for(JsonVariantConst item:catalogue["revoked"].as<JsonArrayConst>())if(str(item,sha256))return true;
 return false;
}
bool extensionCataloguePolicy(JsonVariantConst c,uint64_t now,uint64_t floor,String& error){
 error="";
 if(!c.is<JsonObjectConst>()||!c["schema"].is<unsigned>()||c["schema"].as<unsigned>()!=1||!str(c["kind"],"tactula-catalogue"))return fail(error,"Invalid catalogue schema");
 if(!c["sequence"].is<uint64_t>()||!c["sequence"].as<uint64_t>()||c["sequence"].as<uint64_t>()<floor)return fail(error,"Catalogue sequence rollback");
 // Catalogue validity is content-based, not time-based. Legacy expires_at
 // fields are ignored, including in already signed catalogues. The persisted
 // sequence floor still prevents rollback to an older accepted catalogue.
 (void)now;
 if(!c["extensions"].is<JsonArrayConst>()||!c["revoked"].is<JsonArrayConst>())return fail(error,"Missing catalogue lists");
 auto entries=c["extensions"].as<JsonArrayConst>();auto revoked=c["revoked"].as<JsonArrayConst>();
 if(entries.size()>64||revoked.size()>256)return fail(error,"Catalogue exceeds device limits");
 for(JsonVariantConst h:revoked)if(!hash(h.as<const char*>()))return fail(error,"Invalid revocation hash");
 size_t i=0;
 for(JsonVariantConst r:entries){
   if(!releaseShape(r,error))return false;
   if(extensionRevoked(c,r["sha256"].as<const char*>()))return fail(error,"Catalogue advertises revoked release");
   for(size_t j=0;j<i;++j)if(str(entries[j]["id"],r["id"].as<const char*>()))return fail(error,"Duplicate extension ID");
   ++i;
 }
 return true;
}
bool extensionReleasePolicy(JsonVariantConst r,const char* firmware,String& error){
 error="";if(!releaseShape(r,error))return false;
 #if defined(BOARD_IS_JC8012P4A1C)
 const char* architecture="esp32p4";
 #else
 const char* architecture="esp32s3";
 #endif
 if(!str(r["architecture"],architecture)||r["abi"].as<unsigned>()!=1)return fail(error,"Incompatible architecture or ABI");
 if(!extensionBoardCompatible(r))return fail(error,"Extension not supported on this board");
 uint32_t current[3],required[3];
 if(!version(firmware,current,true)||!version(r["min_firmware"].as<const char*>(),required))return fail(error,"Unknown firmware version");
 for(unsigned i=0;i<3;++i){
   if(current[i]>required[i])return true;
   if(current[i]<required[i])return fail(error,"Firmware update required");
 }
 return true;
}
bool extensionReleaseMatches(JsonVariantConst a,JsonVariantConst m,String& error){
 error="";if(!releaseShape(a,error)||!releaseShape(m,error))return false;
 for(const char* key:{"kind","id","version","architecture","min_firmware","url","sha256"})
   if(!str(a[key],m[key].as<const char*>()))return fail(error,"Manifest does not match catalogue");
 for(const char* key:{"name","description","author","category","license","icon","icon_png","icon_sha256"}){
   auto x=a["display"][key],y=m["display"][key];
   if(x.isNull()!=y.isNull()||(!x.isNull()&&!str(x,y.as<const char*>())))return fail(error,"Manifest display metadata does not match catalogue");
 }
 const bool hasBoards=a.as<JsonObjectConst>().containsKey("boards");
 if(hasBoards!=m.as<JsonObjectConst>().containsKey("boards"))return fail(error,"Manifest boards do not match catalogue");
 if(hasBoards){
   auto x=a["boards"].as<JsonArrayConst>(),y=m["boards"].as<JsonArrayConst>();
   if(x.size()!=y.size())return fail(error,"Manifest boards do not match catalogue");
   for(JsonVariantConst b:x){
     bool found=false;for(JsonVariantConst c:y)if(str(c,b.as<const char*>())){found=true;break;}
     if(!found)return fail(error,"Manifest boards do not match catalogue");
   }
 }
 for(const char* key:{"schema","sequence","abi","size"})
   if(a[key].as<uint64_t>()!=m[key].as<uint64_t>())return fail(error,"Manifest does not match catalogue");
 return true;
}
}
