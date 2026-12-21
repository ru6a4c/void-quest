#include "settings_ui.hpp"

#include <list>
#include <string>
#include <string_view>
#include <vector>

#include "HMUI/ViewController.hpp"
#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/Transform.hpp"
#include "beatsaber-hook/shared/utils/typedefs-wrappers.hpp"
#include "bsml/shared/BSML-Lite.hpp"
#include "bsml/shared/BSML.hpp"
#include "bsml/shared/BSML/Components/Settings/DropdownListSetting.hpp"
#include "bsml/shared/BSML/Components/Settings/SliderSetting.hpp"
#include "bsml/shared/BSML/Components/Settings/ToggleSetting.hpp"
#include "config.hpp"
#include "environment.hpp"
#include "main.hpp"
#include "platforms.hpp"
#include "settings.hpp"

namespace {

using voidenv::CurrentSettings;
using voidenv::Settings;

bool refreshing = false;

template <typename F> void change(F &&edit) {
  if (refreshing) return;
  const Settings before = CurrentSettings().Get();
  CurrentSettings().Update(edit);
  voidenv::SaveConfig();
  if (voidenv::EnvironmentChanged(before, CurrentSettings().Get())) voidenv::ApplyEnvironment();
}

struct Panel {
  SafePtrUnity<BSML::ToggleSetting> enabled, hideSong, hideMenu, fog, pulse;
  SafePtrUnity<BSML::SliderSetting> pulseStrength, limit, lights, bounce;
  SafePtrUnity<BSML::DropdownListSetting> platform, quality, aa;
  SafePtrUnity<BSML::ToggleSetting> flat, bloom;

  static void select(BSML::DropdownListSetting *list, std::string_view wanted) {
    for (auto value : list->values) {
      if (StringW(reinterpret_cast<Il2CppString *>(value)) == wanted) {
        list->set_Value(value);
        return;
      }
    }
  }

  void Refresh() const {
    if (!enabled) return;
    const Settings &s = CurrentSettings().Get();
    refreshing = true;
    enabled->set_Value(s.enabled);
    if (hideSong) hideSong->set_Value(s.hideEnvironment);
    if (hideMenu) hideMenu->set_Value(s.hideMenuEnvironment);
    if (fog) fog->set_Value(s.distanceFog);
    if (pulse) pulse->set_Value(s.pulse);
    if (pulseStrength) pulseStrength->set_Value(s.pulseStrength);
    if (limit) limit->set_Value(s.maxPlatformTriangles / 1000.0f);
    if (lights) lights->set_Value(s.platformLights);
    if (platform) select(platform.ptr(), s.platform.empty() ? std::string_view("None") : std::string_view(s.platform));
    if (quality) select(quality.ptr(), voidenv::Tier(s).name);
    if (flat) flat->set_Value(s.flatShading);
    if (bounce) bounce->set_Value(s.lightBounce);
    if (bloom) bloom->set_Value(s.gameBloom);
    if (aa) select(aa.ptr(), voidenv::kAntiAliasNames[s.antiAliasing]);
    refreshing = false;
  }
};

std::list<Panel> panels;

void refreshAll() {
  for (const auto &p : panels) p.Refresh();
}

void buildPanel(UnityEngine::Transform *parent) {
  const Settings &s = CurrentSettings().Get();
  auto presets = BSML::Lite::CreateHorizontalLayoutGroup(parent);
  BSML::Lite::CreateUIButton(presets->get_transform(), "Competitive", []() {
    change([](Settings &x) {
      if (!x.platform.empty()) x.lastPlatform = x.platform;
      x.enabled = true;
      x.hideEnvironment = true;
      x.distanceFog = false;
      x.pulse = false;
      x.platform.clear();
    });
    refreshAll();
  });
  BSML::Lite::CreateUIButton(presets->get_transform(), "Show", []() {
    change([](Settings &x) {
      x.enabled = true;
      x.hideEnvironment = true;
      x.pulse = true;
      x.pulseStrength = 0.1f;
      x.platformLights = 0.7f;
      if (x.platform.empty()) x.platform = x.lastPlatform;
    });
    refreshAll();
  });
  auto enabled = BSML::Lite::CreateToggle(parent, "Void", s.enabled, [](bool v) {
    change([v](Settings &x) { x.enabled = v; });
  });
  auto hideSong = BSML::Lite::CreateToggle(parent, "Hide song environment", s.hideEnvironment, [](bool v) {
    change([v](Settings &x) { x.hideEnvironment = v; });
  });
  auto hideMenu = BSML::Lite::CreateToggle(parent, "Hide menu environment", s.hideMenuEnvironment, [](bool v) {
    change([v](Settings &x) { x.hideMenuEnvironment = v; });
  });
  auto fog = BSML::Lite::CreateToggle(parent, "Distance fog (notes fade in)", s.distanceFog, [](bool v) {
    change([v](Settings &x) { x.distanceFog = v; });
  });
  auto pulse = BSML::Lite::CreateToggle(parent, "Pulse on light flashes", s.pulse, [](bool v) {
    change([v](Settings &x) { x.pulse = v; });
  });
  auto pulseStrength = BSML::Lite::CreateSliderSetting(parent, "Pulse brightness", 0.01f, s.pulseStrength, 0.02f,
                                                       0.30f, [](float v) {
                                                         change([v](Settings &x) { x.pulseStrength = v; });
                                                       });
  static std::vector<std::string> names;
  static std::vector<std::string_view> views;
  names = voidenv::ListPlatforms();
  names.insert(names.begin(), "None");
  views.assign(names.begin(), names.end());
  std::string current = s.platform.empty() ? "None" : s.platform;
  if (std::find(names.begin(), names.end(), current) == names.end()) current = "None";
  auto platform = BSML::Lite::CreateDropdown(parent, "Platform (next song)", current, views, [](StringW v) {
    std::string name = static_cast<std::string>(v);
    change([name](Settings &x) {
      x.platform = name == "None" ? "" : name;
      if (!x.platform.empty()) x.lastPlatform = x.platform;
    });
  });
  static std::vector<std::string_view> tiers;
  tiers.clear();
  for (auto &t : voidenv::kQualityTiers) tiers.emplace_back(t.name);
  auto quality = BSML::Lite::CreateDropdown(parent, "Platform quality (next song)", voidenv::Tier(s).name, tiers,
                                            [](StringW v) {
                                              for (int q = 0; q < 4; q++) {
                                                if (v != voidenv::kQualityTiers[q].name) continue;
                                                change([q](Settings &x) {
                                                  x.quality = q;
                                                  x.maxPlatformTriangles = voidenv::kQualityTiers[q].triangles;
                                                });
                                              }
                                              refreshAll();
                                            });
  auto flat = BSML::Lite::CreateToggle(parent, "Flat platform shading", s.flatShading, [](bool v) {
    change([v](Settings &x) { x.flatShading = v; });
  });
  auto bloom = BSML::Lite::CreateToggle(parent, "Game bloom in songs (heavy)", s.gameBloom, [](bool v) {
    change([v](Settings &x) { x.gameBloom = v; });
  });
  static std::vector<std::string_view> aaNames(std::begin(voidenv::kAntiAliasNames), std::end(voidenv::kAntiAliasNames));
  auto aa = BSML::Lite::CreateDropdown(parent, "Anti-aliasing in songs", voidenv::kAntiAliasNames[s.antiAliasing], aaNames, [](StringW v) {
    for (int i = 0; i < 4; i++) {
      if (v == voidenv::kAntiAliasNames[i]) change([i](Settings &x) { x.antiAliasing = i; });
    }
  });
  auto bounce = BSML::Lite::CreateSliderSetting(parent, "Light bounce on platform (next song)", 0.05f, s.lightBounce, 0.0f, 1.0f,
                                                [](float v) { change([v](Settings &x) { x.lightBounce = v; }); });
  auto lights = BSML::Lite::CreateSliderSetting(parent, "Platform light brightness", 0.05f, s.platformLights, 0.05f,
                                                1.0f, [](float v) { change([v](Settings &x) { x.platformLights = v; }); });
  auto limit = BSML::Lite::CreateSliderSetting(parent, "Platform triangle limit (thousands)", 25.0f,
                                               s.maxPlatformTriangles / 1000.0f, 25.0f, 500.0f, [](float v) {
                                                 change([v](Settings &x) { x.maxPlatformTriangles = (int)v * 1000; });
                                               });
  std::erase_if(panels, [](const Panel &p) { return !p.enabled; });
  panels.push_back(Panel{enabled, hideSong, hideMenu, fog, pulse, pulseStrength, limit, lights, bounce, platform, quality, aa, flat, bloom});
}

void viewControllerDidActivate(HMUI::ViewController *self, bool firstActivation, bool, bool) {
  if (firstActivation) {
    buildPanel(BSML::Lite::CreateScrollableSettingsContainer(self->get_transform())->get_transform());
  }
  refreshAll();
}

void gameplaySetupDidActivate(UnityEngine::GameObject *self, bool firstActivation) {
  if (firstActivation) {
    buildPanel(BSML::Lite::CreateScrollableSettingsContainer(self->get_transform())->get_transform());
  }
  refreshAll();
}

}

namespace voidenv {

void RegisterSettingsUi() {
  BSML::Init();
  BSML::Register::RegisterSettingsMenu("Void", viewControllerDidActivate, false);
  BSML::Register::RegisterMainMenuViewControllerMethod("Void", "Void", "Play in an empty black space",
                                                       viewControllerDidActivate);
  BSML::Register::RegisterGameplaySetupTab("Void", gameplaySetupDidActivate);
}

}
