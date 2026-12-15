#ifndef RAGEXE_PLUGIN_OPTIMIZESWITCH_OPTIMIZESWITCHAPI_H
#define RAGEXE_PLUGIN_OPTIMIZESWITCH_OPTIMIZESWITCHAPI_H

#include <cstdint>

#ifdef OPTIMIZESWITCH_EXPORTS
#define OPTIMIZESWITCH_API __declspec(dllexport)
#else
#define OPTIMIZESWITCH_API __declspec(dllimport)
#endif

// Optimizations start enabled. Rebuild cached state when the generation changes.
extern "C" OPTIMIZESWITCH_API bool OptimizeSwitch_Enabled();
extern "C" OPTIMIZESWITCH_API std::uint32_t OptimizeSwitch_Generation();

#endif
