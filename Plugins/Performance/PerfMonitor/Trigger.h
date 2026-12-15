// Triggers: conditions over what PerfMonitor measures per frame, armed by name. When a frame matches, the trigger
// fires: the frames around it (some before, from the frame ring, and some after) are kept with the main thread's stack
// samples taken during them, so a client can ask afterwards what the game was doing in exactly those frames.
//
// The game thread does nothing for this: the monitor thread reads the frames the game already publishes (Recorder.h)
// and evaluates the armed conditions on them, compiled once when the trigger is set; nothing is allocated per frame.
// A capture copies only its own frames and samples, into pools allocated when the first trigger is set and never
// grown: FramePoolSize frames and SamplePoolWords words (about 7.5 MB together). When they are full, the oldest
// captures are overwritten.
//
// Condition syntax (perf_trigger_set's `when`): comparisons joined by `and`, `or`, `not` and parentheses.
//   <value> <op> <number>    op: > >= < <= == !=
//   <value> changed          true when the value differs from the previous frame's
// Values: frame_ms work_ms gap_ms median_ms frame_x_median fps rendered actors objects items skills actors_delta
// objects_delta items_delta skills_delta packets_in packets_out bytes_in bytes_out primitives message message_ms
// messages private_mb address_used_mb free_address_mb zone_ms("Zone") zone_total_ms("Zone") zone_calls("Zone")
// slow_load_ms("name part"?) slow_packet_ms("PACKET_NAME" or id?) map_load_ms.
// `when` may also be JSON: {"all": [...]} or {"any": [...]} of conditions (strings or such objects).
#ifndef RAGEXE_PLUGIN_PERFMONITOR_TRIGGER_H
#define RAGEXE_PLUGIN_PERFMONITOR_TRIGGER_H

#include "Recorder.h"

#include <jsoncons/json.hpp>

#include <string>
#include <vector>

namespace perf {
  constexpr std::uint32_t FramePoolSize = 4096;
  constexpr std::size_t SamplePoolWords = 3u << 19;  // 1.5 Mi words, 6 MB
  constexpr int MaxFramesAround = 300;               // before and after, each

  // The monitor thread, on every wake-up: evaluates the frames published since the last call. Nothing to do and no
  // lock taken while no trigger is armed.
  void EvaluateTriggers();

  // A kept capture, copied out for a report.
  struct CaptureCopy {
    std::uint32_t id;
    std::string trigger, when;
    std::uint64_t fired;           // ticks: the start of the frame that matched
    std::uint32_t firstFrame;      // frame number (as counted by the frame ring) of frames[0]
    std::uint32_t firedIndex;      // index in `frames` of the frame that matched
    struct Matched {
      std::string condition;
      double value;
      bool matched;
    };
    std::vector<Matched> matched;  // every comparison of the condition, with its value in the frame that matched
    std::vector<FrameRecord> frames;
    std::vector<std::uint32_t> samples;  // CopySamples records of the main thread over the frames
    bool samplesComplete;          // false when some samples were older than the sampler still kept, or capped
  };

  // Server threads. Each throws std::invalid_argument with a message for the client on a bad request.
  jsoncons::ojson SetTrigger(const jsoncons::ojson& parameters);
  jsoncons::ojson ListTriggers();
  jsoncons::ojson ClearTriggers(const std::string& name);  // all when empty
  // The slow-frame preset, named "slow": min_ms 0 clears it.
  jsoncons::ojson SlowFrameTrigger(const jsoncons::ojson& parameters);
  // Kept captures, newest first, of `trigger` (all when empty), at most `limit`.
  void CopyCaptures(const std::string& trigger, std::size_t limit, std::vector<CaptureCopy>& out);
  bool CopyCapture(std::uint32_t id, CaptureCopy& out);
}

#endif
