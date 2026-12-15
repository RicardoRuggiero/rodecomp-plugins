// Sets the process to the Priority setting's class (Normal or High) where the game applies g_session.m_priorityClass:
// the startup SetPriorityClass is inline in WinMain, so CModeMgr::Run (its next call, run once) sets it first;
// SetApplicationActive is hooked to set it again after the original when the window becomes active.
// InactivePriority: the game drops to IDLE_PRIORITY_CLASS when its window loses focus (SetApplicationActive(0)) and when
// a window menu or a move/resize starts (inline in WindowProc, WM_ENTERMENULOOP/WM_ENTERSIZEMOVE). Both call
// kernel32!SetPriorityClass with IDLE_PRIORITY_CLASS; the system hook gives exe callers Normal instead (WARP
// Idle2NormalPriority), every other caller and class passes through untouched.
#include "RoPlugin.h"

#include "Client/Application/ApplicationActivation.h"
#include "Client/Mode/ModeMgr.h"

#include <cstring>
#include <intrin.h>
#include <windows.h>

namespace {
  constexpr const char* kName = "ProcessPriority";

  DWORD g_priorityClass;

  void (CModeMgr::*g_originalRun)(int, const char*);
  decltype(&SetApplicationActive) g_originalSetApplicationActive;
  decltype(&::SetPriorityClass) g_setPriorityClass;

  struct ModeMgrHook : CModeMgr {
    void Run(int mode, const char* name) {
      SetPriorityClass(GetCurrentProcess(), g_priorityClass);
      (this->*g_originalRun)(mode, name);
    }
  };

  void SetApplicationActiveHook(int value) {
    g_originalSetApplicationActive(value);
    if (value != 0) {
      SetPriorityClass(GetCurrentProcess(), g_priorityClass);
    }
  }

  bool CalledByExe(const void* returnAddress) {
    HMODULE module = nullptr;
    return GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                              static_cast<const char*>(returnAddress), &module) &&
           module == GetModuleHandleA(nullptr);
  }

  BOOL WINAPI SetPriorityClassDetour(HANDLE process, DWORD priorityClass) {
    if (priorityClass == IDLE_PRIORITY_CLASS && CalledByExe(_ReturnAddress())) {
      priorityClass = NORMAL_PRIORITY_CLASS;
    }
    return g_setPriorityClass(process, priorityClass);
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi* host) {
  if (host->version < 6) {
    host->Log("%s: needs RoPluginHost API 6 for settings, found %u", kName, host->version);
    return false;
  }
  const char* priority = host->SettingString(kName, "Priority");
  g_priorityClass = std::strcmp(priority, "Normal") == 0 ? NORMAL_PRIORITY_CLASS : HIGH_PRIORITY_CLASS;
  const bool inactiveNormal = std::strcmp(host->SettingString(kName, "InactivePriority"), "Normal") == 0;
  host->Log("%s: %s priority, %s when inactive", kName, priority, inactiveNormal ? "Normal" : "Idle");
  return ro::Hook(host, &CModeMgr::Run, &ModeMgrHook::Run, g_originalRun, kName) &&
         ro::Hook(host, &SetApplicationActive, &SetApplicationActiveHook, g_originalSetApplicationActive, kName) &&
         (!inactiveNormal || ro::HookSystem(host, "kernel32.dll", "SetPriorityClass", &SetPriorityClassDetour, g_setPriorityClass, kName));
}
