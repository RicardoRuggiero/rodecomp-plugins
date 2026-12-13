#include "ColorLut.h"
#include "Settings.h"

namespace enhanced {
  GradeLutBuilder g_buildGrade;

  bool GraphicsCore_RegisterPost(GradeLutBuilder build) {
    if (!build || g_buildGrade) return false;
    g_buildGrade = build;
    return true;
  }

  void GraphicsCore_SetPost(const PostControls& controls) {
    if (!g_buildGrade) return;
    PostControls& post = g_settings;
    if (post.sharpen == controls.sharpen && post.diffusion == controls.diffusion && post.vignette == controls.vignette &&
        post.tiltShift == controls.tiltShift && post.grade == controls.grade && post.gradeStrength == controls.gradeStrength &&
        post.gradeNightFade == controls.gradeNightFade) return;
    post = controls;
    ++g_settingsRevision;
  }
}
