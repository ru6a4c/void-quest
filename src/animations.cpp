#include "animations.hpp"

#include <algorithm>
#include <cmath>
#include <string>

#include "UnityEngine/Quaternion.hpp"
#include "UnityEngine/Renderer.hpp"
#include "UnityEngine/Transform.hpp"
#include "UnityEngine/Vector3.hpp"
#include "main.hpp"

namespace voidenv {

namespace {

using rapidjson::Value;
using UnityEngine::Quaternion;
using UnityEngine::Vector3;

struct Channel {
  std::vector<float> data;
  std::vector<uint16_t> keys;
  int stride = 0;
  int count = 0;
  int cursor = 0;
  bool Animated() const { return count > 1; }
};

struct Target {
  SafePtrUnity<UnityEngine::Transform> transform;
  SafePtrUnity<UnityEngine::GameObject> object;
  SafePtrUnity<UnityEngine::Renderer> renderer;
};

struct Track {
  Channel pos, rot, scale, active, enabled;
  std::vector<Target> targets;
  int lastActive = -1, lastEnabled = -1;
};

struct Clip {
  SafePtrUnity<UnityEngine::GameObject> owner;
  std::vector<Track> tracks;
  float length = 1, speed = 1, fps = 30, time = 0;
  bool loop = true, done = false;
};

std::vector<Clip> clips;

Channel channel(const QPlat &q, const Value &track, const char *key, int stride) {
  Channel c;
  std::string keysName = std::string(key) + "Keys";
  if (!track.HasMember(key) || !track[key].IsArray() || track[key].Size() < 3) return c;
  if (stride == 4) {
    auto packed = BlobArray<int16_t>(q, track, key);
    c.data.resize(packed.size());
    for (size_t i = 0; i < packed.size(); i++) c.data[i] = packed[i] / 32767.0f;
  } else {
    c.data = BlobArray<float>(q, track, key);
  }
  c.keys = BlobArray<uint16_t>(q, track, keysName.c_str());
  c.stride = stride;
  c.count = std::min({(int)c.data.size() / stride, (int)c.keys.size(), track[key][2].GetInt()});
  if (c.count <= 0) {
    c.data.clear();
    c.count = 0;
  }
  return c;
}

const float *frame(const Channel &c, int i) { return c.data.data() + std::min(i, c.count - 1) * c.stride; }

float locate(Channel &c, float f, int &i) {
  if (c.count <= 1) {
    i = 0;
    return 0;
  }
  if (f < c.keys[c.cursor]) c.cursor = 0;
  while (c.cursor + 2 < c.count && c.keys[c.cursor + 1] <= f) c.cursor++;
  i = c.cursor;
  float k0 = c.keys[i], k1 = c.keys[i + 1];
  return std::clamp(k1 > k0 ? (f - k0) / (k1 - k0) : 0.0f, 0.0f, 1.0f);
}

Vector3 vec(Channel &c, float f) {
  int i;
  float a = locate(c, f, i);
  const float *p = frame(c, i), *q = frame(c, i + 1);
  return Vector3(p[0] + (q[0] - p[0]) * a, p[1] + (q[1] - p[1]) * a, p[2] + (q[2] - p[2]) * a);
}

bool step(Channel &c, float f) {
  int i;
  float a = locate(c, f, i);
  return frame(c, a >= 1.0f ? i + 1 : i)[0] > 0.5f;
}

Quaternion quat(Channel &c, float f) {
  int i;
  float a = locate(c, f, i);
  const float *p = frame(c, i), *q = frame(c, i + 1);
  float sign = p[0] * q[0] + p[1] * q[1] + p[2] * q[2] + p[3] * q[3] < 0 ? -1.0f : 1.0f;
  float x = p[0] + (q[0] * sign - p[0]) * a, y = p[1] + (q[1] * sign - p[1]) * a;
  float z = p[2] + (q[2] * sign - p[2]) * a, w = p[3] + (q[3] * sign - p[3]) * a;
  float l = std::sqrt(x * x + y * y + z * z + w * w);
  if (l < 1e-6f) return Quaternion(0, 0, 0, 1);
  return Quaternion(x / l, y / l, z / l, w / l);
}

void apply(Track &t, float f, bool all) {
  bool pos = t.pos.count > 0 && (all || t.pos.Animated());
  bool rot = t.rot.count > 0 && (all || t.rot.Animated());
  bool scale = t.scale.count > 0 && (all || t.scale.Animated());
  Vector3 p, s;
  Quaternion r;
  if (pos) p = vec(t.pos, f);
  if (rot) r = quat(t.rot, f);
  if (scale) s = vec(t.scale, f);
  int on = t.active.count > 0 ? step(t.active, f) : -1;
  int shown = t.enabled.count > 0 ? step(t.enabled, f) : -1;
  for (auto &target : t.targets) {
    if (target.transform) {
      if (pos && rot) {
        target.transform->SetLocalPositionAndRotation(p, r);
      } else if (pos) {
        target.transform->set_localPosition(p);
      } else if (rot) {
        target.transform->set_localRotation(r);
      }
      if (scale) target.transform->set_localScale(s);
    }
    if (on >= 0 && on != t.lastActive && target.object) target.object->SetActive(on);
    if (shown >= 0 && shown != t.lastEnabled && target.renderer) target.renderer->set_enabled(shown);
  }
  if (on >= 0) t.lastActive = on;
  if (shown >= 0) t.lastEnabled = shown;
}

void sample(Clip &c, bool all) {
  float f = c.time * c.fps;
  for (auto &t : c.tracks) apply(t, f, all);
}

}

int SpawnAnimations(const QPlat &q, const std::vector<Build> &builds, int trackBudget) {
  if (!q.doc.HasMember("animations") || !q.doc["animations"].IsArray() || builds.empty()) return 0;
  auto &list = q.doc["animations"];
  std::vector<rapidjson::SizeType> order(list.Size());
  for (rapidjson::SizeType i = 0; i < list.Size(); i++) order[i] = i;
  std::stable_sort(order.begin(), order.end(), [&](auto x, auto y) { return list[x]["tracks"].Size() < list[y]["tracks"].Size(); });
  int used = 0, skipped = 0;
  for (auto ai : order) {
    auto &a = list[ai];
    if (used + (int)a["tracks"].Size() > trackBudget) {
      skipped++;
      continue;
    }
    int owner = a["object"].GetInt();
    if (owner < 0 || owner >= (int)builds.front().size() || !builds.front()[owner]) continue;
    Clip c;
    c.owner = builds.front()[owner].ptr();
    c.length = std::max(0.001f, a["length"].GetFloat());
    c.loop = a["loop"].GetBool();
    c.speed = a.HasMember("speed") ? a["speed"].GetFloat() : 1.0f;
    c.fps = a.HasMember("fps") ? a["fps"].GetFloat() : 30.0f;
    for (auto &tr : a["tracks"].GetArray()) {
      int index = tr["object"].GetInt();
      Track t;
      t.pos = channel(q, tr, "pos", 3);
      t.rot = channel(q, tr, "rot", 4);
      t.scale = channel(q, tr, "scale", 3);
      t.active = channel(q, tr, "active", 1);
      t.enabled = channel(q, tr, "renderer", 1);
      for (auto &build : builds) {
        if (index < 0 || index >= (int)build.size() || !build[index]) continue;
        auto go = build[index].ptr();
        Target target;
        target.transform = go->get_transform().ptr();
        target.object = go;
        if (t.enabled.count > 0) {
          if (auto r = go->GetComponent<UnityEngine::Renderer *>()) target.renderer = r;
        }
        t.targets.push_back(std::move(target));
      }
      if (t.targets.empty()) continue;
      c.tracks.push_back(std::move(t));
      used++;
    }
    if (c.tracks.empty()) continue;
    sample(c, true);
    clips.push_back(std::move(c));
  }
  if (skipped) PaperLogger.info("animations: {} skipped by quality limit", skipped);
  return used;
}

void UpdateAnimations(float dt) {
  for (auto &c : clips) {
    if (c.done || !c.owner || !c.owner->get_activeInHierarchy()) continue;
    c.time += dt * c.speed;
    if (c.loop) {
      c.time = std::fmod(c.time, c.length);
      if (c.time < 0) c.time += c.length;
    } else {
      c.time = std::clamp(c.time, 0.0f, c.length);
      c.done = c.time >= c.length;
    }
    sample(c, false);
  }
}

void ClearAnimations() { clips.clear(); }

}
