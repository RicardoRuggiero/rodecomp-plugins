// What the game's main thread records while it runs. Everything here is written by that thread alone and read by the
// monitor and server threads without a lock, so measuring never makes the game wait:
// - a Ring is published one record at a time and a reader drops what was overwritten while it copied;
// - the packet tables only ever grow, and a reader copies them until two copies agree.
// Times are TSC ticks (__rdtsc, a few nanoseconds to read where QueryPerformanceCounter costs tens), turned into
// microseconds with a factor the monitor thread measures against QueryPerformanceCounter.
#ifndef RAGEXE_PLUGIN_PERFMONITOR_RECORDER_H
#define RAGEXE_PLUGIN_PERFMONITOR_RECORDER_H

#include <windows.h>

#include <intrin.h>

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <vector>

namespace perf {
  // A part of a frame: one exe function (or a few of one kind), timed on every call. Zones nest: a zone's self time
  // leaves out the zones called inside it, so the selves of all zones add up to the time spent in any of them.
  enum Zone : std::uint8_t {
    ZoneMessages,
    ZoneDispatch,
    ZonePackets,
    ZoneScheduler,
    ZoneInput,
    ZoneSound,
    ZoneEffects,
    ZoneActors,
    ZoneActorUpdate,
    ZoneActorState,
    ZoneEffectUpdate,
    ZoneParticleUpdate,
    ZoneEffectLaunch,
    ZoneParticleLaunch,
    ZoneCamera,
    ZoneScene,
    ZoneModels,
    ZoneGround,
    ZoneActorDraw,
    ZoneSprites,
    ZoneEffectDraw,
    ZoneParticleDraw,
    ZoneMiniMap,
    ZoneInterface,
    ZoneTextMeasure,
    ZoneFlush,
    ZoneDraw,
    ZonePresent,
    ZoneResources,
    ZoneCount
  };

  // The zones inside the parts of the frame that a crowd multiplies (per actor, effect, particle, sprite, text): tens
  // of thousands of calls a frame in a crowd, so they are timed only when asked for (perf_set_zones).
  constexpr bool IsFine(Zone zone) {
    return zone >= ZoneActorUpdate && zone <= ZoneParticleLaunch || zone >= ZoneModels && zone <= ZoneParticleDraw || zone == ZoneTextMeasure;
  }
  // Read by the main thread on every call of a fine zone; set by any thread.
  extern std::atomic<bool> g_fineZones;

  struct ZoneInfo {
    const char* name;      // what the dashboard shows
    const char* function;  // the exe function it times
    const char* parent;    // the zone it is usually called in; nullptr for a part of the frame itself or anywhere
  };
  extern const ZoneInfo kZones[ZoneCount];

  struct Clock {
    std::uint64_t startTicks;
    long long startCounter;
    long long counterFrequency;
    std::atomic<float> microsecondsPerTick;  // 0 until first measured
  };
  extern Clock g_clock;

  inline double UsPerTick() {
    return g_clock.microsecondsPerTick.load(std::memory_order_relaxed);
  }
  inline double Microseconds(std::uint64_t ticks) {
    return static_cast<double>(static_cast<std::int64_t>(ticks)) * UsPerTick();
  }
  inline std::uint64_t TicksOfMicroseconds(double microseconds) {
    const double scale = UsPerTick();
    return scale > 0 && microseconds > 0 ? static_cast<std::uint64_t>(microseconds / scale) : 0;
  }
  // Seconds since the plugin started.
  inline double Uptime(std::uint64_t ticks) {
    return Microseconds(ticks - g_clock.startTicks) / 1e6;
  }
  // Measures the tick length again, over the whole run so far.
  void Calibrate();

  // Single writer, any number of readers. Size is a power of two.
  template <class T, std::uint32_t Size>
  class Ring {
  public:
    // The writer fills Next() and then publishes it.
    T& Next() {
      return m_items[m_head.load(std::memory_order_relaxed) & (Size - 1)];
    }
    void Publish() {
      m_head.store(m_head.load(std::memory_order_relaxed) + 1, std::memory_order_release);
    }
    // Records ever published; record i is valid while Head() - i < Size.
    std::uint32_t Head() const {
      return m_head.load(std::memory_order_acquire);
    }
    // The number of the oldest kept record for which `before` is false, given that it is true of a prefix of the
    // records (they are in time order): Head() when there is none. A record being overwritten may be read torn;
    // Read drops it.
    template <class Before>
    std::uint32_t Find(Before before) const {
      const std::uint32_t head = Head();
      std::uint32_t low = head - std::min(head, Size - 1), high = head;
      while (low < high) {
        const std::uint32_t middle = low + (high - low) / 2;
        if (before(m_items[middle & (Size - 1)])) {
          low = middle + 1;
        } else {
          high = middle;
        }
      }
      return low;
    }
    // Copies record `index` into `out`; false when it is not kept (or was overwritten while it was copied).
    bool Get(std::uint32_t index, T& out) const {
      if (Head() - index - 1 >= Size - 1) {
        return false;
      }
      out = m_items[index & (Size - 1)];
      return Head() - index < Size;
    }
    // Copies the latest `count` records into `out`, oldest first, and returns the number of the first one.
    // `count` is clamped to what is kept.
    std::uint32_t Read(std::uint32_t count, std::vector<T>& out) const {
      const std::uint32_t before = Head();
      count = std::min({count, before, Size - 1});
      return ReadRange(before - count, before, out);
    }
    // Copies records `first` .. `end` - 1 (numbers as Head counts them) that are still kept.
    std::uint32_t ReadRange(std::uint32_t first, std::uint32_t end, std::vector<T>& out) const {
      const std::uint32_t before = Head();
      end = std::min(end, before);
      first = std::max(first, before - std::min(before, Size - 1));
      const std::uint32_t count = end > first ? end - first : 0;
      out.resize(count);
      for (std::uint32_t i = 0; i < count; ++i) {
        out[i] = m_items[(first + i) & (Size - 1)];
      }
      // The writer's next slot held record `after - Size`: it and everything older may be torn.
      const std::uint32_t after = Head();
      if (after >= Size && first <= after - Size) {
        const std::uint32_t lost = std::min(count, after - Size + 1 - first);
        out.erase(out.begin(), out.begin() + lost);
        first += lost;
      }
      return first;
    }

  private:
    T m_items[Size];
    std::atomic<std::uint32_t> m_head{0};
  };

  // One call of a mode's Update. Durations are microseconds.
  struct FrameRecord {
    std::uint64_t begin;        // ticks at the start of Update
    float work;                 // inside Update
    float gap;                  // since the previous Update returned: the mode loop's Sleep(1)
    float self[ZoneCount];      // in the zone itself, not in zones it called
    float total[ZoneCount];     // in the zone and the zones it called
    std::uint16_t calls[ZoneCount];
    std::uint32_t primitives;   // render commands queued for the renderer's Draw
    std::uint32_t actors, objects, items, skills;  // CWorld list sizes (game mode)
    std::uint32_t packetsIn, bytesIn, packetsOut, bytesOut;
    std::uint32_t message, wParam, lParam;  // the slowest window message the game dispatched in the frame
    float messageTime;          // its microseconds; 0 when none was dispatched
    std::uint16_t messages;     // window messages dispatched
    std::uint8_t mode;          // 0 login, 1 game
    std::uint8_t rendered;      // 0 when the frame skipped drawing (inactive window)
  };

  enum EventKind : std::uint8_t { EventSlowLoad, EventSlowPacket, EventMapLoad };

  // Something that took long enough to matter on its own.
  struct EventRecord {
    std::uint64_t time;
    float duration;       // microseconds
    std::uint32_t value;  // EventSlowPacket: the packet id
    EventKind kind;
    char text[67];        // EventSlowLoad: the resource; EventMapLoad: the map
  };

  // The round trip of the game's time-sync packet, as the game measures it (CSession::AddPingSample).
  struct PingRecord {
    std::uint64_t time;
    std::uint32_t milliseconds;
  };

  struct PacketStat {
    std::uint32_t key;    // packet id + 1; 0 is a free slot
    std::uint32_t count;
    std::uint64_t bytes;
    std::uint64_t ticks;  // received: time until the next packet was read, i.e. handling it
    std::uint64_t worst;
  };

  struct FrameCounters {
    std::uint8_t mode;
    std::uint32_t actors, objects, items, skills;
  };

  // About 45 s at 1500 updates a second, 18 min at 60: 368 bytes a frame, 24 MB.
  constexpr std::uint32_t FrameCapacity = 65536;
  constexpr std::uint32_t PacketSlots = 2048;
  constexpr int MaxDepth = 32;
  // A resource load or a packet handler this long, in microseconds, becomes an event.
  constexpr double SlowMicroseconds = 1000.0;

  struct Recorder {
    DWORD mainThread;
    bool inFrame;
    bool flushOpen;
    bool rendered;
    bool skipGap;  // the time before the next frame is a mode change, not a frame gap
    int depth;
    struct Open {
      std::uint64_t start;
      std::uint64_t children;
      Zone zone;
    } stack[MaxDepth];
    std::uint64_t self[ZoneCount];
    std::uint64_t total[ZoneCount];
    std::uint32_t calls[ZoneCount];
    std::uint8_t nested[ZoneCount];
    std::uint64_t frameBegin;
    std::uint64_t previousEnd;
    std::uint32_t primitives, packetsIn, bytesIn, packetsOut, bytesOut;
    bool packetOpen;
    std::uint32_t packetId;
    std::uint64_t packetStart;
    std::uint32_t messages;
    std::uint32_t message, wParam, lParam;
    std::uint64_t messageTicks;
    float scopeTicks;  // what timing one call of a zone costs (Enter and Leave), measured at start

    Ring<FrameRecord, FrameCapacity> frames;
    Ring<EventRecord, 1024> events;
    Ring<PingRecord, 1024> pings;
    PacketStat received[PacketSlots];
    PacketStat sent[PacketSlots];
    std::atomic<std::uintptr_t> socket;  // the game connection's SOCKET, for the monitor's TCP statistics
  };
  extern Recorder g_recorder;

  // Call from RoPlugin_Init, on the game's main thread.
  void InitRecorder();

  // The thread id from the TEB directly: the zones' detours ask on every call.
  inline bool OnMainThread() {
    return __readfsdword(0x24) == g_recorder.mainThread;
  }

  inline void Enter(Zone zone) {
    Recorder& r = g_recorder;
    Recorder::Open& open = r.stack[r.depth++];
    open.zone = zone;
    open.children = 0;
    ++r.nested[zone];
    open.start = __rdtsc();
  }

  inline void Leave() {
    const std::uint64_t now = __rdtsc();
    Recorder& r = g_recorder;
    const Recorder::Open& open = r.stack[--r.depth];
    const std::uint64_t elapsed = now - open.start;
    r.self[open.zone] += elapsed - open.children;
    ++r.calls[open.zone];
    // A zone inside itself (a resource that loads another) counts once in the total.
    if (--r.nested[open.zone] == 0) {
      r.total[open.zone] += elapsed;
    }
    if (r.depth > 0) {
      r.stack[r.depth - 1].children += elapsed;
    }
  }

  // Times the enclosing block as `zone`. Other threads' calls pass untimed: the zones describe the main thread.
  class Scope {
  public:
    explicit Scope(Zone zone) : m_active(OnMainThread() && g_recorder.depth < MaxDepth) {
      if (m_active) {
        Enter(zone);
      }
    }
    ~Scope() {
      if (m_active) {
        Leave();
      }
    }
    Scope(const Scope&) = delete;
    Scope& operator=(const Scope&) = delete;

  private:
    bool m_active;
  };

  // A frame is one call of a mode's Update on the main thread; false when this call is not one (nested, other thread).
  bool BeginFrame();
  void EndFrame(const FrameCounters& counters);
  // ZoneFlush runs from the end of CMode::DrawFadeIn to CMode::TakeScreenshot (or the end of the frame): the
  // renderer's Draw and Present, whatever the backend.
  void OpenFlush(std::uint32_t primitives);
  void CloseFlush();

  // Main thread, from RoPlugin_Init: measures scopeTicks.
  void MeasureScopeCost();

  // Main thread only.
  void MessageDispatched(std::uint32_t message, std::uint32_t wParam, std::uint32_t lParam, std::uint64_t ticks);
  void PacketBoundary();
  void PacketRead(std::uint32_t id, std::uint32_t bytes, std::uintptr_t socket);
  void PacketSent(std::uint32_t id, std::uint32_t bytes, std::uintptr_t socket);
  void AddEvent(EventKind kind, std::uint64_t start, std::uint64_t elapsed, std::uint32_t value, const char* text);
  void SlowLoad(std::uint64_t start, const char* name);
  void AddPing(std::uint32_t milliseconds);

  // A consistent copy of a packet table (only its used slots).
  std::vector<PacketStat> CopyPackets(const PacketStat* table);
}

#endif
