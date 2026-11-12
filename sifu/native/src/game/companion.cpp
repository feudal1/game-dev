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
#include "fight.h"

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

enum class Mode { Follow, Stop, GoTo, Fight, Watch };
const char* ModeName(Mode m) {
    switch (m) {
    case Mode::Follow: return "follow";
    case Mode::Stop: return "stop";
    case Mode::GoTo: return "goto";
    case Mode::Fight: return "fight";
    case Mode::Watch: return "watch";
    }
    return "follow";
}

ue::UObject* g_companion = nullptr;
ue::UObject* g_mesh_comp = nullptr;   // component we applied the male mesh to
ue::UObject* g_male_mesh = nullptr;   // resolved SK_M_MainChar_01 asset
ue::UObject* g_world = nullptr;
unsigned long long g_world_frame = 0;
bool g_spawn_attempted = false;
bool g_enabled = true;
Mode g_mode = Mode::Follow;
ue::FVector g_goto = {};
Fighter g_fighter = {};
PresentationTargets g_ptargets = {};
ue::UObject* g_anim_inst = nullptr; // cached at spawn -- 2 ProcessEvents/frame otherwise
int g_maintain_phase = 0;
int g_respawn_frames = 0;
int g_down_frames = 0; // ~0.5s ticks spent knocked down
DWORD g_next_attack_ms = 0;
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

// UPrimitiveComponent::OverrideMaterials sits at +0x490 (SDK dump). The clone
// copies the player's outfit overrides, so swapped components render the
// player's material set (wrong textures / blank parts) unless it is cleared.
void ClearMaterialOverrides(ue::UObject* comp) {
    if (!comp) return;
    auto* num = reinterpret_cast<std::int32_t*>(
        reinterpret_cast<char*>(comp) + 0x498);
    if (*num != 0) *num = 0;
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

    // NOT invincible-flagged: the flag shorts the whole damage pipeline, so
    // enemy hits produced no reaction and no Hitted order -- "怪打不到它"
    // plus the counter window never armed. 9999 hp refilled every ~0.5s
    // keeps it effectively unkillable while hits land and counters trigger.
    SetInvincible(pawn, false);
    SC_LOG("companion: hittable, health-buffered (invincibility OFF)");

    // The clone's TargetableActorComponent exists but is unregistered until
    // told -- without this, enemy attack sweeps pass straight through it.
    RegisterCompanionTargetable(pawn);

    // Companion uses the base-game male protagonist mesh SK_M_MainChar_01 so
    // it always differs from the (modded) female player model, with its own
    // M materials/textures/physics resolved from the base pak. It may not be
    // resident at runtime, so load it explicitly if FindObject misses.
    ue::UObject* mesh_comp = ue::GetSkeletalMeshComponent(pawn);
    const wchar_t* kMeshPath =
        L"/Game/Characters/MainChar/M/Meshes/SK_M_MainChar_01.SK_M_MainChar_01";
    ue::UObject* male_mesh = ue::FindObjectByPath(kMeshPath);
    if (!male_mesh) {
        // Header dump (V_1.27_6703): TSoftObjectPtr is 0x28 = FSoftObjectPath
        // {FName AssetPathName @0, FString SubPathString @8} + 16B tail
        // (WeakPtr etc). ReturnValue lands at offset 0x28. Zero the tail.
        static wchar_t kSubPath[] = L"SK_M_MainChar_01";
        struct LoadAssetParams {
            ue::FName path;
            const wchar_t* sub_data;
            std::int32_t sub_num;
            std::int32_t sub_max;
            std::uint8_t tail[16];
            ue::UObject* ReturnValue;
        } lap = {};
        ue::MakeFName(
            L"/Game/Characters/MainChar/M/Meshes/SK_M_MainChar_01", &lap.path);
        lap.sub_data = kSubPath;
        lap.sub_num = 17;
        lap.sub_max = 17;
        ue::UObject* kismet = ue::FindObjectByPath(
            L"/Script/Engine.Default__KismetSystemLibrary");
        if (kismet && ue::CallFunction(kismet, L"LoadAsset_Blocking", &lap)) {
            male_mesh = lap.ReturnValue;
            SC_LOG("companion: LoadAsset_Blocking -> %p",
                   static_cast<void*>(male_mesh));
        }
    }
    if (male_mesh && mesh_comp) {
        // Swap every USkeletalMeshComponent on the pawn: Sifu characters use
        // several (body/head/outfit), and GetComponentByClass only returns
        // the first -- the visible one may be another. Use the engine's own
        // K2_GetComponentsByClass (AActor UFUNCTION) to enumerate them; the
        // TSubclassOf param is just the class object, which we take from the
        // component we already hold (UObject::ClassPrivate at +0x10).
        struct CompArray {
            ue::UObject** data;
            std::int32_t num;
            std::int32_t max;
        };
        struct GetCompsParams {
            void* ComponentClass;
            CompArray ReturnValue;
        } gcp = {};
        gcp.ComponentClass =
            *reinterpret_cast<void**>(reinterpret_cast<char*>(mesh_comp) + 0x10);
        struct SetMeshParams {
            ue::UObject* NewMesh;
            bool bReinitPose;
        } mp = {male_mesh, true};
        int swapped = 0;
        if (ue::CallFunction(pawn, L"K2_GetComponentsByClass", &gcp)) {
            SC_LOG("companion: K2_GetComponentsByClass -> %d components",
                   gcp.ReturnValue.num);
            for (std::int32_t i = 0;
                 gcp.ReturnValue.data && i < gcp.ReturnValue.num; ++i) {
                ue::UObject* comp = gcp.ReturnValue.data[i];
                if (!comp) continue;
                char comp_name[160] = {};
                ue::GetObjectPathName(comp, comp_name, sizeof(comp_name));
                // Clear overrides BEFORE the recreate: SetSkeletalMesh marks
                // the render state dirty, so the proxy rebuild sees an empty
                // override list. Zeroing afterwards leaves the proxy holding
                // the stale material array -- a dead pointer on the render
                // thread (the CreateBaseMeshBatch crashes).
                ClearMaterialOverrides(comp);
                if (ue::CallFunction(comp, L"SetSkeletalMesh", &mp)) {
                    ++swapped;
                    // No dynamic shadows either: both render-thread crashes
                    // landed in auxiliary passes (planar reflection, then
                    // shadow gather) on this component's scene proxy.
                    struct ShadowOff {
                        std::uint8_t bNewCastShadow[8];
                    } so = {};
                    ue::CallFunction(comp, L"SetCastShadow", &so);
                    SC_LOG("companion: %s <- SK_M_MainChar_01 (noshadow)", comp_name);
                } else {
                    SC_LOG("companion: %s SetSkeletalMesh did not dispatch",
                           comp_name);
                }
            }
        } else {
            SC_LOG("companion: K2_GetComponentsByClass did not dispatch");
        }
        SC_LOG("companion: mesh swap done, %d components", swapped);
        g_mesh_comp = mesh_comp;
        g_male_mesh = male_mesh;
    } else {
        SC_LOG("companion: mesh swap skipped (asset=%p comp=%p)",
               static_cast<void*>(male_mesh), static_cast<void*>(mesh_comp));
    }

    // Movement component only ticks once a controller exists; then stop the
    // brain so our drive is the only thing moving the body.
    struct Empty {
    } none = {};
    if (ue::CallFunction(pawn, L"SpawnDefaultController", &none)) {
        SC_LOG("companion: controller spawned (movement will tick)");
    } else {
        SC_LOG("companion: SpawnDefaultController missing -- expect sliding");
    }
    // Brain stays ALIVE (experiment): SifuCoop's notes say an active AI
    // controller is the only path where GeNextAttackID actually fires --
    // that is where real move variety lives, since the injected
    // PrepareToLaunchAttack path never consults the selector and can only
    // replay captured blobs ("只会一招"). Our drive still teleports the
    // body; if the brain fights movement, revert this line to StopBrain.
    if (StartBrain(pawn)) {
        SC_LOG("companion: AI brain left RUNNING (native attack path experiment)");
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
    g_anim_inst = ue::GetAnimInstance(pawn);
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
    SetCompanionActor(pawn); // fight hooks tag its component for mirror detection
    g_mode = Mode::Fight; // default combat; no hostiles -> falls back to the follow ring
    ConfigureAlly(pawn, player);
    snprintf(g_last_action, sizeof(g_last_action), "spawned");
    snprintf(g_debug, sizeof(g_debug), "spawned %s", path[0] ? path : "?");
}

// UPlayerAnim field offsets, verified on this build by SifuCoop's structdump:
// owner velocity 0xFB4, length 0xFC0, V0/V1/V2 bands 0xFC4.., wanted 0x15E4.
constexpr std::uintptr_t kAnimOwnerVelocity = 0x0FB4;
constexpr std::uintptr_t kAnimOwnerVelocityLength = 0x0FC0;
constexpr std::uintptr_t kAnimVelocityMaxV0 = 0x0FC4;
constexpr std::uintptr_t kAnimVelocityMaxV1 = 0x0FC8;
constexpr std::uintptr_t kAnimVelocityMaxV2 = 0x0FCC;
constexpr std::uintptr_t kAnimWantedSpeed = 0x15E4;
constexpr std::uintptr_t kAnimMinSize = 0x1600;

void InjectAnimPresentation(ue::UObject* actor, const ue::FVector& velocity) {
    // The anim instance is resolved once per body -- GetAnimInstance is a
    // GetComponentByClass + GetAnimInstance pair of ProcessEvents and this
    // runs every frame.
    ue::UObject* anim = (actor == g_companion) ? g_anim_inst : nullptr;
    if (actor == g_companion && (!anim || !ue::IsValidObject(anim))) {
        anim = g_anim_inst = ue::GetAnimInstance(actor);
    } else if (actor != g_companion) {
        anim = ue::GetAnimInstance(actor);
    }
    if (!anim) return;
    // Only write through when the instance is large enough to actually be a
    // UPlayerAnim-sized object; smaller USCAnimInstance layouts must not be
    // touched.
    if (!ue::RangeReadable(anim, kAnimMinSize)) return;
    auto* bytes = reinterpret_cast<std::uint8_t*>(anim);
    const float speed = sqrtf(velocity.X * velocity.X + velocity.Y * velocity.Y);
    memcpy(bytes + kAnimOwnerVelocity, &velocity, sizeof(velocity));
    memcpy(bytes + kAnimOwnerVelocityLength, &speed, sizeof(speed));
    memcpy(bytes + kAnimWantedSpeed, &speed, sizeof(speed));
}

// Band thresholds as SifuCoop's fallback: idle<=20, walk<240, jog<475, run>=475.
int BandForSpeed(float speed) {
    if (speed <= 20.f) return 0;
    if (speed < 240.f) return 1;
    if (speed < 475.f) return 2;
    return 3;
}

// Corrected-teleport drive, the exact pattern SifuCoop uses for driven bodies:
// the body is dragged toward the target by small per-frame teleports while the
// movement component derives the speed band itself from the direct-move input.
// This is what makes a pawn without a nav path follow at full speed.
void DriveTo(ue::UObject* actor, const ue::FVector& target, const ue::FRotator& rotation,
             float snap_xy = 600.f) {
    ue::FVector current = {};
    if (!ue::GetActorLocation(actor, &current)) {
        TeleportActor(actor, target, rotation);
        return;
    }
    const float dx = target.X - current.X;
    const float dy = target.Y - current.Y;
    const float dz = target.Z - current.Z;
    const float dist = sqrtf(dx * dx + dy * dy);

    if (dist > snap_xy || fabsf(dz) > snap_xy * 0.4f) {
        // Lost it (room transitions, falls): snap to target. Combat chases pass
        // a snap_xy past the target-pick radius so closing on an enemy is
        // always a run, never a blink.
        TeleportActor(actor, target, rotation);
        RequestDirectMove(actor, ue::FVector{}, false);
        WritePresentationVelocity(g_ptargets, ue::FVector{});
        if (!g_ptargets.valid()) SetPresentationVelocity(actor, ue::FVector{});
        InjectAnimPresentation(actor, ue::FVector{});
        return;
    }

    // Natural chase: locomotion carries the body at a speed that scales with
    // the gap (walk close, jog mid, run far). Per-frame corrected teleports
    // looked glued; they stay as the snap fallback above only.
    float speed = 0.f;
    if (dist > 400.f) speed = 850.f;      // run band
    else if (dist > 220.f) speed = 420.f; // jog band
    else speed = 200.f;                   // walk band

    ue::FVector pv{dx / dist * speed, dy / dist * speed, 0.f};
    WritePresentationVelocity(g_ptargets, pv);
    if (!g_ptargets.valid()) SetPresentationVelocity(actor, pv);
    RequestDirectMove(actor, pv, false);
    InjectAnimPresentation(actor, pv);

    // Command the speed band on change only (blend takes 0.3-1s; commanding
    // every frame restarts it every frame).
    static int last_band = -1;
    const int band = BandForSpeed(speed);
    if (band != last_band) {
        SetActorSpeedState(actor, band);
        last_band = band;
    }
}

// Fight tick: strike the target when a captured move is ready. The replay
// goes through PrepareToLaunchAttack on the companion's own attack component
// with the target hook redirecting at the enemy -- so it inherits the
// component's own launch path (montage, root motion, hit windows) and can
// never swing at the player.
void TryAttack(ue::UObject* enemy) {
    const DWORD now = GetTickCount();
    if (now < g_next_attack_ms && !CounterWindow()) return;
    // Vary the cadence -- a metronome swing looks like it is shadowing the
    // player's own attack rhythm even when it is not.
    g_next_attack_ms = now + 1100 + (GetTickCount() % 700);
    // The order mirror is gone for good (clone timing + dead-pointer crash).
    // Combat now comes from director-issued attack orders plus the injected
    // replay, which arms itself off the companion's OWN prepare captures --
    // no player swing required.
    if (CompanionAttack(g_companion, enemy)) {
        NoteSwing();
        snprintf(g_last_action, sizeof(g_last_action), "attack");
        static unsigned long long swings = 0;
        if (++swings <= 12) {
            SC_LOG("fight: companion attack -> %p", static_cast<void*>(enemy));
        }
    } else {
        // Nothing to replay yet (no template): keep the duel hot so the
        // director issues the companion real attack orders -- those swing
        // natively AND arm the injected path via its own prepares.
        static DWORD s_prod_ms = 0;
        if (now - s_prod_ms > 2500) {
            s_prod_ms = now;
            ProdTarget(g_companion, enemy);
        }
        static unsigned long long rejected = 0;
        if (++rejected <= 8) {
            SC_LOG("fight: CompanionAttack rejected (target=%p)",
                   static_cast<void*>(enemy));
        }
    }
}

void Drive(ue::UObject* player) {
    SetPlayerActor(player); // keep the order hook's self-check pointer fresh
    ue::FVector pp = {}, cp = {};
    if (!ue::GetActorLocation(player, &pp) || !ue::GetActorLocation(g_companion, &cp)) return;

    ue::FVector target = pp;
    ue::FRotator prot = {};
    ue::GetActorRotation(player, &prot);
    ue::UObject* fight_target = nullptr;
    float stop_dist = 80.f;

    if (g_mode == Mode::Stop) {
        WritePresentationVelocity(g_ptargets, ue::FVector{});
        if (!g_ptargets.valid()) SetPresentationVelocity(g_companion, ue::FVector{});
        SetActorSpeedState(g_companion, 0);
        RequestDirectMove(g_companion, ue::FVector{}, false);
        InjectAnimPresentation(g_companion, ue::FVector{});
        return;
    }

    if (g_mode == Mode::GoTo) {
        target = {static_cast<float>(g_goto.X), static_cast<float>(g_goto.Y),
                  static_cast<float>(g_goto.Z)};
        stop_dist = 160.f;
    } else if (g_mode == Mode::Fight) {
        // Bodyguard rule: chase the hostile nearest to the companion -- but
        // only inside the duel bubble (10m per user direction). A 25m reach
        // had it sprinting across the hideout to enemies the player never
        // engaged ("吸到怪"), and farther still pulled foreign encounters
        // into the arena flag which locked the exit door.
        fight_target = PickNearestEnemy(cp, player, g_companion, 1000.f);
        if (fight_target) {
            // Steer its aggro onto the companion so the pair actually duels
            // instead of both beating on whoever the player is fighting.
            EngageTargetFor(g_companion, fight_target);
            ue::GetActorLocation(fight_target, &target);
            stop_dist = 170.f;
        }
    }
    if (!fight_target && g_mode != Mode::GoTo) {
        // Hold a ring on the companion's CURRENT side of the player.
        // Recomputing the target from player yaw every frame made the body
        // orbit whenever the player spun in place; anchoring to the
        // companion's own bearing keeps it planted until the player walks away.
        // Watch mode hangs back ~3.5m (bystander); Follow hugs 1.8m.
        const float ring = (g_mode == Mode::Watch) ? 350.f : 180.f;
        float ox = cp.X - pp.X, oy = cp.Y - pp.Y;
        float od = sqrtf(ox * ox + oy * oy);
        if (od < 1.f) { // dead-centre: default to behind the player
            const float rad = prot.Yaw * 3.14159265f / 180.f;
            ox = -cosf(rad); oy = -sinf(rad); od = 1.f;
        }
        target.X = pp.X + ox / od * ring;
        target.Y = pp.Y + oy / od * ring;
    }

    const float dx = target.X - cp.X, dy = target.Y - cp.Y;
    const float dist_xy = sqrtf(dx * dx + dy * dy);

    // Close enough: stand still (and swing, when a hostile is the target).
    if (dist_xy <= stop_dist) {
        WritePresentationVelocity(g_ptargets, ue::FVector{});
        if (!g_ptargets.valid()) SetPresentationVelocity(g_companion, ue::FVector{});
        SetActorSpeedState(g_companion, 0);
        RequestDirectMove(g_companion, ue::FVector{}, false);
        InjectAnimPresentation(g_companion, ue::FVector{});
        if (fight_target) {
            // Counter window armed but the injected path is unarmed (no
            // player template yet): nudge the director so an attack order
            // lands inside the window instead of wasting it.
            if (CounterWindow() && !InjectReady()) {
                ProdTarget(g_companion, fight_target);
            }
            TryAttack(fight_target);
            // Stall provoker: a duel partner circling defensively produces
            // no orders to mirror, so the bodyguard stares at it forever.
            // Re-prod the aggro + ask the director to redistribute -- the
            // incoming attack is exactly what feeds the counter window.
            const DWORD last = LastSwingMs();
            const DWORD now = GetTickCount();
            if (last && now - last > 3500) {
                static DWORD s_last_prod = 0;
                if (now - s_last_prod > 2500) {
                    s_last_prod = now;
                    ProdTarget(g_companion, fight_target);
                    static int stalls = 0;
                    if (++stalls <= 12) {
                        SC_LOG("fight: no swing for %lums -- prodded target",
                               now - last);
                    }
                }
            }
        } else if (g_mode == Mode::GoTo) {
            g_mode = Mode::Follow;
        }
        return;
    }

    // Combat chase: targets are picked inside a 25m bubble, so raise the snap
    // threshold past it -- the bodyguard visibly RUNS at the enemy instead of
    // blinking to it at first contact.
    DriveTo(g_companion, target, prot, fight_target ? 4000.f : 600.f);
}

void ApplyCommand(const bridge::Command& cmd, ue::UObject* player) {
    if (_stricmp(cmd.action, "follow") == 0) {
        // The 8809 brain issues "follow" as its idle-default command, which
        // silently cancelled combat mode -- target pick, the order mirror
        // and director registration are all Fight-gated, so the bodyguard
        // went passive and enemies ignored it too. Fight mode already falls
        // back to the follow ring when no hostile is near, so the command
        // only downgrades an explicitly non-combat state. To disengage for
        // real, the brain can send "stop".
        if (g_mode != Mode::Fight) g_mode = Mode::Follow;
        snprintf(g_last_action, sizeof(g_last_action),
                 g_mode == Mode::Fight ? "follow (combat kept)" : "follow");
    } else if (_stricmp(cmd.action, "stop") == 0) {
        g_mode = Mode::Stop;
        snprintf(g_last_action, sizeof(g_last_action), "stop");
    } else if (_stricmp(cmd.action, "attack") == 0 || _stricmp(cmd.action, "fight") == 0) {
        // Combat mode: chase the nearest hostile and replay the player's own
        // last move on it. Any movement order (follow/goto/stop) exits again.
        g_mode = Mode::Fight;
        g_next_attack_ms = 0;
        snprintf(g_last_action, sizeof(g_last_action), "attack mode");
    } else if (_stricmp(cmd.action, "watch") == 0 || _stricmp(cmd.action, "spectate") == 0 ||
               _stricmp(cmd.action, "bystander") == 0 || _stricmp(cmd.action, "observe") == 0) {
        // Bystander mode: shadow the player at ~3.5m and never engage.
        g_mode = Mode::Watch;
        snprintf(g_last_action, sizeof(g_last_action), "watch mode");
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
        SetCompanionActor(nullptr);
        g_mesh_comp = nullptr;
        g_male_mesh = nullptr;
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

namespace {

void TickCompanionBody() {
    ue::UObject* world = ue::GetWorld();
    if (world != g_world) {
        g_world = world;
        g_world_frame = hooks::FrameCount();
        g_companion = nullptr;
        g_mesh_comp = nullptr;
        g_male_mesh = nullptr;
        g_fighter = {};
        g_ptargets = {};
        g_anim_inst = nullptr;
        g_spawn_attempted = false;
        g_respawn_frames = 0;
        ResetFightForWorld();
        if (world) {
            char level[192] = {};
            ue::GetCurrentLevelPath(level, sizeof(level));
            SC_LOG("companion: world changed -> %s (settle %llus)", level,
                   kSettleFrames / 60);
            // The render thread crashed inside
            // FSkeletalMeshSceneProxy::CreateBaseMeshBatch while gathering the
            // planar-reflection view -- the mod/swapped meshes hit a null in
            // that extra pass. Kill the pass outright; the visual loss is a
            // mirror sheen, the win is no render crash.
            static bool reflections_off = false;
            if (!reflections_off && ue::ExecuteConsoleCommand("r.PlanarReflections 0", nullptr)) {
                reflections_off = true;
                SC_LOG("companion: planar reflections disabled (render crash guard)");
            }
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
            g_mesh_comp = nullptr;
            g_male_mesh = nullptr;
            g_fighter = {};
            g_ptargets = {};
            g_anim_inst = nullptr;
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
        TickFight();
        // Fight mode only: keep the AI director feeding opponents to the
        // bodyguard so it has duels without leaning on the player's fight.
        if (g_mode == Mode::Fight) MaintainDirectorTarget(g_companion);
        Drive(player);
        // Invincibility flag + a periodic health top-up; cheap every ~0.5s.
        if (++g_maintain_phase >= 30) {
            g_maintain_phase = 0;
            if (g_fighter.health && GetHealth(g_fighter) < GetMaxHealth(g_fighter)) {
                SetHealth(g_fighter, GetMaxHealth(g_fighter));
            }
            // Hits can knock it down now (they land -- that is the point);
            // no AI brain means no stand-up logic, so force it back up after
            // ~1.5s on the floor or it lies there "fighting" nobody.
            if (g_fighter.health && IsDown(g_fighter)) {
                if (++g_down_frames >= 3) {
                    SetDown(g_fighter, false);
                    NotifyDownStateChanged(g_fighter, false);
                    g_down_frames = 0;
                    SC_LOG("companion: forced stand-up after knockdown");
                }
            } else {
                g_down_frames = 0;
            }
            // Mesh watchdog: Sifu's outfit system re-applies the outfit mesh
            // after spawn (BeginPlay/possess), silently undoing our swap.
            // Read the component's SkeletalMesh field (USkinnedMeshComponent
            // +0x4C0) and re-assert ours whenever it drifts.
            if (g_mesh_comp && g_male_mesh) {
                auto** cur = reinterpret_cast<ue::UObject**>(
                    reinterpret_cast<char*>(g_mesh_comp) + 0x4C0);
                if (*cur != g_male_mesh) {
                    // Overrides first, then recreate: the reverse order left
                    // the scene proxy reading a dead override array.
                    ClearMaterialOverrides(g_mesh_comp);
                    struct SetMeshParams {
                        ue::UObject* NewMesh;
                        bool bReinitPose;
                    } mp = {g_male_mesh, true};
                    if (ue::CallFunction(g_mesh_comp, L"SetSkeletalMesh", &mp)) {
                        struct ShadowOff {
                            std::uint8_t bNewCastShadow[8];
                        } so = {};
                        ue::CallFunction(g_mesh_comp, L"SetCastShadow", &so);
                        static int reapply_count = 0;
                        if (++reapply_count <= 5) {
                            SC_LOG("companion: mesh re-applied (outfit reset #%d)",
                                   reapply_count);
                        }
                    }
                }
            }
        }
    }

    bridge::PublishSnapshot(snap);
}

} // anonymous namespace

// Perf probe: "很卡" reports keep guessing at the cause, so the tick now
// measures itself -- a 10s rolling summary separates our cost from the
// game's own load.
void TickCompanion() {
    const DWORD t0 = GetTickCount();
    TickCompanionBody();
    const DWORD cost = GetTickCount() - t0;
    static DWORD s_window = 0, s_max = 0, s_sum = 0, s_frames = 0, s_slow = 0;
    if (!s_window) s_window = GetTickCount();
    s_sum += cost;
    ++s_frames;
    if (cost > s_max) s_max = cost;
    if (cost >= 4) ++s_slow;
    const DWORD now = GetTickCount();
    if (now - s_window >= 10000) {
        SC_LOG("perf: companion tick avg=%lums max=%lums slow(>=4ms)=%lu/%lu frames",
               s_frames ? s_sum / s_frames : 0, s_max, s_slow, s_frames);
        s_window = now;
        s_max = s_sum = s_frames = s_slow = 0;
    }
}

} // namespace sifucoop::game
