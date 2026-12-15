#include "Trigger.h"

#include "Monitor.h"
#include "PacketNames.h"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <deque>
#include <stdexcept>

namespace perf {
  namespace {
    using Json = jsoncons::ojson;

    enum class Value : std::uint8_t {
      FrameMs, WorkMs, GapMs, MedianMs, FrameXMedian, Fps, Rendered,
      Actors, Objects, Items, Skills, ActorsDelta, ObjectsDelta, ItemsDelta, SkillsDelta,
      PacketsIn, PacketsOut, BytesIn, BytesOut, Primitives,
      Message, MessageMs, Messages,
      PrivateMb, AddressUsedMb, FreeAddressMb,
      ZoneMs, ZoneTotalMs, ZoneCalls,
      SlowLoadMs, SlowPacketMs, MapLoadMs,
    };

    enum class Argument : std::uint8_t { None, Zone, Text };

    const struct {
      const char* name;
      Value value;
      Argument argument;
    } kValues[] = {
      {"frame_ms", Value::FrameMs, Argument::None},
      {"work_ms", Value::WorkMs, Argument::None},
      {"gap_ms", Value::GapMs, Argument::None},
      {"median_ms", Value::MedianMs, Argument::None},
      {"frame_x_median", Value::FrameXMedian, Argument::None},
      {"fps", Value::Fps, Argument::None},
      {"rendered", Value::Rendered, Argument::None},
      {"actors", Value::Actors, Argument::None},
      {"objects", Value::Objects, Argument::None},
      {"items", Value::Items, Argument::None},
      {"skills", Value::Skills, Argument::None},
      {"actors_delta", Value::ActorsDelta, Argument::None},
      {"objects_delta", Value::ObjectsDelta, Argument::None},
      {"items_delta", Value::ItemsDelta, Argument::None},
      {"skills_delta", Value::SkillsDelta, Argument::None},
      {"packets_in", Value::PacketsIn, Argument::None},
      {"packets_out", Value::PacketsOut, Argument::None},
      {"bytes_in", Value::BytesIn, Argument::None},
      {"bytes_out", Value::BytesOut, Argument::None},
      {"primitives", Value::Primitives, Argument::None},
      {"message", Value::Message, Argument::None},
      {"message_ms", Value::MessageMs, Argument::None},
      {"messages", Value::Messages, Argument::None},
      {"private_mb", Value::PrivateMb, Argument::None},
      {"address_used_mb", Value::AddressUsedMb, Argument::None},
      {"free_address_mb", Value::FreeAddressMb, Argument::None},
      {"zone_ms", Value::ZoneMs, Argument::Zone},
      {"zone_total_ms", Value::ZoneTotalMs, Argument::Zone},
      {"zone_calls", Value::ZoneCalls, Argument::Zone},
      {"slow_load_ms", Value::SlowLoadMs, Argument::Text},
      {"slow_packet_ms", Value::SlowPacketMs, Argument::Text},
      {"map_load_ms", Value::MapLoadMs, Argument::None},
    };

    enum class Op : std::uint8_t { Greater, GreaterEqual, Less, LessEqual, Equal, NotEqual, Changed };

    struct Node {
      enum Kind : std::uint8_t { Leaf, All, Any, Not } kind;
      std::vector<int> children;
      // Leaf
      Value value;
      int zone;
      std::string text;      // slow_load_ms: a part of the resource name; empty for any
      std::uint32_t packet;  // slow_packet_ms: the id, ~0 for any
      Op op;
      double number;
      std::string label;     // the comparison as written back
      double current, previous;
      bool hasPrevious;
    };

    struct Trigger {
      std::string name, when;
      std::vector<Node> nodes;  // nodes[0] is the root
      int before, after;
      std::uint64_t cooldown;   // ticks
      int maxFires;             // 0: no limit
      int hz;
      bool events;  // reads the slow-call or map-load events
      int fires;
      std::uint64_t lastFire;
      bool hasFired;
    };

    struct Pending {
      std::string trigger, when;
      std::uint32_t frame;  // the frame that matched
      int before, after;
      std::uint64_t fired;
      std::vector<CaptureCopy::Matched> matched;
    };

    struct Capture {
      std::uint32_t id;
      std::string trigger, when;
      std::uint64_t fired;
      std::uint32_t firstFrame, firedIndex;
      std::vector<CaptureCopy::Matched> matched;
      std::size_t frameStart, frameCount;
      std::size_t wordStart, wordCount;
      bool complete;
    };

    constexpr std::size_t MaxCaptures = 256;
    constexpr std::size_t MaxCaptureWords = SamplePoolWords / 4;

    SRWLOCK g_lock = SRWLOCK_INIT;
    std::vector<Trigger> g_triggers;
    std::vector<Pending> g_pending;
    std::atomic<int> g_active;  // triggers + pending captures: 0 means nothing to evaluate
    std::deque<Capture> g_captures;
    std::uint32_t g_nextId = 1;
    std::vector<FrameRecord> g_framePool;
    std::vector<std::uint32_t> g_wordPool;
    std::size_t g_frameCursor, g_wordCursor;
    std::vector<FrameRecord> g_scratch;
    std::vector<EventRecord> g_events;
    std::uint32_t g_nextFrame;
    bool g_havePrevious;
    FrameRecord g_previous;

    // ---- parsing ----

    std::string Lower(std::string text) {
      for (char& c : text) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
      }
      return text;
    }

    int ZoneByName(const std::string& name) {
      const std::string wanted = Lower(name);
      for (int zone = 0; zone < ZoneCount; ++zone) {
        if (Lower(kZones[zone].name) == wanted) {
          return zone;
        }
      }
      std::string known;
      for (int zone = 0; zone < ZoneCount; ++zone) {
        known += (zone ? ", " : "") + std::string(kZones[zone].name);
      }
      throw std::invalid_argument("no zone named \"" + name + "\"; zones: " + known);
    }

    std::uint32_t PacketByName(const std::string& text) {
      if (text.empty()) {
        return ~0u;
      }
      char* end = nullptr;
      const unsigned long number = std::strtoul(text.c_str(), &end, 0);
      if (end != text.c_str() && *end == '\0') {
        return static_cast<std::uint32_t>(number);
      }
      const std::string wanted = Lower(text);
      for (const PacketName& packet : kPacketNames) {
        if (Lower(packet.name) == wanted) {
          return static_cast<std::uint32_t>(packet.id);
        }
      }
      throw std::invalid_argument("no packet named " + text + " (give its name as perf_network shows it, or its id)");
    }

    class Parser {
    public:
      Parser(const std::string& text, std::vector<Node>& nodes) : m_text(text), m_nodes(nodes) {}

      int Parse() {
        const int root = Or();
        Skip();
        if (m_at != m_text.size()) {
          Fail("unexpected text");
        }
        return root;
      }

    private:
      [[noreturn]] void Fail(const char* what) {
        throw std::invalid_argument(std::string("condition: ") + what + " at character " + std::to_string(m_at + 1) + " of \"" + m_text + "\"");
      }

      void Skip() {
        while (m_at < m_text.size() && std::isspace(static_cast<unsigned char>(m_text[m_at]))) {
          ++m_at;
        }
      }

      bool Accept(const char* token) {
        Skip();
        const std::size_t length = std::strlen(token);
        if (m_text.compare(m_at, length, token) != 0) {
          return false;
        }
        // A word must end there.
        if (std::isalpha(static_cast<unsigned char>(token[0])) && m_at + length < m_text.size() &&
            (std::isalnum(static_cast<unsigned char>(m_text[m_at + length])) || m_text[m_at + length] == '_')) {
          return false;
        }
        m_at += length;
        return true;
      }

      int Add(Node::Kind kind) {
        Node node = {};
        node.kind = kind;
        m_nodes.push_back(std::move(node));
        return static_cast<int>(m_nodes.size() - 1);
      }

      int Or() {
        int first = And();
        while (Accept("or") || Accept("||")) {
          const int node = Add(Node::Any);
          m_nodes[node].children = {first, And()};
          first = node;
        }
        return first;
      }

      int And() {
        int first = Unary();
        while (Accept("and") || Accept("&&")) {
          const int node = Add(Node::All);
          m_nodes[node].children = {first, Unary()};
          first = node;
        }
        return first;
      }

      int Unary() {
        if (Accept("not") || Accept("!")) {
          const int node = Add(Node::Not);
          const int child = Unary();
          m_nodes[node].children = {child};
          return node;
        }
        if (Accept("(")) {
          const int node = Or();
          if (!Accept(")")) {
            Fail("missing )");
          }
          return node;
        }
        return Compare();
      }

      std::string Word() {
        Skip();
        const std::size_t start = m_at;
        while (m_at < m_text.size() && (std::isalnum(static_cast<unsigned char>(m_text[m_at])) || m_text[m_at] == '_')) {
          ++m_at;
        }
        return m_text.substr(start, m_at - start);
      }

      std::string Quoted() {
        Skip();
        if (m_at < m_text.size() && (m_text[m_at] == '"' || m_text[m_at] == '\'')) {
          const char quote = m_text[m_at++];
          const std::size_t end = m_text.find(quote, m_at);
          if (end == std::string::npos) {
            Fail("missing closing quote");
          }
          std::string text = m_text.substr(m_at, end - m_at);
          m_at = end + 1;
          return text;
        }
        // Unquoted: up to the closing parenthesis.
        const std::size_t end = m_text.find(')', m_at);
        if (end == std::string::npos) {
          Fail("missing )");
        }
        std::string text = m_text.substr(m_at, end - m_at);
        while (!text.empty() && std::isspace(static_cast<unsigned char>(text.back()))) {
          text.pop_back();
        }
        m_at = end;
        return text;
      }

      int Compare() {
        const std::size_t start = (Skip(), m_at);
        const std::string name = Lower(Word());
        if (name.empty()) {
          Fail("expected a value name");
        }
        const auto known = std::find_if(std::begin(kValues), std::end(kValues), [&](const auto& entry) { return name == entry.name; });
        if (known == std::end(kValues)) {
          std::string names;
          for (const auto& entry : kValues) {
            names += (names.empty() ? "" : ", ") + std::string(entry.name);
          }
          throw std::invalid_argument("condition: no value named " + name + "; values: " + names);
        }
        const int index = Add(Node::Leaf);
        Node node = {};
        node.kind = Node::Leaf;
        node.value = known->value;
        node.packet = ~0u;
        if (known->argument != Argument::None || Accept("(")) {
          if (known->argument != Argument::None && !Accept("(")) {
            Fail("this value needs an argument in parentheses");
          }
          const std::string argument = Accept(")") ? std::string() : Quoted();
          if (!argument.empty() && !Accept(")")) {
            Fail("missing )");
          }
          if (known->argument == Argument::Zone) {
            node.zone = ZoneByName(argument);
          } else if (known->value == Value::SlowPacketMs) {
            node.packet = PacketByName(argument);
          } else {
            node.text = argument;
          }
        }
        if (Accept("changed")) {
          node.op = Op::Changed;
        } else {
          static const struct {
            const char* token;
            Op op;
          } ops[] = {{">=", Op::GreaterEqual}, {"<=", Op::LessEqual}, {"==", Op::Equal}, {"!=", Op::NotEqual}, {">", Op::Greater}, {"<", Op::Less}, {"=", Op::Equal}};
          bool found = false;
          for (const auto& op : ops) {
            if (Accept(op.token)) {
              node.op = op.op;
              found = true;
              break;
            }
          }
          if (!found) {
            Fail("expected > >= < <= == != or changed");
          }
          Skip();
          char* end = nullptr;
          node.number = std::strtod(m_text.c_str() + m_at, &end);
          if (end == m_text.c_str() + m_at) {
            Fail("expected a number");
          }
          m_at = static_cast<std::size_t>(end - m_text.c_str());
        }
        node.label = m_text.substr(start, m_at - start);
        m_nodes[index] = std::move(node);
        return index;
      }

      const std::string& m_text;
      std::vector<Node>& m_nodes;
      std::size_t m_at = 0;
    };

    // `when` as text, or JSON {"all": [...]} / {"any": [...]} / {"not": ...} of texts and such objects.
    int Compile(const Json& when, std::vector<Node>& nodes, std::string& text) {
      if (when.is_string()) {
        const std::string source = when.as<std::string>();
        text = source;
        return Parser(source, nodes).Parse();
      }
      if (!when.is_object() || when.size() != 1) {
        throw std::invalid_argument("when must be a condition text, or an object with one key: all, any or not");
      }
      const auto& member = *when.object_range().begin();
      const std::string key(member.key());
      if (key == "not") {
        std::string inner;
        const int child = Compile(member.value(), nodes, inner);
        Node node = {};
        node.kind = Node::Not;
        node.children = {child};
        nodes.push_back(std::move(node));
        text = "not (" + inner + ")";
        return static_cast<int>(nodes.size() - 1);
      }
      if ((key != "all" && key != "any") || !member.value().is_array() || member.value().empty()) {
        throw std::invalid_argument("when: all and any take a non-empty list of conditions");
      }
      std::vector<int> children;
      for (const Json& item : member.value().array_range()) {
        std::string inner;
        children.push_back(Compile(item, nodes, inner));
        text += (text.empty() ? "(" : key == "all" ? " and " : " or ") + inner;
      }
      text += ")";
      Node node = {};
      node.kind = key == "all" ? Node::All : Node::Any;
      node.children = std::move(children);
      nodes.push_back(std::move(node));
      return static_cast<int>(nodes.size() - 1);
    }

    // ---- evaluation (monitor thread, under g_lock) ----

    struct Context {
      const FrameRecord* frame;
      const FrameRecord* previous;
      std::uint64_t end;  // ticks at the end of the frame
      double median, fps;
      ProcessStats process;
    };

    double EventMs(const Context& context, EventKind kind, const Node& node) {
      double worst = 0;
      const std::uint64_t from = kind == EventMapLoad ? context.previous->begin : context.frame->begin;
      for (const EventRecord& event : g_events) {
        if (event.kind != kind || event.time < from || event.time > context.end) {
          continue;
        }
        if (kind == EventSlowPacket && node.packet != ~0u && event.value != node.packet) {
          continue;
        }
        if (kind == EventSlowLoad && !node.text.empty() && Lower(event.text).find(Lower(node.text)) == std::string::npos) {
          continue;
        }
        worst = std::max(worst, event.duration / 1000.0);
      }
      return worst;
    }

    double Read(const Node& node, const Context& context) {
      const FrameRecord& f = *context.frame;
      const FrameRecord& p = *context.previous;
      const double period = (f.gap + f.work) / 1000.0;
      switch (node.value) {
      case Value::FrameMs: return period;
      case Value::WorkMs: return f.work / 1000.0;
      case Value::GapMs: return f.gap / 1000.0;
      case Value::MedianMs: return context.median;
      case Value::FrameXMedian: return context.median > 0 ? period / context.median : 0.0;
      case Value::Fps: return context.fps;
      case Value::Rendered: return f.rendered;
      case Value::Actors: return f.actors;
      case Value::Objects: return f.objects;
      case Value::Items: return f.items;
      case Value::Skills: return f.skills;
      case Value::ActorsDelta: return static_cast<double>(f.actors) - p.actors;
      case Value::ObjectsDelta: return static_cast<double>(f.objects) - p.objects;
      case Value::ItemsDelta: return static_cast<double>(f.items) - p.items;
      case Value::SkillsDelta: return static_cast<double>(f.skills) - p.skills;
      case Value::PacketsIn: return f.packetsIn;
      case Value::PacketsOut: return f.packetsOut;
      case Value::BytesIn: return f.bytesIn;
      case Value::BytesOut: return f.bytesOut;
      case Value::Primitives: return f.primitives;
      case Value::Message: return f.messageTime > 0 ? f.message : 0.0;
      case Value::MessageMs: return f.messageTime / 1000.0;
      case Value::Messages: return f.messages;
      case Value::PrivateMb: return context.process.privateMb;
      case Value::AddressUsedMb: return context.process.totalAddressMb - context.process.freeAddressMb;
      case Value::FreeAddressMb: return context.process.freeAddressMb;
      case Value::ZoneMs: return f.self[node.zone] / 1000.0;
      case Value::ZoneTotalMs: return f.total[node.zone] / 1000.0;
      case Value::ZoneCalls: return f.calls[node.zone];
      case Value::SlowLoadMs: return EventMs(context, EventSlowLoad, node);
      case Value::SlowPacketMs: return EventMs(context, EventSlowPacket, node);
      case Value::MapLoadMs: return EventMs(context, EventMapLoad, node);
      }
      return 0;
    }

    // Every leaf is read (no short cut), so `changed` always compares with the frame just before.
    bool Evaluate(std::vector<Node>& nodes, int index, const Context& context) {
      Node& node = nodes[index];
      switch (node.kind) {
      case Node::Leaf: {
        node.current = Read(node, context);
        bool result = false;
        switch (node.op) {
        case Op::Greater: result = node.current > node.number; break;
        case Op::GreaterEqual: result = node.current >= node.number; break;
        case Op::Less: result = node.current < node.number; break;
        case Op::LessEqual: result = node.current <= node.number; break;
        case Op::Equal: result = node.current == node.number; break;
        case Op::NotEqual: result = node.current != node.number; break;
        case Op::Changed: result = node.hasPrevious && node.current != node.previous; break;
        }
        node.previous = node.current;
        node.hasPrevious = true;
        return result;
      }
      case Node::Not:
        return !Evaluate(nodes, node.children[0], context);
      case Node::All: {
        bool result = true;
        for (const int child : node.children) {
          result = Evaluate(nodes, child, context) && result;
        }
        return result;
      }
      case Node::Any: {
        bool result = false;
        for (const int child : node.children) {
          result = Evaluate(nodes, child, context) || result;
        }
        return result;
      }
      }
      return false;
    }

    bool LeafResult(const Node& node) {
      switch (node.op) {
      case Op::Greater: return node.current > node.number;
      case Op::GreaterEqual: return node.current >= node.number;
      case Op::Less: return node.current < node.number;
      case Op::LessEqual: return node.current <= node.number;
      case Op::Equal: return node.current == node.number;
      case Op::NotEqual: return node.current != node.number;
      case Op::Changed: return true;  // it fired, so a `changed` in the match did change
      }
      return false;
    }

    // Makes room for `count` items at the cursor of a pool of `size`, wrapping to its start when they don't fit
    // before its end, and drops the captures whose items are there. Returns where they go.
    std::size_t Reserve(std::size_t& cursor, std::size_t count, std::size_t size, std::size_t Capture::*start, std::size_t Capture::*length) {
      if (cursor + count > size) {
        cursor = 0;
      }
      const std::size_t begin = cursor, end = cursor + count;
      g_captures.erase(std::remove_if(g_captures.begin(), g_captures.end(),
                                      [&](const Capture& capture) {
                                        const std::size_t first = capture.*start, last = first + capture.*length;
                                        return capture.*length != 0 && first < end && begin < last;
                                      }),
                       g_captures.end());
      return begin;
    }

    void Finish(Pending& pending) {
      const Ring<FrameRecord, FrameCapacity>& ring = g_recorder.frames;
      const std::uint32_t first = pending.frame - std::min<std::uint32_t>(pending.frame, static_cast<std::uint32_t>(pending.before));
      const std::uint32_t kept = ring.ReadRange(first, pending.frame + pending.after + 1, g_scratch);
      if (g_scratch.empty() || kept > pending.frame) {
        return;  // the frame that matched is already gone from the ring
      }
      Capture capture;
      capture.id = g_nextId++;
      capture.trigger = std::move(pending.trigger);
      capture.when = std::move(pending.when);
      capture.fired = pending.fired;
      capture.firstFrame = kept;
      capture.firedIndex = pending.frame - kept;
      capture.matched = std::move(pending.matched);
      capture.frameCount = g_scratch.size();
      capture.frameStart = Reserve(g_frameCursor, capture.frameCount, FramePoolSize, &Capture::frameStart, &Capture::frameCount);
      std::copy(g_scratch.begin(), g_scratch.end(), g_framePool.begin() + capture.frameStart);
      g_frameCursor += capture.frameCount;

      const FrameRecord& head = g_scratch.front();
      const FrameRecord& tail = g_scratch.back();
      const std::uint64_t from = head.begin;
      const std::uint64_t to = tail.begin + TicksOfMicroseconds(tail.work);
      capture.complete = OldestSample() <= from;
      capture.wordStart = Reserve(g_wordCursor, MaxCaptureWords, SamplePoolWords, &Capture::wordStart, &Capture::wordCount);
      bool truncated = false;
      capture.wordCount = CopySamples(g_recorder.mainThread, from, to, g_wordPool.data() + capture.wordStart, MaxCaptureWords, truncated);
      capture.complete = capture.complete && !truncated;
      g_wordCursor += capture.wordCount;
      if (g_captures.size() == MaxCaptures) {
        g_captures.pop_front();
      }
      g_captures.push_back(std::move(capture));
    }

    void UpdateRateFloor() {
      int hz = 0;
      for (const Trigger& trigger : g_triggers) {
        hz = std::max(hz, trigger.hz);
      }
      SetSampleRateFloor(hz);
    }

    void Activity() {
      g_active.store(static_cast<int>(g_triggers.size() + g_pending.size()), std::memory_order_release);
    }

    Json TriggerJson(const Trigger& trigger) {
      Json json(jsoncons::json_object_arg);
      json.insert_or_assign("name", trigger.name);
      json.insert_or_assign("when", trigger.when);
      json.insert_or_assign("before_frames", trigger.before);
      json.insert_or_assign("after_frames", trigger.after);
      json.insert_or_assign("cooldown_s", Microseconds(trigger.cooldown) / 1e6);
      json.insert_or_assign("max_fires", trigger.maxFires);
      json.insert_or_assign("fires", trigger.fires);
      json.insert_or_assign("hz", trigger.hz);
      return json;
    }

    double NumberOf(const Json& parameters, const char* key, double fallback, double low, double high) {
      if (!parameters.contains(key)) {
        return fallback;
      }
      const Json& item = parameters.at(key);
      double value;
      if (item.is_number()) {
        value = item.as_double();
      } else if (item.is_string()) {
        char* end = nullptr;
        const std::string text = item.as<std::string>();
        value = std::strtod(text.c_str(), &end);
        if (end == text.c_str() || *end != '\0') {
          throw std::invalid_argument(std::string(key) + " must be a number");
        }
      } else {
        throw std::invalid_argument(std::string(key) + " must be a number");
      }
      return std::clamp(value, low, high);
    }

    Json Arm(Trigger trigger) {
      AcquireSRWLockExclusive(&g_lock);
      if (g_framePool.empty()) {
        g_framePool.resize(FramePoolSize);
        g_wordPool.resize(SamplePoolWords);
        g_scratch.reserve(2 * MaxFramesAround + 1);
        g_events.reserve(1024);
      }
      // push_back may reallocate, so the trigger is found again by index, not through the iterator from before.
      const auto existing = std::find_if(g_triggers.begin(), g_triggers.end(), [&](const Trigger& t) { return t.name == trigger.name; });
      std::size_t index;
      if (existing != g_triggers.end()) {
        index = static_cast<std::size_t>(existing - g_triggers.begin());
        g_triggers[index] = std::move(trigger);
      } else {
        g_triggers.push_back(std::move(trigger));
        index = g_triggers.size() - 1;
      }
      const Json json = TriggerJson(g_triggers[index]);
      UpdateRateFloor();
      Activity();
      ReleaseSRWLockExclusive(&g_lock);
      return json;
    }
  }

  void EvaluateTriggers() {
    const std::uint32_t head = g_recorder.frames.Head();
    if (g_active.load(std::memory_order_acquire) == 0) {
      g_nextFrame = head;
      g_havePrevious = false;
      return;
    }
    if (g_nextFrame == head && g_pending.empty()) {
      return;
    }
    AcquireSRWLockExclusive(&g_lock);
    if (head - g_nextFrame > FrameCapacity - 2) {
      g_nextFrame = head - (FrameCapacity - 2);
      g_havePrevious = false;
    }
    if (g_nextFrame != head && !g_triggers.empty()) {
      Context context = {};
      static std::vector<SecondRecord> seconds;
      if (seconds.capacity() == 0) {
        seconds.reserve(4);
      }
      g_seconds.Read(1, seconds);
      context.median = seconds.empty() ? 0.0 : seconds[0].p50;
      context.fps = seconds.empty() ? 0.0 : seconds[0].fps;
      context.process = Process();
      if (std::any_of(g_triggers.begin(), g_triggers.end(), [](const Trigger& trigger) { return trigger.events; })) {
        g_recorder.events.Read(1023, g_events);
      } else {
        g_events.clear();
      }
      FrameRecord frame;
      for (; g_nextFrame != head; ++g_nextFrame) {
        if (!g_recorder.frames.Get(g_nextFrame, frame)) {
          g_havePrevious = false;
          continue;
        }
        context.frame = &frame;
        context.previous = g_havePrevious ? &g_previous : &frame;
        context.end = frame.begin + TicksOfMicroseconds(frame.work);
        for (Trigger& trigger : g_triggers) {
          const bool hit = Evaluate(trigger.nodes, 0, context);
          if (!hit || (trigger.maxFires > 0 && trigger.fires >= trigger.maxFires) ||
              (trigger.hasFired && frame.begin - trigger.lastFire < trigger.cooldown)) {
            continue;
          }
          ++trigger.fires;
          trigger.hasFired = true;
          trigger.lastFire = frame.begin;
          Pending pending;
          pending.trigger = trigger.name;
          pending.when = trigger.when;
          pending.frame = g_nextFrame;
          pending.before = trigger.before;
          pending.after = trigger.after;
          pending.fired = frame.begin;
          for (const Node& node : trigger.nodes) {
            if (node.kind == Node::Leaf) {
              pending.matched.push_back({node.label, node.current, LeafResult(node)});
            }
          }
          g_pending.push_back(std::move(pending));
        }
        g_previous = frame;
        g_havePrevious = true;
      }
    }
    g_nextFrame = head;
    for (auto pending = g_pending.begin(); pending != g_pending.end();) {
      if (head - pending->frame > static_cast<std::uint32_t>(pending->after)) {
        Finish(*pending);
        pending = g_pending.erase(pending);
      } else {
        ++pending;
      }
    }
    Activity();
    ReleaseSRWLockExclusive(&g_lock);
  }

  Json SetTrigger(const Json& parameters) {
    if (!parameters.is_object() || !parameters.contains("name") || !parameters.at("name").is_string() || !parameters.contains("when")) {
      throw std::invalid_argument("name (text) and when are required");
    }
    Trigger trigger = {};
    trigger.name = parameters.at("name").as<std::string>();
    if (trigger.name.empty()) {
      throw std::invalid_argument("name must not be empty");
    }
    std::vector<Node> nodes;
    Json when = parameters.at("when");
    if (when.is_string()) {
      const std::string text = when.as<std::string>();
      const std::size_t first = text.find_first_not_of(" \t\r\n");
      if (first != std::string::npos && text[first] == '{') {
        try {
          when = Json::parse(text);
        } catch (const std::exception& error) {
          throw std::invalid_argument(std::string("when is not valid JSON: ") + error.what());
        }
      }
    }
    const int root = Compile(when, nodes, trigger.when);
    // Evaluate starts at nodes[0]: put the root there.
    if (root != 0) {
      std::swap(nodes[0], nodes[root]);
      for (Node& node : nodes) {
        for (int& child : node.children) {
          child = child == 0 ? root : child == root ? 0 : child;
        }
      }
    }
    trigger.events = std::any_of(nodes.begin(), nodes.end(), [](const Node& node) {
      return node.kind == Node::Leaf && (node.value == Value::SlowLoadMs || node.value == Value::SlowPacketMs || node.value == Value::MapLoadMs);
    });
    trigger.nodes = std::move(nodes);
    trigger.before = static_cast<int>(NumberOf(parameters, "before_frames", 2, 0, MaxFramesAround));
    trigger.after = static_cast<int>(NumberOf(parameters, "after_frames", 2, 0, MaxFramesAround));
    trigger.cooldown = TicksOfMicroseconds(NumberOf(parameters, "cooldown_s", 0, 0, 3600) * 1e6);
    trigger.maxFires = static_cast<int>(NumberOf(parameters, "max_fires", 0, 0, 100000));
    trigger.hz = static_cast<int>(NumberOf(parameters, "hz", 0, 0, MaxSampleRate));
    return Arm(std::move(trigger));
  }

  Json SlowFrameTrigger(const Json& parameters) {
    const double minimum = NumberOf(parameters, "min_ms", -1, 0, 100000);
    if (parameters.contains("min_ms") && minimum == 0) {
      return ClearTriggers("slow");
    }
    Json set(jsoncons::json_object_arg);
    set.insert_or_assign("name", "slow");
    set.insert_or_assign("when", minimum > 0 ? "frame_ms >= " + std::to_string(minimum) : std::string("frame_x_median >= 2.5 and frame_ms >= 8"));
    set.insert_or_assign("before_frames", 0);
    set.insert_or_assign("after_frames", 0);
    set.insert_or_assign("max_fires", NumberOf(parameters, "keep", 0, 0, 100000));
    set.insert_or_assign("hz", NumberOf(parameters, "hz", 0, 0, MaxSampleRate));
    return SetTrigger(set);
  }

  Json ListTriggers() {
    Json out(jsoncons::json_object_arg);
    Json list(jsoncons::json_array_arg);
    AcquireSRWLockShared(&g_lock);
    for (const Trigger& trigger : g_triggers) {
      list.push_back(TriggerJson(trigger));
    }
    out.insert_or_assign("pending_captures", g_pending.size());
    out.insert_or_assign("captures_kept", g_captures.size());
    std::size_t frames = 0, words = 0;
    for (const Capture& capture : g_captures) {
      frames += capture.frameCount;
      words += capture.wordCount;
    }
    const bool allocated = !g_framePool.empty();
    ReleaseSRWLockShared(&g_lock);
    out.insert_or_assign("triggers", std::move(list));
    Json memory(jsoncons::json_object_arg);
    memory.insert_or_assign("pool_mb", allocated ? (FramePoolSize * sizeof(FrameRecord) + SamplePoolWords * 4) / (1024.0 * 1024.0) : 0.0);
    memory.insert_or_assign("frames_used", frames);
    memory.insert_or_assign("frames_capacity", FramePoolSize);
    memory.insert_or_assign("sample_words_used", words);
    memory.insert_or_assign("sample_words_capacity", SamplePoolWords);
    out.insert_or_assign("memory", std::move(memory));
    return out;
  }

  Json ClearTriggers(const std::string& name) {
    AcquireSRWLockExclusive(&g_lock);
    const std::size_t before = g_triggers.size();
    g_triggers.erase(std::remove_if(g_triggers.begin(), g_triggers.end(), [&](const Trigger& t) { return name.empty() || t.name == name; }),
                     g_triggers.end());
    const std::size_t cleared = before - g_triggers.size();
    UpdateRateFloor();
    Activity();
    ReleaseSRWLockExclusive(&g_lock);
    if (!name.empty() && cleared == 0) {
      throw std::invalid_argument("no trigger named " + name);
    }
    Json out(jsoncons::json_object_arg);
    out.insert_or_assign("cleared", cleared);
    return out;
  }

  namespace {
    void CopyOut(const Capture& capture, CaptureCopy& out) {
      out.id = capture.id;
      out.trigger = capture.trigger;
      out.when = capture.when;
      out.fired = capture.fired;
      out.firstFrame = capture.firstFrame;
      out.firedIndex = capture.firedIndex;
      out.matched = capture.matched;
      out.frames.assign(g_framePool.begin() + capture.frameStart, g_framePool.begin() + capture.frameStart + capture.frameCount);
      out.samples.assign(g_wordPool.begin() + capture.wordStart, g_wordPool.begin() + capture.wordStart + capture.wordCount);
      out.samplesComplete = capture.complete;
    }
  }

  void CopyCaptures(const std::string& trigger, std::size_t limit, std::vector<CaptureCopy>& out) {
    out.clear();
    AcquireSRWLockShared(&g_lock);
    for (auto capture = g_captures.rbegin(); capture != g_captures.rend() && out.size() < limit; ++capture) {
      if (trigger.empty() || capture->trigger == trigger) {
        out.emplace_back();
        CopyOut(*capture, out.back());
      }
    }
    ReleaseSRWLockShared(&g_lock);
  }

  bool CopyCapture(std::uint32_t id, CaptureCopy& out) {
    bool found = false;
    AcquireSRWLockShared(&g_lock);
    for (const Capture& capture : g_captures) {
      if (capture.id == id) {
        CopyOut(capture, out);
        found = true;
        break;
      }
    }
    ReleaseSRWLockShared(&g_lock);
    return found;
  }
}
