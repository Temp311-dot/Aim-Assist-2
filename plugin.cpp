#include <RE/Skyrim.h>
#include <SKSE/SKSE.h>
#include <algorithm>
#include <cmath>
#include <fstream>
#include <string>

namespace AimAssist {
    constexpr float MAX_DISTANCE = 3500.0f;      // Alcance máximo (~50 metros no jogo)

    // Estimativas de projéteis (unidades do jogo)
    constexpr float SPELL_SPEED = 1500.0f;       // Velocidade estimada de magia de projétil
    constexpr float ARROW_GRAVITY = 470.0f;      // Aceleração da queda da flecha (estimativa)
    constexpr float MAX_LEAD_TIME = 1.5f;        // Nunca mira mais que 1,5 s à frente
    constexpr float MAX_TARGET_SPEED = 2500.0f;  // Velocidade máxima considerada do alvo
    constexpr float INPUT_DEADZONE = 0.0006f;    // Giro mínimo (rad/frame) contado como ajuste do jogador

    // Configurações (valores padrão, sobrescritos pelo .ini)
    struct Settings {
        float maxAngleDeg = 12.0f;          // Cone para escolher o alvo (graus)
        float smoothSpeed = 8.0f;           // Modo clássico: força do puxão (0 = desligado)
        float targetHeight = 0.75f;         // Reserva: altura do alvo caso o osso não exista
        bool aimAtHead = false;             // false = peito, true = cabeça
        float frictionStrength = 0.5f;      // Modo clássico: slowdown
        float frictionAngleDeg = 6.0f;      // Modo clássico: raio do slowdown
        bool dragonUseBodyCenter = true;    // Dragões: mira no centro do corpo
        float dragonHeightOffset = 0.0f;    // Ajuste fino da altura nos dragões
        bool lockMode = true;               // true = lock com offset, false = modo clássico
        float lockInputScale = 0.6f;        // Velocidade do stick enquanto travado (1 = normal)
        float lockMaxOffsetDeg = 10.0f;     // Distância máxima do centro (e ponto de "escapar")
        float lockPullSpeed = 8.0f;         // Puxão inicial até o centro (só antes do 1º ajuste)
        int magicAimMode = 1;               // 0 = qualquer magia, 1 = só projéteis, 2 = qualquer magia mirada
        bool lockBreakAway = true;          // Empurrar o stick além do limite solta o lock
        bool requireLineOfSight = true;     // Só trava em alvos que o jogador enxerga
        float lockLosGraceSec = 0.5f;       // Tempo sem visão antes de soltar o lock
        float lockMaxPitchDeg = 45.0f;      // Inclinação máxima (cima/baixo) para travar
        float arrowPredictionStrength = 1.0f; // Flechas: adiantamento em alvos em movimento
        float arrowDropComp = 1.0f;         // Flechas: compensação da queda (0 = desligada)
        float arrowSpeed = 4500.0f;         // Flechas: velocidade estimada (unidades/s)
        float magicPredictionStrength = 0.0f; // Magias: adiantamento (0 = como antes)
        float lockTargetSmoothing = 25.0f;  // Suavização do alvo (0 = desligada, maior = mais rápido)
    };
    inline Settings g_settings;

    // Estado do frame anterior
    inline bool g_hasPrev = false;
    inline float g_prevYaw = 0.0f;
    inline float g_prevPitch = 0.0f;

    // Estado do lock
    inline RE::FormID g_lockId = 0;
    inline RE::FormID g_ignoreId = 0;       // alvo solto: ignorado até soltar o arco
    inline float g_offYaw = 0.0f;
    inline float g_offPitch = 0.0f;
    inline bool g_userAdjusted = false;
    inline float g_noLosTime = 0.0f;

    // Suavização do ângulo-alvo
    inline bool g_smValid = false;
    inline float g_smYaw = 0.0f;
    inline float g_smPitch = 0.0f;

    // Estado da prediction
    inline bool g_isBow = true;             // true = arco/besta, false = magia
    inline RE::FormID g_velId = 0;
    inline bool g_velValid = false;
    inline RE::NiPoint3 g_velLastPos{};
    inline RE::NiPoint3 g_vel{};

    void ResetVelocity() {
        g_velId = 0;
        g_velValid = false;
        g_velLastPos = RE::NiPoint3{};
        g_vel = RE::NiPoint3{};
    }

    // keepIgnore = true mantém o alvo ignorado (usado ao escapar do lock)
    void ResetLock(bool keepIgnore = false) {
        g_lockId = 0;
        g_offYaw = 0.0f;
        g_offPitch = 0.0f;
        g_userAdjusted = false;
        g_noLosTime = 0.0f;
        g_hasPrev = false;
        g_smValid = false;
        if (!keepIgnore) g_ignoreId = 0;
        ResetVelocity();
    }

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
            else if (key == "LockMode") g_settings.lockMode = (f >= 0.5f);
            else if (key == "LockInputScale") g_settings.lockInputScale = f;
            else if (key == "LockMaxOffsetDeg") g_settings.lockMaxOffsetDeg = f;
            else if (key == "LockPullSpeed") g_settings.lockPullSpeed = f;
            else if (key == "MagicAimMode") g_settings.magicAimMode = static_cast<int>(f);
            else if (key == "LockBreakAway") g_settings.lockBreakAway = (f >= 0.5f);
            else if (key == "RequireLineOfSight") g_settings.requireLineOfSight = (f >= 0.5f);
            else if (key == "LockLosGraceSec") g_settings.lockLosGraceSec = f;
            else if (key == "LockMaxPitchDeg") g_settings.lockMaxPitchDeg = f;
            else if (key == "ArrowPredictionStrength") g_settings.arrowPredictionStrength = f;
            else if (key == "ArrowDropComp") g_settings.arrowDropComp = f;
            else if (key == "ArrowSpeed") g_settings.arrowSpeed = f;
            else if (key == "MagicPredictionStrength") g_settings.magicPredictionStrength = f;
            else if (key == "LockTargetSmoothing") g_settings.lockTargetSmoothing = f;
        }

        // Limites de segurança
        g_settings.maxAngleDeg = std::clamp(g_settings.maxAngleDeg, 0.5f, 90.0f);
        g_settings.smoothSpeed = std::clamp(g_settings.smoothSpeed, 0.0f, 100.0f);
        g_settings.targetHeight = std::clamp(g_settings.targetHeight, 0.0f, 1.2f);
        g_settings.frictionStrength = std::clamp(g_settings.frictionStrength, 0.0f, 0.95f);
        g_settings.frictionAngleDeg = std::clamp(g_settings.frictionAngleDeg, 0.5f, 90.0f);
        g_settings.dragonHeightOffset = std::clamp(g_settings.dragonHeightOffset, -300.0f, 300.0f);
        g_settings.lockInputScale = std::clamp(g_settings.lockInputScale, 0.05f, 1.0f);
        g_settings.lockMaxOffsetDeg = std::clamp(g_settings.lockMaxOffsetDeg, 1.0f, 45.0f);
        g_settings.lockPullSpeed = std::clamp(g_settings.lockPullSpeed, 0.0f, 100.0f);
        g_settings.magicAimMode = std::clamp(g_settings.magicAimMode, 0, 2);
        g_settings.lockLosGraceSec = std::clamp(g_settings.lockLosGraceSec, 0.0f, 5.0f);
        g_settings.lockMaxPitchDeg = std::clamp(g_settings.lockMaxPitchDeg, 5.0f, 89.0f);
        g_settings.arrowPredictionStrength = std::clamp(g_settings.arrowPredictionStrength, 0.0f, 2.0f);
        g_settings.arrowDropComp = std::clamp(g_settings.arrowDropComp, 0.0f, 3.0f);
        g_settings.arrowSpeed = std::clamp(g_settings.arrowSpeed, 500.0f, 20000.0f);
        g_settings.magicPredictionStrength = std::clamp(g_settings.magicPredictionStrength, 0.0f, 2.0f);
        g_settings.lockTargetSmoothing = std::clamp(g_settings.lockTargetSmoothing, 0.0f, 100.0f);

        SKSE::log::info(
            "AimAssist: MaxAngleDeg={}, SmoothSpeed={}, TargetHeight={}, AimAtHead={}, "
            "FrictionStrength={}, FrictionAngleDeg={}, DragonUseBodyCenter={}, DragonHeightOffset={}, "
            "LockMode={}, LockInputScale={}, LockMaxOffsetDeg={}, LockPullSpeed={}, MagicAimMode={}, "
            "LockBreakAway={}, RequireLineOfSight={}, LockLosGraceSec={}, LockMaxPitchDeg={}, "
            "ArrowPredictionStrength={}, ArrowDropComp={}, ArrowSpeed={}, MagicPredictionStrength={}, "
            "LockTargetSmoothing={}",
            g_settings.maxAngleDeg, g_settings.smoothSpeed, g_settings.targetHeight,
            g_settings.aimAtHead, g_settings.frictionStrength, g_settings.frictionAngleDeg,
            g_settings.dragonUseBodyCenter, g_settings.dragonHeightOffset,
            g_settings.lockMode, g_settings.lockInputScale, g_settings.lockMaxOffsetDeg,
            g_settings.lockPullSpeed, g_settings.magicAimMode,
            g_settings.lockBreakAway, g_settings.requireLineOfSight,
            g_settings.lockLosGraceSec, g_settings.lockMaxPitchDeg,
            g_settings.arrowPredictionStrength, g_settings.arrowDropComp,
            g_settings.arrowSpeed, g_settings.magicPredictionStrength,
            g_settings.lockTargetSmoothing);
    }

    // Verifica se o ator é um dragão (pela palavra-chave da raça)
    bool IsDragon(RE::Actor* actor) {
        auto race = actor->GetRace();
        return race && race->HasKeywordString("ActorTypeDragon");
    }

    // Ponto de mira no corpo do inimigo.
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

    // ---------------- PREDICTION ----------------
    // Atualiza a velocidade estimada do alvo (chamar uma vez por frame, para o alvo atual)
    void TrackVelocity(RE::Actor* actor, float delta) {
        if (!actor || delta <= 0.0001f || delta > 0.1f) return;

        RE::NiPoint3 pos = actor->GetPosition();
        if (!g_velValid || g_velId != actor->GetFormID()) {
            g_velId = actor->GetFormID();
            g_velLastPos = pos;
            g_vel = RE::NiPoint3{};
            g_velValid = true;
            return;
        }

        RE::NiPoint3 raw = (pos - g_velLastPos) * (1.0f / delta);
        g_velLastPos = pos;

        // Salto grande (teleporte, troca de célula): ignora e zera
        if (raw.Length() > MAX_TARGET_SPEED * 2.0f) {
            g_vel = RE::NiPoint3{};
            return;
        }

        // Velocidade vertical só para dragões (em outros, vira ruído de salto/animação)
        if (!IsDragon(actor)) raw.z = 0.0f;

        // Suaviza para o movimento da animação não causar tremor
        g_vel = g_vel * 0.7f + raw * 0.3f;

        // Limita a velocidade considerada
        float speed = g_vel.Length();
        if (speed > MAX_TARGET_SPEED && speed > 0.0f) {
            g_vel = g_vel * (MAX_TARGET_SPEED / speed);
        }
    }

    // Ajusta o ponto de mira conforme o tipo de projétil:
    //  - Flecha: adianta pelo movimento do alvo e sobe o ponto para compensar a queda
    //  - Magia: só adianta pelo movimento (e só se MagicPredictionStrength > 0)
    RE::NiPoint3 ApplyLead(const RE::NiPoint3& aimPos, const RE::NiPoint3& camPos) {
        float dist = (aimPos - camPos).Length();
        RE::NiPoint3 result = aimPos;

        if (g_isBow) {
            float t = std::min(dist / g_settings.arrowSpeed, MAX_LEAD_TIME);

            if (g_settings.arrowPredictionStrength > 0.0f && g_velValid) {
                result = result + g_vel * (t * g_settings.arrowPredictionStrength);
            }
            if (g_settings.arrowDropComp > 0.0f) {
                result.z += 0.5f * ARROW_GRAVITY * t * t * g_settings.arrowDropComp;
            }
        } else {
            if (g_settings.magicPredictionStrength > 0.0f && g_velValid) {
                float t = std::min(dist / SPELL_SPEED, MAX_LEAD_TIME);
                result = result + g_vel * (t * g_settings.magicPredictionStrength);
            }
        }
        return result;
    }

    // O jogador enxerga este ator? (se a opção estiver desligada, sempre true)
    bool HasLOS(RE::PlayerCharacter* player, RE::Actor* actor) {
        if (!g_settings.requireLineOfSight) return true;
        bool los = true;
        bool ok = player->HasLineOfSight(actor, los);
        return ok && los;
    }

    // Decide se a magia na mão conta como "mirando", conforme MagicAimMode
    bool SpellCountsForAim(RE::MagicItem* spell) {
        if (g_settings.magicAimMode == 0) return true;   // qualquer magia
        if (!spell) return false;
        if (spell->GetDelivery() != RE::MagicSystem::Delivery::kAimed) return false;
        if (g_settings.magicAimMode == 1) {
            // só projéteis: mirada + dispara e esquece
            return spell->GetCastingType() == RE::MagicSystem::CastingType::kFireAndForget;
        }
        return true;   // modo 2: qualquer magia mirada (inclui contínuas)
    }

    // Arco/besta sendo puxado?
    bool IsBowAim(RE::PlayerCharacter* player) {
        auto attackState = player->AsActorState()->GetAttackState();
        return attackState == RE::ATTACK_STATE_ENUM::kBowDraw ||
               attackState == RE::ATTACK_STATE_ENUM::kBowAttached ||
               attackState == RE::ATTACK_STATE_ENUM::kBowDrawn;
    }

    // Verifica se o jogador está mirando com arco/besta ou carregando magia
    bool IsPlayerAiming(RE::PlayerCharacter* player) {
        if (!player) return false;

        // 1. Arco/besta
        if (IsBowAim(player)) return true;

        // 2. Magia do tipo escolhido em qualquer mão
        for (int i = 0; i < 2; ++i) {
            auto caster = player->GetMagicCaster(static_cast<RE::MagicSystem::CastingSource>(i));
            if (caster && caster->state.underlying() != 0 &&
                SpellCountsForAim(caster->currentSpell)) {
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

    // Ângulos (yaw, pitch) e distância da câmera até um ponto. false se fora do alcance.
    bool AnglesTo(const RE::NiPoint3& camPos, const RE::NiPoint3& pos,
                  float& yaw, float& pitch, float& dist) {
        RE::NiPoint3 dir = pos - camPos;
        dist = dir.Length();
        if (dist < 50.0f || dist > MAX_DISTANCE) return false;
        yaw = std::atan2(dir.x, dir.y);
        float horiz = std::sqrt(dir.x * dir.x + dir.y * dir.y);
        pitch = -std::atan2(dir.z, horiz);
        return true;
    }

    // Suaviza o ângulo-alvo para filtrar o balanço rápido do osso e da velocidade
    void SmoothTarget(float& yaw, float& pitch, float delta) {
        if (g_settings.lockTargetSmoothing <= 0.0f) return;

        if (!g_smValid) {
            g_smYaw = yaw;
            g_smPitch = pitch;
            g_smValid = true;
            return;
        }

        float a = 1.0f - std::exp(-g_settings.lockTargetSmoothing * delta);
        g_smYaw += NormalizeAngle(yaw - g_smYaw) * a;
        g_smPitch += NormalizeAngle(pitch - g_smPitch) * a;
        yaw = g_smYaw;
        pitch = g_smPitch;
    }

    // Procura o inimigo hostil mais próximo da mira dentro do cone (em radianos)
    RE::Actor* FindBestTarget(RE::PlayerCharacter* player, const RE::NiPoint3& camPos,
                              float curYaw, float curPitch, float maxDiff,
                              RE::NiPoint3& outPos) {
        auto processLists = RE::ProcessLists::GetSingleton();
        if (!processLists) return nullptr;

        const float maxPitch = g_settings.lockMaxPitchDeg * (RE::NI_PI / 180.0f);
        RE::Actor* best = nullptr;
        float bestDiff = maxDiff;

        for (auto& handle : processLists->highActorHandles) {
            auto actor = handle.get().get();
            if (!actor || actor == player || actor->IsDead() || actor->IsDisabled()) continue;
            if (g_ignoreId != 0 && actor->GetFormID() == g_ignoreId) continue;
            if (!actor->IsHostileToActor(player)) continue;

            RE::NiPoint3 pos = GetAimPoint(actor);
            float tYaw = 0.0f, tPitch = 0.0f, dist = 0.0f;
            if (!AnglesTo(camPos, pos, tYaw, tPitch, dist)) continue;

            float dYaw = std::abs(NormalizeAngle(tYaw - curYaw));
            float dPitch = std::abs(NormalizeAngle(tPitch - curPitch));
            float total = std::sqrt(dYaw * dYaw + dPitch * dPitch);

            if (total < bestDiff) {
                if (std::abs(tPitch) > maxPitch) continue;   // muito acima ou abaixo
                if (!HasLOS(player, actor)) continue;        // sem linha de visão
                bestDiff = total;
                best = actor;
                outPos = pos;
            }
        }
        return best;
    }

    // ---------------- MODO LOCK COM OFFSET ----------------
    void UpdateLock(RE::PlayerCharacter* player, float delta, const RE::NiPoint3& camPos) {
        const float rad = RE::NI_PI / 180.0f;
        float curYaw = player->data.angle.z;
        float curPitch = player->data.angle.x;

        // 1) Valida o alvo já travado
        RE::Actor* target = nullptr;
        if (g_lockId != 0) {
            target = RE::TESForm::LookupByID<RE::Actor>(g_lockId);
            if (!target || target->IsDead() || target->IsDisabled() || !target->Is3DLoaded()) {
                target = nullptr;
                ResetLock();
            }
        }

        // 1b) Perdeu a visão por muito tempo? Solta e ignora este alvo.
        if (target) {
            if (!HasLOS(player, target)) {
                g_noLosTime += delta;
                if (g_noLosTime > g_settings.lockLosGraceSec) {
                    g_ignoreId = g_lockId;
                    ResetLock(true);
                    target = nullptr;
                }
            } else {
                g_noLosTime = 0.0f;
            }
        }

        float tYaw = 0.0f, tPitch = 0.0f, dist = 0.0f;
        if (target) {
            TrackVelocity(target, delta);
            RE::NiPoint3 aim = ApplyLead(GetAimPoint(target), camPos);
            if (AnglesTo(camPos, aim, tYaw, tPitch, dist)) {
                SmoothTarget(tYaw, tPitch, delta);
            } else {
                target = nullptr;
                ResetLock();
            }
        }

        // 2) Sem alvo: procura um dentro do cone
        if (!target) {
            RE::NiPoint3 pos{};
            target = FindBestTarget(player, camPos, curYaw, curPitch,
                                    g_settings.maxAngleDeg * rad, pos);
            if (!target) {
                g_prevYaw = curYaw;
                g_prevPitch = curPitch;
                g_hasPrev = true;
                return;
            }
            ResetVelocity();
            TrackVelocity(target, delta);
            AnglesTo(camPos, ApplyLead(pos, camPos), tYaw, tPitch, dist);
            g_smValid = false;
            SmoothTarget(tYaw, tPitch, delta);   // inicializa o filtro com o valor atual
            g_lockId = target->GetFormID();
            g_offYaw = NormalizeAngle(curYaw - tYaw);
            g_offPitch = NormalizeAngle(curPitch - tPitch);
            g_userAdjusted = false;
            g_noLosTime = 0.0f;
            g_prevYaw = curYaw;
            g_prevPitch = curPitch;
            g_hasPrev = true;
        } else if (g_hasPrev) {
            // 3) Quanto o jogador mexeu o stick neste frame
            float inYaw = NormalizeAngle(curYaw - g_prevYaw);
            float inPitch = NormalizeAngle(curPitch - g_prevPitch);
            float mag = std::sqrt(inYaw * inYaw + inPitch * inPitch);
            if (mag > INPUT_DEADZONE) {
                g_offYaw += inYaw * g_settings.lockInputScale;
                g_offPitch += inPitch * g_settings.lockInputScale;
                g_userAdjusted = true;
            }
        }

        // 4) Antes do primeiro ajuste, puxa suavemente para o centro
        if (!g_userAdjusted && g_settings.lockPullSpeed > 0.0f) {
            float s = std::min(1.0f, g_settings.lockPullSpeed * delta);
            g_offYaw -= g_offYaw * s;
            g_offPitch -= g_offPitch * s;
        }

        // 5) Limite de offset: escapa do lock (BreakAway) ou segura no limite
        float magOff = std::sqrt(g_offYaw * g_offYaw + g_offPitch * g_offPitch);
        float maxOff = g_settings.lockMaxOffsetDeg * rad;
        if (magOff > maxOff && magOff > 0.0f) {
            if (g_settings.lockBreakAway && g_userAdjusted) {
                // Solta o alvo: a mira fica livre e este alvo é ignorado até soltar o arco
                g_ignoreId = g_lockId;
                ResetLock(true);
                g_prevYaw = curYaw;
                g_prevPitch = curPitch;
                g_hasPrev = true;
                return;
            }
            float k = maxOff / magOff;
            g_offYaw *= k;
            g_offPitch *= k;
        }

        // 6) Aplica: posição do alvo (com prediction e queda) + offset do jogador
        float yaw = curYaw + NormalizeAngle(tYaw + g_offYaw - curYaw);
        float pitch = curPitch + NormalizeAngle(tPitch + g_offPitch - curPitch);
        player->SetRotationZ(yaw);
        player->SetRotationX(pitch);

        g_prevYaw = yaw;
        g_prevPitch = pitch;
        g_hasPrev = true;
    }

    // ---------------- MODO CLÁSSICO (slowdown + puxão) ----------------
    void UpdateClassic(RE::PlayerCharacter* player, float delta, const RE::NiPoint3& camPos) {
        float currentYaw = player->data.angle.z;
        float currentPitch = player->data.angle.x;

        RE::NiPoint3 bestTargetPos{};
        float bestAngleDiff = g_settings.maxAngleDeg * (RE::NI_PI / 180.0f);
        RE::Actor* bestTarget = nullptr;

        auto processLists = RE::ProcessLists::GetSingleton();
        if (!processLists) return;

        for (auto& handle : processLists->highActorHandles) {
            auto actor = handle.get().get();
            if (!actor || actor == player || actor->IsDead() || actor->IsDisabled()) continue;
            if (!actor->IsHostileToActor(player)) continue;

            RE::NiPoint3 targetPos = GetAimPoint(actor);
            float targetYaw = 0.0f, targetPitch = 0.0f, dist = 0.0f;
            if (!AnglesTo(camPos, targetPos, targetYaw, targetPitch, dist)) continue;

            float diffYaw = std::abs(NormalizeAngle(targetYaw - currentYaw));
            float diffPitch = std::abs(NormalizeAngle(targetPitch - currentPitch));
            float totalDiff = std::sqrt(diffYaw * diffYaw + diffPitch * diffPitch);

            if (totalDiff < bestAngleDiff) {
                if (!HasLOS(player, actor)) continue;
                bestAngleDiff = totalDiff;
                bestTarget = actor;
                bestTargetPos = targetPos;
            }
        }

        float yaw = currentYaw;
        float pitch = currentPitch;

        if (bestTarget) {
            TrackVelocity(bestTarget, delta);
            bestTargetPos = ApplyLead(bestTargetPos, camPos);

            // 1) Friction: devolve parte do giro que o jogador acabou de fazer
            if (g_hasPrev && g_settings.frictionStrength > 0.0f &&
                bestAngleDiff < g_settings.frictionAngleDeg * (RE::NI_PI / 180.0f)) {
                float keep = 1.0f - g_settings.frictionStrength;
                yaw = g_prevYaw + NormalizeAngle(currentYaw - g_prevYaw) * keep;
                pitch = g_prevPitch + NormalizeAngle(currentPitch - g_prevPitch) * keep;
            }

            // 2) Puxão (magnetismo) opcional: SmoothSpeed = 0 desliga
            float targetYaw = 0.0f, targetPitch = 0.0f, dist = 0.0f;
            if (AnglesTo(camPos, bestTargetPos, targetYaw, targetPitch, dist)) {
                float step = std::min(1.0f, g_settings.smoothSpeed * delta);
                yaw += NormalizeAngle(targetYaw - yaw) * step;
                pitch += NormalizeAngle(targetPitch - pitch) * step;
            }

            player->SetRotationZ(yaw);
            player->SetRotationX(pitch);
        } else {
            ResetVelocity();
        }

        g_prevYaw = yaw;
        g_prevPitch = pitch;
        g_hasPrev = true;
    }

    void UpdateAimAssist(RE::PlayerCharacter* player, float delta) {
        if (!IsPlayerAiming(player)) {
            ResetLock();
            return;
        }

        auto camera = RE::PlayerCamera::GetSingleton();
        if (!camera || !camera->cameraRoot) return;

        RE::NiPoint3 camPos = camera->cameraRoot->world.translate;
        g_isBow = IsBowAim(player);

        if (g_settings.lockMode) {
            UpdateLock(player, delta, camPos);
        } else {
            UpdateClassic(player, delta, camPos);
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
    AimAssist::LoadSettings();
    AimAssist::Install();
    return true;
}
