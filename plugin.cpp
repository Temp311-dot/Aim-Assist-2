#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>
#include <cmath>
#include <algorithm>

namespace AimAssist {
    // Configurações do Aim Assist
    constexpr float MAX_DISTANCE = 3500.0f;   // Alcance máximo (~50 metros no jogo)
    constexpr float MAX_ANGLE_DEG = 12.0f;    // Cone de detecção ao redor da mira (graus)
    constexpr float SMOOTH_SPEED = 8.0f;      // Velocidade do "puxão" da mira

    // Verifica se o jogador está mirando com arco/besta ou carregando magia
    bool IsPlayerAiming(RE::PlayerCharacter* player) {
        if (!player) return false;

        // 1. Checa se está puxando a corda do arco ou mirando com besta
        auto attackState = player->AsActorState()->GetAttackState();
        if (attackState == RE::ATTACK_STATE_ENUM::kBowDraw ||
            attackState == RE::ATTACK_STATE_ENUM::kBowAttached ||
            attackState == RE::ATTACK_STATE_ENUM::kBowDrawn) {
            return true;
        }

        // 2. Checa se está carregando uma magia em qualquer mão
        for (int i = 0; i < 2; ++i) {
            auto caster = player->GetMagicCaster(static_cast<RE::MagicSystem::CastingSource>(i));
            if (caster && caster->state == RE::MagicCaster::State::kCharging) {
                return true;
            }
        }

        return false;
    }

    // Calcula a diferença angular mínima entre dois ângulos em radianos
    float NormalizeAngle(float angle) {
        while (angle > RE::NI_PI) angle -= RE::NI_TWO_PI;
        while (angle < -RE::NI_PI) angle += RE::NI_TWO_PI;
        return angle;
    }

    void UpdateAimAssist(RE::PlayerCharacter* player, float delta) {
        if (!IsPlayerAiming(player)) return;

        auto camera = RE::PlayerCamera::GetSingleton();
        if (!camera || !camera->cameraRoot) return;

        RE::NiPoint3 camPos = camera->cameraRoot->world.translate;
        float currentYaw = player->data.angle.z;
        float currentPitch = player->data.angle.x;

        RE::Actor* bestTarget = nullptr;
        float bestAngleDiff = MAX_ANGLE_DEG * (RE::NI_PI / 180.0f);

        // Varre todos os atores carregados na célula atual
        auto processLists = RE::ProcessLists::GetSingleton();
        if (!processLists) return;

        for (auto& handle : processLists->highActorHandles) {
            auto actor = handle.get().get();
            if (!actor || actor == player || actor->IsDead() || actor->IsDisabled()) continue;
            if (!actor->IsHostileToActor(player)) continue;

            // Mira na altura aproximada do peito/ombros do inimigo
            RE::NiPoint3 targetPos = actor->GetPosition();
            targetPos.z += actor->GetHeight() * 0.75f;

            RE::NiPoint3 dir = targetPos - camPos;
            float dist = dir.Length();
            if (dist > MAX_DISTANCE || dist < 50.0f) continue;

            // Converte vetor direção para ângulos Yaw (Z) e Pitch (X) do Skyrim
            float targetYaw = std::atan2(dir.x, dir.y);
            float horizontalDist = std::sqrt(dir.x * dir.x + dir.y * dir.y);
            float targetPitch = -std::atan2(dir.z, horizontalDist);

            float diffYaw = std::abs(NormalizeAngle(targetYaw - currentYaw));
            float diffPitch = std::abs(NormalizeAngle(targetPitch - currentPitch));
            float totalDiff = std::sqrt(diffYaw * diffYaw + diffPitch * diffPitch);

            if (totalDiff < bestAngleDiff) {
                bestAngleDiff = totalDiff;
                bestTarget = actor;
            }
        }

        // Aplica o soft-lock suave no melhor alvo encontrado
        if (bestTarget) {
            RE::NiPoint3 targetPos = bestTarget->GetPosition();
            targetPos.z += bestTarget->GetHeight() * 0.75f;
            RE::NiPoint3 dir = targetPos - camPos;

            float targetYaw = std::atan2(dir.x, dir.y);
            float horizontalDist = std::sqrt(dir.x * dir.x + dir.y * dir.y);
            float targetPitch = -std::atan2(dir.z, horizontalDist);

            float step = std::min(1.0f, SMOOTH_SPEED * delta);
            player->SetRotationZ(currentYaw + NormalizeAngle(targetYaw - currentYaw) * step);
            player->SetRotationX(currentPitch + NormalizeAngle(targetPitch - currentPitch) * step);
        }
    }

    // Hook na função Update do PlayerCharacter
    struct PlayerUpdateHook {
        static void thunk(RE::PlayerCharacter* a_this, float a_delta) {
            func(a_this, a_delta);
            UpdateAimAssist(a_this, a_delta);
        }
        static inline REL::Relocation<decltype(thunk)> func;
    };

    void Install() {
        REL::Relocation<std::uintptr_t> playerVtbl{ RE::VTABLE_PlayerCharacter[0] };
        PlayerUpdateHook::func = playerVtbl.write_vfunc(0xAD, PlayerUpdateHook::thunk);
    }
}

SKSEPluginLoad(const SKSE::LoadInterface* a_skse) {
    SKSE::Init(a_skse);
    AimAssist::Install();
    return true;
}
