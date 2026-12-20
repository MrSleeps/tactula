// Storage only: the Voice Assist ELF validates and runs the uploaded model.
#include "wake_word.h"
#if defined(BOARD_IS_WAVESHARE_7B)
#include "deck_sd.h"
#include "deck_config.h"
#include "deck_native.h"
#include <cstring>
namespace {
const char* path(){return deck::wallOnSd()?deck::sdLayout().wakeModel:"/wake-model.tflite";}
bool valid(const uint8_t* data,size_t size){
#if defined(TACTULA_NATIVE_EXPERIMENT) && TACTULA_NATIVE_EXPERIMENT
 return data&&size>=8&&size<=WAKE_MODEL_MAX&&!memcmp(data+4,"TFL3",4)&&deck::nativeVoiceModelValidate(data,size);
#else
 return false;
#endif
}
}
bool wakeStoreModel(const uint8_t* data,size_t size,String& error){
  if(!valid(data,size)){error="Start Voice Assist, stop listening, and upload a valid TFLite model";return false;}
  if(!deck::wallOnSd()&&!deck::deckFsReady()){error="Storage unavailable";return false;}
  auto& fs=deck::wallFs();
  if(deck::wallOnSd())fs.mkdir(deck::sdLayout().root);
  String target=path(), tmp=target+".tmp", old=target+".old";
  fs.remove(tmp);
  File f=fs.open(tmp,"w");
  if(!f){error="Cannot create model file";return false;}
  const size_t written=f.write(data,size); f.close();
  if(written!=size){fs.remove(tmp);error="Model write incomplete";return false;}
  fs.remove(old);
  const bool existed=fs.exists(target);
  if(existed&&!fs.rename(target,old)){fs.remove(tmp);error="Cannot preserve previous model";return false;}
  if(!fs.rename(tmp,target)){if(existed)fs.rename(old,target);fs.remove(tmp);error="Cannot store model";return false;}
  fs.remove(old);
  return true;
}
#else
bool wakeStoreModel(const uint8_t*,size_t,String& e){e="Unsupported board";return false;}
#endif
