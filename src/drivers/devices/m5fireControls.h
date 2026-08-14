#ifndef _M5_FIRE_CONTROLS_H_
#define _M5_FIRE_CONTROLS_H_

#ifdef M5STACK_FIRE

void m5fireControlsInit();
void m5fireControlsUpdate();
bool m5fireConfigRequestedAtBoot();

#endif // M5STACK_FIRE

#endif // _M5_FIRE_CONTROLS_H_
