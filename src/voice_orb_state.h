#pragma once
#include <stdint.h>
#include <string.h>

// Owner-loop state only. No audio, networking, allocation or LVGL dependency.
namespace voice_orb {
enum Phase : uint8_t { Idle, Listening, Thinking, Speaking };
inline const char* haAction(const char* state){
  if(!strcmp(state,"listening"))return "orb-listening";
  if(!strcmp(state,"processing"))return "orb-thinking";
  if(!strcmp(state,"responding"))return "orb-speaking";
  if(!strcmp(state,"idle"))return "orb-idle";
  return nullptr;
}
// A first reading establishes a baseline, never displays a previous conversation.
// Hash only (no retained transcript); changes while idle are also baselined.
struct CaptionBaseline {
  bool known=false;
  uint32_t hash=0;
  bool update(const char* value){
    if(!value||!*value||!strcmp(value,"unknown")||!strcmp(value,"unavailable")){known=false;return false;}
    uint32_t next=2166136261u;
    for(auto p=reinterpret_cast<const unsigned char*>(value);*p;++p){next^=*p;next*=16777619u;}
    bool fresh=known&&hash!=next;known=true;hash=next;return fresh;
  }
};
struct Remote {
  Phase phase=Idle;
  uint32_t updated=0;
  char heard[129]{}, reply[129]{};
  void clear(){phase=Idle;updated=0;heard[0]=reply[0]=0;}
  void expire(uint32_t now){if(phase!=Idle && uint32_t(now-updated)>=20000)clear();}
  bool command(const char* action,const char* text,uint32_t now){
    expire(now);
    Phase next;
    if(!strcmp(action,"orb-idle")) {clear();return true;}
    if(!strcmp(action,"orb-listening"))next=Listening;
    else if(!strcmp(action,"orb-thinking"))next=Thinking;
    else if(!strcmp(action,"orb-speaking"))next=Speaking;
    else {
      if(phase==Idle || strlen(text)>128)return false;
      char* dest=!strcmp(action,"orb-heard")?heard:!strcmp(action,"orb-reply")?reply:nullptr;
      if(!dest)return false;
      memcpy(dest,text,strlen(text)+1);
      return true;
    }
    if((next==Listening && phase!=Listening)||(next==Thinking&&phase==Speaking))heard[0]=reply[0]=0;
    phase=next;updated=now;return true;
  }
};
}
