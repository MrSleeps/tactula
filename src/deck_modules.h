#pragma once
#include <Arduino.h>
#include <lvgl.h>
namespace deck {
void modulesBegin();
void modulesTick();
String modulesWidgetRegistry();
struct ModuleWidgetView {
  String title,shortTitle,icon,value,secondaryTitle,secondaryValue;
  bool horizontal=false,progress=false;
  int progressValue=-1;
};
uint32_t modulesWidgetRevision();
bool modulesWidgetView(const String& key,ModuleWidgetView& out,const String& selection=String(),bool selected=false);
}
