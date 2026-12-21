#pragma once

#include <vector>

#include "UnityEngine/GameObject.hpp"
#include "beatsaber-hook/shared/utils/typedefs-wrappers.hpp"
#include "qplat.hpp"

namespace voidenv {

using Build = std::vector<SafePtrUnity<UnityEngine::GameObject>>;

int SpawnAnimations(const QPlat &q, const std::vector<Build> &builds, int trackBudget);
void UpdateAnimations(float dt);
void ClearAnimations();

}
