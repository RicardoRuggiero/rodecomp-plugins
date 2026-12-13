#pragma once

#ifdef ENHANCEDGRAPHICS_EXPORTS
#define ENHANCEDGRAPHICS_API __declspec(dllexport)
#else
#define ENHANCEDGRAPHICS_API __declspec(dllimport)
#endif

#include "ShadowApi.h"
#include "SkyApi.h"
#include "WindowApi.h"
