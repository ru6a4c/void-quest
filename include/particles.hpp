#pragma once

#include "UnityEngine/GameObject.hpp"
#include "UnityEngine/Material.hpp"
#include "UnityEngine/Mesh.hpp"
#include "UnityEngine/Texture2D.hpp"
#include "qplat.hpp"

namespace voidenv {

struct ParticleBudget {
  float amount = 1;
  int cap = 1000;
  bool fade = true;
};

int SpawnParticles(UnityEngine::GameObject *owner, const rapidjson::Value &p, UnityEngine::Texture2D *texture,
                   UnityEngine::Mesh *mesh, UnityEngine::Material *fallback, const ParticleBudget &budget);
void ParticleCall(int emitter, std::string_view method, int count);
void UpdateParticles(float dt);
void ClearParticles();
int ParticleCount();

}
