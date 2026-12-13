#pragma once
#include <cmath>
#include <vector>
class CTexture;

namespace enhanced::windows {
  struct Vec {
    float x, y, z;
  };
  inline Vec operator+(Vec a, Vec b) {
    return {a.x + b.x, a.y + b.y, a.z + b.z};
  }
  inline Vec operator-(Vec a, Vec b) {
    return {a.x - b.x, a.y - b.y, a.z - b.z};
  }
  inline Vec operator*(Vec a, float s) {
    return {a.x * s, a.y * s, a.z * s};
  }
  inline float Dot(Vec a, Vec b) {
    return a.x * b.x + a.y * b.y + a.z * b.z;
  }
  inline Vec Cross(Vec a, Vec b) {
    return {a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
  }
  inline float Length(Vec a) {
    return std::sqrt(Dot(a, a));
  }
  inline Vec Unit(Vec a) {
    const float len = Length(a);
    return len > 1e-6f ? a * (1.0f / len) : Vec{};
  }
  struct Vertex {
    Vec p;
    float u, v;
  };
  struct Piece {
    const CTexture* texture;
    std::vector<Vertex> vertices;
  };
  struct Window {
    Vec origin, t, b, n;
    float size, level, warmth, on;
    unsigned mapRevision = 0;
    int slot = -1;
    bool fresh = true;
    std::vector<Piece> pieces;
  };
}
