#include "GraphicsCoreApi.h"
#include "LutMath.h"
#include "RoPlugin.h"

#include <iterator>

namespace enhanced {
  namespace {
    using namespace lut;

    constexpr const char* kName = "PostProcessing";
    constexpr const char* kGrades[] = {"Off", "Cinematic", "Vivid", "Warm", "Cold", "Noir", "Vintage"};
    constexpr SettingInfo kSettings[] = {
      {"Sharpen", "Sharpening", Kind::Amount, 1.0f, 0.05f, nullptr, 0},
      {"LightDiffusion", "Light diffusion", Kind::Amount, 1.0f, 0.05f, nullptr, 0},
      {"Vignette", "Vignette", Kind::Amount, 1.0f, 0.05f, nullptr, 0},
      {"TiltShift", "Tilt-shift", Kind::Amount, 1.0f, 0.05f, nullptr, 0},
      {"Grade", "Colour grade", Kind::Choice, 0, 0, kGrades, std::size(kGrades)},
      {"GradeStrength", "Colour grade strength", Kind::Amount, 1.0f, 0.05f, nullptr, 0},
    };
    PostControls g_post;

    void SetPost(int index, float value) {
      switch (index) {
        case 0: g_post.sharpen = value; break;
        case 1: g_post.diffusion = value; break;
        case 2: g_post.vignette = value; break;
        case 3: g_post.tiltShift = value; break;
        case 4:
          g_post.grade = static_cast<Grade>(static_cast<int>(value));
          g_post.gradeNightFade = g_post.grade == Grade::Cinematic ? 0.75f : 0.0f;
          break;
        case 5: g_post.gradeStrength = value; break;
      }
      GraphicsCore_SetPost(g_post);
    }

    Color GradeLook(Color c, Grade grade) {
      switch (grade) {
        case Grade::Cinematic:
          // Teal shadows, warm highlights, gentle S-curve.
          c = SplitTone(c, {0.38f, 0.52f, 0.58f}, {0.62f, 0.54f, 0.44f}, 0.35f);
          c = Contrast(c, 0.25f);
          return Saturation(c, 1.05f);
        case Grade::Vivid:
          c = Saturation(c, 1.35f);
          return Contrast(c, 0.2f);
        case Grade::Warm:
          c = Scale(c, {1.08f, 1.0f, 0.88f});
          return Contrast(c, 0.1f);
        case Grade::Cold:
          c = Scale(c, {0.9f, 0.98f, 1.1f});
          return Contrast(c, 0.1f);
        case Grade::Noir: {
          const float y = Curve(Luma(c), 0.5f);
          return {y, y, y};
        }
        case Grade::Vintage:
          c = Saturation(c, 0.7f);
          c = SplitTone(c, {0.45f, 0.5f, 0.55f}, {0.6f, 0.55f, 0.42f}, 0.4f);
          return Lift(Contrast(c, -0.05f), 0.05f);
        default:
          return c;
      }
    }

    void BuildGrade(Grade grade, float strength, std::uint32_t* texels) {
      Fill(texels, strength, [grade](Color c) { return GradeLook(c, grade); });
    }
  }
}

RO_PLUGIN_EXPORT bool RoPlugin_Init(const RoHostApi*) {
  using namespace enhanced;
  return GraphicsCore_RegisterPost(BuildGrade) && GraphicsCore_RegisterSettings(kName, kSettings, std::size(kSettings), SetPost);
}
