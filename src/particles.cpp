#include "particles.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <random>
#include <set>
#include <string>
#include <vector>

#include "UnityEngine/Color32.hpp"
#include "UnityEngine/ParticleSystem.hpp"
#include "UnityEngine/ParticleSystemRenderMode.hpp"
#include "UnityEngine/ParticleSystemRenderSpace.hpp"
#include "UnityEngine/ParticleSystemRenderer.hpp"
#include "UnityEngine/ParticleSystemScalingMode.hpp"
#include "UnityEngine/ParticleSystemSimulationSpace.hpp"
#include "UnityEngine/Quaternion.hpp"
#include "UnityEngine/Resources.hpp"
#include "UnityEngine/Shader.hpp"
#include "UnityEngine/Transform.hpp"
#include "UnityEngine/Vector3.hpp"
#include "beatsaber-hook/shared/utils/byref.hpp"
#include "beatsaber-hook/shared/utils/typedefs-wrappers.hpp"
#include "main.hpp"
#include "platforms.hpp"

namespace voidenv {

namespace {

using rapidjson::Value;
using UnityEngine::Color;
using UnityEngine::Vector3;
using Particle = UnityEngine::ParticleSystem_Particle;

constexpr float kPi = 3.14159265f;
constexpr int kLifeSamples = 5;

struct Range {
  float lo = 0, hi = 0;
  float At(float u) const { return lo + (hi - lo) * u; }
};

struct Burst {
  float time, count, interval, probability;
  int cycles, fired = 0;
};

struct Shape {
  int type = -1;
  float angle = 25, radius = 1, thickness = 1, arc = 360, length = 5, donut = 0.2f, randomDir = 0, sphericalDir = 0;
};

struct Emitter {
  SafePtrUnity<UnityEngine::ParticleSystem> ps;
  SafePtrUnity<UnityEngine::Transform> shapeSpace;
  SafePtrUnity<UnityEngine::GameObject> owner;
  SafePtr<Array<Particle>> buffer;
  Shape shape;
  Range lifetime, speed, size, rotation;
  Color colorLo{1, 1, 1, 1}, colorHi{1, 1, 1, 1};
  Vector3 velocity{0, 0, 0};
  bool velocityWorld = false, loop = true, playOnAwake = true, prewarm = true;
  bool playing = false, wasActive = false, fade = false, hasColorLife = false, hasSizeLife = false;
  float gravity = 0, rate = 0, duration = 5, simSpeed = 1, time = 0, carry = 0;
  int max = 1000;
  std::vector<Burst> bursts;
  Color colorLife[kLifeSamples];
  float sizeLife[kLifeSamples];
};

std::vector<Emitter> emitters;
std::vector<SafePtrUnity<UnityEngine::Material>> materials;
SafePtrUnity<UnityEngine::Material> templateMaterial;
bool templateSearched = false;
std::mt19937 rng{std::random_device{}()};
std::uniform_real_distribution<float> unit(0.0f, 1.0f);

float rand01() { return unit(rng); }

Vector3 add(Vector3 a, Vector3 b) { return Vector3(a.x + b.x, a.y + b.y, a.z + b.z); }
Vector3 mul(Vector3 a, float k) { return Vector3(a.x * k, a.y * k, a.z * k); }
Vector3 mix(Vector3 a, Vector3 b, float t) { return add(mul(a, 1 - t), mul(b, t)); }
float length(Vector3 a) { return std::sqrt(a.x * a.x + a.y * a.y + a.z * a.z); }

Vector3 normalized(Vector3 a) {
  float l = length(a);
  return l > 1e-6f ? mul(a, 1 / l) : Vector3(0, 0, 1);
}

Vector3 randomUnit() {
  float z = rand01() * 2 - 1, a = rand01() * 2 * kPi, r = std::sqrt(std::max(0.0f, 1 - z * z));
  return Vector3(r * std::cos(a), r * std::sin(a), z);
}

float annulus(float radius, float thickness) {
  float inner = radius * (1 - std::clamp(thickness, 0.0f, 1.0f));
  return std::sqrt(inner * inner + rand01() * (radius * radius - inner * inner));
}

Color mul(Color a, Color b) { return Color(a.r * b.r, a.g * b.g, a.b * b.b, a.a * b.a); }

Color lerp(Color a, Color b, float t) {
  return Color(a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t);
}

UnityEngine::Color32 pack(Color c) {
  auto byte = [](float v) { return (uint8_t)std::clamp((int)std::lround(v * 255), 0, 255); };
  return UnityEngine::Color32(0, byte(c.r), byte(c.g), byte(c.b), byte(c.a));
}

template <typename T> T curve(const T (&samples)[kLifeSamples], float t, T (*blend)(T, T, float)) {
  float x = std::clamp(t, 0.0f, 1.0f) * (kLifeSamples - 1);
  int i = std::min((int)x, kLifeSamples - 2);
  return blend(samples[i], samples[i + 1], x - i);
}

float lerpf(float a, float b, float t) { return a + (b - a) * t; }

Range range(const Value &o, const char *key, float fallback) {
  if (!o.HasMember(key) || !o[key].IsArray() || o[key].Size() < 2) return {fallback, fallback};
  return {o[key][0].GetFloat(), o[key][1].GetFloat()};
}

Color color(const Value &v) {
  if (!v.IsArray() || v.Size() < 4) return Color(1, 1, 1, 1);
  return Color(v[0].GetFloat(), v[1].GetFloat(), v[2].GetFloat(), v[3].GetFloat());
}

Vector3 vector(const Value &o, const char *key, Vector3 fallback) {
  if (!o.HasMember(key) || !o[key].IsArray() || o[key].Size() < 3) return fallback;
  return Vector3(o[key][0].GetFloat(), o[key][1].GetFloat(), o[key][2].GetFloat());
}

float number(const Value &o, const char *key, float fallback) {
  return o.HasMember(key) && o[key].IsNumber() ? o[key].GetFloat() : fallback;
}

bool flag(const Value &o, const char *key, bool fallback) {
  return o.HasMember(key) && o[key].IsBool() ? o[key].GetBool() : fallback;
}

void sample(const Shape &s, Vector3 &pos, Vector3 &dir) {
  float a = rand01() * s.arc * kPi / 180;
  switch (s.type) {
    case 0: case 1: case 2: case 3:
      dir = randomUnit();
      if (s.type >= 2 && dir.z < 0) dir.z = -dir.z;
      pos = mul(dir, s.radius * (1 - std::clamp(s.thickness, 0.0f, 1.0f) * (1 - std::cbrt(rand01()))));
      break;
    case 4: case 7: case 8: {
      float r = s.type == 7 ? s.radius : annulus(s.radius, s.thickness);
      pos = Vector3(std::cos(a) * r, std::sin(a) * r, 0);
      float spread = std::tan(std::clamp(s.angle, 0.0f, 89.0f) * kPi / 180) * (s.radius > 0 ? r / s.radius : 0);
      dir = normalized(Vector3(std::cos(a) * spread, std::sin(a) * spread, 1));
      if (s.type == 8) pos = add(pos, mul(dir, s.length * rand01()));
      break;
    }
    case 10:
      pos = Vector3((rand01() * 2 - 1) * s.radius, 0, 0);
      dir = Vector3(0, 1, 0);
      break;
    case 17: {
      Vector3 ring(std::cos(a) * s.radius, std::sin(a) * s.radius, 0);
      pos = add(ring, mul(randomUnit(), s.donut * rand01()));
      dir = normalized(ring);
      break;
    }
    case 18: {
      float r = annulus(s.radius, s.thickness);
      pos = Vector3(std::cos(a) * r, std::sin(a) * r, 0);
      dir = Vector3(std::cos(a), std::sin(a), 0);
      break;
    }
    case 20:
      pos = Vector3(rand01() - 0.5f, rand01() - 0.5f, 0);
      dir = Vector3(0, 0, 1);
      break;
    case -1:
      pos = Vector3(0, 0, 0);
      dir = Vector3(0, 0, 1);
      break;
    default:
      pos = Vector3(rand01() - 0.5f, rand01() - 0.5f, rand01() - 0.5f);
      dir = Vector3(0, 0, 1);
      break;
  }
  if (s.sphericalDir > 0 && length(pos) > 1e-5f) dir = normalized(mix(dir, normalized(pos), s.sphericalDir));
  if (s.randomDir > 0) dir = normalized(mix(dir, randomUnit(), s.randomDir));
}

Color lifeColor(const Emitter &e, float t) {
  return e.hasColorLife ? curve<Color>(e.colorLife, t, lerp) : Color(1, 1, 1, 1);
}

float lifeSize(const Emitter &e, float t) { return e.hasSizeLife ? curve<float>(e.sizeLife, t, lerpf) : 1; }

void emit(Emitter &e, float age, Vector3 extraVelocity) {
  Vector3 local, localDir;
  sample(e.shape, local, localDir);
  auto space = e.shapeSpace.ptr();
  Vector3 pos = space->TransformPoint(local);
  Vector3 vel = add(mul(normalized(space->TransformDirection(localDir)), e.speed.At(rand01())), extraVelocity);
  float life = std::max(0.01f, e.lifetime.At(rand01()));
  if (age > 0) {
    float g = -9.81f * e.gravity;
    age = std::min(age, life * 0.98f);
    pos = add(pos, mul(vel, age));
    pos.y += 0.5f * g * age * age;
    vel.y += g * age;
  }
  uint32_t seed = rng();
  float ua = (seed & 0xffff) / 65535.0f, ub = (seed >> 16) / 65535.0f, t = age / life;
  bool animate = e.fade;
  float sz = e.size.At(ub) * (animate ? lifeSize(e, t) : 1);
  Color c = lerp(e.colorLo, e.colorHi, ua);
  if (animate) c = mul(c, lifeColor(e, t));

  Particle p;
  std::memset(&p, 0, sizeof(p));
  p.m_Position = pos;
  p.m_Velocity = vel;
  p.m_AxisOfRotation = Vector3(0, 0, 1);
  p.m_Rotation = Vector3(0, 0, e.rotation.At(rand01()));
  p.m_StartSize = Vector3(sz, sz, sz);
  p.m_StartColor = pack(c);
  p.m_RandomSeed = seed;
  p.m_Lifetime = life - age;
  p.m_StartLifetime = life;
  e.ps->Emit(p);
}

Vector3 extraVelocity(const Emitter &e) {
  if (e.velocity.x == 0 && e.velocity.y == 0 && e.velocity.z == 0) return e.velocity;
  return e.velocityWorld ? e.velocity : e.owner->get_transform()->TransformDirection(e.velocity);
}

void restart(Emitter &e) {
  e.playing = true;
  e.time = 0;
  e.carry = 0;
  for (auto &b : e.bursts) b.fired = 0;
  if (!e.prewarm) return;
  e.prewarm = false;
  if (!e.loop || e.rate <= 0) return;
  float life = std::min((e.lifetime.lo + e.lifetime.hi) / 2, 30.0f);
  int n = std::min(e.max, (int)std::min(1e6f, e.rate * life));
  Vector3 extra = extraVelocity(e);
  for (int i = 0; i < n; i++) emit(e, rand01() * life, extra);
}

void step(Emitter &e, float dt) {
  dt *= e.simSpeed;
  e.time += dt;
  e.carry += e.rate * dt;
  int n = (int)std::min(e.carry, 1e6f);
  e.carry -= n;
  for (auto &b : e.bursts) {
    while (b.cycles <= 0 || b.fired < b.cycles) {
      if (b.time + b.fired * b.interval > e.time) break;
      b.fired++;
      if (rand01() <= b.probability) n += (int)std::lround(b.count);
    }
  }
  n = std::min(n, e.max - e.ps->get_particleCount());
  if (n > 0) {
    Vector3 extra = extraVelocity(e);
    for (int i = 0; i < n; i++) emit(e, 0, extra);
  }
  if (e.time < e.duration) return;
  if (!e.loop) {
    e.playing = false;
    return;
  }
  e.time = std::fmod(e.time, std::max(0.01f, e.duration));
  for (auto &b : e.bursts) b.fired = 0;
}

void animate(Emitter &e) {
  int n = e.ps->get_particleCount();
  if (n <= 0) return;
  if (!e.buffer || (int)e.buffer->get_Length() < n) {
    ArrayW<Particle> fresh(il2cpp_array_size_t(std::max(n, e.max)));
    e.buffer.emplace(static_cast<Array<Particle> *>(fresh));
  }
  ArrayW<Particle> arr(e.buffer.ptr());
  int got = e.ps->GetParticles(ByRef<ArrayW<Particle>>(arr), n);
  for (int i = 0; i < got; i++) {
    auto &p = arr[i];
    float t = 1 - p.m_Lifetime / std::max(p.m_StartLifetime, 1e-4f);
    float ua = (p.m_RandomSeed & 0xffff) / 65535.0f, ub = (p.m_RandomSeed >> 16) / 65535.0f;
    if (e.hasColorLife) p.m_StartColor = pack(mul(lerp(e.colorLo, e.colorHi, ua), lifeColor(e, t)));
    if (e.hasSizeLife) {
      float sz = e.size.At(ub) * lifeSize(e, t);
      p.m_StartSize = Vector3(sz, sz, sz);
    }
  }
  e.ps->SetParticles(ByRef<ArrayW<Particle>>(arr), got);
}

UnityEngine::Material *particleTemplate() {
  if (templateMaterial) return templateMaterial.ptr();
  if (templateSearched) return nullptr;
  templateSearched = true;
  std::set<std::string> seen;
  UnityEngine::Material *best = nullptr;
  int bestScore = -1;
  for (auto r : UnityEngine::Resources::FindObjectsOfTypeAll<UnityEngine::ParticleSystemRenderer *>()) {
    if (!r) continue;
    auto m = r->get_sharedMaterial();
    if (!m) continue;
    auto shader = m->get_shader();
    std::string name = shader ? std::string(shader->get_name()) : std::string();
    std::string lower = name;
    std::transform(lower.begin(), lower.end(), lower.begin(), ::tolower);
    int score = (lower.find("particle") != std::string::npos ? 2 : 0) + (lower.find("add") != std::string::npos ? 1 : 0) +
                (m->HasProperty("_MainTex") ? 2 : 0);
    if (seen.insert(name + " (" + std::string(m->get_name()) + ")").second && score > bestScore) {
      best = m.ptr();
      bestScore = score;
    }
  }
  std::string list;
  for (auto &s : seen) list += (list.empty() ? "" : ", ") + s;
  PaperLogger.info("particle materials in game: {}", list.empty() ? "none" : list);
  if (best) {
    templateMaterial.emplace(best);
    PaperLogger.info("particle template: {}", std::string(best->get_name()));
  }
  return best;
}

UnityEngine::Material *makeMaterial(UnityEngine::Texture2D *texture, Color tint, UnityEngine::Material *fallback) {
  auto base = particleTemplate();
  if (!base) base = fallback;
  if (!base) return nullptr;
  auto m = UnityEngine::Material::New_ctor(base);
  materials.emplace_back(m);
  if (texture) {
    for (auto prop : {"_MainTex", "_BaseMap", "_Tex"}) {
      if (m->HasProperty(prop)) m->SetTexture(prop, texture);
    }
  }
  for (auto prop : {"_TintColor", "_Color", "_BaseColor"}) {
    if (m->HasProperty(prop)) m->SetColor(prop, tint);
  }
  return m;
}

}

int SpawnParticles(UnityEngine::GameObject *owner, const Value &p, UnityEngine::Texture2D *texture,
                   UnityEngine::Mesh *mesh, UnityEngine::Material *fallback, const ParticleBudget &budget) {
  if (!owner || !p.HasMember("render") || !p.HasMember("shape")) return -1;
  auto &render = p["render"];
  int mode = (int)number(render, "mode", 0);
  int sourceMax = std::max(1, (int)number(p, "max", 1000));
  bool prop = mode == 4 && mesh && sourceMax <= 4;
  float amount = prop ? 1.0f : budget.amount;
  if (amount <= 0) return -1;
  if (mode == 4 && !mesh) mode = 0;

  Emitter e;
  auto &shape = p["shape"];
  e.shape.type = (int)number(shape, "type", -1);
  e.shape.angle = number(shape, "angle", 25);
  e.shape.radius = number(shape, "radius", 1);
  e.shape.thickness = number(shape, "thickness", 1);
  e.shape.arc = number(shape, "arc", 360);
  e.shape.length = number(shape, "length", 5);
  e.shape.donut = number(shape, "donut", 0.2f);
  e.shape.randomDir = number(shape, "randomDir", 0);
  e.shape.sphericalDir = number(shape, "sphericalDir", 0);
  e.lifetime = range(p, "lifetime", 5);
  e.speed = range(p, "startSpeed", 5);
  e.size = range(p, "size", 1);
  e.rotation = range(p, "rotation", 0);
  if (p.HasMember("color") && p["color"].IsArray() && p["color"].Size() >= 2) {
    e.colorLo = color(p["color"][0]);
    e.colorHi = color(p["color"][1]);
  }
  e.velocity = vector(p, "velocity", Vector3(0, 0, 0));
  e.velocityWorld = flag(p, "velocityWorld", false);
  e.loop = flag(p, "loop", true);
  e.playOnAwake = flag(p, "playOnAwake", true);
  e.gravity = number(p, "gravity", 0);
  e.duration = std::max(0.01f, number(p, "duration", 5));
  e.simSpeed = std::max(0.0f, number(p, "speed", 1));
  e.max = prop ? sourceMax : std::max(1, std::min(sourceMax, budget.cap));
  e.rate = number(p, "rate", 0) * amount;
  e.fade = budget.fade;
  if (p.HasMember("bursts") && p["bursts"].IsArray()) {
    for (auto &b : p["bursts"].GetArray()) {
      float count = number(b, "count", 0);
      e.bursts.push_back({number(b, "time", 0), count >= 1 ? std::max(1.0f, std::round(count * amount)) : count,
                          std::max(0.01f, number(b, "interval", 0.01f)), number(b, "probability", 1),
                          (int)number(b, "cycles", 1)});
    }
  }
  if (p.HasMember("colorOverLife") && p["colorOverLife"].IsArray() && p["colorOverLife"].Size() == kLifeSamples) {
    for (int i = 0; i < kLifeSamples; i++) e.colorLife[i] = color(p["colorOverLife"][i]);
    e.hasColorLife = true;
  }
  if (p.HasMember("sizeOverLife") && p["sizeOverLife"].IsArray() && p["sizeOverLife"].Size() == kLifeSamples) {
    for (int i = 0; i < kLifeSamples; i++) e.sizeLife[i] = p["sizeOverLife"][i].GetFloat();
    e.hasSizeLife = true;
  }

  auto shapeGo = UnityEngine::GameObject::New_ctor("VoidParticleShape");
  auto st = shapeGo->get_transform();
  st->SetParent(owner->get_transform(), false);
  st->set_localPosition(vector(shape, "pos", Vector3(0, 0, 0)));
  if (shape.HasMember("rot") && shape["rot"].IsArray() && shape["rot"].Size() == 4) {
    auto &r = shape["rot"];
    st->set_localRotation(UnityEngine::Quaternion(r[0].GetFloat(), r[1].GetFloat(), r[2].GetFloat(), r[3].GetFloat()));
  }
  st->set_localScale(vector(shape, "scale", Vector3(1, 1, 1)));

  auto go = UnityEngine::GameObject::New_ctor("VoidParticles");
  go->set_layer(kPlatformLayer);
  go->get_transform()->SetParent(owner->get_transform(), false);
  auto ps = go->AddComponent<UnityEngine::ParticleSystem *>();
  if (!ps) return -1;
  ps->set_enableEmission(false);
  ps->set_loop(true);
  ps->set_playOnAwake(true);
  ps->set_maxParticles(e.max);
  ps->set_simulationSpace(UnityEngine::ParticleSystemSimulationSpace::World);
  ps->set_scalingMode(UnityEngine::ParticleSystemScalingMode::Shape);
  ps->set_gravityModifier(e.gravity);
  ps->set_playbackSpeed(e.simSpeed);

  auto renderer = go->GetComponent<UnityEngine::ParticleSystemRenderer *>();
  if (!renderer) renderer = go->AddComponent<UnityEngine::ParticleSystemRenderer *>();
  if (renderer) {
    renderer->set_renderMode(UnityEngine::ParticleSystemRenderMode(mode));
    renderer->set_lengthScale(number(render, "lengthScale", 2));
    renderer->set_velocityScale(number(render, "velocityScale", 0));
    renderer->set_cameraVelocityScale(number(render, "cameraVelocityScale", 0));
    renderer->set_maxParticleSize(std::max(0.01f, number(render, "maxSize", 0.5f)));
    renderer->set_alignment(UnityEngine::ParticleSystemRenderSpace((int)number(render, "alignment", 0)));
    if (mode == 4) renderer->set_mesh(mesh);
    Color tint = p.HasMember("tint") ? color(p["tint"]) : Color(1, 1, 1, 1);
    if (auto mat = makeMaterial(texture, tint, fallback)) renderer->set_sharedMaterial(mat);
  }
  ps->Play();

  e.ps = ps;
  e.owner = owner;
  e.shapeSpace = st.ptr();
  emitters.push_back(std::move(e));
  return (int)emitters.size() - 1;
}

void ParticleCall(int index, std::string_view method, int count) {
  if (index < 0 || index >= (int)emitters.size()) return;
  auto &e = emitters[index];
  if (!e.ps || !e.owner || !e.shapeSpace) return;
  if (method == "Play") {
    if (!e.playing) restart(e);
  } else if (method == "Stop") {
    e.playing = false;
  } else if (method == "Clear") {
    e.ps->Clear();
  } else if (method == "Emit") {
    Vector3 extra = extraVelocity(e);
    int n = std::min(count, e.max - e.ps->get_particleCount());
    for (int i = 0; i < n; i++) emit(e, 0, extra);
  }
}

void UpdateParticles(float dt) {
  for (auto &e : emitters) {
    if (!e.ps || !e.owner || !e.shapeSpace) continue;
    bool active = e.owner->get_activeInHierarchy();
    if (active && !e.wasActive && e.playOnAwake) restart(e);
    e.wasActive = active;
    if (!active) continue;
    if (e.playing) step(e, dt);
    if (e.fade && (e.hasColorLife || e.hasSizeLife)) animate(e);
  }
}

void ClearParticles() {
  for (auto &m : materials) {
    if (m) UnityEngine::Object::Destroy(m.ptr());
  }
  materials.clear();
  emitters.clear();
  templateSearched = false;
}

int ParticleCount() {
  int total = 0;
  for (auto &e : emitters) {
    if (e.ps) total += e.ps->get_particleCount();
  }
  return total;
}

}
