#include <LittleFS.h>

#include "Common.h"
#include "Splash.h"

static bool decodePng(LGFX_Sprite &target, const char *path)
{
  bool decoded = target.drawPngFile(LittleFS, path);
  target.releasePngMemory();
  return(decoded);
}

bool splashDraw()
{
  spr.fillSprite(TFT_BLACK);
  if(!decodePng(spr, SPLASH_PATH)) return(false);

  spr.pushSprite(0, 0);
  return(true);
}
