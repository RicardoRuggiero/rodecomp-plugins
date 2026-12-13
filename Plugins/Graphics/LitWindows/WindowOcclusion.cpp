#include "WindowOcclusion.h"

#include "ModelTriangles.h"
#include "WindowMask.h"

#include "Contents/Ground/GroundGeometry.h"
#include "Contents/World/World.h"
#include "Render/Textures/Texture.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <vector>

namespace litwindows {
  namespace {
    constexpr int kSide = 64;
    constexpr float kHalf = kSide * .5f;
    std::vector<vector3d> g_points;  // VisitModelFaces scratch, shared between windows on the render thread

    Vec Local(const Window& w, Vec p) {
      p = p - w.origin;
      return {Dot(p, w.t), Dot(p, w.b), Dot(p, w.n)};
    }

    // Invert the shader's stereographic projection at texel centres. A zero direction outside the disc
    // cannot intersect any plane. Positive rows go up the window (along b), not down the screen.
    const auto kRays = [] {
      std::array<Vec, kSide * kSide> rays{};
      for (int y = 0; y < kSide; ++y) {
        const float v = (y + .5f) / kHalf - 1;
        for (int x = 0; x < kSide; ++x) {
          const float u = (x + .5f) / kHalf - 1;
          const float r2 = u * u + v * v;
          if (r2 <= 1)
            rays[y * kSide + x] = Vec{2 * u, 2 * v, 1 - r2} * (1 / (1 + r2));
        }
      }
      return rays;
    }();

    struct Footprint {
      int x0, y0, x1, y1;

      // Clip at the horizon first. A face crossing the light's plane can have a curved fourth edge
      // there, and projecting its vertices behind the light would go through the projection pole.
      Footprint(Vec a, Vec b, Vec c) {
        Vec edge[4];
        int count = 0;
        Vec p = c;
        for (Vec q : {a, b, c}) {
          if ((p.z < 0 && q.z > 0) || (p.z > 0 && q.z < 0))
            edge[count++] = Unit(p + (q - p) * (p.z / (p.z - q.z)));
          if (q.z >= 0)
            edge[count++] = Unit(q);
          p = q;
        }

        // Bound each curved edge with six intervals on the sphere. Between adjacent unit directions
        // the length of their lerp is at least cos(angle/2). Replacing it by 1 gives a point between
        // the two projected endpoints, off by at most 1 - cos(angle/2) <= (1 - dot) / 2 per axis.
        float left = 1, right = -1, bottom = 1, top = -1, minDot = 1;
        Vec start = edge[count - 1];
        for (int i = 0; i < count; ++i) {
          Vec prev = start;
          const Vec step = (edge[i] - start) * (1.f / 6);
          for (int j = 1; j <= 6; ++j) {
            const Vec dir = j == 6 ? edge[i] : Unit(start + step * static_cast<float>(j));
            minDot = std::min(minDot, Dot(prev, dir));
            const float scale = 1 / (1 + dir.z);
            const float u = dir.x * scale, v = dir.y * scale;
            left = std::min(left, u);
            right = std::max(right, u);
            bottom = std::min(bottom, v);
            top = std::max(top, v);
            prev = dir;
          }
          start = edge[i];
        }
        const float pad = .5f * (1 - minDot) + 1e-5f;
        x0 = std::max(0, static_cast<int>((1 + left - pad) * kHalf + .5f));
        y0 = std::max(0, static_cast<int>((1 + bottom - pad) * kHalf + .5f));
        x1 = std::min(kSide, static_cast<int>((1 + right + pad) * kHalf + .5f));
        y1 = std::min(kSide, static_cast<int>((1 + top + pad) * kHalf + .5f));
      }
    };

    struct Map {
      float* slot;
      unsigned pitch;
      float nearest[kSide * kSide];

      Map(float* pixels, unsigned stride, float reach) : slot(pixels), pitch(stride) {
        std::fill_n(nearest, kSide * kSide, reach);
        for (int y = 0; y < kSide; ++y) {
          float* dst = slot + pitch * y;
          for (int x = 0; x < kSide; ++x, dst += 4) {
            dst[0] = dst[1] = dst[2] = 0;
            dst[3] = 1e4f;
          }
        }
      }

      void Rasterize(const Vertex& a, const Vertex& b, const Vertex& c, const CTexture* texture, Vec normal, float d) {
        const Footprint box(a.p, b.p, c.p);
        if (box.x0 >= box.x1 || box.y0 >= box.y1) return;

        // Barycentric gradients on the original plane. Test each candidate ray exactly, not against
        // straight chords between projected samples: those leave seams and warp cutouts on near faces.
        const Vec ab = b.p - a.p, ac = c.p - a.p;
        const Vec gradB = Cross(ac, normal);
        const float invArea = 1 / Dot(gradB, ab);
        const Vec wb = gradB * invArea, wc = Cross(normal, ab) * invArea;
        for (int y = box.y0; y < box.y1; ++y) {
          float* pixel = slot + pitch * y + 4 * box.x0;
          for (int x = box.x0; x < box.x1; ++x, pixel += 4) {
            const int index = y * kSide + x;
            const Vec ray = kRays[index];
            const float slope = Dot(normal, ray);
            if (slope * nearest[index] <= d) continue;
            const float distance = d / slope;
            const Vec offset = ray * distance - a.p;
            const float v = Dot(wb, offset), w = Dot(wc, offset);
            if (v < -1e-5f || w < -1e-5f || v + w > 1.00001f) continue;
            if (texture && !Opaque(texture, a.u + v * (b.u - a.u) + w * (c.u - a.u),
                                   a.v + v * (b.v - a.v) + w * (c.v - a.v))) continue;
            nearest[index] = distance;
            pixel[0] = normal.x;
            pixel[1] = normal.y;
            pixel[2] = normal.z;
            pixel[3] = d;
          }
        }
      }
    };

    // One traversal and the same rejection rules for both map construction and the diagnostic dump.
    struct Geometry {
      const Window& window;
      float reach;
      Map* map;
      FILE* file;

      void Triangle(const Vertex& a, const Vertex& b, const Vertex& c, const CTexture* texture,
                    const char* source, unsigned object, int face) const {
        if (std::max({a.p.z, b.p.z, c.p.z}) <= 0 || std::min({a.p.z, b.p.z, c.p.z}) >= reach ||
            std::max({a.p.x, b.p.x, c.p.x}) <= -reach || std::min({a.p.x, b.p.x, c.p.x}) >= reach ||
            std::max({a.p.y, b.p.y, c.p.y}) <= -reach || std::min({a.p.y, b.p.y, c.p.y}) >= reach) return;
        Vec normal = Unit(Cross(b.p - a.p, c.p - a.p));
        float d = Dot(normal, a.p);
        // Both windings block light. Orient each plane so the light lies on the negative side and
        // the shader's signed distance (including its 0.1 world unit bias) is positive behind it.
        if (d < 0) {
          normal = normal * -1;
          d = -d;
        }
        if (d < 1e-5f || d >= reach) return;
        if (map) {
          map->Rasterize(a, b, c, texture, normal, d);
        } else {
          std::fprintf(file, "triangle %u %s %d", object, source, face);
          for (const Vertex* v : {&a, &b, &c})
            std::fprintf(file, " %.9g %.9g %.9g %.9g %.9g", v->p.x, v->p.y, v->p.z, v->u, v->v);
          std::fprintf(file, " %.256s\n", texture ? texture->m_name : "-");
        }
      }

      void Ground(const GroundGeometry& ground) const {
        const float size = ground.cellSize;
        if (size <= 0 || ground.cells.size() != static_cast<size_t>(ground.width) * ground.height) return;
        const int col = static_cast<int>(std::floor(window.origin.x / size)) + ground.width / 2;
        const int row = static_cast<int>(std::floor(window.origin.z / size)) + ground.height / 2;
        const int cells = static_cast<int>(std::ceil(reach / size));
        for (int y = std::max(0, row - cells); y <= std::min(ground.height - 1, row + cells); ++y) {
          for (int x = std::max(0, col - cells); x <= std::min(ground.width - 1, col + cells); ++x) {
            const unsigned index = y * ground.width + x;
            const GroundCell& cell = ground.cells[index];
            const auto quad = [&](const GroundQuad* q, const char* name, float sink) {
              if (!q) return;
              Vertex v[4];
              for (int i = 0; i < 4; ++i) {
                const GroundVertex& src = q->vertices[i];
                const float* p = src.position;
                v[i] = {Local(window, {p[0], p[1] + sink, p[2]}), src.u, src.v};
              }
              Triangle(v[0], v[1], v[2], q->texture, name, index, 0);
              Triangle(v[2], v[1], v[3], q->texture, name, index, 1);
            };
            // World y increases downwards. Sink only the tops, keeping the full height of stair risers.
            quad(cell.top, "top", size * .25f);
            quad(cell.side1, "side1", 0);
            quad(cell.side2, "side2", 0);
          }
        }
      }

      void Visit(CWorld& world) const {
        const int published = std::min(world.published, static_cast<int>(world.models.size()));
        const Vec p = window.origin;
        for (int i = 0; i < published; ++i) {
          C3dActor* model = world.models[i];
          if (!model || model->maximum[0] < p.x - reach || model->minimum[0] > p.x + reach ||
              model->maximum[1] < p.y - reach || model->minimum[1] > p.y + reach ||
              model->maximum[2] < p.z - reach || model->minimum[2] > p.z + reach) continue;
          enhanced::VisitModelFaces(*model, g_points, [&](const C3dNode& node, int face, const vector3d& a, const vector3d& b, const vector3d& c) {
            const Vec pa = Local(window, {a.x, a.y, a.z}), pb = Local(window, {b.x, b.y, b.z}), pc = Local(window, {c.x, c.y, c.z});
            const bool textured = !node.textures.empty() && static_cast<size_t>(face) < node.faceState.size();
            const CTexture* texture = textured ? node.textures[node.mesh->faces[face].texture % node.textures.size()] : nullptr;
            static constexpr float none[3][2] = {};
            const float (*uv)[2] = texture ? node.faceState[face].uv : none;
            Triangle({pa, uv[0][0], uv[0][1]}, {pb, uv[1][0], uv[1][1]}, {pc, uv[2][0], uv[2][1]},
                     texture, node.name.c_str(), model->color, face);
          });
        }
        if (world.ground) Ground(*world.ground);
      }
    };

    float Reach(const Window& window) {
      return std::clamp(5 * window.size, 45.f, 75.f);
    }

    void Trim(Piece& piece, const Window& window, float edge, float sign, std::vector<Vertex>& out) {
      out.clear();
      Vertex a = piece.vertices.back();
      float da = sign * (Dot(a.p - window.origin, window.t) - edge);
      for (const Vertex& b : piece.vertices) {
        const float db = sign * (Dot(b.p - window.origin, window.t) - edge);
        if ((da < 0 && db > 0) || (da > 0 && db < 0)) {
          const float t = da / (da - db);
          out.push_back({a.p + (b.p - a.p) * t, a.u + (b.u - a.u) * t, a.v + (b.v - a.v) * t});
        }
        if (db >= 0) out.push_back(b);
        a = b;
        da = db;
      }
      out.swap(piece.vertices);
    }
  }

  void ClipShutters(C3dActor& model, Window& window) {
    float left = window.size, right = -left, bottom = left, top = right;
    for (const Piece& piece : window.pieces) {
      for (const Vertex& v : piece.vertices) {
        const Vec p = Local(window, v.p);
        left = std::min(left, p.x);
        right = std::max(right, p.x);
        bottom = std::min(bottom, p.y);
        top = std::max(top, p.y);
      }
    }
    const float height = top - bottom, width = right - left;
    float keepLeft = left, keepRight = right;
    enhanced::VisitModelFaces(model, g_points, [&](const C3dNode&, int, const vector3d& a, const vector3d& b, const vector3d& c) {
      // The glass is one unit behind the origin. Look for an upright panel of roughly window height
      // with its hinge just inside the wall and its free end outside. This excludes the painted face
      // itself, roof slopes, sills, and full storey walls at building corners.
      const Vec p = Local(window, {a.x, a.y, a.z}), q = Local(window, {b.x, b.y, b.z}), r = Local(window, {c.x, c.y, c.z});
      const float nearZ = std::min({p.z, q.z, r.z}) + 1, farZ = std::max({p.z, q.z, r.z}) + 1;
      if (nearZ >= -.001f || nearZ < -.25f * height || farZ <= .05f) return;
      const float low = std::min({p.y, q.y, r.y}), high = std::max({p.y, q.y, r.y});
      if (high - low > 1.8f * height || std::min(top, high) - std::max(bottom, low) < .6f * height) return;
      const Vec normal = Cross(q - p, r - p);
      if (std::fabs(normal.y) > .1f * Length(normal)) return;

      // Only remove the part hidden behind the painted glass. Depth testing already hides the glow
      // wherever the shutter is in front. Project the back portion onto the tangent at the hinge.
      const Vec hinge = p.z <= q.z && p.z <= r.z ? p : (q.z <= r.z ? q : r);
      const Vec tip = p.z >= q.z && p.z >= r.z ? p : (q.z >= r.z ? q : r);
      const float crossing = hinge.x + (tip.x - hinge.x) * (-nearZ / (farZ - nearZ));
      if (std::fabs(hinge.x - left) < .25f * width)
        keepLeft = std::max({keepLeft, hinge.x, crossing});
      if (std::fabs(hinge.x - right) < .25f * width)
        keepRight = std::min({keepRight, hinge.x, crossing});
    });
    if (keepLeft == left && keepRight == right) return;
    std::vector<Vertex> out;
    auto& pieces = window.pieces;
    pieces.erase(std::remove_if(pieces.begin(), pieces.end(), [&](Piece& piece) {
      if (keepLeft > left) Trim(piece, window, keepLeft, 1, out);
      if (keepRight < right && piece.vertices.size() >= 3) Trim(piece, window, keepRight, -1, out);
      return piece.vertices.size() < 3;
    }), pieces.end());
  }

  void BuildOcclusion(CWorld& world, Window& window, float* slot, unsigned pitch) {
    const float reach = Reach(window);
    Map map(slot, pitch, reach);
    Geometry{window, reach, &map, nullptr}.Visit(world);
  }

  void DumpOcclusion(CWorld& world, const Window& window, FILE* file) {
    std::fprintf(file, "# triangle placement-or-cell node-or-surface face (t b n u v) x 3 texture\n");
    Geometry{window, Reach(window), nullptr, file}.Visit(world);
  }
}
