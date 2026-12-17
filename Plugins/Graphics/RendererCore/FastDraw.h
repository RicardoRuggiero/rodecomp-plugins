#pragma once
#include "NativeDevice.h"

// Positions are object space. Dot each row with (x,y,z,1) for D3D clip coordinates
// (including half-pixel correction). z in [0,w]. Colors packed as D3DCOLOR.
struct WorldVertex {
  float x, y, z;
  std::uint32_t diffuse, specular;
  float u, v, u1, v1;
};
struct WorldMesh {
  const WorldVertex* vertices; // triangle list, immutable until release
  UINT count;
  float minimum[3], maximum[3];
  std::uint64_t id; // globally unique, never reused
};
struct WorldDraw {
  WorldMesh mesh;
  float clip[4][4];
  bool lightmapped;
  std::uint8_t cull = 0; // 0 inherits the queue; otherwise D3DCULL
  float fogStart = 0, fogEnd = 0; // increasing range derives specular alpha from clip w
};
struct SpriteQuad {
  struct Vertex { float x, y, z, rhw; std::uint32_t diffuse, specular; float u, v; } vertices[4];
  GpuResource* texture;
};
// A queued sprite read in place: its four strip vertices (the game's RenderVertex, the same 32 bytes as
// SpriteQuad::Vertex) and its texture. The backend copies the vertices straight into GPU upload memory.
struct SpriteSource {
  const SpriteQuad::Vertex* vertices;
  GpuResource* texture;
};
// Backends advertise support only after successful pipeline setup. False means no draws recorded.
struct FastDraw {
  virtual bool WorldReady() const = 0;
  virtual void World(const WorldDraw& draw, std::uint32_t key, const DrawConstants& constants, GpuResource* first, GpuResource* second) = 0;
  virtual void ReleaseWorld(std::uint64_t id) = 0;
  virtual bool Sprites(const SpriteQuad* quads, UINT count, std::uint32_t key, const DrawConstants& constants) = 0;
};
