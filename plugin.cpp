#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <string>

namespace AimAssist {
    constexpr float MAX_DISTANCE = 3500.0f;   // Alcance máximo (~50 metros no jogo)

    // Configurações (valores padrão, sobrescritos pelo .ini)
    struct Settings {
        float maxAngleDeg = 12.0f;          // Cone de detecção ao redor da mira (graus)
        float smoothSpeed = 8.0f;           // Força do puxão (0 = desligado)
        float targetHeight = 0.75f;         // Reserva: altura do alvo caso o osso não exista
        bool aimAtHead = false;             // false = peito, true = cabeça
        float frictionStrength = 0.5f;      // Slowdown: 0 = desligado, 0.5 = metade da velocidade
        float frictionAngleDeg = 6.0f;      // Raio (graus) ao redor do inimigo onde o slowdown age
        bool dragonUseBodyCenter = true;    // Dragões: mira no centro do corpo
        float dragonHeightOffset = 0.0f;    // Ajuste fino da altura nos dragões (+ sobe, - desce)
    };
    inline Settings g_settings;

    // Estado do frame anterior (usado pelo slowdown)
    inline bool g_hasPrev = false;
    inline float g_prevYaw = 0.0f;
    inline float g_prevPitch = 0.0f;

    // Remove espaços no começo e no fim
    std::string Trim(const std::string& s) {
        const char* ws = " \t\r\n";
        auto start = s.find_first_not_of(ws);
        if (start == std::string::npos) return "";
        auto end = s.find_last_not_of(ws);
        return s.substr(start, end - start + 1);
    }

    // Converte texto em float (aceita "12.0", "12.0f", "12,0")
    bool ParseFloat(std::string text, float& out) {
        text = Trim(text);
        if (!text.empty() && (text.back() == 'f' || text.back() == 'F')) text.pop_back();
        std::replace(text.begin(), text.end(), ',', '.');
        if (text.empty()) return false;
        try {
            size_t idx = 0;
            float v = std::stof(text, &idx);
            if (idx != text.size()) return false;
            out = v;
            return true;
        } catch (...) {
            return false;
        }
    }

    void LoadSettings() {
        const char* path = "Data\\SKSE\\Plugins\\AimAssist.ini";
        std::ifstream file(path);
        if (!file.is_open()) {
            SKSE::log::info("AimAssist.ini nao encontrado, usando valores padrao.");
            return;
        }

        std::string line;
        while (std::getline(file, line)) {
            line = Trim(line);
            if (line.empty() || line[0] == ';' || line[0] == '#' || line[0] == '[') continue;

            auto eq = line.find('=');
            if (eq == std::string::npos) continue;

            std::string key = Trim(line.substr(0, eq));
            std::string val = line.substr(eq + 1);

            // Remove comentário no fim da linha
            auto comment = val.find(';');
            if (comment != std::string::npos) val = val.substr(0, comment);

            float f;
            if (!ParseFloat(val, f)) continue;

            if (key == "MaxAngleDeg") g_settings.maxAngleDeg = f;
            else if (key == "SmoothSpeed") g_settings.smoothSpeed = f;
            else if (key == "TargetHeight") g_settings.targetHeight = f;
            else if (key == "AimAtHead") g_settings.aimAtHead = (f >= 0.5f);
            else if (key == "FrictionStrength") g_settings.frictionStrength = f;
            else if (key == "FrictionAngleDeg") g_settings.frictionAngleDeg = f;
            else if (key == "DragonUseBodyCenter") g_settings.dragonUseBodyCenter = (f >= 0.5f);
            else if (key == "DragonHeightOffset") g_settings.dragonHeightOffset = f;
        }

        // Limites de segurança
        g_settings.maxAngleDeg = std::clamp(g_settings.maxAngleDeg, 0.5f, 90.0f);
        g_settings.smoothSpeed = std::clamp(g_settings.smoothSpeed, 0.0f, 100.0f);
        g_settings.targetHeight = std::clamp(g_settings.targetHeight, 0.0f, 1.2f);
        g_settings.frictionStrength = std::clamp(g_settings.frictionStrength, 0.0f, 0.95f);
        g_settings.frictionAngleDeg = std::clamp(g_settings.frictionAngleDeg, 0.5f, 90.0f);
        g_settings.dragonHeightOffset = std::clamp(g_settings.dragonHeightOffset, -300.0f, 300.0f);

        SKSE::log::info(
            "AimAssist: MaxAngleDeg={}, SmoothSpeed={}, TargetHeight={}, AimAtHead={}, "
            "FrictionStrength={}, FrictionAngleDeg={}, DragonUseBodyCenter={}, DragonHeightOffset={}",
            g_settings.maxAngleDeg, g_settings.smoothSpeed, g_settings.targetHeight,
            g_settings.aimAtHead, g_settings.frictionStrength, g_settings.frictionAngleDeg,
            g_settings.dragonUseBodyCenter, g_settings.dragonHeightOffset);
    }

    // Verifica se o ator é um dragão (pela palavra-chave da raça)
    bool IsDragon(RE::Actor* actor) {
        auto race = actor->GetRace();
        return race && race->HasKeywordString("ActorTypeDragon");
    }

    // Ponto de mira no corpo do inimigo.
    // - Dragões: centro do volume do modelo 3D (o esqueleto deles não segue o de humanoides)
    // - Outros: osso do peito/cabeça (acompanha a animação). Se não achar, usa a altura aproximada.
    RE::NiPoint3 GetAimPoint(RE::Actor* actor) {
        auto root = actor->Get3D();

        if (root && g_settings.dragonUseBodyCenter && IsDragon(actor)) {
            RE::NiPoint3 center = root->worldBound.center;
            center.z += g_settings.dragonHeightOffset;
            return center;
        }

        if (root) {
            static const char* chestBones[] = {
                "NPC Spine2 [Spn2]", "NPC Spine1 [Spn1]", "NPC Spine [Spn0]"
            };
            static const char* headBones[] = { "NPC Head [Head]" };

            if (g_settings.aimAtHead) {
                for (auto name : headBones) {
                    auto node = root->GetObjectByName(name);
                    if (node) return node->world.translate;
                }
            }
            for (auto name : chestBones) {
                auto node = root->GetObjectByName(name);
                if (node) return node->world.translate;
            }
        }

        RE::NiPoint3 pos = actor->GetPosition();
        pos.z += actor->GetHeight() * g_settings.targetHeight;
        return pos;
    }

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

        // 2. Checa se está carregando/preparando uma magia em qualquer mão
        for (int i = 0; i < 2; ++i) {
            auto caster = player->GetMagicCaster(static_cast<RE::MagicSystem::CastingSource>(i));
            if (caster && caster->state.underlying() != 0) {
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
        if (!IsPlayerAiming(player)) {
            g_hasPrev = false;
            return;
        }

        auto camera = RE::PlayerCamera::GetSingleton();
        if (!camera || !camera->cameraRoot) return;

        RE::NiPoint3 camPos = camera->cameraRoot->world.translate;
        float currentYaw = player->data.angle.z;
        float currentPitch = player->data.angle.x;

        RE::Actor* bestTarget = nullptr;
        RE::NiPoint3 bestTargetPos{};
        float bestAngleDiff = g_settings.maxAngleDeg * (RE::NI_PI / 180.0f);

        // Varre todos os atores carregados na célula atual
        auto processLists = RE::ProcessLists::GetSingleton();
        if (!processLists) return;

        for (auto& handle : processLists->highActorHandles) {
            auto actor = handle.get().get();
            if (!actor || actor == player || actor->IsDead() || actor->IsDisabled()) continue;
            if (!actor->IsHostileToActor(player)) continue;

            RE::NiPoint3 targetPos = GetAimPoint(actor);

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
                bestTargetPos = targetPos;
            }
        }

        float yaw = currentYaw;
        float pitch = currentPitch;

        if (bestTarget) {
            // 1) Friction: devolve parte do giro que o jogador acabou de fazer
            if (g_hasPrev && g_settings.frictionStrength > 0.0f &&
                bestAngleDiff < g_settings.frictionAngleDeg * (RE::NI_PI / 180.0f)) {
                float keep = 1.0f - g_settings.frictionStrength;
                yaw = g_prevYaw + NormalizeAngle(currentYaw - g_prevYaw) * keep;
                pitch = g_prevPitch + NormalizeAngle(currentPitch - g_prevPitch) * keep;
            }

            // 2) Puxão (magnetismo) opcional: SmoothSpeed = 0 desliga
            RE::NiPoint3 dir = bestTargetPos - camPos;

            float targetYaw = std::atan2(dir.x, dir.y);
            float horizontalDist = std::sqrt(dir.x * dir.x + dir.y * dir.y);
            float targetPitch = -std::atan2(dir.z, horizontalDist);

            float step = std::min(1.0f, g_settings.smoothSpeed * delta);
            yaw += NormalizeAngle(targetYaw - yaw) * step;
            pitch += NormalizeAngle(targetPitch - pitch) * step;

            player->SetRotationZ(yaw);
            player->SetRotationX(pitch);
        }

        g_prevYaw = yaw;
        g_prevPitch = pitch;
        g_hasPrev = true;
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
    AimAssist::LoadSettings();
    AimAssist::Install();
    return true;
}
