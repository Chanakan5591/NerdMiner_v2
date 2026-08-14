#include "m5fireControls.h"

#ifdef M5STACK_FIRE

#include <M5Unified.h>

#include "../displays/display.h"
#include "../../wManager.h"

namespace {
constexpr uint32_t RESET_HOLD_MS = 5000;
bool configRequestedAtBoot = false;
}

void m5fireControlsInit()
{
  M5.BtnC.setHoldThresh(RESET_HOLD_MS);
  M5.update();
  configRequestedAtBoot = M5.BtnC.isPressed();

  if (configRequestedAtBoot)
  {
    Serial.println("M5Stack FIRE: C held at boot; opening configuration portal");
  }
}

bool m5fireConfigRequestedAtBoot()
{
  return configRequestedAtBoot;
}

void m5fireControlsUpdate()
{
  M5.update();

  if (M5.BtnA.wasSingleClicked())
  {
    switchToPreviousScreen();
  }

  if (M5.BtnB.wasSingleClicked())
  {
    alternateScreenState();
  }
  else if (M5.BtnB.wasDoubleClicked())
  {
    alternateScreenRotation();
  }

  if (M5.BtnC.wasHold())
  {
    reset_configuration();
  }
  else if (M5.BtnC.wasSingleClicked())
  {
    switchToNextScreen();
  }
}

#endif // M5STACK_FIRE
