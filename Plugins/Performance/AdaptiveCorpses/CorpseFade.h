#pragma once
#include <cstdint>

// A short history of creation times, not actor pointers. Subtraction is modulo 2^32
// because the game's millisecond clock wraps. Only the world thread touches this.
struct CorpseFade {
  static constexpr unsigned threshold = 32;
  static constexpr unsigned window = 1000;
  static constexpr unsigned duration = 500;
  std::uint32_t births[threshold]{};
  unsigned next = 0, count = 0;
  std::uint32_t start = 0, last = 0, peak = 0;
  bool active = false;

  void Spawn(std::uint32_t now) {
    if (count && now - last > window) count = 0;
    if (active && now - peak >= duration) active = false;
    last = now;
    births[next] = now;
    next = (next + 1) % threshold;
    if (count < threshold) ++count;
    if (count == threshold && now - births[next] <= window) {
      if (!active) start = now;
      active = true;
      peak = now;
    }
  }

  // Existing bodies accelerate from their current opacity, not from full white.
  // Bodies created during the burst get their own full fade. A later quiet death
  // must not revive or extend a body from an earlier burst.
  unsigned Alpha(std::uint32_t now, std::uint32_t born, unsigned original) const {
    if (!active) return original;
    const auto age = now - born;
    if (age < now - peak) return original;
    const auto since = now - start;
    const auto elapsed = age < since ? age : since;
    if (elapsed >= duration) return 0;
    const auto initialAge = age - elapsed;
    const auto initial = initialAge < 6120 ? (6120 - initialAge) / 24 : 0;
    const auto alpha = initial * (duration - elapsed) / duration;
    return alpha < original ? alpha : original;
  }
};
