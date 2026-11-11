#include "companion.h"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstring>

#include "../bridge/bridge.h"
#include "../core/hooks.h"
#include "../core/log.h"
#include "../core/offsets.g.h"
#include "actors.h"

namespace sifucoop::game {
namespace {

namespace offsets = sifucoop::offsets;
namespace ue = sifucoop::ue;
namespace rel = sifucoop::game::relationship;

// AActor::SpawnActor isn't a UFunction -- it's a plain C++ method -- so Lua
// could never reach it properly. Native code calls it directly, exactly like
// SifuCoop's SpawnPlayerClone: (world, class, &loc, &rot, FActorSpawnParameters&).
using SpawnActorFn = ue::UObject*(__fastcall*)(void* world, void* uclass,
                                             const ue::FVector* location,
                                             const ue::FRotator* rotation,
                                             const void* spawn_params);
SpawnActorFn g_spawn_actor = nullptr;

// UObject::ClassPrivate -- same hardcoded field SifuCoop reads for GetClass().
void* ObjectClass(ue::UObject* object) {
    if (!object) return nullptr;
    return *reinterpret_cast<void**>(reinterpret_cast<std::uintptr_t>(object) + 0x10);
}

enum class Mode { Follow, Stop, GoTo };
const char* ModeName(Mode m) {
    switch (m) {
    case Mode::Follow: return "follow";
    case Mode::Stop: return "stop";
    case Mode::GoTo: return "goto";
    }
    return "follow";
}

ue::UObject* g_companion = nullptr;
ue::UObject* g_world = nullptr;
unsigned long long g_world_frame = 0;
bool g_spawn_attempted = false;
bool g_enabled = true;
Mode g_mode = Mode::Follow;
ue::FVector g_goto = {};
Fighter g_fighter = {};
PresentationTargets g_ptargets = {};
int g_maintain_phase = 0;
int g_respawn_frames = 0;
char g_debug[128] = "";
char g_last_action[128] = "";

constexpr unsigned long long kSettleFrames = 300; // ~5s after a world appears

bool NonGameplayLevel() {
    char level[192] = {};
    if (!ue::GetCurrentLevelPath(level, sizeof(level))) return false;
    static const char* const kBad[] = {"MainMenu", "Frontend", "Startup", "EntryLevel",
                                       "SelectHideoutLevel"};
    for (const char* fragment : kBad) {
        if (strstr(level, fragment) != nullptr) return true;
    }
    return false;
}

bool IsCompanionAlive() {
    if (!g_companion) return false;
    if (g_fighter.health && IsDead(g_fighter)) return false;
    // A pawn wrecked by travel leaves a stale pointer; validity check first.
    if (!ue::IsValidObject(g_companion)) return false;
    return true;
}

void ConfigureAlly(ue::UObject* pawn, ue::UObject* player) {
    // Same faction as the player -> allies, same trick SifuCoop uses for the
    // co-op partner's body (coop mode), not the versus flip.
    const int player_faction = GetFaction(player);
    if (player_faction >= 0) {
        SetFaction(pawn, player_faction);
        SC_LOG("companion: faction %d (mirrored from player)", player_faction);
    } else {
        SetFaction(pawn, rel::kAlly);
        SC_LOG("companion: player faction unreadable -- forced ally (%d)", rel::kAlly);
    }

    struct CollisionParams {
        std::uint8_t bNewActorEnableCollision[8];
    } collision = {};
    collision.bNewActorEnableCollision[0] = 1;
    ue::CallFunction(pawn, L"SetActorEnableCollision", &collision);

    struct HiddenParams {
        std::uint8_t bNewHidden[8];
    } hidden = {};
    ue::CallFunction(pawn, L"SetActorHiddenInGame", &hidden);

    SetInvincible(pawn, true);
    SC_LOG("companion: invincibility ON");

    // Movement component only ticks once a controller exists; then stop the
    // brain so our drive is the only thing moving the body.
    struct Empty {
    } none = {};
    if (ue::CallFunction(pawn, L"SpawnDefaultController", &none)) {
        SC_LOG("companion: controller spawned (movement will tick)");
    } else {
        SC_LOG("companion: SpawnDefaultController missing -- expect sliding");
    }
    if (StopBrain(pawn)) {
        SC_LOG("companion: AI brain stopped (drive is the only mover)");
    }

    ue::UObject* pawn_social = GetSocialComponent(pawn);
    ue::UObject* player_social = GetSocialComponent(player);
    WriteRelationshipChecked(pawn_social, player, rel::kAlly);
    WriteRelationshipChecked(player_social, pawn, rel::kAlly);

    g_fighter = ResolveFighter(pawn);
    if (g_fighter.health) {
        SetMaxHealth(g_fighter, 9999.f);
        SetHealth(g_fighter, 9999.f);
        SC_LOG("companion: health locked at 9999");
    } else {
        SC_LOG("companion: no health component resolved (invincible flag only)");
    }
    g_ptargets = ResolvePresentationTargets(pawn);
    if (!g_ptargets.valid()) {
        SC_LOG("companion: presentation targets missing -- anim may not show speed");
    }
}

void TrySpawn(ue::UObject* world, ue::UObject* player) {
    g_spawn_attempted = true;
    if (!g_spawn_actor) {
        SC_LOG("companion: SpawnActor address unresolved -- cannot spawn");
        return;
    }
    void* cls = ObjectClass(player);
    if (!cls) {
        SC_LOG("companion: player UClass unreadable -- cannot clone");
        return;
    }
    ue::FVector loc = {};
    ue::FRotator rot = {};
    ue::GetActorLocation(player, &loc);
    ue::GetActorRotation(player, &rot);
    const float rad = rot.Yaw * 3.14159265f / 180.f;
    loc.X += 150.f * cosf(rad);
    loc.Y += 150.f * sinf(rad);
    loc.Z += 50.f;

    alignas(16) unsigned char spawn_params[128] = {};
    ue::UObject* pawn = g_spawn_actor(world, cls, &loc, &rot, spawn_params);
    if (!pawn) {
        SC_LOG("companion: SpawnActor returned NULL");
        snprintf(g_debug, sizeof(g_debug), "spawn failed");
        return;
    }
    char path[256] = {};
    ue::GetObjectPathName(pawn, path, sizeof(path));
    SC_LOG("companion: spawned %p -- %s", static_cast<void*>(pawn), path);

    g_companion = pawn;
    g_mode = Mode::Follow;
    ConfigureAlly(pawn, player);
    snprintf(g_last_action, sizeof(g_last_action), "spawned");
    snprintf(g_debug, sizeof(g_debug), "spawned %s", path[0] ? path : "?");
}

void Drive(ue::UObject* player) {
    ue::FVector pp = {}, cp = {};
    if (!ue::GetActorLocation(player, &pp) || !ue::GetActorLocation(g_companion, &cp)) return;

    float tx = pp.X, ty = pp.Y, tz = pp.Z;
    float stop_dist = 220.f;
    float teleport_dist = 3000.f;
    if (g_mode == Mode::GoTo) {
        tx = static_cast<float>(g_goto.X);
        ty = static_cast<float>(g_goto.Y);
        tz = static_cast<float>(g_goto.Z);
        stop_dist = 160.f;
        teleport_dist = 1e9f; // never teleport on a goto
    } else if (g_mode == Mode::Stop) {
        WritePresentationVelocity(g_ptargets, ue::FVector{});
        SetPresentationVelocity(g_companion, ue::FVector{});
        SetActorSpeedState(g_companion, 0);
        return;
    }

    const float dx = tx - cp.X, dy = ty - cp.Y, dz = tz - cp.Z;
    const float dist = sqrtf(dx * dx + dy * dy + dz * dz);

    if (dist > teleport_dist) {
        ue::FRotator pr = {};
        ue::GetActorRotation(player, &pr);
        const float rad = pr.Yaw * 3.14159265f / 180.f;
        ue::FVector np{pp.X + 150.f * cosf(rad), pp.Y + 150.f * sinf(rad), pp.Z + 30.f};
        if (TeleportActor(g_companion, np, pr)) {
            SC_LOG("companion: teleported next to player (was %.0fcm away)", dist);
        }
        return;
    }

    ue::FVector vel = {};
    if (dist > stop_dist) {
        const float speed = dist > 800.f ? 600.f : 320.f;
        vel = {dx / dist * speed, dy / dist * speed, dz / dist * speed};
        RequestDirectMove(g_companion, vel, false);
        SetActorSpeedState(g_companion, dist > 800.f ? 2 : 1);
    } else {
        SetActorSpeedState(g_companion, 0);
        if (g_mode == Mode::GoTo) g_mode = Mode::Follow;
    }
    WritePresentationVelocity(g_ptargets, vel);
    SetPresentationVelocity(g_companion, vel);
}

void ApplyCommand(const bridge::Command& cmd, ue::UObject* player) {
    if (_stricmp(cmd.action, "follow") == 0) {
        g_mode = Mode::Follow;
        snprintf(g_last_action, sizeof(g_last_action), "follow");
    } else if (_stricmp(cmd.action, "stop") == 0) {
        g_mode = Mode::Stop;
        snprintf(g_last_action, sizeof(g_last_action), "stop");
    } else if (_stricmp(cmd.action, "goto") == 0 || _stricmp(cmd.action, "go") == 0) {
        g_goto = {static_cast<float>(cmd.x), static_cast<float>(cmd.y), static_cast<float>(cmd.z)};
        g_mode = Mode::GoTo;
        snprintf(g_last_action, sizeof(g_last_action), "goto %.0f,%.0f,%.0f", cmd.x, cmd.y, cmd.z);
    } else if (_stricmp(cmd.action, "despawn") == 0 || _stricmp(cmd.action, "dismiss") == 0) {
        if (g_companion) {
            struct Empty {
            } none = {};
            ue::CallFunction(g_companion, L"K2_DestroyActor", &none);
            SC_LOG("companion: despawned by command");
        }
        g_companion = nullptr;
        g_fighter = {};
        g_enabled = false;
        snprintf(g_last_action, sizeof(g_last_action), "despawned");
    } else if (_stricmp(cmd.action, "spawn") == 0 || _stricmp(cmd.action, "recall") == 0 ||
               _stricmp(cmd.action, "teleport") == 0) {
        g_enabled = true;
        if (!g_companion) {
            g_spawn_attempted = false; // allow a fresh try
            snprintf(g_last_action, sizeof(g_last_action), "spawn requested");
        } else {
            // Recall = teleport beside the player.
            ue::FVector pp = {};
            ue::FRotator pr = {};
            ue::GetActorLocation(player, &pp);
            ue::GetActorRotation(player, &pr);
            const float rad = pr.Yaw * 3.14159265f / 180.f;
            ue::FVector np{pp.X + 120.f * cosf(rad), pp.Y + 120.f * sinf(rad), pp.Z + 20.f};
            TeleportActor(g_companion, np, pr);
            g_mode = Mode::Follow;
            snprintf(g_last_action, sizeof(g_last_action), "recalled");
        }
    }
}

}

void InitCompanion(std::uintptr_t base) {
    g_spawn_actor = reinterpret_cast<SpawnActorFn>(base + offsets::UWorld_SpawnActor_VecRot);
    SC_LOG("companion: ready (SpawnActor at %p)", reinterpret_cast<void*>(g_spawn_actor));
}

void TickCompanion() {
    ue::UObject* world = ue::GetWorld();
    if (world != g_world) {
        g_world = world;
        g_world_frame = hooks::FrameCount();
        g_companion = nullptr;
        g_fighter = {};
        g_ptargets = {};
        g_spawn_attempted = false;
        g_respawn_frames = 0;
        if (world) {
            char level[192] = {};
            ue::GetCurrentLevelPath(level, sizeof(level));
            SC_LOG("companion: world changed -> %s (settle %llus)", level,
                   kSettleFrames / 60);
        }
    }
    if (!world || !ActorsReady()) return;

    ue::UObject* player = ue::GetPlayerCharacter(world, 0);
    bridge::Snapshot snap = {};
    snap.has_player = player != nullptr;
    lstrcpynA(snap.mode, ModeName(g_mode), sizeof(snap.mode));
    lstrcpynA(snap.debug, g_debug, sizeof(snap.debug));
    lstrcpynA(snap.last_action, g_last_action, sizeof(snap.last_action));
    g_last_action[0] = 0;

    bridge::Command cmd = {};
    while (bridge::PopCommand(&cmd)) {
        if (player) ApplyCommand(cmd, player);
    }

    if (!player || NonGameplayLevel()) {
        bridge::PublishSnapshot(snap);
        return;
    }

    ue::FVector pp = {};
    if (ue::GetActorLocation(player, &pp)) {
        snap.px = pp.X; snap.py = pp.Y; snap.pz = pp.Z;
    }
    Fighter you = ResolveFighter(player);
    if (you.health) snap.player_health = GetHealth(you);

    // Settle: touching actors while the level streams is what froze the Lua
    // version -- the same 5s quiet period applies here.
    if (hooks::FrameCount() - g_world_frame < kSettleFrames) {
        snprintf(snap.debug, sizeof(snap.debug), "settling");
        bridge::PublishSnapshot(snap);
        return;
    }

    if (!IsCompanionAlive()) {
        if (g_companion) {
            SC_LOG("companion: body lost (dead or invalid) -- will respawn");
            snprintf(g_last_action, sizeof(g_last_action), "ped_down");
            g_companion = nullptr;
            g_fighter = {};
            g_ptargets = {};
            g_respawn_frames = 120; // ~2s before trying again
        }
        if (g_enabled) {
            if (g_respawn_frames > 0) {
                --g_respawn_frames;
            } else if (!g_spawn_attempted) {
                TrySpawn(world, player);
            } else {
                // Body was lost after a successful spawn: retry, throttled to
                // ~2s via g_respawn_frames which is set again on failure.
                g_respawn_frames = 120;
                g_spawn_attempted = false;
            }
        }
    }

    if (g_companion) {
        snap.has_companion = true;
        ue::FVector cp = {};
        if (ue::GetActorLocation(g_companion, &cp)) {
            snap.cx = cp.X; snap.cy = cp.Y; snap.cz = cp.Z;
        }
        if (g_fighter.health) snap.companion_health = GetHealth(g_fighter);
        Drive(player);
        // Invincibility flag + a periodic health top-up; cheap every ~0.5s.
        if (++g_maintain_phase >= 30) {
            g_maintain_phase = 0;
            if (g_fighter.health && GetHealth(g_fighter) < GetMaxHealth(g_fighter)) {
                SetHealth(g_fighter, GetMaxHealth(g_fighter));
            }
        }
    }

    bridge::PublishSnapshot(snap);
}

}
