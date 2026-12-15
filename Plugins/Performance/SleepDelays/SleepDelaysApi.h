// SleepDelays: lets another plugin give the game's own Sleep(0)/Sleep(1) delays back for a while (OptimizeSwitch's
// /optimize off), without changing the settings.
#ifndef SLEEPDELAYS_API_H
#define SLEEPDELAYS_API_H

#ifdef SLEEPDELAYS_EXPORTS
#define SLEEPDELAYS_API extern "C" __declspec(dllexport)
#else
#define SLEEPDELAYS_API extern "C" __declspec(dllimport)
#endif

// true: the settings' delays apply (the default). false: Sleep(0) and Sleep(1) sleep what the game asked for.
SLEEPDELAYS_API void SleepDelays_SetActive(bool active);

#endif
