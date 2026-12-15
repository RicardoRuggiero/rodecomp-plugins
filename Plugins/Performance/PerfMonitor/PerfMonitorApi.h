// What PerfMonitor offers other plugins. Optional for them: look it up with GetProcAddress on PerfMonitor.dll rather
// than linking to it, so a client without PerfMonitor still runs.
#pragma once

#ifdef PERFMONITOR_EXPORTS
#define PERFMONITOR_API __declspec(dllexport)
#else
#define PERFMONITOR_API __declspec(dllimport)
#endif

// The port the dashboard and the MCP server listen on (http://127.0.0.1:<port>/mcp), 0 when none could be bound.
extern "C" PERFMONITOR_API int PerfMonitor_Port();
