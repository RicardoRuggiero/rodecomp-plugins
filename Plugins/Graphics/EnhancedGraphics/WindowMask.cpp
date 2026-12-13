#include "WindowMask.h"

#include "RoPlugin.h"
#include "Settings.h"
#include "Render/Textures/Texture.h"
#include "Resource/Bitmap/BitmapResource.h"
#include "Resource/ResourceMgr.h"
#include "Utility/Threading/CSyncObject.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <iterator>
#include <unordered_map>

namespace enhanced::windows {
  namespace {
    // One string per light. Coordinates are in the original paintings, not the reduced GPU textures.
    constexpr const char* kHouse1[] = {
      "r 395.5 97 427 123.5 a 15",
      "r 94 172 125 218 a 12 t 6 v 110 t 5 h 186.5 204",
      "r 236 172 267 218 a 12 t 6 v 252 t 5 h 186.5 204",
      "r 752 44 848 102 t 5 v 773.5 826.5 t 10 v 800 t 6 h 63.5 87",
      "r 946 60 984 103 t 5 v 965.5 t 6 h 72 t 3 h 92.5",
      "r 664 533 731 625 a 29 t 9 v 697.5 t 7 h 565.5 t 5 h 586.5 607.5 "
      "t 7 l 666 541 697 565 729 541 698 565 t 5 l 665 626 695 608 730 626 700 608"};
    constexpr const char* kHouse2[] = {
      "r 68.5 90 99.5 117 a 15",
      "r 458 52 511 128 p 519 52 575 52 575 128 533 128 533 105 524 100 520 87 k 0.5",
      "r 871 83 894 122 t 4 v 882 t 2.5 h 89 101 113 r 942 83 952 122 t 2.5 h 89 101 113 k 0.45",
      "r 453 178 479 208 a 11 t 4 v 466 t 5 h 190.5",
      "r 531 178 556 208 a 11 t 4 v 543 t 5 h 190.5",
      "r 152.5 334 185.5 393 a 12 t 4 v 169 h 365 k 0.45",
      "r 261 399 311 424 t 5 v 276.5 294.5",
      "r 172.5 597 203.5 633 a 13 t 5 v 188.5 h 611.5"};
    constexpr const char* kDormers[] = {
      "r 72.5 322 97 351.5 a 10 t 4 v 85 h 335 t 1.3 v 77.5 92.5 h 344.5",
      "r 136.5 322 161 351.5 a 10 t 4 v 149 h 335 t 1.3 v 141.5 156.5 h 344.5",
      "r 199.5 322 224 351.5 a 10 t 4 v 212 h 335 t 1.3 v 204.5 219.5 h 344.5",
      "r 452.5 58 477 87.5 a 10 t 4 v 465 h 71 t 1.3 v 457.5 472.5 h 80.5",
      "r 570.5 58 595 87.5 a 10 t 4 v 583 h 71 t 1.3 v 575.5 590.5 h 80.5"};
    constexpr const char* kInn[] = {
      "r 830 136 852.5 170.5 t 4 v 841 h 146 161 k 0.45",
      "r 442 279 474 320 a 15 t 5 v 458 h 292.5 307.5 k 0.45",
      "r 987 487 1018 535.5 t 6 v 1003 t 5 h 503 520 k 0.45",
      "r 771 490 802 532 a 14 t 6 v 787 t 5 h 503.5 519.5 k 0.45",
      "c 355.5 585 12.5 12 t 8 v 355.5 t 7 h 585",
      "r 450 566 491 611.5 t 7 v 470.5 t 5 h 581 597.5 k 0.45",
      "r 582 566 623 611.5 t 7 v 602.5 t 5 h 581 597.5 k 0.45",
      "r 986 605 1021 646 a 15 t 6 v 1004 t 5 h 619.5 634.5 k 0.45",
      "r 69 652 99 690.5 t 5 v 83.5 h 665.5 679.5 k 0.45",
      "r 220.5 665 243.5 692 a 11 t 1.5 v 225.5 232.5 239.5 h 677.5 686"};
    constexpr const char* kTavern[] = {
      "r 899 10 954 70 t 4 v 928 h 32 52.5 k 0.45 !",
      "r 842 309 876 361 a 13 t 3 v 859 h 322.5 334.5 347 k 0.45 !",
      "c 533 646.5 34 34 x 490 600 531.5 690 t 2 l 531 646 523 613 531 646 514 618 "
      "531 646 507 625 531 646 507 668 531 646 514 675 531 646 523 680 t 3 h 646.5 "
      "r 534.5 615.5 611 680 t 2 v 539.5 548 556.5 564 572.5 581.5 590 598.5 606 "
      "h 625 635.5 656.5 667 677.5 t 4 h 646 k -0.6 !",
      "c 533 721 27 33 x 505 688 529 720 t 1.5 l 529 720 523 689 529 720 516 695 529 720 510 704 "
      "r 534.5 690 611 720 t 2 v 539.5 548 556.5 564 572.5 581.5 590 598.5 606 h 691.5 702 712.5 k -0.6 !",
      "p 888 838.5 903 840.5 915 847 922 857 922.5 890 921 917 857 917 855.5 890 856.5 866 860.5 853.5 869 844.5 k 0.5 !"};
    constexpr const char* kGallery[] = {
      "r 12 121 47 231 a 10 t 1.7 v 15.5 22.5 29.5 36 42.5 h 127.5 135.5 144.5 152 160.5 169 178 186.5 194 202.5 211 219.5 227 k -0.6",
      "r 61 121 96 231 a 10 t 1.7 v 64.5 71.5 78.5 85 91.5 h 127.5 135.5 144.5 152 160.5 169 178 186.5 194 202.5 211 219.5 227 k -0.6",
      "r 146 121 182 231 a 10 t 1.7 v 149.5 156.5 164 170.5 178 h 127.5 135.5 144.5 152 160.5 169 178 186.5 194 202.5 211 219.5 227 k -0.6",
      "r 197 121 233 231 a 10 t 1.7 v 201 208.5 215.5 222.5 229.5 h 127.5 135.5 144.5 152 160.5 169 178 186.5 194 202.5 211 219.5 227 k -0.6",
      "r 249 121 285 231 a 10 t 1.7 v 252.5 260 267.5 274 281.5 h 127.5 135.5 144.5 152 160.5 169 178 186.5 194 202.5 211 219.5 227 k -0.6",
      "r 305 121 340 231 a 10 t 1.7 v 308.5 315.5 322.5 329 335.5 h 127.5 135.5 144.5 152 160.5 169 178 186.5 194 202.5 211 219.5 227 k -0.6",
      "r 354 121 389 231 a 10 t 1.7 v 357.5 364.5 371.5 378 384.5 h 127.5 135.5 144.5 152 160.5 169 178 186.5 194 202.5 211 219.5 227 k -0.6"};

    struct Painting {
      const char* name;
      unsigned size;
      const char* const* windows;
      unsigned count;
    };
    template <std::size_t N>
    constexpr Painting Paint(const char* name, unsigned size, const char* const (&windows)[N]) {
      return {name, size, windows, N};
    }
    // Classic Prontera uses the CP949 folder name rather than the renewal texture set.
    constexpr const char* kClassic21[] = {
      "r 44 115 90 144 t 2 v 55 67 79 h 129", "r 153 114 199 144 t 2 v 164 176 188 h 129",
      "r 145 171 211 214 t 3 v 161 178 195 h 192 k -0.6"};
    constexpr const char* kClassic22[] = {
      "r 64 114 110 144 t 2 v 75 87 99 h 129", "r 126 114 172 144 t 2 v 137 149 161 h 129",
      "r 84 170 150 213 t 3 v 100 117 134 h 191 k -0.6"};
    constexpr const char* kClassic31[] = {
      "r 34 102 63 141 t 4 v 48.5 t 1.5 v 40 56 h 111 122 132",
      "r 107 102 136 141 t 4 v 121 t 1.5 v 113 129 h 111 122 132",
      "r 200 102 229 141 t 4 v 214 t 1.5 v 206 222 h 111 122 132",
      "r 29 200 49 227 t 2 v 39 h 214", "r 125 200 145 227 t 2 v 135 h 214",
      "r 192 200 236 227 t 2 v 202 214 226 h 214"};
    constexpr const char* kClassic32[] = {
      "r 71 102 100 141 t 4 v 85 t 1.5 v 77 93 h 111 122 132",
      "r 201 102 230 141 t 4 v 215 t 1.5 v 207 223 h 111 122 132",
      "r 28 200 72 227 t 2 v 38 50 62 h 214", "r 96 200 140 227 t 2 v 106 118 130 h 214",
      "r 204 200 224 227 t 2 v 214 h 214"};
    constexpr const char* kClassic41[] = {"r 108 69 138 111 t 2 v 123.5 h 85.5",
      "r 56 172 66 203 v 61 h 182 193", "r 181 172 191 203 v 186 h 182 193"};
    constexpr const char* kClassic42[] = {"r 25 15 53 59 v 34 44 h 25 36 48",
      "r 78 171 88 202 v 83 h 181 192", "r 94 171 104 202 v 99 h 181 192",
      "r 160 171 170 202 v 165 h 181 192", "r 176 171 186 202 v 181 h 181 192"};
    constexpr const char* kClassic44[] = {"r 88 76 116 120 v 97 107 h 86 97 109", "r 130 76 158 120 v 139 149 h 86 97 109",
      "r 112 165 138 201 t 2 v 125 h 179", "r 26 170 36 201 v 31 h 180 191", "r 207 170 217 201 v 212 h 180 191"};
#define CLASSIC_HOUSE(id, panes) Paint("\xC7\xC1\xB7\xD0\xC5\xD7\xB6\xF3\\pron_min" id ".bmp", 256, panes)
    constexpr Painting kTextures[] = {
      CLASSIC_HOUSE("02_01", kClassic21), CLASSIC_HOUSE("02_02", kClassic22),
      CLASSIC_HOUSE("03_01", kClassic31), CLASSIC_HOUSE("03_02", kClassic32),
      CLASSIC_HOUSE("04_01", kClassic41), CLASSIC_HOUSE("04_02", kClassic42), CLASSIC_HOUSE("04_04", kClassic44),
      Paint("prontera_re\\prt_h_01.bmp", 1024, kHouse1),
      Paint("prontera_re\\prt_h_02.bmp", 1024, kHouse2),
      Paint("prontera_re\\prt_h_06.bmp", 1024, kDormers),
      Paint("prontera_re\\prt_h_22.bmp", 1024, kInn),
      Paint("prontera_re\\prt_s_22.bmp", 1024, kTavern),
      Paint("prontera_re\\prt_s_24.bmp", 1024, kGallery)};
#undef CLASSIC_HOUSE

    struct Point { float x, y; };
    struct Box {
      float left, top, right, bottom;
      bool Valid() const { return left < right && top < bottom; }
      void Include(Box b) {
        left = std::min(left, b.left);
        top = std::min(top, b.top);
        right = std::max(right, b.right);
        bottom = std::max(bottom, b.bottom);
      }
      float Distance(Point p) const {
        return std::min(std::min(p.x - left, right - p.x), std::min(p.y - top, bottom - p.y));
      }
    };
    struct Segment {
      Point start, delta;
      float inverseLength2;
      Segment(Point a, Point b) : start(a), delta{b.x - a.x, b.y - a.y} {
        const float length2 = delta.x * delta.x + delta.y * delta.y;
        inverseLength2 = length2 ? 1.0f / length2 : 0;
      }
      float Distance2(Point p) const {
        float x = p.x - start.x, y = p.y - start.y;
        const float t = std::clamp((x * delta.x + y * delta.y) * inverseLength2, 0.0f, 1.0f);
        x -= t * delta.x;
        y -= t * delta.y;
        return x * x + y * y;
      }
    };
    struct Bar { Segment line; float radius2; };
    struct Outline {
      Box bounds{}, clip{};
      float arch = 0;
      bool ellipse = false;
      std::vector<Segment> edges;
      std::vector<Bar> bars;

      // Positive inside. The profile follows the frame, not the leading between panes.
      float Distance(Point p) const {
        float d = clip.Distance(p);
        if (d < 0) return d;
        if (!edges.empty()) {
          bool inside = false;
          float nearest = d * d;
          for (const auto& edge : edges) {
            const Point a = edge.start, v = edge.delta;
            if ((a.y > p.y) != (a.y + v.y > p.y) && a.x + (p.y - a.y) * v.x / v.y > p.x) inside = !inside;
            nearest = std::min(nearest, edge.Distance2(p));
          }
          if (!inside) return -1;
          d = std::sqrt(nearest);
        } else if (ellipse || p.y < bounds.top + arch) {
          const float rx = (bounds.right - bounds.left) * 0.5f;
          const float ry = ellipse ? (bounds.bottom - bounds.top) * 0.5f : arch;
          const float x = (p.x - bounds.left - rx) / rx, y = (p.y - bounds.top - ry) / ry;
          const float r2 = x * x + y * y;
          if (r2 > 1) return -1;
          d = std::min(d, (1 - std::sqrt(r2)) * std::min(rx, ry));
        }
        for (const auto& bar : bars) if (bar.line.Distance2(p) <= bar.radius2) return -1;
        return d;
      }
    };
    struct Shape {
      std::vector<Outline> outlines;
      Box box{};
      float detail = 0.35f;
      bool always = false;
      float Distance(Point p) const {
        float d = -1;
        for (const auto& outline : outlines) d = std::max(d, outline.Distance(p));
        return d;
      }
    };

    bool Parse(const char* text, Shape& shape) {
      auto number = [&](float& value) {
        char* end;
        value = std::strtof(text, &end);
        if (end == text || !std::isfinite(value)) return false;
        text = end;
        return true;
      };
      auto point = [&](Point& p) { return number(p.x) && number(p.y); };
      auto box = [&](Box& b) { return number(b.left) && number(b.top) && number(b.right) && number(b.bottom) && b.Valid(); };
      float thickness = 1.5f;
      Outline* outline = nullptr;
      while (*text) {
        const char cmd = *text++;
        if (cmd == ' ' || cmd == '\t' || cmd == '\n') continue;
        if (cmd == '!') { shape.always = true; continue; }
        if (cmd == 'k') { if (!number(shape.detail)) return false; continue; }
        if (cmd == 't') { if (!number(thickness) || thickness <= 0) return false; continue; }
        if (cmd == 'r' || cmd == 'c' || cmd == 'p') {
          outline = &shape.outlines.emplace_back();
          Box& b = outline->bounds;
          if (cmd == 'r') {
            if (!box(b)) return false;
          } else if (cmd == 'c') {
            Point center, radius;
            if (!point(center) || !point(radius) || radius.x <= 0 || radius.y <= 0) return false;
            b = {center.x - radius.x, center.y - radius.y, center.x + radius.x, center.y + radius.y};
            outline->ellipse = true;
          } else {
            Point first, next;
            if (!point(first)) return false;
            b = {first.x, first.y, first.x, first.y};
            Point last = first;
            while (number(next.x)) {
              if (!number(next.y)) return false;
              b.Include({next.x, next.y, next.x, next.y});
              outline->edges.emplace_back(last, next);
              last = next;
            }
            if (outline->edges.size() < 2 || !b.Valid()) return false;
            outline->edges.emplace_back(last, first);
          }
          outline->clip = b;
          continue;
        }
        if (!outline) return false;
        Box& clip = outline->clip;
        if (cmd == 'x') {
          Box b;
          if (!box(b)) return false;
          clip = {std::max(clip.left, b.left), std::max(clip.top, b.top),
                  std::min(clip.right, b.right), std::min(clip.bottom, b.bottom)};
          if (!clip.Valid()) return false;
        } else if (cmd == 'a') {
          if (outline->ellipse || !outline->edges.empty() || !number(outline->arch) || outline->arch <= 0 ||
              outline->arch > outline->bounds.bottom - outline->bounds.top) return false;
        } else if (cmd == 'v' || cmd == 'h' || cmd == 'l') {
          float coordinate;
          if (!number(coordinate)) return false;
          do {
            Point a, b;
            if (cmd == 'v') { a = {coordinate, clip.top}; b = {coordinate, clip.bottom}; }
            else if (cmd == 'h') { a = {clip.left, coordinate}; b = {clip.right, coordinate}; }
            else {
              a.x = coordinate;
              if (!number(a.y) || !point(b)) return false;
            }
            outline->bars.push_back({{a, b}, thickness * thickness * 0.25f});
          } while (number(coordinate));
        } else return false;
      }
      if (!outline) return false;
      shape.box = shape.outlines.front().clip;
      for (const auto& part : shape.outlines) shape.box.Include(part.clip);
      return true;
    }

    struct Mask {
      std::vector<MaskBox> boxes;
      std::vector<std::uint32_t> pixels;
      unsigned size = 0;
    };
    struct Surface {
      const Painting* painting = nullptr;
      unsigned width = 0, height = 0;
      std::vector<std::uint32_t> holes;
    };
    std::array<Mask, std::size(kTextures)> g_masks;
    std::unordered_map<const CTexture*, Surface> g_surfaces;

    Surface& Lookup(const CTexture* texture) {
      auto it = g_surfaces.find(texture);
      if (it != g_surfaces.end()) return it->second;
      Surface& surface = g_surfaces[texture];
      if (!texture) return surface;
      char name[sizeof(texture->m_name)];
      const char* path = texture->m_name;
      for (unsigned i = 0; ; ++i) {
        const char c = path[i];
        name[i] = c == '/' ? '\\' : c >= 'A' && c <= 'Z' ? char(c + 'a' - 'A') : c;
        if (!c) break;
      }
      path = name;
      if (std::strncmp(path, "data\\", 5) == 0) path += 5;
      if (std::strncmp(path, "texture\\", 8) == 0) path += 8;
      for (const Painting& painting : kTextures) {
        if (std::strcmp(path, painting.name) == 0) {
          surface.painting = &painting;
          break;
        }
      }
      return surface;
    }

    unsigned Luminance(std::uint32_t pixel) {
      return (77 * ((pixel >> 16) & 255) + 150 * ((pixel >> 8) & 255) + 29 * (pixel & 255) + 128) >> 8;
    }

    void Rasterize(const Shape& shape, const BitmapImage& image, float size, Mask& mask) {
      const Box b = shape.box;
      const float dx = size / image.width, dy = size / image.height;
      unsigned histogram[256] = {}, count = 0;
      for (int y = int(b.top / dy); y < std::min(image.height, int(std::ceil(b.bottom / dy))); ++y) {
        for (int x = int(b.left / dx); x < std::min(image.width, int(std::ceil(b.right / dx))); ++x) {
          if (shape.Distance({(x + 0.5f) * dx, (y + 0.5f) * dy}) < 0) continue;
          ++histogram[Luminance(image.pixels[y * image.width + x])];
          ++count;
        }
      }
      unsigned median = 0, sum = 0;
      while (median < 255 && (sum += histogram[median]) <= count / 2) ++median;
      const float step = size / mask.size;
      const float radius = 0.4f * std::min(b.right - b.left, b.bottom - b.top);
      const unsigned x1 = std::min(mask.size, unsigned(std::ceil(b.right / step)));
      const unsigned y1 = std::min(mask.size, unsigned(std::ceil(b.bottom / step)));
      for (unsigned y = unsigned(b.top / step); y < y1; ++y) {
        for (unsigned x = unsigned(b.left / step); x < x1; ++x) {
          unsigned hits = 0;
          float distance = 0;
          for (int j = 0; j < 3; ++j) {
            for (int i = 0; i < 3; ++i) {
              const float d = shape.Distance({(x + (i + 0.5f) / 3) * step, (y + (j + 0.5f) / 3) * step});
              if (d >= 0) { ++hits; distance += d; }
            }
          }
          if (!hits) continue;
          const int sx = int((x + 0.5f) * step / dx), sy = int((y + 0.5f) * step / dy);
          const float painted = float(Luminance(image.pixels[sy * image.width + sx]));
          const float detail = count ? std::clamp(1 + shape.detail * (painted - median) / 64, 0.15f, 1.3f) : 1;
          const float t = std::min(distance / (hits * radius), 1.0f);
          const float profile = 0.5f + 0.5f * t * t * (3 - 2 * t);
          const unsigned alpha = (255 * hits + 4) / 9;
          const unsigned light = std::min(255u, unsigned(255.0f / 9 * hits * profile * detail + 0.5f));
          mask.pixels[y * mask.size + x] = (alpha << 24) | (light * 0x010101u);
        }
      }
      mask.boxes.push_back({b.left / size, b.top / size, b.right / size, b.bottom / size, shape.always});
    }

    // Like TextureCache::Create, use the client's decoder for archives and loose overrides alike.
    // Keep only one bit per texel for cutouts, and nothing for fully opaque surfaces.
    void Decode(const CTexture& texture, Surface& surface, Mask* mask) {
      const Painting* painting = surface.painting;
      const char* name = painting ? painting->name : texture.m_name;
      surface.width = 1;
      const char* ext = std::strrchr(name, '.');
      if (!ext || (_stricmp(ext, ".bmp") && _stricmp(ext, ".tga") && _stricmp(ext, ".png") && _stricmp(ext, ".jpg"))) return;
      ResourceMgr& resources = ResourceMgr::Instance();
      CSyncObject lock(&resources.m_lock);
      auto* bitmap = static_cast<CBitmapRes*>(resources.Load(name));
      if (!bitmap) {
        if (painting) g_host->Log("%s: windows: %s not found", kName, name);
        return;
      }
      const BitmapImage& image = bitmap->image;
      surface.width = image.width;
      surface.height = image.height;
      const unsigned bits = image.alpha ? 0x00F0F0F0u : 0x00F8F8F8u;
      const unsigned count = image.width * image.height;
      for (unsigned i = 0; i < count; ++i) {
        const auto color = image.pixels[i];
        const auto rgb = color & bits;
        if (rgb == (0x00FF00FFu & bits) || (image.alpha && color < 0x80000000u) || (texture.transparent && !rgb)) {
          if (surface.holes.empty()) surface.holes.resize((count + 31) / 32);
          surface.holes[i / 32] |= 1u << (i % 32);
        }
      }
      if (mask) {
        const float size = float(painting->size);
        mask->pixels.resize(mask->size * mask->size);
        for (unsigned i = 0; i < painting->count; ++i) {
          Shape shape;
          if (!Parse(painting->windows[i], shape) || shape.box.left < 0 || shape.box.top < 0 ||
              shape.box.right > size || shape.box.bottom > size) {
            g_host->Log("%s: windows: %s window %u cannot be read", kName, name, i + 1);
            continue;
          }
          Rasterize(shape, image, size, *mask);
        }
      }
      if (!bitmap->references) resources.Remove(bitmap);
    }

    Mask& GetMask(const CTexture* texture) {
      static Mask empty;
      Surface& surface = Lookup(texture);
      if (!surface.painting) return empty;
      Mask& mask = g_masks[surface.painting - kTextures];
      if (!mask.size) {
        mask.size = std::min(1024u, surface.painting->size * 4);
        Decode(*texture, surface, &mask);
      }
      return mask;
    }
  }

  const std::vector<MaskBox>& Masks(const CTexture* texture) { return GetMask(texture).boxes; }
  unsigned MaskSize(const CTexture* texture) { return GetMask(texture).size; }
  const char* MaskName(const CTexture* texture) {
    const Painting* painting = Lookup(texture).painting;
    return painting ? painting->name : nullptr;
  }
  const std::uint32_t* MaskPixels(const CTexture* texture, unsigned& width, unsigned& height) {
    const Mask& mask = GetMask(texture);
    width = height = mask.size;
    return mask.pixels.empty() ? nullptr : mask.pixels.data();
  }
  bool Opaque(const CTexture* texture, float u, float v) {
    if (!texture) return true;
    Surface& surface = Lookup(texture);
    if (!surface.width) {
      if (surface.painting) GetMask(texture);
      if (!surface.width) Decode(*texture, surface, nullptr);
    }
    if (surface.holes.empty()) return true;
    const unsigned x = unsigned((u - std::floor(u)) * surface.width) % surface.width;
    const unsigned y = unsigned((v - std::floor(v)) * surface.height) % surface.height;
    const unsigned index = y * surface.width + x;
    return !(surface.holes[index / 32] & (1u << (index % 32)));
  }
  void DumpMaterials(FILE* file) {
    for (const auto& entry : g_surfaces) {
      if (entry.first) std::fprintf(file, "material %s %s\n", entry.second.painting ? "mapped" : "unmapped", entry.first->m_name);
    }
  }

  void ClearMasks() {
    g_surfaces.clear();
    for (Mask& mask : g_masks) mask = {};
  }
}
