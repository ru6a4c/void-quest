#include "config.hpp"

#include <memory>

#include "beatsaber-hook/shared/config/config-utils.hpp"
#include "main.hpp"

namespace voidenv {

namespace {
std::unique_ptr<Configuration> config;
}

void LoadConfig(const modloader::ModInfo &info) {
  config = std::make_unique<Configuration>(info);
  config->Load();
  auto &doc = config->config;
  Settings s;
  if (doc.IsObject()) {
    auto boolean = [&](const char *name, bool &value) {
      if (doc.HasMember(name) && doc[name].IsBool()) value = doc[name].GetBool();
    };
    boolean("enabled", s.enabled);
    boolean("hideEnvironment", s.hideEnvironment);
    boolean("hideMenuEnvironment", s.hideMenuEnvironment);
    boolean("distanceFog", s.distanceFog);
    boolean("pulse", s.pulse);
    if (doc.HasMember("pulseStrength") && doc["pulseStrength"].IsNumber())
      s.pulseStrength = doc["pulseStrength"].GetFloat();
    if (doc.HasMember("platform") && doc["platform"].IsString()) s.platform = doc["platform"].GetString();
    if (doc.HasMember("lastPlatform") && doc["lastPlatform"].IsString()) s.lastPlatform = doc["lastPlatform"].GetString();
    if (doc.HasMember("maxPlatformTriangles") && doc["maxPlatformTriangles"].IsInt())
      s.maxPlatformTriangles = doc["maxPlatformTriangles"].GetInt();
    if (doc.HasMember("platformLights") && doc["platformLights"].IsNumber())
      s.platformLights = doc["platformLights"].GetFloat();
    if (doc.HasMember("quality") && doc["quality"].IsInt()) s.quality = doc["quality"].GetInt();
    boolean("flatShading", s.flatShading);
    if (doc.HasMember("lightBounce") && doc["lightBounce"].IsNumber()) s.lightBounce = doc["lightBounce"].GetFloat();
    boolean("gameBloom", s.gameBloom);
    if (doc.HasMember("antiAliasing") && doc["antiAliasing"].IsInt()) s.antiAliasing = doc["antiAliasing"].GetInt();
  }
  CurrentSettings().Set(s);
  SaveConfig();
  const Settings &c = CurrentSettings().Get();
  PaperLogger.info("settings: enabled={} hideEnvironment={} hideMenuEnvironment={} distanceFog={} pulse={} "
                   "pulseStrength={} platform={} maxPlatformTriangles={} quality={} flatShading={}",
                   c.enabled, c.hideEnvironment, c.hideMenuEnvironment, c.distanceFog, c.pulse, c.pulseStrength, c.platform,
                   c.maxPlatformTriangles, Tier(c).name, c.flatShading);
}

void SaveConfig() {
  if (!config) return;
  const Settings &s = CurrentSettings().Get();
  auto &doc = config->config;
  auto &alloc = doc.GetAllocator();
  doc.SetObject();
  doc.AddMember("enabled", s.enabled, alloc);
  doc.AddMember("hideEnvironment", s.hideEnvironment, alloc);
  doc.AddMember("hideMenuEnvironment", s.hideMenuEnvironment, alloc);
  doc.AddMember("distanceFog", s.distanceFog, alloc);
  doc.AddMember("pulse", s.pulse, alloc);
  doc.AddMember("pulseStrength", s.pulseStrength, alloc);
  doc.AddMember("platform", rapidjson::Value(s.platform.c_str(), alloc).Move(), alloc);
  doc.AddMember("lastPlatform", rapidjson::Value(s.lastPlatform.c_str(), alloc).Move(), alloc);
  doc.AddMember("maxPlatformTriangles", s.maxPlatformTriangles, alloc);
  doc.AddMember("platformLights", s.platformLights, alloc);
  doc.AddMember("quality", s.quality, alloc);
  doc.AddMember("flatShading", s.flatShading, alloc);
  doc.AddMember("lightBounce", s.lightBounce, alloc);
  doc.AddMember("gameBloom", s.gameBloom, alloc);
  doc.AddMember("antiAliasing", s.antiAliasing, alloc);
  config->Write();
}

}
