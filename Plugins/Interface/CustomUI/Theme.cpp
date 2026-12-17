// The built-in style sheet: every colour and metric of the windows, per theme (a class on each document's body). A
// player's CustomUI/theme.rcss is loaded after it and overrides any rule.
#include "CustomUI.h"

#include <cstdio>
#include <string>

namespace {
  struct Palette {
    const char* panel;    // window background, RGB (the opacity setting is the alpha)
    const char* border;
    const char* title;    // title bar background
    const char* text;
    const char* muted;
    const char* accent;
    const char* track;    // gauge background
    const char* hover;
  };

  const Palette kDark = {"161b22", "ffffff26", "1f2630", "e9edf2", "9aa4b2", "3d7fd8", "0d1117", "ffffff18"};
  const Palette kLight = {"f4f6f9", "00000026", "e3e8ef", "1d232b", "5b6573", "2f6fcf", "d5dbe3", "00000012"};
  const Palette kClassic = {"e8eef6", "7d93b3", "a9bfdf", "20252c", "4e5a6b", "5277b4", "c4cfe0", "5277b422"};

  const Palette& Choose() {
    if (cui::g_settings.theme == "Light") {
      return kLight;
    }
    if (cui::g_settings.theme == "Classic") {
      return kClassic;
    }
    return kDark;
  }
}

std::string cui::ThemeSheet() {
  const Palette& p = Choose();
  char alpha[3];
  std::snprintf(alpha, sizeof(alpha), "%02x", static_cast<int>(g_settings.opacity * 255.0f + 0.5f));
  std::string css = R"(
body { font-family: "Segoe UI"; font-size: 13dp; color: #TEXT; position: absolute;
       background-color: #PANELALPHA; border: 1dp #BORDER; border-radius: 8dp; }
.cui-basicinfo { width: 250dp; }
.cui-status { width: 420dp; }
.cui-columns { display: flex; }
.cui-column { flex: 1; margin-right: 10dp; }
.cui-stat-name { display: inline-block; width: 30dp; color: #MUTED; }
.cui-stat-value { display: inline-block; width: 28dp; text-align: right; margin-right: 4dp; font-weight: bold; }
.cui-icon-button.disabled { opacity: 0.35; }
.cui-title { display: block; height: 24dp; padding: 0 8dp; background-color: #TITLE; border-radius: 8dp 8dp 0 0;
             cursor: move; }
.cui-title-text { font-size: 12dp; font-weight: bold; line-height: 24dp; color: #TEXT; }
.cui-title-buttons { position: absolute; right: 4dp; top: 3dp; }
.cui-icon-button { display: inline-block; width: 18dp; height: 18dp; line-height: 18dp; text-align: center;
                   border-radius: 4dp; color: #MUTED; font-size: 12dp; margin-left: 2dp; cursor: pointer; }
.cui-icon-button:hover { background-color: #HOVER; color: #TEXT; }
.cui-content { display: block; padding: 6dp 10dp 8dp 10dp; }
.cui-row { display: block; height: 18dp; line-height: 18dp; }
.cui-name { font-size: 14dp; font-weight: bold; }
.cui-muted { color: #MUTED; font-size: 12dp; }
.cui-right { float: right; }
.cui-gauge { display: block; position: relative; height: 14dp; margin: 3dp 0; border-radius: 4dp;
             background-color: #TRACK; }
.cui-gauge-fill { display: block; position: absolute; left: 0; top: 0; height: 100%; border-radius: 4dp;
                  transition: width 0.25s cubic-out; }
.cui-gauge-text { display: block; position: absolute; left: 0; right: 0; top: 0; text-align: center; font-size: 11dp;
                  line-height: 14dp; color: #ffffff; font-effect: outline(1px #000000aa); }
.cui-gauge-label { display: block; position: absolute; left: 6dp; top: 0; font-size: 10dp; line-height: 14dp;
                   font-weight: bold; color: #ffffffcc; font-effect: outline(1px #00000088); }
.cui-gauge.thin { height: 6dp; margin: 2dp 0; }
.hp .cui-gauge-fill { background-color: #3fb950; }
.hp.low .cui-gauge-fill { background-color: #e5534b; }
.sp .cui-gauge-fill { background-color: #388bfd; }
.ap .cui-gauge-fill { background-color: #d29922; }
.base .cui-gauge-fill { background-color: #e3a33b; }
.job .cui-gauge-fill { background-color: #8957e5; }
.cui-warn { color: #e5534b; }
.cui-buttons { display: block; margin-top: 6dp; }
.cui-button { display: inline-block; padding: 2dp 6dp; margin: 0 3dp 3dp 0; border-radius: 4dp; font-size: 11dp;
              background-color: #HOVER; color: #TEXT; cursor: pointer; transition: background-color 0.1s; }
.cui-button:hover { background-color: #ACCENT66; }
.cui-button:active { background-color: #ACCENT; }
.cui-inventory { width: 300dp; }
.cui-equipment { width: 380dp; }
.cui-skills { width: 300dp; }
.cui-tabs { display: block; padding: 4dp 8dp 0 8dp; border-bottom: 1dp #BORDER; }
.cui-tab { display: inline-block; padding: 2dp 8dp; margin-right: 2dp; font-size: 11dp; color: #MUTED; cursor: pointer;
           border-radius: 4dp 4dp 0 0; }
.cui-tab:hover { color: #TEXT; background-color: #HOVER; }
.cui-tab.selected { color: #TEXT; background-color: #ACCENT66; }
.cui-grid { display: block; height: 216dp; overflow-y: auto; margin-bottom: 4dp; }
.cui-slot { display: inline-block; position: relative; width: 32dp; height: 32dp; margin: 1dp; border-radius: 4dp;
            background-color: #TRACK; vertical-align: middle; }
.cui-grid .cui-slot:hover, .cui-equip:hover .cui-slot, .cui-skill:hover .cui-slot { background-color: #ACCENT66; }
.cui-slot img { position: absolute; left: 4dp; top: 4dp; width: 24dp; height: 24dp; }
.cui-slot-count { position: absolute; right: 2dp; bottom: 0; font-size: 10dp; color: #ffffff;
                  font-effect: outline(1px #000000cc); }
.cui-equip { display: block; height: 36dp; margin-bottom: 2dp; cursor: pointer; }
.cui-equip-text { display: inline-block; margin-left: 4dp; vertical-align: middle; font-size: 11dp; line-height: 14dp;
                  width: 130dp; white-space: nowrap; overflow: hidden; }
.cui-list { display: block; height: 260dp; overflow-y: auto; margin-bottom: 4dp; }
.cui-skill { display: block; position: relative; height: 36dp; margin-bottom: 2dp; cursor: pointer; }
.cui-skill.unlearned { opacity: 0.5; }
.cui-skill-text { display: inline-block; margin-left: 4dp; vertical-align: middle; font-size: 12dp; line-height: 15dp; }
.cui-skill-up { position: absolute; right: 6dp; top: 9dp; background-color: #ACCENT66; color: #TEXT; }
scrollbarvertical { width: 6dp; margin-left: 2dp; }
scrollbarvertical slidertrack { background-color: #TRACK; border-radius: 3dp; }
scrollbarvertical sliderbar { background-color: #MUTED; border-radius: 3dp; min-height: 16dp; }
scrollbarvertical sliderarrowdec, scrollbarvertical sliderarrowinc { width: 0; height: 0; }
.cui-hover { max-width: 320dp; padding: 6dp 8dp; pointer-events: none; }
.cui-tooltip, .cui-roundtooltip { max-width: 360dp; padding: 4dp 8dp; pointer-events: none; font-size: 12dp; }
.cui-tooltip-title { display: block; font-weight: bold; margin-bottom: 3dp; }
.cui-tooltip-body { display: block; font-size: 12dp; line-height: 16dp; }
)";
  const auto replace = [&css](const std::string& key, const std::string& value) {
    for (size_t at = css.find(key); at != std::string::npos; at = css.find(key, at + value.size())) {
      css.replace(at, key.size(), value);
    }
  };
  replace("#PANELALPHA", std::string("#") + p.panel + alpha);
  replace("#BORDER", std::string("#") + p.border);
  replace("#TITLE", std::string("#") + p.title);
  replace("#TEXT", std::string("#") + p.text);
  replace("#MUTED", std::string("#") + p.muted);
  replace("#ACCENT", std::string("#") + p.accent);
  replace("#TRACK", std::string("#") + p.track);
  replace("#HOVER", std::string("#") + p.hover);
  return css;
}
