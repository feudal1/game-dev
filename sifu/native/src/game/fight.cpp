// fight.cpp -- native attack path for the companion.
//
// Self-contained version of the three hooks SifuCoop's orders.cpp uses for
// attack replay, minus the whole net/coop stack this DLL does not ship:
//
//   1. UAttackComponent::PrepareToLaunchAttack -- observe every attack the
//      LOCAL PLAYER starts and capture its 192-byte delayed-action template.
//      Replaying that struct on the companion's own attack component
//      reproduces the exact same move: the companion fights with Sifu's moves.
//   2. FComboTransitions::GeNextAttackID -- during the inject window the
//      combo selector would pick a context-appropriate entry; forcing the
//      captured attack id makes the replay exact.
//   3. UAttackComponent::SetNextAttackTarget -- during the same window the
//      component's next-attack target is redirected at the enemy we picked,
//      so hits land on the hostile and never on the player.
//
// Enemy discovery uses UGameplayStatics::GetAllActorsOfClass on
// AFightingCharacter; the companion is a player-class clone and never lives
// in the coop enemy roster, so hostiles are filtered here by vitals + faction.

#include "fight.h"

#include <windows.h>

#include <cmath>
#include <cstdio>
#include <cstring>

#include "../../third_party/minhook/include/MinHook.h"
#include "../core/log.h"
#include "../core/offsets.g.h"
#include "actors.h"

namespace sifucoop::game {
namespace {

namespace offsets = sifucoop::offsets;
namespace ue = sifucoop::ue;

std::uintptr_t g_module_base = 0;

// ---------------------------------------------------------------------------
// Enemy enumeration (UGameplayStatics::GetAllActorsOfClass).

struct TArrayRaw {
    void** data = nullptr;
    std::int32_t num = 0;
    std::int32_t max = 0;
};

using GetAllActorsFn = void(__fastcall*)(const ue::UObject* world_context,
                                         void* actor_class, TArrayRaw* out);
using StaticClassFn = void*(__fastcall*)();

GetAllActorsFn g_get_all_actors = nullptr;
StaticClassFn g_fighting_character_class = nullptr;
TArrayRaw g_actors;
// GetAllActorsOfClass walks the whole actor set and allocates, and re-filtering
// the roster costs one K2_GetActorLocation (ProcessEvent) per actor -- doing
// either every tick stutters. Rescan at most every 400ms; between scans the
// chosen target is revalidated through direct function pointers only.
DWORD g_next_roster_ms = 0;
ue::UObject* g_cached_enemy = nullptr;

// ---------------------------------------------------------------------------
// Attack template capture (same layout orders.cpp uses: depth 0x40, tree 0x48,
// index 0x50 over a 192-byte delayed action).

constexpr int kOffsetDepth = 0x40;
constexpr int kOffsetTree = 0x48;
constexpr int kOffsetIndex = 0x50;
constexpr std::size_t kDelayedActionSize = 192;

std::uint8_t g_attack_template[kDelayedActionSize] = {};
bool g_have_template = false;
std::int32_t g_last_index = 0;
std::int32_t g_last_depth = 0;
char g_last_tree_path[256] = {};

bool LooksLikeUObject(const void* object) {
    if (!object) return false;
    const auto vtable = *reinterpret_cast<const std::uintptr_t*>(object);
    return vtable >= g_module_base && vtable - g_module_base <= 0x10000000u;
}

ue::UObject* LocalPlayerAttackComponent() {
    ue::UObject* world = ue::GetWorld();
    ue::UObject* local = world ? ue::GetPlayerCharacter(world, 0) : nullptr;

    static ue::UObject* cached_world = nullptr;
    static ue::UObject* cached_pawn = nullptr;
    static ue::UObject* cached_component = nullptr;

    if (local != cached_pawn || world != cached_world) {
        cached_world = world;
        cached_pawn = local;
        cached_component = local ? ResolveFighter(local).attack : nullptr;
    }
    return cached_component;
}

extern "C" void* g_prepare_attack_trampoline = nullptr;

extern "C" void on_prepare_attack(void* self, const void* delayed_action) {
    if (!delayed_action) return;
    if (self != LocalPlayerAttackComponent()) return;
    if (!ue::RangeReadable(delayed_action, kDelayedActionSize)) return;

    const auto* bytes = static_cast<const std::uint8_t*>(delayed_action);
    auto* tree = *reinterpret_cast<ue::UObject* const*>(bytes + kOffsetTree);
    if (!LooksLikeUObject(tree)) return;

    std::memcpy(g_attack_template, bytes, kDelayedActionSize);
    g_last_index = *reinterpret_cast<const std::int32_t*>(bytes + kOffsetIndex);
    g_last_depth = *reinterpret_cast<const std::int32_t*>(bytes + kOffsetDepth);
    ue::GetObjectPathName(tree, g_last_tree_path, sizeof(g_last_tree_path));
    g_have_template = true;

    static unsigned long long count = 0;
    if (++count <= 8) {
        SC_LOG("fight: captured player move #%llu index=0x%X depth=%d tree=%s",
               count, g_last_index, g_last_depth, g_last_tree_path);
    }
}

asm(".globl fight_prepare_attack_detour\n"
    "fight_prepare_attack_detour:\n"
    "  sub  $0x48, %rsp\n"
    "  mov  %rcx, 0x20(%rsp)\n"
    "  mov  %rdx, 0x28(%rsp)\n"
    "  mov  %r8,  0x30(%rsp)\n"
    "  mov  %r9,  0x38(%rsp)\n"
    "  call on_prepare_attack\n"
    "  mov  0x20(%rsp), %rcx\n"
    "  mov  0x28(%rsp), %rdx\n"
    "  mov  0x30(%rsp), %r8\n"
    "  mov  0x38(%rsp), %r9\n"
    "  add  $0x48, %rsp\n"
    "  jmp  *g_prepare_attack_trampoline(%rip)\n");

extern "C" void fight_prepare_attack_detour();

// ---------------------------------------------------------------------------
// Combo selector override + next-attack target redirect (inject window only).

using GeNextAttackIDFn = int(__fastcall*)(const void* self, const void* character,
                                          const void* combo, unsigned int transition,
                                          void* trace);
GeNextAttackIDFn g_original_next_attack_id = nullptr;

using SetNextAttackTargetFn = void(__fastcall*)(void* attack_component, void* target);
SetNextAttackTargetFn g_original_set_next_attack_target = nullptr;

using PrepareAttackFn = unsigned char(__fastcall*)(void* self, const void* delayed_action);

const void* g_forced_character = nullptr;
int g_forced_attack_id = -1;
void* g_inject_component = nullptr;
void* g_inject_target = nullptr;

int __fastcall GeNextAttackIDHook(const void* self, const void* character,
                                  const void* combo, unsigned int transition,
                                  void* trace) {
    if (g_forced_attack_id >= 0 && character == g_forced_character) {
        const int forced = g_forced_attack_id;
        g_forced_attack_id = -1;
        g_forced_character = nullptr;
        return forced;
    }
    return g_original_next_attack_id(self, character, combo, transition, trace);
}

void __fastcall SetNextAttackTargetHook(void* attack_component, void* target) {
    if (attack_component == g_inject_component && g_inject_target) {
        target = g_inject_target;
    }
    g_original_set_next_attack_target(attack_component, target);
}

}  // namespace

void InitFight(std::uintptr_t base) {
    g_module_base = base;

    if (offsets::UGameplayStatics_GetAllActorsOfClass != 0) {
        g_get_all_actors = reinterpret_cast<GetAllActorsFn>(
            base + offsets::UGameplayStatics_GetAllActorsOfClass);
    }
    if (offsets::AFightingCharacter_StaticClass != 0) {
        g_fighting_character_class = reinterpret_cast<StaticClassFn>(
            base + offsets::AFightingCharacter_StaticClass);
    }
    SC_LOG("fight: enemy roster %s",
           g_get_all_actors && g_fighting_character_class ? "available"
                                                          : "UNAVAILABLE on this build");

    if (MH_Initialize() != MH_OK) {
        SC_LOG("fight: MH_Initialize failed -- attacks disabled");
        return;
    }

    bool hooks_ok = true;

    auto* prepare = reinterpret_cast<void*>(
        base + offsets::UAttackComponent_PrepareToLaunchAttack);
    if (offsets::UAttackComponent_PrepareToLaunchAttack != 0 &&
        MH_CreateHook(prepare, reinterpret_cast<void*>(&fight_prepare_attack_detour),
                      &g_prepare_attack_trampoline) == MH_OK &&
        MH_EnableHook(prepare) == MH_OK) {
        SC_LOG("fight: PrepareToLaunchAttack hook ACTIVE at %p (trampoline %p)",
               prepare, g_prepare_attack_trampoline);
    } else {
        hooks_ok = false;
        SC_LOG("fight: PrepareToLaunchAttack hook FAILED -- no template capture");
    }

    auto* selector =
        reinterpret_cast<void*>(base + offsets::FComboTransitions_GeNextAttackID);
    if (offsets::FComboTransitions_GeNextAttackID != 0 &&
        MH_CreateHook(selector, reinterpret_cast<void*>(&GeNextAttackIDHook),
                      reinterpret_cast<void**>(&g_original_next_attack_id)) == MH_OK &&
        MH_EnableHook(selector) == MH_OK) {
        SC_LOG("fight: move selector hook ACTIVE at %p", selector);
    } else {
        hooks_ok = false;
        SC_LOG("fight: move selector hook FAILED -- forced moves unavailable");
    }

    auto* set_next_target = reinterpret_cast<void*>(
        base + offsets::UAttackComponent_SetNextAttackTarget);
    if (offsets::UAttackComponent_SetNextAttackTarget != 0 &&
        MH_CreateHook(set_next_target, reinterpret_cast<void*>(&SetNextAttackTargetHook),
                      reinterpret_cast<void**>(&g_original_set_next_attack_target)) == MH_OK &&
        MH_EnableHook(set_next_target) == MH_OK) {
        SC_LOG("fight: attack target hook ACTIVE at %p", set_next_target);
    } else {
        hooks_ok = false;
        SC_LOG("fight: attack target hook FAILED -- attacks keep component lock");
    }

    if (!hooks_ok) {
        SC_LOG("fight: incomplete -- companion will chase but not strike");
    }
}

void ResetFightForWorld() {
    g_have_template = false;
    g_last_tree_path[0] = 0;
    g_forced_character = nullptr;
    g_forced_attack_id = -1;
    g_inject_component = nullptr;
    g_inject_target = nullptr;
    g_next_roster_ms = 0;
    g_actors = {};
    g_cached_enemy = nullptr;
}

bool FightReady() { return g_have_template; }

// Cheap revalidation: direct function pointers only, no ProcessEvent calls,
// so it is safe to run on the cached target every tick.
bool IsValidEnemy(ue::UObject* actor, ue::UObject* ex_a, ue::UObject* ex_b,
                  int player_faction) {
    if (!actor || actor == ex_a || actor == ex_b) return false;
    if (!ue::IsValidObject(actor)) return false;
    const int faction = GetFaction(actor);
    if (player_faction >= 0 && faction >= 0 && faction == player_faction) return false;
    Fighter fighter = ResolveFighter(actor);
    if (fighter.health && (IsDead(fighter) || IsDown(fighter))) return false;
    return true;
}

ue::UObject* PickNearestEnemy(const ue::FVector& from, ue::UObject* ex_a,
                              ue::UObject* ex_b, float max_dist) {
    if (!g_get_all_actors || !g_fighting_character_class) return nullptr;

    const int player_faction = ex_a ? GetFaction(ex_a) : -1;
    const DWORD now = GetTickCount();

    // Fresh enough: ride the cached target while it still validates. A null
    // cache in the window means the last scan found nobody -- returning here
    // is what keeps enemy-free areas (the hideout) from rescanning per tick.
    if (now < g_next_roster_ms) {
        if (g_cached_enemy && IsValidEnemy(g_cached_enemy, ex_a, ex_b, player_faction)) {
            return g_cached_enemy;
        }
        g_cached_enemy = nullptr;
        return nullptr;
    }

    ue::UObject* world = ue::GetWorld();
    if (!world) return nullptr;
    g_next_roster_ms = now + 400;
    g_actors.num = 0; // engine appends; resetting reuses the buffer
    g_get_all_actors(world, g_fighting_character_class(), &g_actors);
    if (!g_actors.data || g_actors.num <= 0) return nullptr;

    ue::UObject* best = nullptr;
    float best_d = max_dist;
    const int count = g_actors.num < 128 ? g_actors.num : 128;
    for (int i = 0; i < count; ++i) {
        ue::UObject* actor = static_cast<ue::UObject*>(g_actors.data[i]);
        if (!IsValidEnemy(actor, ex_a, ex_b, player_faction)) continue;
        ue::FVector pos = {};
        if (!ue::GetActorLocation(actor, &pos)) continue;
        if (IsPooled(pos)) continue; // parked far away in the void
        const float dx = pos.X - from.X;
        const float dy = pos.Y - from.Y;
        const float dist = sqrtf(dx * dx + dy * dy);
        if (dist < best_d) {
            best_d = dist;
            best = actor;
        }
    }
    g_cached_enemy = best;
    return best;
}

bool CompanionAttack(ue::UObject* actor, ue::UObject* target) {
    if (!actor || !g_have_template || !g_prepare_attack_trampoline) return false;

    Fighter fighter = ResolveFighter(actor);
    if (!fighter.attack) return false;

    ue::UObject* tree = GetDefaultCombo(fighter);
    if (!tree && g_last_tree_path[0]) {
        wchar_t wide_path[256] = {};
        MultiByteToWideChar(CP_UTF8, 0, g_last_tree_path, -1, wide_path, 256);
        tree = ue::FindObjectByPath(wide_path);
    }
    if (!tree) return false;

    alignas(16) std::uint8_t rebuilt[kDelayedActionSize];
    std::memcpy(rebuilt, g_attack_template, kDelayedActionSize);
    *reinterpret_cast<ue::UObject**>(rebuilt + kOffsetTree) = tree;
    *reinterpret_cast<std::int32_t*>(rebuilt + kOffsetIndex) = g_last_index;
    *reinterpret_cast<std::int32_t*>(rebuilt + kOffsetDepth) = g_last_depth;

    g_forced_character = actor;
    g_forced_attack_id = g_last_index;
    g_inject_component = fighter.attack;
    g_inject_target = target;

    auto prepare = reinterpret_cast<PrepareAttackFn>(g_prepare_attack_trampoline);
    prepare(fighter.attack, rebuilt);

    g_forced_character = nullptr;
    g_forced_attack_id = -1;
    g_inject_component = nullptr;
    g_inject_target = nullptr;
    return true;
}

}
