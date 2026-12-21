#pragma once

#include <string>
#include <vector>

#include "UnityEngine/Color.hpp"
#include "UnityEngine/SceneManagement/Scene.hpp"

namespace voidenv {

constexpr const char *kPlatformDir = "/sdcard/ModData/com.beatgames.beatsaber/Mods/Void/Platforms/";
constexpr int kPlatformLayer = 0;

std::vector<std::string> ListPlatforms();
void SpawnPlatform(UnityEngine::SceneManagement::Scene scene);
bool PlatformActive();

struct KeepParts {
  bool floor = false;
  bool highway = false;
};
KeepParts PlatformKeeps();
void OnLightEvent(int eventType, int value, float brightness, UnityEngine::Color normal, UnityEngine::Color highlight);
void OnRingSpawnerEvent(int eventType);
void OnSongEvent(int eventType, int value);
void OnRingEffect(float angle, float step);
void UpdatePlatform();

}
