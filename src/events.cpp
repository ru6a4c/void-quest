#include "events.hpp"

#include <algorithm>
#include <cstdint>
#include <vector>

#include "GlobalNamespace/BasicBeatmapEventData.hpp"
#include "GlobalNamespace/BeatmapDataItem.hpp"
#include "GlobalNamespace/IReadonlyBeatmapData.hpp"
#include "System/Collections/Generic/LinkedListNode_1.hpp"
#include "System/Collections/Generic/LinkedList_1.hpp"
#include "beatsaber-hook/shared/utils/il2cpp-functions.hpp"
#include "beatsaber-hook/shared/utils/il2cpp-utils.hpp"
#include "main.hpp"
#include "platforms.hpp"
#include "pulse.hpp"

namespace voidenv {

namespace {

using UnityEngine::Color;

struct MapEvent {
  float time;
  int type, value;
  float brightness;
};

constexpr int kBoostEvent = 5;
constexpr int kLightEventTypes = 5;

std::vector<MapEvent> events;
size_t cursor = 0;
uintptr_t source = 0;
float lastTime = 0;
bool boost = false;

Color schemeColors[2][3];
bool haveScheme = false;
Color effectColors[2][3][2];
bool haveEffect[2][3] = {};

int colorSlot(int value) {
  if (value >= 5 && value <= 8) return 0;
  if (value >= 9 && value <= 12) return 2;
  return 1;
}

Color brighter(Color c) { return Color(std::min(c.r * 1.25f, 1.5f), std::min(c.g * 1.25f, 1.5f), std::min(c.b * 1.25f, 1.5f), c.a); }

void colorsFor(int value, Color &normal, Color &highlight) {
  int slot = colorSlot(value), b = boost ? 1 : 0;
  if (haveEffect[b][slot]) {
    normal = effectColors[b][slot][0];
    highlight = effectColors[b][slot][1];
    return;
  }
  static const Color fallback[3] = {Color(0.85f, 0.15f, 0.15f, 1), Color(0.15f, 0.55f, 1, 1), Color(1, 1, 1, 1)};
  normal = haveScheme ? schemeColors[b][slot] : fallback[slot];
  highlight = brighter(normal);
}

void dispatch(const MapEvent &e) {
  OnSongEvent(e.type, e.value);
  if (e.type == kBoostEvent) {
    boost = e.value == 1;
    return;
  }
  if (e.type >= 0 && e.type < kLightEventTypes) {
    Color normal, highlight;
    colorsFor(e.value, normal, highlight);
    OnLightEvent(e.type, e.value, e.brightness, normal, highlight);
    OnPulseEvent(e.type, e.value, e.brightness, highlight);
    return;
  }
  OnRingSpawnerEvent(e.type);
}

void load(GlobalNamespace::IReadonlyBeatmapData *data) {
  events.clear();
  boost = false;
  haveScheme = false;
  for (auto &h : haveEffect) std::fill(std::begin(h), std::end(h), false);
  auto list = data->get_allBeatmapDataItems();
  if (!list) return;
  auto basic = classof(GlobalNamespace::BasicBeatmapEventData *);
  for (auto node = list->get_First(); node; node = node->get_Next()) {
    auto item = node->get_Value();
    if (!item || il2cpp_functions::object_get_class(reinterpret_cast<Il2CppObject *>(item)) != basic) continue;
    auto e = reinterpret_cast<GlobalNamespace::BasicBeatmapEventData *>(item);
    events.push_back({e->time, e->basicBeatmapEventType.value__, e->value, e->floatValue});
    if (node->get_Next() == list->get_First()) break;
  }
  std::stable_sort(events.begin(), events.end(), [](const MapEvent &a, const MapEvent &b) { return a.time < b.time; });
  PaperLogger.info("map events: {}", events.size());
}

size_t firstAfter(float time) {
  return std::upper_bound(events.begin(), events.end(), time,
                          [](float t, const MapEvent &e) { return t < e.time; }) -
         events.begin();
}

}

void OnCallbacksUpdate(GlobalNamespace::BeatmapCallbacksController *callbacks, float songTime) {
  auto data = callbacks->_beatmapData;
  auto key = reinterpret_cast<uintptr_t>(data);
  if (!data) return;
  if (key != source) {
    source = key;
    load(data);
    cursor = firstAfter(songTime);
    lastTime = songTime;
    return;
  }
  if (songTime < lastTime - 0.1f) cursor = firstAfter(songTime);
  lastTime = songTime;
  while (cursor < events.size() && events[cursor].time <= songTime) dispatch(events[cursor++]);
}

void CaptureColorScheme(GlobalNamespace::ColorScheme *scheme) {
  if (haveScheme || !scheme) return;
  schemeColors[0][0] = scheme->get_environmentColor0();
  schemeColors[0][1] = scheme->get_environmentColor1();
  schemeColors[0][2] = scheme->get_environmentColorW();
  schemeColors[1][0] = scheme->get_environmentColor0Boost();
  schemeColors[1][1] = scheme->get_environmentColor1Boost();
  schemeColors[1][2] = scheme->get_environmentColorWBoost();
  haveScheme = true;
}

void CaptureEffectColors(int value, bool isBoost, Color normal, Color highlight) {
  if (value <= 0) return;
  int slot = colorSlot(value), b = isBoost ? 1 : 0;
  effectColors[b][slot][0] = normal;
  effectColors[b][slot][1] = highlight;
  haveEffect[b][slot] = true;
}

}
