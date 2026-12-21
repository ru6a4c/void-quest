#pragma once

#include <string>

namespace voidenv {

struct Settings {
  bool enabled = true;
  bool hideEnvironment = true;
  bool hideMenuEnvironment = false;
  bool distanceFog = false;
  bool pulse = false;
  float pulseStrength = 0.08f;
  std::string platform;
  std::string lastPlatform;
  int maxPlatformTriangles = 150000;
  float platformLights = 1.0f;
  int quality = 2;
  bool flatShading = true;
  float lightBounce = 0.5f;
  bool gameBloom = false;
  int antiAliasing = 0;
};

struct QualityTier {
  const char *name;
  int triangles;
  float particles;
  int particleCap;
  bool particleFade;
  int reflections;
  int animationTracks;
  bool bounce;
};

inline constexpr QualityTier kQualityTiers[] = {
    {"Low", 60000, 0.0f, 0, false, 0, 32, false},
    {"Medium", 100000, 0.35f, 300, false, 1, 128, true},
    {"High", 150000, 0.7f, 800, true, 2, 512, true},
    {"Ultra", 300000, 1.0f, 2000, true, 2, 100000, true},
};

inline const QualityTier &Tier(const Settings &s) { return kQualityTiers[s.quality]; }

inline constexpr const char *kAntiAliasNames[] = {"Game", "2x", "4x", "8x"};
inline constexpr int kAntiAliasLevels[] = {0, 2, 4, 8};

inline bool EnvironmentChanged(const Settings &a, const Settings &b) {
  return a.enabled != b.enabled || a.hideEnvironment != b.hideEnvironment ||
         a.hideMenuEnvironment != b.hideMenuEnvironment || a.distanceFog != b.distanceFog || a.pulse != b.pulse;
}

inline Settings Sanitize(Settings s) {
  if (!(s.pulseStrength >= 0.02f)) s.pulseStrength = 0.02f;
  if (s.pulseStrength > 0.30f) s.pulseStrength = 0.30f;
  if (s.maxPlatformTriangles < 25000) s.maxPlatformTriangles = 25000;
  if (s.maxPlatformTriangles > 500000) s.maxPlatformTriangles = 500000;
  if (!(s.platformLights >= 0.05f)) s.platformLights = 0.05f;
  if (s.platformLights > 1.0f) s.platformLights = 1.0f;
  if (s.quality < 0 || s.quality > 3) s.quality = 2;
  if (s.antiAliasing < 0 || s.antiAliasing > 3) s.antiAliasing = 0;
  if (s.lightBounce < 0.0f) s.lightBounce = 0.0f;
  if (s.lightBounce > 1.0f) s.lightBounce = 1.0f;
  return s;
}

inline bool WantPulse(const Settings &s) { return s.enabled && s.hideEnvironment && s.pulse; }

inline bool WantBloomFog(bool gameFog, const Settings &s) {
  return gameFog && (!s.enabled || !s.hideEnvironment || s.distanceFog);
}

inline bool BlackOutLightTexture(const Settings &s, bool inGameplay) {
  return s.enabled && (inGameplay ? s.hideEnvironment : s.hideMenuEnvironment);
}

class LiveSettings {
public:
  const Settings &Get() const { return value_; }
  void Set(const Settings &s) { value_ = Sanitize(s); }
  template <typename F> void Update(F &&change) {
    change(value_);
    value_ = Sanitize(value_);
  }

private:
  Settings value_;
};

inline LiveSettings &CurrentSettings() {
  static LiveSettings instance;
  return instance;
}

}
