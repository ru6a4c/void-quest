#include "hooks.hpp"

#include "GlobalNamespace/AudioTimeSyncController.hpp"
#include "GlobalNamespace/BasicBeatmapEventData.hpp"
#include "GlobalNamespace/BeatmapCallbacksController.hpp"
#include "GlobalNamespace/BloomPrePassRendererSO.hpp"
#include "GlobalNamespace/ColorManager.hpp"
#include "GlobalNamespace/ColorType.hpp"
#include "GlobalNamespace/LightSwitchEventEffect.hpp"
#include "GlobalNamespace/MainCameraCullingMask.hpp"
#include "GlobalNamespace/SceneType.hpp"
#include "GlobalNamespace/SettingsApplicatorSO.hpp"
#include "BeatSaber/Settings/Settings.hpp"
#include "GlobalNamespace/ToneMapping.hpp"
#include "GlobalNamespace/TrackLaneRingsRotationEffect.hpp"
#include "UnityEngine/SceneManagement/LoadSceneMode.hpp"
#include "UnityEngine/SceneManagement/SceneManager.hpp"
#include "environment.hpp"
#include "events.hpp"
#include "main.hpp"
#include "platforms.hpp"
#include "pulse.hpp"
#include "settings.hpp"

MAKE_HOOK_MATCH(SceneManager_Internal_SceneLoaded,
                &UnityEngine::SceneManagement::SceneManager::Internal_SceneLoaded, void,
                UnityEngine::SceneManagement::Scene scene, UnityEngine::SceneManagement::LoadSceneMode mode) {
  SceneManager_Internal_SceneLoaded(scene, mode);
  voidenv::OnSceneLoaded(scene);
}

MAKE_HOOK_MATCH(SettingsApplicatorSO_ApplyGraphicSettings, &GlobalNamespace::SettingsApplicatorSO::ApplyGraphicSettings, void,
                GlobalNamespace::SettingsApplicatorSO *self, ByRef<BeatSaber::Settings::Settings> settings,
                GlobalNamespace::SceneType sceneType) {
  const voidenv::Settings &cfg = voidenv::CurrentSettings().Get();
  if (sceneType != GlobalNamespace::SceneType::Game || !cfg.enabled || (!cfg.gameBloom && cfg.antiAliasing == 0)) {
    SettingsApplicatorSO_ApplyGraphicSettings(self, settings, sceneType);
    return;
  }
  BeatSaber::Settings::Settings copy = settings.heldRef;
  if (cfg.gameBloom) {
    copy.quality.mainEffect = BeatSaber::Settings::QualitySettings_MainEffectOption::Game;
    copy.quality.bloom = BeatSaber::Settings::QualitySettings_BloomQuality::Game;
  }
  if (cfg.antiAliasing > 0) copy.quality.antiAliasingLevel = voidenv::kAntiAliasLevels[cfg.antiAliasing];
  PaperLogger.info("song graphics: bloom={} antiAliasing={}x", cfg.gameBloom, copy.quality.antiAliasingLevel);
  SettingsApplicatorSO_ApplyGraphicSettings(self, ByRef<BeatSaber::Settings::Settings>(copy), sceneType);
}

MAKE_HOOK_MATCH(MainCameraCullingMask_Start, &GlobalNamespace::MainCameraCullingMask::Start, void,
                GlobalNamespace::MainCameraCullingMask *self) {
  MainCameraCullingMask_Start(self);
  if (self->_camera) voidenv::OnGameplayCamera(self->_camera.ptr());
}

MAKE_HOOK_MATCH(BloomPrePassRendererSO_SetDataToShaders, &GlobalNamespace::BloomPrePassRendererSO::SetDataToShaders,
                void, float_t stereoCameraEyeOffset, UnityEngine::Vector2 textureToScreenRatio,
                UnityEngine::Texture *bloomFogTexture, GlobalNamespace::ToneMapping toneMapping) {
  BloomPrePassRendererSO_SetDataToShaders(stereoCameraEyeOffset, textureToScreenRatio,
                                          voidenv::LightTexture(bloomFogTexture), toneMapping);
}

MAKE_HOOK_MATCH(BeatmapCallbacksController_ManualUpdate, &GlobalNamespace::BeatmapCallbacksController::ManualUpdate,
                void, GlobalNamespace::BeatmapCallbacksController *self, float_t songTime) {
  BeatmapCallbacksController_ManualUpdate(self, songTime);
  voidenv::OnCallbacksUpdate(self, songTime);
}

MAKE_HOOK_MATCH(ColorManager_ColorForType, static_cast<UnityEngine::Color (GlobalNamespace::ColorManager::*)(
                                               GlobalNamespace::ColorType)>(&GlobalNamespace::ColorManager::ColorForType),
                UnityEngine::Color, GlobalNamespace::ColorManager *self, GlobalNamespace::ColorType type) {
  voidenv::CaptureColorScheme(self->_colorScheme);
  return ColorManager_ColorForType(self, type);
}

MAKE_HOOK_MATCH(LightSwitchEventEffect_HandleColorChangeBeatmapEvent,
                &GlobalNamespace::LightSwitchEventEffect::HandleColorChangeBeatmapEvent, void,
                GlobalNamespace::LightSwitchEventEffect *self, GlobalNamespace::BasicBeatmapEventData *data) {
  LightSwitchEventEffect_HandleColorChangeBeatmapEvent(self, data);
  if (!data) return;
  bool boost = self->_usingBoostColors;
  voidenv::CaptureEffectColors(data->value, boost, self->GetNormalColor(data->value, boost),
                               self->GetHighlightColor(data->value, boost));
}

MAKE_HOOK_MATCH(TrackLaneRingsRotationEffect_AddRingRotationEffect,
                &GlobalNamespace::TrackLaneRingsRotationEffect::AddRingRotationEffect, void,
                GlobalNamespace::TrackLaneRingsRotationEffect *self, float_t angle, float_t step, int32_t propagationSpeed,
                float_t flexySpeed) {
  TrackLaneRingsRotationEffect_AddRingRotationEffect(self, angle, step, propagationSpeed, flexySpeed);
  voidenv::OnRingEffect(angle, step);
}

MAKE_HOOK_MATCH(AudioTimeSyncController_Update, &GlobalNamespace::AudioTimeSyncController::Update, void,
                GlobalNamespace::AudioTimeSyncController *self) {
  AudioTimeSyncController_Update(self);
  voidenv::UpdatePulse();
  voidenv::UpdatePlatform();
}

namespace voidenv {

void InstallHooks() {
  INSTALL_HOOK(PaperLogger, SceneManager_Internal_SceneLoaded);
  INSTALL_HOOK(PaperLogger, MainCameraCullingMask_Start);
  INSTALL_HOOK(PaperLogger, SettingsApplicatorSO_ApplyGraphicSettings);
  INSTALL_HOOK(PaperLogger, BloomPrePassRendererSO_SetDataToShaders);
  INSTALL_HOOK(PaperLogger, BeatmapCallbacksController_ManualUpdate);
  INSTALL_HOOK(PaperLogger, ColorManager_ColorForType);
  INSTALL_HOOK(PaperLogger, LightSwitchEventEffect_HandleColorChangeBeatmapEvent);
  INSTALL_HOOK(PaperLogger, TrackLaneRingsRotationEffect_AddRingRotationEffect);
  INSTALL_HOOK(PaperLogger, AudioTimeSyncController_Update);
}

}
