#pragma once

namespace shake {
  struct Offset {
    float x, z, distance, pitch;
  };

  // Index the noise by start time and sample, not the number of frames drawn. Skipped
  // samples cost nothing and do not advance the game's shared random sequence.
  inline unsigned Mix(unsigned n) {
    n ^= n >> 16;
    n *= 0x7feb352du;
    n ^= n >> 15;
    n *= 0x846ca68bu;
    return n ^ (n >> 16);
  }

  inline float Jitter(unsigned byte, float divisor) {
    return (static_cast<int>((byte & 255u) % 5) - 2) / divisor;
  }

  inline Offset Sample(unsigned seed, unsigned index, float horizontal, float distance, float pitch) {
    const unsigned noise = Mix(seed + index);
    const float sign = index & 1 ? -1.f : 1.f;
    return {sign*horizontal + Jitter(noise,10.f), sign*horizontal + Jitter(noise >> 8,10.f),
            sign*distance + Jitter(noise >> 16,10.f), sign*pitch + Jitter(noise >> 24,15.f)};
  }

  inline Offset At(unsigned start, unsigned elapsed, unsigned rate, float horizontal, float distance, float pitch) {
    const auto ticks = static_cast<unsigned long long>(elapsed) * rate;
    const unsigned index = static_cast<unsigned>(ticks / 1000);
    const float t = static_cast<float>(ticks % 1000) * .001f;
    const float blend = t*t*(3.f - 2.f*t);
    const auto a = Sample(start,index,horizontal,distance,pitch);
    const auto b = Sample(start,index+1,horizontal,distance,pitch);
    return {a.x + (b.x-a.x)*blend, a.z + (b.z-a.z)*blend,
            a.distance + (b.distance-a.distance)*blend, a.pitch + (b.pitch-a.pitch)*blend};
  }
}
