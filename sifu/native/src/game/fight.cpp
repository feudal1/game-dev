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
// Sifu's own lock-on marker: hostiles carry a TargetableActorComponent,
// the player and player-class clones do not. Faction is useless offline
// (every FightingCharacter reports 0), so this is the real enemy test.
using GetTargetableFn = ue::UObject*(__fastcall*)(const ue::UObject*);
GetTargetableFn g_get_targetable = nullptr;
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

// The delayed action is rebuilt per swing: tree/index/depth come from the
// move identity below, the surrounding bytes from a template captured THIS
// session. A blob persisted across processes carries dead pointers into a
// previous run (sanitized or not, the engine validates more than 3 fields),
// so the save file only stores the identity -- never the raw struct.
std::uint8_t g_attack_template[kDelayedActionSize] = {};
bool g_have_template = false; // set only by an in-session capture
std::int32_t g_move_index = -1; // the attack to replay (-1 = nothing known)
std::int32_t g_move_depth = 0;
char g_move_tree[256] = {};

// Who supplied the current session template bytes: 0 = none, 1 = borrowed
// from another character, 2 = the local player. The move identity itself
// may come from the save file independent of these bytes.
int g_template_source = 0;
// A player capture is marked dirty and flushed to disk on the fight tick
// cadence -- writing the file inside the attack hook would hitch every punch.
bool g_move_dirty = false;
// What the file on disk already holds -- recapturing the same move does not
// rewrite it (attack spam used to flush + log every swing).
std::int32_t g_persisted_index = -1;
std::int32_t g_persisted_depth = -1;
char g_persisted_tree[256] = {};

// %LOCALAPPDATA%\Sifu\Saved\Logs always exists by the time the fight path runs
// (log::Open made it at attach), so the save rides that folder.
bool BuildMovePath(char* out, DWORD size) {
    char local[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", local, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    snprintf(out, size, "%s\\Sifu\\Saved\\Logs\\gamebuddy_move.bin", local);
    return true;
}

constexpr std::uint32_t kMoveMagic = 0x314D4247; // 'GBM1'
struct SavedMove {
    std::uint32_t magic;
    std::uint32_t version;
    char tree_path[256];
    std::int32_t index;
    std::int32_t depth;
    std::uint8_t blob[kDelayedActionSize]; // legacy field -- ignored on load
};

void PersistMove() {
    char path[MAX_PATH] = {};
    if (!BuildMovePath(path, sizeof(path))) return;
    SavedMove rec = {};
    rec.magic = kMoveMagic;
    rec.version = 1;
    lstrcpynA(rec.tree_path, g_move_tree, sizeof(rec.tree_path));
    rec.index = g_move_index;
    rec.depth = g_move_depth;
    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(f, &rec, sizeof(rec), &written, nullptr);
    CloseHandle(f);
    g_persisted_index = g_move_index;
    g_persisted_depth = g_move_depth;
    lstrcpynA(g_persisted_tree, g_move_tree, sizeof(g_persisted_tree));
}

bool g_load_attempted = false;
// Restores the move IDENTITY only. The raw delayed-action blob in the file
// is process-dead data; a session-fresh struct is captured on the next
// observed attack (borrowed or the player's) and the saved identity rides it.
void TryLoadSavedMove() {
    if (g_load_attempted) return;
    g_load_attempted = true;
    char path[MAX_PATH] = {};
    if (!BuildMovePath(path, sizeof(path))) return;
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    SavedMove rec = {};
    DWORD got = 0;
    ReadFile(f, &rec, sizeof(rec), &got, nullptr);
    CloseHandle(f);
    if (got != sizeof(rec) || rec.magic != kMoveMagic || !rec.tree_path[0]) return;
    lstrcpynA(g_move_tree, rec.tree_path, sizeof(g_move_tree));
    g_move_index = rec.index;
    g_move_depth = rec.depth;
    g_persisted_index = g_move_index;
    g_persisted_depth = g_move_depth;
    lstrcpynA(g_persisted_tree, g_move_tree, sizeof(g_persisted_tree));
    SC_LOG("fight: restored saved move index=0x%X depth=%d tree=%s "
           "(arms on the next captured attack)",
           g_move_index, g_move_depth, g_move_tree);
}

bool LooksLikeUObject(const void* object) {
    if (!object || !ue::RangeReadable(object, 8)) return false;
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
    ue::UObject* player_comp = LocalPlayerAttackComponent();
    const bool from_player = (self == player_comp);
    // Non-player captures exist to supply session-fresh delayed-action
    // bytes. They fill in whenever the template is empty -- including under
    // a restored move identity, whose bytes would otherwise never arrive.
    // The vtable check matters: PrepareToLaunchAttack is called on several
    // component classes and only a true UAttackComponent carries this
    // layout; reading +0x48 as a tree pointer elsewhere is a wild pointer.
    if (!from_player) {
        if (g_have_template || !player_comp) return;
        if (*reinterpret_cast<const std::uintptr_t*>(self) !=
            *reinterpret_cast<const std::uintptr_t*>(player_comp)) return;
    }
    if (!ue::RangeReadable(delayed_action, kDelayedActionSize)) return;

    const auto* bytes = static_cast<const std::uint8_t*>(delayed_action);
    auto* tree = *reinterpret_cast<ue::UObject* const*>(bytes + kOffsetTree);
    if (!LooksLikeUObject(tree)) return;

    std::memcpy(g_attack_template, bytes, kDelayedActionSize);
    g_have_template = true;

    if (from_player) {
        g_template_source = 2;
        g_move_index = *reinterpret_cast<const std::int32_t*>(bytes + kOffsetIndex);
        g_move_depth = *reinterpret_cast<const std::int32_t*>(bytes + kOffsetDepth);
        ue::GetObjectPathName(tree, g_move_tree, sizeof(g_move_tree));
        // Same move already on disk? Keep it -- dirty only on a real change.
        if (g_move_index != g_persisted_index || g_move_depth != g_persisted_depth ||
            lstrcmpA(g_move_tree, g_persisted_tree) != 0) {
            g_move_dirty = true; // flushed on the fight tick, not inside this hook
        }
        static unsigned long long count = 0;
        if (++count <= 8) {
            SC_LOG("fight: captured player move #%llu index=0x%X depth=%d tree=%s",
                   count, g_move_index, g_move_depth, g_move_tree);
        }
    } else {
        g_template_source = 1;
        if (g_move_index < 0) {
            g_move_index = *reinterpret_cast<const std::int32_t*>(bytes + kOffsetIndex);
            g_move_depth = *reinterpret_cast<const std::int32_t*>(bytes + kOffsetDepth);
            ue::GetObjectPathName(tree, g_move_tree, sizeof(g_move_tree));
            SC_LOG("fight: borrowed move index=0x%X depth=%d tree=%s",
                   g_move_index, g_move_depth, g_move_tree);
        } else {
            SC_LOG("fight: session template armed for saved move index=0x%X",
                   g_move_index);
        }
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

// UAttackComponent::LaunchAttack fires when a prepared attack actually
// starts on a body -- watching it for the companion's component separates
// "prepare rejected" from "launched but invisible".
using LaunchAttackFn = void(__fastcall*)(void* self, const void* order_ref,
                                         unsigned int quadrant, unsigned int flag);
LaunchAttackFn g_original_launch_attack = nullptr;
void* g_diag_attack_comp = nullptr;

void __fastcall LaunchAttackHook(void* self, const void* order_ref,
                                 unsigned int quadrant, unsigned int flag) {
    if (self && self == g_diag_attack_comp) {
        SC_LOG("fight: attack LAUNCHED on companion (quadrant=%u flag=%u)",
               quadrant & 0xFF, flag & 0xFF);
    }
    g_original_launch_attack(self, order_ref, quadrant, flag);
}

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
    if (offsets::UTargetableActorHelper_GetTargetableActorComponent != 0) {
        g_get_targetable = reinterpret_cast<GetTargetableFn>(
            base + offsets::UTargetableActorHelper_GetTargetableActorComponent);
    }
    SC_LOG("fight: enemy roster %s (targetable marker %s)",
           g_get_all_actors && g_fighting_character_class ? "available"
                                                          : "UNAVAILABLE on this build",
           g_get_targetable ? "resolved" : "missing -- class-compare fallback");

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

    // Diagnostic only -- attacks still work if this hook fails to land.
    auto* launch = reinterpret_cast<void*>(base + offsets::UAttackComponent_LaunchAttack);
    if (offsets::UAttackComponent_LaunchAttack != 0 &&
        MH_CreateHook(launch, reinterpret_cast<void*>(&LaunchAttackHook),
                      reinterpret_cast<void**>(&g_original_launch_attack)) == MH_OK &&
        MH_EnableHook(launch) == MH_OK) {
        SC_LOG("fight: LaunchAttack watch hook ACTIVE at %p", launch);
    } else {
        SC_LOG("fight: LaunchAttack watch hook unavailable -- no launch telemetry");
    }

    if (!hooks_ok) {
        SC_LOG("fight: incomplete -- companion will chase but not strike");
    }
}

void ResetFightForWorld() {
    g_have_template = false;
    g_move_index = -1;
    g_move_depth = 0;
    g_move_tree[0] = 0;
    g_forced_character = nullptr;
    g_forced_attack_id = -1;
    g_inject_component = nullptr;
    g_inject_target = nullptr;
    g_diag_attack_comp = nullptr;
    if (g_move_dirty) {
        g_move_dirty = false;
        PersistMove();
    }
    g_next_roster_ms = 0;
    g_actors = {};
    g_cached_enemy = nullptr;
    g_template_source = 0;
    g_load_attempted = false;
}

bool FightReady() {
    if (g_move_index < 0) TryLoadSavedMove();
    return g_have_template && g_move_index >= 0;
}

// Cheap per-tick hook from the companion drive loop: flush a captured player
// move to disk on our own cadence instead of inside the attack hook.
void TickFight() {
    if (g_move_dirty) {
        g_move_dirty = false;
        PersistMove();
        static int saved_logs = 0;
        if (++saved_logs <= 5) {
            SC_LOG("fight: move saved for next session");
        }
    }
}

// Hostility test: the lock-on TargetableActorComponent is the game's own
// "this can be fought" mark. Faction is useless offline (every actor reads
// 0), so when the helper resolves we trust the component; otherwise fall
// back to class identity -- anything not the player's class is fair game.
bool IsHostileByMarker(ue::UObject* actor, ue::UObject* ex_a) {
    if (g_get_targetable) {
        return g_get_targetable(actor) != nullptr;
    }
    if (ex_a) {
        const auto class_of = [](const ue::UObject* o) {
            return *reinterpret_cast<void* const*>(
                reinterpret_cast<std::uintptr_t>(o) + 0x10);
        };
        if (class_of(actor) == class_of(ex_a)) return false;
    }
    return true;
}

// Cheap revalidation: direct function pointers only, no ProcessEvent calls,
// so it is safe to run on the cached target every tick.
bool IsValidEnemy(ue::UObject* actor, ue::UObject* ex_a, ue::UObject* ex_b) {
    if (!actor || actor == ex_a || actor == ex_b) return false;
    if (!ue::IsValidObject(actor)) return false;
    if (!IsHostileByMarker(actor, ex_a)) return false;
    Fighter fighter = ResolveFighter(actor);
    if (fighter.health && (IsDead(fighter) || IsDown(fighter))) return false;
    return true;
}

ue::UObject* PickNearestEnemy(const ue::FVector& from, ue::UObject* ex_a,
                              ue::UObject* ex_b, float max_dist) {
    if (!g_get_all_actors || !g_fighting_character_class) return nullptr;

    const DWORD now = GetTickCount();

    // Fresh enough: ride the cached target while it still validates. A null
    // cache in the window means the last scan found nobody -- returning here
    // is what keeps enemy-free areas (the hideout) from rescanning per tick.
    if (now < g_next_roster_ms) {
        if (g_cached_enemy && IsValidEnemy(g_cached_enemy, ex_a, ex_b)) {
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
    int total = 0, not_hostile = 0, dead = 0, pooled = 0, too_far = 0, rejected = 0;
    const int count = g_actors.num < 128 ? g_actors.num : 128;
    for (int i = 0; i < count; ++i) {
        ue::UObject* actor = static_cast<ue::UObject*>(g_actors.data[i]);
        if (!actor || actor == ex_a || actor == ex_b || !ue::IsValidObject(actor)) {
            ++rejected;
            continue;
        }
        ++total;
        if (!IsHostileByMarker(actor, ex_a)) {
            ++not_hostile;
            continue;
        }
        Fighter fighter = ResolveFighter(actor);
        if (fighter.health && (IsDead(fighter) || IsDown(fighter))) {
            ++dead;
            continue;
        }
        ue::FVector pos = {};
        if (!ue::GetActorLocation(actor, &pos)) continue;
        if (IsPooled(pos)) {
            ++pooled; // parked far away in the void
            continue;
        }
        const float dx = pos.X - from.X;
        const float dy = pos.Y - from.Y;
        const float dist = sqrtf(dx * dx + dy * dy);
        if (dist >= max_dist) {
            ++too_far;
            continue;
        }
        if (dist < best_d) {
            best_d = dist;
            best = actor;
        }
    }
    if (!best) {
        static DWORD last_empty_log = 0;
        if (now - last_empty_log > 10000) {
            last_empty_log = now;
            SC_LOG("fight: scan empty -- actors=%d nothostile=%d dead=%d pooled=%d far=%d rejected=%d",
                   total, not_hostile, dead, pooled, too_far, rejected);
        }
    }
    g_cached_enemy = best;
    return best;
}

bool CompanionAttack(ue::UObject* actor, ue::UObject* target) {
    if (!actor || !g_have_template || !g_prepare_attack_trampoline) return false;

    Fighter fighter = ResolveFighter(actor);
    if (!fighter.attack) return false;

    // The tree the move was captured on owns the attack index; resolving it
    // by path first keeps borrowed (non-player-tree) templates replayable.
    ue::UObject* tree = nullptr;
    if (g_move_tree[0]) {
        wchar_t wide_path[256] = {};
        MultiByteToWideChar(CP_UTF8, 0, g_move_tree, -1, wide_path, 256);
        tree = ue::FindObjectByPath(wide_path);
    }
    if (!tree) tree = GetDefaultCombo(fighter);
    if (!tree) return false;

    alignas(16) std::uint8_t rebuilt[kDelayedActionSize];
    std::memcpy(rebuilt, g_attack_template, kDelayedActionSize);
    *reinterpret_cast<ue::UObject**>(rebuilt + kOffsetTree) = tree;
    *reinterpret_cast<std::int32_t*>(rebuilt + kOffsetIndex) = g_move_index;
    *reinterpret_cast<std::int32_t*>(rebuilt + kOffsetDepth) = g_move_depth;

    g_forced_character = actor;
    g_forced_attack_id = g_move_index;
    g_inject_component = fighter.attack;
    g_inject_target = target;
    g_diag_attack_comp = fighter.attack;

    auto prepare = reinterpret_cast<PrepareAttackFn>(g_prepare_attack_trampoline);
    const unsigned char ok = prepare(fighter.attack, rebuilt);

    g_forced_character = nullptr;
    g_forced_attack_id = -1;
    g_inject_component = nullptr;
    g_inject_target = nullptr;

    if (!ok) {
        static unsigned long long rejected = 0;
        if (++rejected <= 10) {
            SC_LOG("fight: prepare REJECTED #%llu (comp=%p index=0x%X depth=%d)",
                   rejected, static_cast<void*>(fighter.attack), g_move_index,
                   g_move_depth);
        }
        return false;
    }
    return true;
}

}
