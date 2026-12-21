#include "platforms.hpp"

#include <dirent.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <map>
#include <optional>
#include <random>

#include "UnityEngine/BoneWeight.hpp"
#include "UnityEngine/Bounds.hpp"
#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/Matrix4x4.hpp"
#include "UnityEngine/SkinnedMeshRenderer.hpp"
#include "UnityEngine/Material.hpp"
#include "UnityEngine/MaterialPropertyBlock.hpp"
#include "UnityEngine/Renderer.hpp"
#include "UnityEngine/Mesh.hpp"
#include "UnityEngine/MeshFilter.hpp"
#include "UnityEngine/MeshRenderer.hpp"
#include "UnityEngine/Object.hpp"
#include "UnityEngine/Quaternion.hpp"
#include "UnityEngine/Rendering/IndexFormat.hpp"
#include "UnityEngine/Resources.hpp"
#include "UnityEngine/SceneManagement/SceneManager.hpp"
#include "UnityEngine/Shader.hpp"
#include "UnityEngine/Texture2D.hpp"
#include "UnityEngine/Time.hpp"
#include "UnityEngine/Transform.hpp"
#include "UnityEngine/Vector2.hpp"
#include "UnityEngine/Vector3.hpp"
#include "beatsaber-hook/shared/utils/typedefs-wrappers.hpp"
#include "bsml/shared/Helpers/utilities.hpp"
#include "animations.hpp"
#include "main.hpp"
#include "particles.hpp"
#include "qplat.hpp"
#include "settings.hpp"

namespace voidenv {

namespace {

using rapidjson::Value;
using UnityEngine::Color;
using UnityEngine::GameObject;
using UnityEngine::Material;
using UnityEngine::Mesh;
using UnityEngine::Transform;
using UnityEngine::Vector3;

constexpr int kEventTypes = 5;

struct GameMaterials {
  SafePtrUnity<Material> dark, glow, transparentGlow;
  SafePtrUnity<UnityEngine::Shader> lit, unlitTexture, unlitColor;
  bool Complete() const { return dark && glow && transparentGlow && lit; }
};

struct RingEvent {
  float time, target, dir;
};

constexpr int kRingHistory = 16;
constexpr float kRingLag = 0.008f;

struct RingSet {
  std::vector<SafePtrUnity<Transform>> rings;
  std::vector<float> angle;
  int eventType = -1;
  float step = 0, flexy = 1, target = 0;
  RingEvent history[kRingHistory];
  int events = 0, head = 0;

  void Push(float time, float to, float dir) {
    target = to;
    history[head] = {time, to, dir};
    head = (head + 1) % kRingHistory;
    events = std::min(events + 1, kRingHistory);
  }

  const RingEvent *For(float now, size_t ring) const {
    if (events == 0) return nullptr;
    float lag = ring * kRingLag;
    const RingEvent *oldest = nullptr;
    for (int e = 0; e < events; e++) {
      const RingEvent &ev = history[(head - 1 - e + kRingHistory) % kRingHistory];
      if (now - ev.time >= lag) return &ev;
      oldest = &ev;
    }
    return oldest;
  }
};

struct LightState {
  Color from{0, 0, 0, 0}, to{0, 0, 0, 0};
  float start = 0, duration = 0;
  bool seen = false;

  Color At(float now) const {
    if (duration <= 0 || now >= start + duration) return to;
    float t = std::max(0.0f, (now - start) / duration);
    return Color(from.r + (to.r - from.r) * t, from.g + (to.g - from.g) * t, from.b + (to.b - from.b) * t,
                 from.a + (to.a - from.a) * t);
  }
};

struct SongCall {
  int object;
  std::string method;
  int arg;
};

struct SongEvent {
  int type, value;
  bool any;
  std::vector<SongCall> calls;
};

struct Spawned {
  SafePtrUnity<GameObject> root;
  std::map<int, SafePtrUnity<Material>> lightMaterials;
  std::vector<SafePtrUnity<UnityEngine::Renderer>> lightRenderers[kEventTypes];
  std::vector<SafePtrUnity<UnityEngine::Renderer>> reflectedLights[kEventTypes];
  std::vector<RingSet> rings;
  std::vector<SafePtrUnity<UnityEngine::Object>> assets;
  std::vector<std::vector<SafePtrUnity<GameObject>>> builds;
  std::vector<int> emitterOf;
  std::vector<SongEvent> events;
  Color reflection{0, 0, 0, 0};
  std::vector<std::pair<SafePtrUnity<Material>, Color>> bounce;
  Color ambient{-1, -1, -1, 0};
};

std::optional<QPlat> loaded;
std::optional<GameMaterials> gameMaterials;
std::optional<Spawned> spawned;
LightState lights[kEventTypes];
Color appliedColor[kEventTypes];
bool applied[kEventTypes] = {};
std::optional<SafePtr<UnityEngine::MaterialPropertyBlock>> lightBlock, reflectedBlock;
int colorId = 0;
bool ringEffectsSeen = false;
int lastRingEffectFrame = -1;
std::mt19937 rng{std::random_device{}()};

template <typename T> T *own(T *asset) {
  if (asset && spawned) spawned->assets.emplace_back(static_cast<UnityEngine::Object *>(asset));
  return asset;
}

void destroySpawned() {
  ClearParticles();
  ClearAnimations();
  if (!spawned) return;
  if (spawned->root) UnityEngine::Object::Destroy(spawned->root.ptr());
  for (auto &a : spawned->assets) {
    if (a) UnityEngine::Object::Destroy(a.ptr());
  }
  spawned.reset();
}

Color jsonColor(const Value &v, Color fallback = {1, 1, 1, 1}) {
  if (!v.IsArray() || v.Size() < 4) return fallback;
  return Color(v[0].GetFloat(), v[1].GetFloat(), v[2].GetFloat(), v[3].GetFloat());
}

Vector3 jsonVector(const Value &v) { return Vector3(v[0].GetFloat(), v[1].GetFloat(), v[2].GetFloat()); }

Material *findMaterial(std::string_view name) {
  for (auto m : UnityEngine::Resources::FindObjectsOfTypeAll<Material *>()) {
    if (m && std::string(m->get_name()) == name) return m;
  }
  return nullptr;
}

UnityEngine::Shader *findShader(std::string_view name) {
  for (auto s : UnityEngine::Resources::FindObjectsOfTypeAll<UnityEngine::Shader *>()) {
    if (s && std::string(s->get_name()) == name) return s;
  }
  return nullptr;
}

Material *newLitMaterial(Material *environmentBase, UnityEngine::Shader *shader, bool textured) {
  auto mat = environmentBase ? Material::New_ctor(environmentBase) : Material::New_ctor(shader);
  for (auto keyword : {"DIFFUSE", "ENABLE_DIFFUSE"}) mat->EnableKeyword(keyword);
  mat->SetFloat("_EnableDiffuse", 1);
  if (textured) {
    for (auto keyword : {"DIFFUSE_TEXTURE", "ENABLE_DIFFUSE_TEXTURE", "_DIFFUSE_TEXTURE_SOURCE_TEXTURE"}) {
      mat->EnableKeyword(keyword);
    }
    mat->SetFloat("_EnableDiffuseTexture", 1);
  }
  return mat;
}

GameMaterials &materialsFromGame() {
  if (gameMaterials && gameMaterials->Complete()) return *gameMaterials;
  gameMaterials.emplace();
  auto &g = *gameMaterials;
  if (auto m = findMaterial("DarkEnvironmentSimple")) g.dark.emplace(m);
  for (auto [name, slot] : {std::pair{"EnvLightOpaque", &g.glow}, std::pair{"EnvLight", &g.transparentGlow}}) {
    if (auto m = findMaterial(name)) {
      m->DisableKeyword("ENABLE_HEIGHT_FOG");
      slot->emplace(m);
    }
  }
  for (auto name : {"Custom/SimpleLit", "Standard", "Legacy Shaders/Diffuse"}) {
    if (auto s = findShader(name)) {
      g.lit.emplace(s);
      break;
    }
  }
  if (auto s = findShader("Unlit/Texture")) {
    g.unlitTexture.emplace(s);
  } else if (auto found = UnityEngine::Shader::Find("Unlit/Texture")) {
    g.unlitTexture.emplace(found.ptr());
  }
  if (auto s = findShader("Unlit/Color")) {
    g.unlitColor.emplace(s);
  } else if (auto found = UnityEngine::Shader::Find("Unlit/Color")) {
    g.unlitColor.emplace(found.ptr());
  }
  return g;
}

Mesh *buildMesh(const QPlat &q, const Value &m) {
  int n = m["vertexCount"].GetInt();
  auto verts = BlobArray<float>(q, m, "vertices");
  if ((int)verts.size() < n * 3) return nullptr;
  auto mesh = own(Mesh::New_ctor());
  if (m.HasMember("name")) mesh->set_name(m["name"].GetString());
  if (n > 65000) mesh->set_indexFormat(UnityEngine::Rendering::IndexFormat::UInt32);

  ArrayW<Vector3> v(n);
  for (int i = 0; i < n; i++) v[i] = Vector3(verts[i * 3], verts[i * 3 + 1], verts[i * 3 + 2]);
  mesh->set_vertices(v);

  auto normals = BlobArray<float>(q, m, "normals");
  bool hasNormals = (int)normals.size() >= n * 3;
  if (hasNormals) {
    ArrayW<Vector3> nv(n);
    for (int i = 0; i < n; i++) nv[i] = Vector3(normals[i * 3], normals[i * 3 + 1], normals[i * 3 + 2]);
    mesh->set_normals(nv);
  }
  auto uv = BlobArray<float>(q, m, "uv0");
  if ((int)uv.size() >= n * 2) {
    ArrayW<UnityEngine::Vector2> uvw(n);
    for (int i = 0; i < n; i++) uvw[i] = UnityEngine::Vector2(uv[i * 2], uv[i * 2 + 1]);
    mesh->set_uv(uvw);
  }
  auto colors = BlobArray<float>(q, m, "colors");
  if ((int)colors.size() >= n * 4) {
    ArrayW<Color> cw(n);
    for (int i = 0; i < n; i++) cw[i] = Color(colors[i * 4], colors[i * 4 + 1], colors[i * 4 + 2], colors[i * 4 + 3]);
    mesh->set_colors(cw);
  }

  auto &subs = m["submeshes"];
  mesh->set_subMeshCount((int)subs.Size());
  for (rapidjson::SizeType s = 0; s < subs.Size(); s++) {
    size_t len = 0;
    const uint8_t *p = BlobRange(q, subs[s], len);
    if (!p) continue;
    size_t count = len / 4;
    ArrayW<int32_t> tris(count);
    std::memcpy(tris.begin(), p, count * 4);
    for (size_t i = 0; i < count; i++) {
      if (tris[i] < 0 || tris[i] >= n) tris[i] = 0;
    }
    mesh->SetTriangles(tris, (int)s, false);
  }
  auto weights = BlobArray<float>(q, m, "boneWeights");
  auto indices = BlobArray<int32_t>(q, m, "boneIndices");
  auto binds = BlobArray<float>(q, m, "bindposes");
  if ((int)weights.size() >= n * 4 && (int)indices.size() >= n * 4 && binds.size() >= 16) {
    int bones = (int)binds.size() / 16;
    ArrayW<UnityEngine::BoneWeight> bw(n);
    for (int i = 0; i < n; i++) {
      const float *w = &weights[i * 4];
      const int32_t *b = &indices[i * 4];
      auto clampBone = [bones](int32_t v) { return v >= 0 && v < bones ? v : 0; };
      bw[i].m_Weight0 = w[0];
      bw[i].m_Weight1 = w[1];
      bw[i].m_Weight2 = w[2];
      bw[i].m_Weight3 = w[3];
      bw[i].m_BoneIndex0 = clampBone(b[0]);
      bw[i].m_BoneIndex1 = clampBone(b[1]);
      bw[i].m_BoneIndex2 = clampBone(b[2]);
      bw[i].m_BoneIndex3 = clampBone(b[3]);
    }
    mesh->set_boneWeights(bw);
    ArrayW<UnityEngine::Matrix4x4> bp(bones);
    for (int j = 0; j < bones; j++) {
      const float *e = &binds[j * 16];
      auto &x = bp[j];
      x.m00 = e[0], x.m01 = e[1], x.m02 = e[2], x.m03 = e[3];
      x.m10 = e[4], x.m11 = e[5], x.m12 = e[6], x.m13 = e[7];
      x.m20 = e[8], x.m21 = e[9], x.m22 = e[10], x.m23 = e[11];
      x.m30 = e[12], x.m31 = e[13], x.m32 = e[14], x.m33 = e[15];
    }
    mesh->set_bindposes(bp);
  }
  if (!hasNormals) mesh->RecalculateNormals();
  mesh->RecalculateBounds();
  return mesh;
}

Mesh *unitCube() {
  static const float v[] = {0.5f, -0.5f, -0.5f, 0.5f, -0.5f, 0.5f, 0.5f, 0.5f, -0.5f, 0.5f, 0.5f, 0.5f,
                            -0.5f, -0.5f, -0.5f, -0.5f, -0.5f, 0.5f, -0.5f, 0.5f, -0.5f, -0.5f, 0.5f, 0.5f};
  static const int t[] = {0, 2, 3, 0, 3, 1, 4, 5, 7, 4, 7, 6, 2, 6, 7, 2, 7, 3,
                          0, 1, 5, 0, 5, 4, 0, 4, 6, 0, 6, 2, 1, 3, 7, 1, 7, 5};
  auto mesh = own(Mesh::New_ctor());
  ArrayW<Vector3> verts(8);
  for (int i = 0; i < 8; i++) verts[i] = Vector3(v[i * 3], v[i * 3 + 1], v[i * 3 + 2]);
  mesh->set_vertices(verts);
  ArrayW<int32_t> tris(36);
  for (int i = 0; i < 36; i++) tris[i] = t[i];
  mesh->SetTriangles(tris, 0);
  mesh->RecalculateNormals();
  mesh->RecalculateBounds();
  return mesh;
}

UnityEngine::Texture2D *buildTexture(const QPlat &q, const Value &t) {
  size_t len = 0;
  const uint8_t *p = BlobRange(q, t["png"], len);
  if (!p) return nullptr;
  ArrayW<uint8_t> data(len);
  std::memcpy(data.begin(), p, len);
  return own(BSML::Utilities::LoadTextureRaw(data));
}

Material *buildMaterial(const Value &m, const std::vector<SafePtrUnity<UnityEngine::Texture2D>> &textures,
                        GameMaterials &g) {
  std::string kind = m["kind"].GetString();
  if (kind == "dark" && g.dark) return g.dark.ptr();
  if (kind == "glow" && g.glow) return g.glow.ptr();
  if (kind == "transparent_glow" && g.transparentGlow) return g.transparentGlow.ptr();

  Color c = jsonColor(m["color"]);
  bool hasEmission = m.HasMember("emission") && m["emission"].IsArray();
  std::string shader = m.HasMember("shader") ? m["shader"].GetString() : "";
  int tex = m.HasMember("texture") ? m["texture"].GetInt() : -1;
  bool textured = tex >= 0 && tex < (int)textures.size() && textures[tex];
  bool glowy = hasEmission || shader.find("Glow") != std::string::npos || shader.find("Neon") != std::string::npos;
  bool unlit = shader.starts_with("Unlit/");
  bool flat = CurrentSettings().Get().flatShading;

  Material *mat = nullptr;
  if (glowy && !textured && g.glow) {
    mat = own(Material::New_ctor(g.glow.ptr()));
    if (hasEmission) c = jsonColor(m["emission"], c);
  } else if ((unlit || flat) && textured && g.unlitTexture) {
    mat = own(Material::New_ctor(g.unlitTexture.ptr()));
  } else if (flat && !textured && g.unlitColor) {
    mat = own(Material::New_ctor(g.unlitColor.ptr()));
  } else if (g.lit) {
    bool darkIsLit = g.dark && g.dark->get_shader() && g.dark->get_shader().ptr() == g.lit.ptr();
    mat = own(newLitMaterial(darkIsLit ? g.dark.ptr() : nullptr, g.lit.ptr(), textured));
  } else if (g.dark) {
    mat = own(Material::New_ctor(g.dark.ptr()));
  }
  if (!mat) return nullptr;
  mat->SetColor("_Color", c);
  if (!(glowy && !textured) && !((unlit || flat) && textured)) spawned->bounce.emplace_back(mat, c);
  for (auto prop : {"_BaseColor", "_TintColor", "_MainColor"}) {
    if (mat->HasProperty(prop)) mat->SetColor(prop, c);
  }
  if (textured) {
    for (auto prop : {"_DiffuseTexture", "_MainTex", "_BaseMap", "_Tex"}) {
      if (mat->HasProperty(prop)) mat->SetTexture(prop, textures[tex].ptr());
    }
  }
  return mat;
}

Material *lightMaterial(int eventType, bool transparent, Color base) {
  auto &g = *gameMaterials;
  Material *src = transparent && g.transparentGlow ? g.transparentGlow.ptr() : g.glow ? g.glow.ptr() : nullptr;
  if (!src) return nullptr;
  if (eventType < 0) {
    auto m = own(Material::New_ctor(src));
    m->set_color(base);
    return m;
  }
  int key = eventType * 2 + (transparent ? 1 : 0);
  auto it = spawned->lightMaterials.find(key);
  if (it != spawned->lightMaterials.end() && it->second) return it->second.ptr();
  auto m = own(Material::New_ctor(src));
  m->set_color(base);
  spawned->lightMaterials.erase(key);
  spawned->lightMaterials.emplace(key, SafePtrUnity<Material>(m));
  return m;
}

void addTubeBox(GameObject *go, const Value &tube, Material *mat, Mesh *cube) {
  if (!cube || !mat) return;
  float width = tube["width"].GetFloat(), length = tube["length"].GetFloat(), center = tube["center"].GetFloat();
  auto box = GameObject::New_ctor("TubeBox");
  box->set_layer(kPlatformLayer);
  auto t = box->get_transform();
  t->SetParent(go->get_transform(), false);
  t->set_localPosition(Vector3(0, (0.5f - center) * length, 0));
  t->set_localScale(Vector3(width * 2, length, width * 2));
  box->AddComponent<UnityEngine::MeshFilter *>()->set_sharedMesh(cube);
  box->AddComponent<UnityEngine::MeshRenderer *>()->set_sharedMaterial(mat);
}

struct Assets {
  std::vector<SafePtrUnity<UnityEngine::Texture2D>> textures;
  std::vector<SafePtrUnity<Material>> materials;
  std::vector<SafePtrUnity<Mesh>> meshes;
  SafePtrUnity<Mesh> cube;
};

Assets buildAssets(const QPlat &q, const BuildPlan &plan, GameMaterials &g) {
  auto &doc = q.doc;
  Assets a;
  if (doc.HasMember("textures")) {
    for (auto &t : doc["textures"].GetArray()) a.textures.emplace_back(buildTexture(q, t));
  }
  if (doc.HasMember("materials")) {
    for (auto &m : doc["materials"].GetArray()) a.materials.emplace_back(buildMaterial(m, a.textures, g));
  }
  auto &meshes = doc["meshes"];
  a.meshes.resize(meshes.Size());
  auto &objs = doc["objects"];
  for (rapidjson::SizeType i = 0; i < objs.Size(); i++) {
    int mi = MeshIndex(objs[i]);
    if (plan.skip[i] || mi < 0 || mi >= (int)meshes.Size() || a.meshes[mi]) continue;
    a.meshes[mi] = buildMesh(q, meshes[mi]);
  }
  for (auto &o : objs.GetArray()) {
    if (!o.HasMember("particles") || !o["particles"].HasMember("render")) continue;
    auto &r = o["particles"]["render"];
    int mi = r.HasMember("mesh") && r["mesh"].IsInt() ? r["mesh"].GetInt() : -1;
    if (mi >= 0 && mi < (int)meshes.Size() && !a.meshes[mi]) a.meshes[mi] = buildMesh(q, meshes[mi]);
  }
  return a;
}

UnityEngine::Renderer *addRenderer(GameObject *go, const Value &o, Mesh *mesh, Assets &a, GameMaterials &g) {
  UnityEngine::Renderer *renderer;
  if (o.HasMember("skin")) {
    auto skinned = go->AddComponent<UnityEngine::SkinnedMeshRenderer *>();
    skinned->set_sharedMesh(mesh);
    renderer = skinned;
  } else {
    go->AddComponent<UnityEngine::MeshFilter *>()->set_sharedMesh(mesh);
    renderer = go->AddComponent<UnityEngine::MeshRenderer *>();
  }
  if (o.HasMember("tube")) {
    auto &tube = o["tube"];
    int id = tube["lightsID"].GetInt();
    int eventType = (id >= 1 && id <= kEventTypes) ? id - 1 : -1;
    renderer->set_sharedMaterial(lightMaterial(eventType, false, jsonColor(tube["color"])));
  } else if (o.HasMember("materials")) {
    auto &mats = o["materials"];
    ArrayW<Material *> arr(mats.Size());
    for (rapidjson::SizeType k = 0; k < mats.Size(); k++) {
      int mi = mats[k].GetInt();
      bool valid = mi >= 0 && mi < (int)a.materials.size() && a.materials[mi];
      arr[k] = valid ? a.materials[mi].ptr() : g.dark ? g.dark.ptr() : nullptr;
    }
    renderer->set_sharedMaterials(arr);
  }
  if (o.HasMember("rendererEnabled") && !o["rendererEnabled"].GetBool()) renderer->set_enabled(false);
  return renderer;
}

void bindSkins(const Value &objs, std::vector<SafePtrUnity<GameObject>> &gos) {
  for (rapidjson::SizeType i = 0; i < objs.Size(); i++) {
    if (!objs[i].HasMember("skin") || !gos[i]) continue;
    auto skinned = gos[i]->GetComponent<UnityEngine::SkinnedMeshRenderer *>();
    if (!skinned) continue;
    auto &skin = objs[i]["skin"];
    auto self = gos[i]->get_transform().ptr();
    auto at = [&](int b) { return b >= 0 && b < (int)gos.size() && gos[b] ? gos[b]->get_transform().ptr() : self; };
    auto &bones = skin["bones"];
    ArrayW<Transform *> arr(bones.Size());
    for (rapidjson::SizeType k = 0; k < bones.Size(); k++) arr[k] = at(bones[k].GetInt());
    skinned->set_bones(arr);
    if (skin["root"].GetInt() >= 0) skinned->set_rootBone(at(skin["root"].GetInt()));
  }
}

void spawnParticles(const Value &p, int index, GameObject *go, Assets &a, GameMaterials &g) {
  const QualityTier &tier = Tier(CurrentSettings().Get());
  ParticleBudget budget{tier.particles, tier.particleCap, tier.particleFade};
  int tex = p.HasMember("texture") && p["texture"].IsInt() ? p["texture"].GetInt() : -1;
  auto texture = tex >= 0 && tex < (int)a.textures.size() && a.textures[tex] ? a.textures[tex].ptr() : nullptr;
  auto &r = p["render"];
  int mi = r.HasMember("mesh") && r["mesh"].IsInt() ? r["mesh"].GetInt() : -1;
  auto mesh = mi >= 0 && mi < (int)a.meshes.size() && a.meshes[mi] ? a.meshes[mi].ptr() : nullptr;
  auto fallback = g.transparentGlow ? g.transparentGlow.ptr() : nullptr;
  spawned->emitterOf[index] = SpawnParticles(go, p, texture, mesh, fallback, budget);
}

std::vector<SafePtrUnity<GameObject>> buildObjects(const QPlat &q, const BuildPlan &plan, Assets &a,
                                                   GameMaterials &g, Transform *root, bool reflection) {
  auto &objs = q.doc["objects"];
  std::vector<SafePtrUnity<GameObject>> gos(objs.Size());
  for (rapidjson::SizeType i = 0; i < objs.Size(); i++) {
    auto &o = objs[i];
    auto go = GameObject::New_ctor(o["name"].GetString());
    gos[i] = go;
    go->set_layer(kPlatformLayer);

    int parent = o["parent"].GetInt();
    bool hasParent = parent >= 0 && parent < (int)i && gos[parent];
    auto t = go->get_transform();
    t->SetParent(hasParent ? gos[parent]->get_transform().ptr() : root, false);
    if (o.HasMember("pos")) {
      auto &r = o["rot"];
      t->set_localPosition(jsonVector(o["pos"]));
      t->set_localRotation(UnityEngine::Quaternion(r[0].GetFloat(), r[1].GetFloat(), r[2].GetFloat(), r[3].GetFloat()));
      t->set_localScale(jsonVector(o["scale"]));
    }

    int mi = MeshIndex(o);
    bool hasMesh = !plan.skip[i] && mi >= 0 && mi < (int)a.meshes.size() && a.meshes[mi];
    if (hasMesh) {
      addRenderer(go, o, a.meshes[mi].ptr(), a, g);
    } else if (o.HasMember("tube")) {
      auto &tube = o["tube"];
      int id = tube["lightsID"].GetInt();
      int eventType = (id >= 1 && id <= kEventTypes) ? id - 1 : -1;
      if (!a.cube) a.cube = unitCube();
      addTubeBox(go, tube, lightMaterial(eventType, true, jsonColor(tube["color"])), a.cube.ptr());
    }
    if (!reflection && o.HasMember("particles") && o["particles"].HasMember("render")) {
      spawnParticles(o["particles"], (int)i, go, a, g);
    }

    bool isTemplate = o.HasMember("template") && o["template"].GetBool();
    go->SetActive(o["active"].GetBool() && !isTemplate);
  }
  bindSkins(objs, gos);
  return gos;
}

void buildRings(const QPlat &q, const BuildPlan &plan, std::vector<SafePtrUnity<GameObject>> &gos) {
  auto &objs = q.doc["objects"];
  for (rapidjson::SizeType i = 0; i < objs.Size(); i++) {
    auto &o = objs[i];
    if (!o.HasMember("rings") || !gos[i]) continue;
    auto &r = o["rings"];
    int prefab = r.HasMember("prefab") ? r["prefab"].GetInt() : -1;
    if (prefab < 0 || prefab >= (int)gos.size() || !gos[prefab]) continue;

    auto templ = gos[prefab].ptr();
    templ->SetActive(false);
    RingSet set;
    set.eventType = r["rotation"].GetBool() ? r["rotationEvent"].GetInt() : -1;
    set.step = r["rotationStep"].GetFloat();
    set.flexy = std::max(0.05f, r["flexy"].GetFloat());
    float startAngle = r["startAngle"].GetFloat(), startStep = r["startStep"].GetFloat();
    float posStep = r["step"].GetFloat();
    set.target = startAngle;

    for (int k = 0; k < plan.ringCount[i]; k++) {
      auto ring = UnityEngine::Object::Instantiate(templ, gos[i]->get_transform().ptr(), false);
      auto rt = ring->get_transform();
      float angle = startAngle + k * startStep;
      rt->set_localPosition(Vector3(0, 0, k * posStep));
      rt->set_localEulerAngles(Vector3(0, 0, angle));
      ring->SetActive(true);
      set.rings.emplace_back(rt.ptr());
      set.angle.push_back(angle);
    }
    spawned->rings.push_back(std::move(set));
  }
}

int lightType(UnityEngine::Renderer *renderer) {
  auto shared = renderer->get_sharedMaterial();
  if (!shared) return -1;
  for (auto &[key, mat] : spawned->lightMaterials) {
    if (mat && mat.ptr() == shared.ptr()) return key / 2;
  }
  return -1;
}

void registerLightRenderers(GameObject *root) {
  for (auto renderer : root->GetComponentsInChildren<UnityEngine::MeshRenderer *>(true)) {
    if (!renderer) continue;
    int type = lightType(renderer);
    if (type >= 0) spawned->lightRenderers[type].emplace_back(renderer);
  }
}

struct Quat {
  float x, y, z, w;
};

Vector3 cross(Vector3 a, Vector3 b) { return Vector3(a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x); }
float dot(Vector3 a, Vector3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

Quat fromUp(Vector3 n) {
  Vector3 up(0, 1, 0);
  float d = dot(up, n);
  if (d < -0.9999f) return {1, 0, 0, 0};
  Vector3 c = cross(up, n);
  Quat q{c.x, c.y, c.z, 1 + d};
  float l = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
  return {q.x / l, q.y / l, q.z / l, q.w / l};
}

Vector3 rotate(Quat q, Vector3 v) {
  Vector3 u(q.x, q.y, q.z);
  Vector3 t = cross(u, v);
  t = Vector3(t.x * 2, t.y * 2, t.z * 2);
  Vector3 ut = cross(u, t);
  return Vector3(v.x + q.w * t.x + ut.x, v.y + q.w * t.y + ut.y, v.z + q.w * t.z + ut.z);
}

constexpr float kReflectivity = 0.45f;

int reflectionMode(const BuildPlan &plan) {
  const Settings &cfg = CurrentSettings().Get();
  const QualityTier &tier = Tier(cfg);
  if (tier.reflections >= 2 && plan.trianglesAfter * 2 > tier.triangles * 3 / 2) return 1;
  return tier.reflections;
}

void buildReflection(const QPlat &q, const BuildPlan &plan, Assets &a, GameMaterials &g,
                     std::vector<SafePtrUnity<GameObject>> &gos, Transform *root) {
  int mode = reflectionMode(plan);
  auto &objs = q.doc["objects"];
  int best = -1;
  float bestArea = 0;
  Vector3 center, extents;
  std::vector<UnityEngine::MeshRenderer *> mirrors;
  for (rapidjson::SizeType i = 0; i < objs.Size(); i++) {
    if (!objs[i].HasMember("mirror") || !gos[i]) continue;
    auto r = gos[i]->GetComponent<UnityEngine::MeshRenderer *>();
    if (!r) continue;
    mirrors.push_back(r);
    auto b = r->get_bounds();
    Vector3 e = b.get_extents();
    float area = e.x * e.z + e.x * e.y + e.y * e.z;
    if (area > bestArea) {
      best = (int)i;
      bestArea = area;
      center = b.get_center();
      extents = e;
    }
  }
  if (best < 0 || mode <= 0) return;

  Vector3 n = gos[best]->get_transform()->get_up();
  float nl = std::sqrt(dot(n, n));
  n = nl > 1e-5f ? Vector3(n.x / nl, n.y / nl, n.z / nl) : Vector3(0, 1, 0);
  float lift = std::abs(n.x) * extents.x + std::abs(n.y) * extents.y + std::abs(n.z) * extents.z;
  Vector3 p(center.x + n.x * lift, center.y + n.y * lift, center.z + n.z * lift);
  Color tint = jsonColor(objs[best]["mirror"]["tint"]);
  spawned->reflection = Color(tint.r * kReflectivity, tint.g * kReflectivity, tint.b * kReflectivity, 1);
  for (auto r : mirrors) r->set_enabled(false);

  Quat rot = fromUp(n), inv{-rot.x, -rot.y, -rot.z, rot.w};
  auto outer = GameObject::New_ctor("VoidReflection");
  auto ot = outer->get_transform();
  ot->SetParent(root, false);
  ot->set_localPosition(p);
  ot->set_localRotation(UnityEngine::Quaternion(rot.x, rot.y, rot.z, rot.w));
  ot->set_localScale(Vector3(1, -1, 1));
  auto inner = GameObject::New_ctor("VoidReflected");
  auto it = inner->get_transform();
  it->SetParent(ot, false);
  it->set_localRotation(UnityEngine::Quaternion(inv.x, inv.y, inv.z, inv.w));
  it->set_localPosition(rotate(inv, Vector3(-p.x, -p.y, -p.z)));

  auto copy = buildObjects(q, plan, a, g, it.ptr(), true);
  buildRings(q, plan, copy);
  for (rapidjson::SizeType i = 0; i < objs.Size(); i++) {
    if (!objs[i].HasMember("mirror") || !copy[i]) continue;
    for (auto r : copy[i]->GetComponentsInChildren<UnityEngine::Renderer *>(true)) r->set_enabled(false);
  }

  if (!colorId) colorId = UnityEngine::Shader::PropertyToID("_Color");
  auto block = UnityEngine::MaterialPropertyBlock::New_ctor();
  bool horizontal = std::abs(n.y) > 0.9f;
  int kept = 0;
  for (auto r : inner->GetComponentsInChildren<UnityEngine::Renderer *>(true)) {
    if (!r || !r->get_enabled()) continue;
    auto b = r->get_bounds();
    Vector3 c = b.get_center(), e = b.get_extents();
    Vector3 rel(c.x - p.x, c.y - p.y, c.z - p.z);
    int type = lightType(r);
    bool glow = type >= 0 || (g.glow && r->get_sharedMaterial() && r->get_sharedMaterial()->get_shader() == g.glow->get_shader());
    bool outside = horizontal && (std::abs(c.x - center.x) > extents.x * 1.2f + e.x ||
                                  std::abs(c.z - center.z) > extents.z * 1.2f + e.z);
    if (dot(rel, n) > -0.02f || outside || (mode == 1 && !glow)) {
      r->set_enabled(false);
      continue;
    }
    kept++;
    if (type >= 0) {
      spawned->reflectedLights[type].emplace_back(r);
      continue;
    }
    auto shared = r->get_sharedMaterial();
    Color base = shared && shared->HasProperty(colorId) ? shared->get_color() : Color(1, 1, 1, 1);
    auto k = spawned->reflection;
    block->SetColor(colorId, Color(base.r * k.r, base.g * k.g, base.b * k.b, base.a));
    r->SetPropertyBlock(block);
  }
  spawned->builds.push_back(std::move(copy));
  PaperLogger.info("reflection: {} from {}, {} renderers", mode == 1 ? "lights" : "full", objs[best]["name"].GetString(),
                   kept);
}

void loadEvents(const QPlat &q) {
  if (!q.doc.HasMember("events") || !q.doc["events"].IsArray()) return;
  for (auto &ev : q.doc["events"].GetArray()) {
    SongEvent e{ev["type"].GetInt(), ev["value"].GetInt(), ev.HasMember("any") && ev["any"].GetBool(), {}};
    for (auto &c : ev["calls"].GetArray()) {
      int arg = 0;
      if (c.HasMember("arg")) {
        if (c["arg"].IsBool()) arg = c["arg"].GetBool() ? 1 : 0;
        else if (c["arg"].IsNumber()) arg = (int)c["arg"].GetFloat();
      }
      e.calls.push_back({c["object"].GetInt(), c["method"].GetString(), arg});
    }
    spawned->events.push_back(std::move(e));
  }
}

void build(const QPlat &q, UnityEngine::SceneManagement::Scene scene) {
  auto &g = materialsFromGame();
  spawned.emplace();
  BuildPlan plan = PlanBuild(q.doc, CurrentSettings().Get().maxPlatformTriangles);
  if (plan.trianglesAfter < plan.trianglesBefore) {
    PaperLogger.info("platform {}: {} triangles over the limit, trimmed to {}", q.file, plan.trianglesBefore,
                     plan.trianglesAfter);
  }

  Assets assets = buildAssets(q, plan, g);
  auto root = GameObject::New_ctor("VoidPlatform");
  UnityEngine::SceneManagement::SceneManager::MoveGameObjectToScene(root, scene);
  spawned->root.emplace(root);

  spawned->emitterOf.assign(q.doc["objects"].Size(), -1);
  auto gos = buildObjects(q, plan, assets, g, root->get_transform().ptr(), false);
  buildRings(q, plan, gos);
  registerLightRenderers(root);
  spawned->builds.push_back(gos);
  buildReflection(q, plan, assets, g, gos, root->get_transform().ptr());
  loadEvents(q);
  int tracks = SpawnAnimations(q, spawned->builds, Tier(CurrentSettings().Get()).animationTracks);
  if (tracks > 0) PaperLogger.info("animations: {} tracks", tracks);
  int emitters = (int)std::count_if(spawned->emitterOf.begin(), spawned->emitterOf.end(), [](int e) { return e >= 0; });
  PaperLogger.info("platform {} spawned: {} objects, {} triangles, {} ring sets, {} particle systems, {} song events, quality {}",
                   q.file, gos.size(), plan.trianglesAfter, spawned->rings.size(), emitters, spawned->events.size(),
                   Tier(CurrentSettings().Get()).name);
}

}

std::vector<std::string> ListPlatforms() {
  std::vector<std::string> out;
  if (DIR *dir = opendir(kPlatformDir)) {
    while (auto e = readdir(dir)) {
      std::string n = e->d_name;
      if (n.size() > 6 && n.ends_with(".qplat")) out.push_back(n.substr(0, n.size() - 6));
    }
    closedir(dir);
  }
  std::sort(out.begin(), out.end());
  return out;
}

void SpawnPlatform(UnityEngine::SceneManagement::Scene scene) {
  if (PlatformActive()) return;
  ringEffectsSeen = false;
  for (auto &l : lights) l = {};
  std::fill(std::begin(applied), std::end(applied), false);
  destroySpawned();
  const Settings &cfg = CurrentSettings().Get();
  if (!cfg.enabled || !cfg.hideEnvironment || cfg.platform.empty()) return;

  if (!loaded || loaded->file != cfg.platform) {
    loaded.reset();
    QPlat q;
    std::string error;
    if (!ReadQPlat(std::string(kPlatformDir) + cfg.platform + ".qplat", q, error)) {
      PaperLogger.warn("platform {}: {}", cfg.platform, error);
      return;
    }
    q.file = cfg.platform;
    loaded.emplace(std::move(q));
  }
  try {
    build(*loaded, scene);
  } catch (const std::exception &e) {
    PaperLogger.error("platform {}: build failed: {}", cfg.platform, e.what());
    destroySpawned();
  }
}

bool PlatformActive() { return spawned && spawned->root; }

KeepParts PlatformKeeps() {
  KeepParts keep;
  if (!PlatformActive() || !loaded || !loaded->doc.HasMember("hide")) return keep;
  auto &hide = loaded->doc["hide"];
  auto flag = [&](const char *name) { return hide.HasMember(name) && hide[name].IsBool() && hide[name].GetBool(); };
  keep.floor = !flag("hideDefaultPlatform");
  keep.highway = !flag("hideHighway");
  return keep;
}

void OnLightEvent(int eventType, int value, float brightness, Color normal, Color highlight) {
  if (eventType < 0 || eventType >= kEventTypes) return;
  if (!(brightness > 0)) brightness = 1;
  auto scale = [brightness](Color c) { return Color(c.r * brightness, c.g * brightness, c.b * brightness, c.a); };
  auto &l = lights[eventType];
  float now = UnityEngine::Time::get_time();
  Color current = l.At(now);
  Color off(normal.r, normal.g, normal.b, 0);
  l.seen = true;
  l.start = now;
  switch (value) {
    case 0:
      l.from = l.to = Color(0, 0, 0, 0);
      l.duration = 0;
      break;
    case 2: case 6: case 10:
      l.from = scale(highlight);
      l.to = scale(normal);
      l.duration = 0.6f;
      break;
    case 3: case 7: case 11:
      l.from = scale(highlight);
      l.to = off;
      l.duration = 1.5f;
      break;
    case 4: case 8: case 12:
      l.from = current;
      l.to = scale(normal);
      l.duration = 0.2f;
      break;
    default:
      l.from = l.to = scale(normal);
      l.duration = 0;
      break;
  }
}

void OnSongEvent(int eventType, int value) {
  if (!PlatformActive()) return;
  for (auto &ev : spawned->events) {
    if (ev.type != eventType || (!ev.any && ev.value != value)) continue;
    for (auto &c : ev.calls) {
      if (c.method == "SetActive") {
        for (auto &build : spawned->builds) {
          if (c.object >= 0 && c.object < (int)build.size() && build[c.object]) build[c.object]->SetActive(c.arg != 0);
        }
      } else if (c.method == "set_enabled") {
        auto &build = spawned->builds.front();
        if (c.object < 0 || c.object >= (int)build.size() || !build[c.object]) continue;
        if (auto r = build[c.object]->GetComponent<UnityEngine::Renderer *>()) r->set_enabled(c.arg != 0);
      } else if (c.object >= 0 && c.object < (int)spawned->emitterOf.size()) {
        ParticleCall(spawned->emitterOf[c.object], c.method, c.arg);
      }
    }
  }
}

void OnRingSpawnerEvent(int eventType) {
  if (!PlatformActive() || ringEffectsSeen) return;
  float now = UnityEngine::Time::get_time();
  for (auto &set : spawned->rings) {
    if (set.eventType != eventType) continue;
    float dir = (rng() & 1) ? 1.0f : -1.0f;
    set.Push(now, set.target + dir * 90.0f, dir);
  }
}

void OnRingEffect(float angle, float step) {
  ringEffectsSeen = true;
  int frame = UnityEngine::Time::get_frameCount();
  if (!PlatformActive() || frame == lastRingEffectFrame) return;
  lastRingEffectFrame = frame;
  float now = UnityEngine::Time::get_time();
  for (auto &set : spawned->rings) {
    if (set.eventType < 0) continue;
    set.Push(now, angle, step < 0 ? -1.0f : 1.0f);
  }
}

void updateBounce(float now, float brightness) {
  const Settings &cfg = CurrentSettings().Get();
  float b = Tier(cfg).bounce ? cfg.lightBounce : 0.0f;
  if (b <= 0 || spawned->bounce.empty()) return;
  float r = 0, gr = 0, bl = 0;
  int n = 0;
  for (int type = 0; type < kEventTypes; type++) {
    if (!lights[type].seen) continue;
    Color c = lights[type].At(now);
    r += c.r * c.a;
    gr += c.g * c.a;
    bl += c.b * c.a;
    n++;
  }
  float k = n ? brightness / n : 0.0f;
  Color amb(r * k, gr * k, bl * k, 1);
  Color &last = spawned->ambient;
  if (std::abs(amb.r - last.r) < 0.01f && std::abs(amb.g - last.g) < 0.01f && std::abs(amb.b - last.b) < 0.01f) return;
  last = amb;
  float base = 1 - 0.5f * b, gain = 2 * b;
  auto lift = [&](float v) { return std::min(1.5f, base + gain * v); };
  for (auto &[mat, c] : spawned->bounce) {
    if (mat) mat->SetColor(colorId, Color(c.r * lift(amb.r), c.g * lift(amb.g), c.b * lift(amb.b), c.a));
  }
}

void UpdatePlatform() {
  if (!PlatformActive()) return;
  float now = UnityEngine::Time::get_time();
  if (!colorId) colorId = UnityEngine::Shader::PropertyToID("_Color");
  if (!lightBlock || !*lightBlock) lightBlock.emplace(UnityEngine::MaterialPropertyBlock::New_ctor());
  if (!reflectedBlock || !*reflectedBlock) reflectedBlock.emplace(UnityEngine::MaterialPropertyBlock::New_ctor());
  auto block = lightBlock->ptr();
  auto mirrored = reflectedBlock->ptr();
  const Color k = spawned->reflection;
  const float brightness = CurrentSettings().Get().platformLights;
  for (int type = 0; type < kEventTypes; type++) {
    if (!lights[type].seen) continue;
    Color c = lights[type].At(now);
    c = Color(std::min(1.0f, c.r * brightness), std::min(1.0f, c.g * brightness), std::min(1.0f, c.b * brightness),
              std::min(1.0f, c.a));
    if (applied[type] && c.r == appliedColor[type].r && c.g == appliedColor[type].g &&
        c.b == appliedColor[type].b && c.a == appliedColor[type].a) {
      continue;
    }
    applied[type] = true;
    appliedColor[type] = c;
    for (auto &[key, mat] : spawned->lightMaterials) {
      if (key / 2 == type && mat) mat->SetColor(colorId, c);
    }
    block->SetColor(colorId, c);
    for (auto &r : spawned->lightRenderers[type]) {
      if (r) r->SetPropertyBlock(block);
    }
    if (spawned->reflectedLights[type].empty()) continue;
    mirrored->SetColor(colorId, Color(c.r * k.r, c.g * k.g, c.b * k.b, c.a));
    for (auto &r : spawned->reflectedLights[type]) {
      if (r) r->SetPropertyBlock(mirrored);
    }
  }
  float dt = UnityEngine::Time::get_deltaTime();
  for (auto &set : spawned->rings) {
    if (set.eventType < 0) continue;
    float ease = std::min(1.0f, dt * set.flexy * 2.0f);
    for (size_t k = 0; k < set.rings.size(); k++) {
      const RingEvent *ev = set.For(now, k);
      if (!set.rings[k] || !ev) continue;
      float want = ev->target + ev->dir * k * set.step;
      if (std::abs(want - set.angle[k]) < 0.01f) continue;
      set.angle[k] += (want - set.angle[k]) * ease;
      set.rings[k]->set_localEulerAngles(Vector3(0, 0, set.angle[k]));
    }
  }
  updateBounce(now, brightness);
  UpdateAnimations(dt);
  UpdateParticles(dt);
}

}
