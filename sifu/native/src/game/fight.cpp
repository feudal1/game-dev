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
#include "companion.h"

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
// The actor-manager registration that makes a body selectable by enemy AI:
// a spawned clone HAS a TargetableActorComponent but is never registered,
// so enemy attack sweeps pass straight through it -- "怪打不到它".
using RegisterTargetableFn = void(__fastcall*)(ue::UObject*);
RegisterTargetableFn g_register_targetable = nullptr;
// UAttackComponent::SetTarget -- the pointer the hit pipeline actually
// resolves against. BPF_ForceEnemy only steers aggro; enemy swings kept
// aiming at the player because THIS was never retargeted.
using SetAttackTargetFn = void(__fastcall*)(ue::UObject*, ue::UObject*);
SetAttackTargetFn g_set_attack_target = nullptr;

// TWeakObjectPtr {index, serial} at UAttackComponent+0x6B4 is the current
// attack victim; UObject+0xC holds the object's internal index.
constexpr std::uintptr_t kAttackCompTarget = 0x6B4;
std::int32_t InternalIndexOf(const ue::UObject* object) {
    if (!object) return -1;
    std::int32_t index = -1;
    std::memcpy(&index,
                reinterpret_cast<const std::uint8_t*>(object) + 0x0C,
                sizeof(index));
    return index;
}
std::int32_t AttackTargetIndexOf(const ue::UObject* attack_component) {
    if (!attack_component) return -1;
    std::int32_t index = -1, serial = 0;
    const auto* bytes = reinterpret_cast<const std::uint8_t*>(attack_component);
    std::memcpy(&index, bytes + kAttackCompTarget, sizeof(index));
    std::memcpy(&serial, bytes + kAttackCompTarget + 4, sizeof(serial));
    return (index < 0 || serial == 0) ? -1 : index;
}
StaticClassFn g_ai_fighting_class = nullptr;
TArrayRaw g_actors;

// ---------------------------------------------------------------------------
// Enemy aggro (UAIFightingComponent): every AI combatant carries one; the
// player class does not. It doubles as a better hostility marker than the
// lock-on component (which only exists while the enemy is engaged) and lets
// us read/steer who the enemy is currently fighting.
constexpr std::uint8_t kBehaviorAlerted = 3;

ue::UObject* GetAIFightingComponent(ue::UObject* actor) {
    if (!actor || !g_ai_fighting_class) return nullptr;
    struct Params {
        void* ComponentClass;
        ue::UObject* ReturnValue;
    } params = {};
    params.ComponentClass = g_ai_fighting_class();
    if (!ue::CallFunction(actor, L"GetComponentByClass", &params)) return nullptr;
    return params.ReturnValue;
}

// Who this enemy is currently fighting (nullptr = dormant).
ue::UObject* ReadAIEnemy(ue::UObject* ai_fighting) {
    if (!ai_fighting) return nullptr;
    struct Params {
        ue::UObject* ReturnValue;
    } params = {};
    if (!ue::CallFunction(ai_fighting, L"BPF_GetEnemy", &params)) return nullptr;
    return params.ReturnValue;
}

// ---------------------------------------------------------------------------
// AI director: registering the companion as a combat target makes the game
// itself assign enemies to it -- dormant pool fighters get pulled in on
// their own instead of waiting for the player to engage them.
using DirectorRegisterFn = void(__fastcall*)(ue::UObject* director,
                                             ue::UObject* target,
                                             std::uint8_t behavior,
                                             const ue::UObject* instigator);
using DirectorRemoveForTargetFn = void(__fastcall*)(ue::UObject* director,
                                                    const ue::UObject* target,
                                                    ue::UObject* actor);
using DirectorRedistributeFn = void(__fastcall*)(const ue::UObject* target,
                                                  bool immediate,
                                                  std::uint8_t reason);
DirectorRegisterFn g_director_register = nullptr;
DirectorRemoveForTargetFn g_director_remove = nullptr;
DirectorRedistributeFn g_director_redistribute = nullptr;
StaticClassFn g_director_class = nullptr;
DWORD g_next_director_ms = 0;
ue::UObject* g_director = nullptr; // resolved once per world
// Registration dedup: only NEW fighter pointers get registered on each
// pass; the set resets every 30s so dropped registrations self-heal
// without paying 86 calls every cycle.
constexpr int kRegisteredCap = 256;
ue::UObject* g_registered[kRegisteredCap] = {};
int g_registered_count = 0;
DWORD g_registered_reset_ms = 0;
TArrayRaw g_director_actors; // separate buffer -- g_actors holds fighters
// GetAllActorsOfClass walks the whole actor set and allocates, and re-filtering
// the roster costs one K2_GetActorLocation (ProcessEvent) per actor -- doing
// either every tick stutters. Rescan at most every 400ms; between scans the
// chosen target is revalidated through direct function pointers only.
DWORD g_next_roster_ms = 0;
ue::UObject* g_cached_enemy = nullptr;
// Hostile roster: the "who is an AI combatant" marker test is a
// GetComponentByClass ProcessEvent per actor -- sweeping ~86 actors every
// 400ms was a periodic hitch. The hostile set changes slowly, so the marker
// pass runs every 2s; the 400ms refresh only walks the marked subset with
// native vitals reads plus one location call each. The director pass also
// rides this list instead of sweeping on its own.
constexpr int kHostileCap = 96;
ue::UObject* g_hostiles[kHostileCap] = {};
int g_hostile_count = 0;
DWORD g_next_marker_ms = 0;

// Companion identity for mirror diagnostics + redirect: the game may feed
// the player-class clone its own attack orders (input mirroring). Our
// injections go through the trampoline and never re-enter the prepare hook,
// so ANY prepare the hook sees on the companion's component is external.
ue::UObject* g_companion_actor = nullptr;
ue::UObject* g_companion_attack = nullptr;
// Launch calls inside this window count as ours; anything outside came
// from the game itself.
DWORD g_inject_until_ms = 0;
// Counter window: a hit/defense order landing on the companion -- or its
// duel partner throwing an attack order -- opens a short window that lets
// the next swing bypass the regular cadence, so it visibly answers attacks
// instead of trading on a metronome. g_last_swing_ms drives the stall
// provoker: an enemy circling defensively feeds the mirror nothing.
DWORD g_counter_until_ms = 0;
DWORD g_last_swing_ms = 0;

bool IsReactionOrder(unsigned int type) {
    switch (type) {
        case 3:  // Hitted
        case 58: // HittedGeneric
        case 5:  // Avoided
        case 65: // Deflected
        case 2:  // ParryVictim
        case 27: // FallFromPushed
        case 30: // Reaction
        case 10: // KnockedDown
        case 11: // Dizzy
        case 12: // Pushed
        case 33: // AttackEnvVictim
            return true;
        default:
            return false;
    }
}

// ---------------------------------------------------------------------------
// Attack template capture (same layout orders.cpp uses: depth 0x40, tree 0x48,
// index 0x50 over a 192-byte delayed action).

constexpr int kOffsetDepth = 0x40;
constexpr int kOffsetTree = 0x48;
constexpr int kOffsetIndex = 0x50;
constexpr std::size_t kDelayedActionSize = 192;

// The delayed action is rebuilt per swing: tree/index/depth come from the
// picked move below, the surrounding bytes from a template captured THIS
// session. A blob persisted across processes carries dead pointers into a
// previous run, so the save file only stores move identities -- never the
// raw struct.
std::uint8_t g_attack_template[kDelayedActionSize] = {};
bool g_have_template = false; // set only by an in-session capture

// Scratch copy of an enemy's attack-order payload: when its attack-component
// victim slot is pinned on the companion, the order's baked victim is still
// the player, so the hit test whiffs. The original call gets a copy with
// every player-pointer slot repointed at the companion.
constexpr std::size_t kOrderPayloadCopy = 512;
std::uint8_t g_order_scratch[kOrderPayloadCopy] = {};

// Move repertoire: every distinct attack the player throws joins the list
// (and is persisted); borrowed attacks add session-only variety. Each swing
// picks one at random, and some swings skip forcing entirely so the combo
// selector can roam the tree on its own.
struct MoveEntry {
    char tree[256];
    std::int32_t index;
    std::int32_t depth;
    ue::UObject* tree_obj = nullptr; // resolved lazily for selector matching
    // Per-move delayed-action blob, captured THIS session when that exact
    // move was prepared. Replaying a template from a DIFFERENT move with
    // only index/depth patched kept the old montage/asset pointers -- the
    // companion visibly replayed the last captured swing every time.
    std::uint8_t blob[kDelayedActionSize] = {};
    bool has_blob = false;
};
constexpr int kMaxMoves = 12;
MoveEntry g_moves[kMaxMoves] = {};
bool g_move_from_player[kMaxMoves] = {}; // player-taught moves get persisted
// Deep combo links cannot launch standalone -- a depth-N action blob expects
// the chain before it and PrepareToLaunchAttack rejects it cold. Count each
// move's failures and retire it for the session at two strikes so the pick
// converges on moves that actually fire ("只会出第一招": only depth-0 blobs
// ever launched). Session-only, never persisted.
int g_move_fails[kMaxMoves] = {};
int g_move_count = 0;

int FindMove(const char* tree, std::int32_t index, std::int32_t depth) {
    for (int i = 0; i < g_move_count; ++i) {
        if (g_moves[i].index == index && g_moves[i].depth == depth &&
            lstrcmpA(g_moves[i].tree, tree) == 0) return i;
    }
    return -1;
}

// Returns true when the entry was newly added or upgraded to player-taught
// -- the cases that dirty the save file.
bool AddMove(const char* tree, std::int32_t index, std::int32_t depth,
             bool from_player) {
    if (!tree || !tree[0]) return false;
    const int at = FindMove(tree, index, depth);
    if (at >= 0) {
        if (from_player && !g_move_from_player[at]) {
            g_move_from_player[at] = true;
            return true;
        }
        return false;
    }
    if (g_move_count >= kMaxMoves) return false;
    MoveEntry& m = g_moves[g_move_count];
    lstrcpynA(m.tree, tree, sizeof(m.tree));
    m.index = index;
    m.depth = depth;
    g_move_from_player[g_move_count] = from_player;
    ++g_move_count;
    return from_player;
}

// Who supplied the current session template bytes: 0 = none, 1 = borrowed
// from another character, 2 = the local player. The move identity itself
// may come from the save file independent of these bytes.
int g_template_source = 0;
// Only a player-captured template replays through the injected path:
// blobs built by order machinery (mirrored or restored) are bound to their
// dead order objects and get rejected -- the logs showed 10/10 rejects.
// Before the player's first swing the order mirror carries combat instead.
ue::UObject* g_player_actor = nullptr;
// A player capture is marked dirty and flushed to disk on the fight tick
// cadence -- writing the file inside the attack hook would hitch every punch.
bool g_move_dirty = false;

// Tiny LCG -- no <random> needed inside a game hook.
unsigned int NextRand() {
    static unsigned int s = 0;
    if (!s) s = GetTickCount() | 1;
    s = s * 1664525u + 1013904223u;
    return s;
}

// %LOCALAPPDATA%\Sifu\Saved\Logs always exists by the time the fight path runs
// (log::Open made it at attach), so the save rides that folder.
bool BuildMovePath(char* out, DWORD size) {
    char local[MAX_PATH] = {};
    DWORD n = GetEnvironmentVariableA("LOCALAPPDATA", local, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) return false;
    snprintf(out, size, "%s\\Sifu\\Saved\\Logs\\gamebuddy_move.bin", local);
    return true;
}

constexpr std::uint32_t kMoveMagicV1 = 0x314D4247; // 'GBM1' -- single move + dead blob
constexpr std::uint32_t kMoveMagicV2 = 0x324D4247; // 'GBM2' -- move repertoire
struct SavedMoveFile {
    std::uint32_t magic;
    std::uint32_t version;
    std::int32_t count;
    MoveEntry moves[kMaxMoves];
};
struct SavedMoveV1 {
    std::uint32_t magic;
    std::uint32_t version;
    char tree_path[256];
    std::int32_t index;
    std::int32_t depth;
    std::uint8_t blob[kDelayedActionSize];
};

// Only player-taught moves are persisted -- borrowed AI archetypes are
// session spice, not the user's style.
void PersistMove() {
    char path[MAX_PATH] = {};
    if (!BuildMovePath(path, sizeof(path))) return;
    SavedMoveFile rec = {};
    rec.magic = kMoveMagicV2;
    rec.version = 2;
    for (int i = 0; i < g_move_count; ++i) {
        if (!g_move_from_player[i]) continue;
        rec.moves[rec.count++] = g_moves[i];
    }
    HANDLE f = CreateFileA(path, GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS,
                           FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    DWORD written = 0;
    WriteFile(f, &rec, sizeof(rec), &written, nullptr);
    CloseHandle(f);
}

bool g_load_attempted = false;
// Restores the move repertoire only. A session-fresh delayed-action struct
// is captured on the next observed attack and the saved identities ride it.
void TryLoadSavedMove() {
    if (g_load_attempted) return;
    g_load_attempted = true;
    char path[MAX_PATH] = {};
    if (!BuildMovePath(path, sizeof(path))) return;
    HANDLE f = CreateFileA(path, GENERIC_READ, FILE_SHARE_READ, nullptr,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (f == INVALID_HANDLE_VALUE) return;
    SavedMoveFile rec = {};
    DWORD got = 0;
    ReadFile(f, &rec, sizeof(rec), &got, nullptr);
    CloseHandle(f);
    int loaded = 0;
    if (got == sizeof(rec) && rec.magic == kMoveMagicV2) {
        const int n = rec.count < kMaxMoves ? rec.count : kMaxMoves;
        for (int i = 0; i < n; ++i) {
            if (AddMove(rec.moves[i].tree, rec.moves[i].index, rec.moves[i].depth,
                        true)) ++loaded;
        }
    } else if (got == sizeof(SavedMoveV1)) {
        const auto* v1 = reinterpret_cast<const SavedMoveV1*>(&rec);
        if (v1->magic == kMoveMagicV1 && v1->tree_path[0] &&
            AddMove(v1->tree_path, v1->index, v1->depth, true)) ++loaded;
    }
    if (loaded > 0) {
        SC_LOG("fight: restored %d saved move%s (arm on the next captured attack)",
               loaded, loaded == 1 ? "" : "s");
    }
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

// Move injection at the order boundary: when the companion's own component
// prepares an attack -- from ANY order source (mirrored, director-issued,
// whatever) -- rewrite the action's move identity to a random repertoire
// entry that lives on the action's SAME tree. The order pipeline stays
// fully native, but the move that comes out is ours, not a clone.
// Director-issued and other external orders reach the companion's attack
// component with a game-built delayed action. Patching only the identity
// triple left the action's animation payload untouched -- the swing still
// played the order's own (often enemy-archetype) move: "好像有学怪的技能".
// When a blob exists we now overwrite the WHOLE action with a repertoire
// move's own captured action -- the order keeps its native cadence but the
// content is always a player move. No blob yet -> identity patch fallback.
void MutateCompanionAction(void* delayed_action) {
    auto* bytes = static_cast<std::uint8_t*>(delayed_action);
    auto* tree = *reinterpret_cast<ue::UObject**>(bytes + kOffsetTree);
    // The companion's combo tree is overridden to the player's (see
    // SetCompanionActor): an order action already built on that tree IS a
    // real player move the game picked itself -- let it ride, it is the
    // variety the blob path cannot supply. Only rewrite when the action
    // still came in on some other (enemy/archetype) tree.
    const Fighter cf = {g_companion_actor, nullptr, g_companion_attack, nullptr};
    ue::UObject* own_combo = GetDefaultCombo(cf);
    if (own_combo && tree == own_combo) {
        static unsigned long long native_moves = 0;
        if (++native_moves <= 15) {
            std::int32_t idx = 0, dep = 0;
            std::memcpy(&idx, bytes + kOffsetIndex, 4);
            std::memcpy(&dep, bytes + kOffsetDepth, 4);
            SC_LOG("fight: native player-tree order move index=0x%X depth=%d",
                   idx, dep);
        }
        return;
    }
    if (g_move_count <= 0) return;

    int with_blob[kMaxMoves];
    int nb = 0;
    int player_moves[kMaxMoves];
    int np = 0;
    int matches[kMaxMoves];
    int n = 0;
    for (int i = 0; i < g_move_count; ++i) {
        if (!g_moves[i].tree_obj && g_moves[i].tree[0]) {
            wchar_t wide[256] = {};
            MultiByteToWideChar(CP_UTF8, 0, g_moves[i].tree, -1, wide, 256);
            g_moves[i].tree_obj = ue::FindObjectByPath(wide);
        }
        if (g_move_fails[i] >= 2) continue;
        if (g_move_from_player[i] && g_moves[i].tree_obj) {
            player_moves[np++] = i;
            if (g_moves[i].has_blob) with_blob[nb++] = i;
        } else if (n < kMaxMoves && g_moves[i].tree_obj == tree) {
            matches[n++] = i;
        }
    }

    int pick = -1;
    bool whole_blob = false;
    if (nb > 0) {
        pick = with_blob[NextRand() % nb];
        whole_blob = true;
    } else if (np > 0) pick = player_moves[NextRand() % np];
    else if (n > 0) pick = matches[NextRand() % n]; // cold start: any swing
    if (pick < 0) return;

    const MoveEntry& m = g_moves[pick];
    if (whole_blob) {
        std::memcpy(bytes, m.blob, kDelayedActionSize);
    } else {
        if (m.tree_obj != tree) {
            *reinterpret_cast<ue::UObject**>(bytes + kOffsetTree) = m.tree_obj;
        }
        *reinterpret_cast<std::int32_t*>(bytes + kOffsetIndex) = m.index;
        *reinterpret_cast<std::int32_t*>(bytes + kOffsetDepth) = m.depth;
    }
    static unsigned long long mutated = 0;
    if (++mutated <= 12) {
        SC_LOG("fight: companion order move -> %s index=0x%X depth=%d",
               whole_blob ? "blob" : "patched", m.index, m.depth);
    }
}

extern "C" void on_prepare_attack(void* self, const void* delayed_action) {
    if (!delayed_action) return;
    ue::UObject* player_comp = LocalPlayerAttackComponent();
    const bool from_player = (self == player_comp);
    // Our injections travel the trampoline and bypass this hook, so a
    // prepare landing on the companion's component is game-driven input
    // mirroring -- log it, it explains "punches when I punch".
    const bool from_companion = (self == g_companion_attack);
    if (from_companion && ue::RangeReadable(delayed_action, kDelayedActionSize)) {
        // Any order reaching the companion gets our move, not whatever was
        // baked in -- a mirrored enemy order is plumbing, not a script.
        MutateCompanionAction(const_cast<void*>(delayed_action));
    }
    // Non-player captures supply session-fresh delayed-action bytes and
    // extra repertoire entries for variety. The vtable check matters:
    // PrepareToLaunchAttack is called on several component classes and only
    // a true UAttackComponent carries this layout; reading +0x48 as a tree
    // pointer elsewhere is a wild pointer.
    if (!from_player) {
        if (!player_comp) return;
        if (*reinterpret_cast<const std::uintptr_t*>(self) !=
            *reinterpret_cast<const std::uintptr_t*>(player_comp)) return;
    }
    if (!ue::RangeReadable(delayed_action, kDelayedActionSize)) return;

    const auto* bytes = static_cast<const std::uint8_t*>(delayed_action);
    auto* tree = *reinterpret_cast<ue::UObject* const*>(bytes + kOffsetTree);
    if (!LooksLikeUObject(tree)) return;

    TryLoadSavedMove(); // cheap after first call; keeps the repertoire seeded

    // Template blob only from components whose struct replays cleanly on
    // the companion: the player and the companion itself (a player-class
    // clone -- the game builds a real, live delayed action for it). Enemy
    // prepares still feed the repertoire below but must NOT overwrite the
    // template: their blobs were rejected 10/10 and clobbered the good one.
    if (from_player) {
        std::memcpy(g_attack_template, bytes, kDelayedActionSize);
        g_have_template = true;
        g_template_source = 2;
    } else if (from_companion) {
        std::memcpy(g_attack_template, bytes, kDelayedActionSize);
        g_have_template = true;
        if (g_template_source != 2) g_template_source = 3;
    }

    const std::int32_t cap_index =
        *reinterpret_cast<const std::int32_t*>(bytes + kOffsetIndex);
    const std::int32_t cap_depth =
        *reinterpret_cast<const std::int32_t*>(bytes + kOffsetDepth);

    // Fast dedup by pointer: the pathname walk below allocates an FString and
    // climbs the outer chain on every swing -- skip it when this exact
    // (tree,index,depth) is already in the repertoire.
    int mi = -1;
    for (int i = 0; i < g_move_count; ++i) {
        if (g_moves[i].tree_obj == tree && g_moves[i].index == cap_index &&
            g_moves[i].depth == cap_depth) {
            mi = i;
            break;
        }
    }
    // Player captures only: stash the whole delayed action under the move so
    // replays carry that move's REAL animation payload, not a patched
    // template from a different swing. Companion captures are skipped -- by
    // the time they reach here their identity fields were mutated, while the
    // hidden fields still belong to the order's original move.
    if (from_player && mi >= 0 && !g_moves[mi].has_blob) {
        std::memcpy(g_moves[mi].blob, bytes, kDelayedActionSize);
        g_moves[mi].has_blob = true;
    }
    if (mi >= 0) return;

    char cap_tree[256] = {};
    ue::GetObjectPathName(tree, cap_tree, sizeof(cap_tree));

    if (from_player) {
        if (AddMove(cap_tree, cap_index, cap_depth, true)) {
            g_move_dirty = true; // flushed on the fight tick, not inside this hook
        }
        const int ni = FindMove(cap_tree, cap_index, cap_depth);
        if (ni >= 0 && !g_moves[ni].has_blob) {
            g_moves[ni].tree_obj = tree;
            std::memcpy(g_moves[ni].blob, bytes, kDelayedActionSize);
            g_moves[ni].has_blob = true;
        }
        static unsigned long long count = 0;
        if (++count <= 8) {
            SC_LOG("fight: captured player move #%llu index=0x%X depth=%d tree=%s",
                   count, cap_index, cap_depth, cap_tree);
        }
    } else {
        if (AddMove(cap_tree, cap_index, cap_depth, false)) {
            if (!from_companion) {
                SC_LOG("fight: borrowed move index=0x%X depth=%d tree=%s",
                       cap_index, cap_depth, cap_tree);
            }
        } else {
            static bool armed_logged = false;
            if (!armed_logged) {
                armed_logged = true;
                SC_LOG("fight: session template armed (%d moves known)",
                       g_move_count);
            }
        }
    }
    // Pin the object pointer on the repertoire entry so repeat swings take
    // the pointer-fast path above.
    const int at = FindMove(cap_tree, cap_index, cap_depth);
    if (at >= 0) g_moves[at].tree_obj = tree;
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
    if (self && (self == g_diag_attack_comp || self == g_companion_attack)) {
        // inside the inject window = our replay; outside = the game driving
        // the clone on its own (input mirror).
        const bool ours = static_cast<LONG>(GetTickCount() - g_inject_until_ms) < 0;
        SC_LOG("fight: attack LAUNCHED on companion %s (quadrant=%u flag=%u)",
               ours ? "OURS" : "EXTERNAL", quadrant & 0xFF, flag & 0xFF);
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
    int result = 0;
    const char* src = "orig";
    if (g_forced_attack_id >= 0 && character == g_forced_character) {
        result = g_forced_attack_id;
        g_forced_attack_id = -1;
        g_forced_character = nullptr;
        src = "forced";
    } else if (character == g_companion_actor && g_move_count > 0) {
        // The companion's own selector calls (game-driven or otherwise): pick a
        // random repertoire move that lives on THIS combo tree, so director or
        // naturally-chosen swings still come out varied.
        int matches[kMaxMoves];
        int n = 0;
        for (int i = 0; i < g_move_count && n < kMaxMoves; ++i) {
            if (!g_moves[i].tree_obj && g_moves[i].tree[0]) {
                wchar_t wide[256] = {};
                MultiByteToWideChar(CP_UTF8, 0, g_moves[i].tree, -1, wide, 256);
                g_moves[i].tree_obj = ue::FindObjectByPath(wide);
            }
            if (g_moves[i].tree_obj == combo) matches[n++] = i;
        }
        if (n > 0) {
            result = g_moves[matches[NextRand() % n]].index;
            src = "companion";
        } else {
            result = g_original_next_attack_id(self, character, combo, transition, trace);
        }
    } else {
        result = g_original_next_attack_id(self, character, combo, transition, trace);
    }
    // "只会出最后一招" diagnosis: is the companion's selector even matching
    // our branches, and what id comes out?
    static unsigned long long sel = 0;
    if (++sel <= 20) {
        SC_LOG("sel #%llu char=%p (comp=%p) src=%s id=0x%X",
               sel, character, static_cast<void*>(g_companion_actor), src, result);
    }
    return result;
}

void __fastcall SetNextAttackTargetHook(void* attack_component, void* target) {
    if (attack_component == g_inject_component && g_inject_target) {
        target = g_inject_target;
    } else if (attack_component == g_companion_attack && g_cached_enemy) {
        // A mirrored/external swing would aim at whatever the clone's
        // component fancies -- possibly the player. Redirect at our hostile.
        target = g_cached_enemy;
    }
    g_original_set_next_attack_target(attack_component, target);
}

// ---------------------------------------------------------------------------
// AFightingCharacter::PlayOrder -- every order a fighter executes flows
// through here (attack=0, dodge, hitted, ...). An ENEMY's live attack order
// can be replayed verbatim on the companion: the order's own OnStart builds
// a real delayed action, so the swing launches natively -- no captured
// template needed. Bonus: that prepare lands on the companion's player-class
// component and arms the template for the injected path from then on.
// Replaying PLAYER orders is deliberately skipped -- the companion must not
// shadow the player's rhythm.

using PlayOrderFn = unsigned char(__fastcall*)(void* self, unsigned int order_type,
                                               const void* net_order_struct,
                                               const void* play_order_infos);
PlayOrderFn g_original_play_order = nullptr;

// Native AI attack path (SifuCoop's ApplyEnemyAttack): the enemy's own
// FAIAttackHandler builds a real delayed action, and UAttackBTTask::
// LaunchAttack executes it on whatever character/attack component it is
// given -- the order object it creates is freshly built for that character,
// so nothing is shared with the enemy the way the order mirror was. Needs
// no captured template at all.
using LaunchAIAttackFn = unsigned char(__fastcall*)(void* character,
                                                    void* attack_component,
                                                    void* blackboard,
                                                    void* ai_fighting_component);
using GetAttackHandlerFn = void*(__fastcall*)(void* ai_fighting_component);
using PrepareNextAIAttackFn = unsigned char(__fastcall*)(void* attack_handler);
LaunchAIAttackFn g_launch_ai_attack = nullptr;
GetAttackHandlerFn g_get_attack_handler = nullptr;
PrepareNextAIAttackFn g_prepare_next_ai_attack = nullptr;

ue::UObject* LocalPlayer() {
    // The companion drive loop pushes the pawn every tick via SetPlayerActor,
    // so this hot order path never re-queries the world. Lazy fallback covers
    // orders arriving before the first tick.
    if (!g_player_actor) {
        ue::UObject* world = ue::GetWorld();
        g_player_actor = world ? ue::GetPlayerCharacter(world, 0) : nullptr;
    }
    return g_player_actor;
}

unsigned char __fastcall PlayOrderHook(void* self, unsigned int order_type,
                                       const void* net_order_struct,
                                       const void* play_order_infos) {
    const unsigned int type = order_type & 0xFF;
    static unsigned long long count = 0;
    if (++count <= 40) {
        const char* who = "other";
        if (self == g_companion_actor) who = "companion";
        else if (self == LocalPlayer()) who = "PLAYER";
        SC_LOG("order: #%llu %s type=%u net=%p infos=%p", count, who, type,
               net_order_struct, play_order_infos);
    }
    if (self == g_companion_actor) {
        // Companion's own orders: an attack order IS a swing; a hit/defense
        // reaction opens the counter window. Companion order-type telemetry
        // stays on while we learn which reactions actually fire (the
        // invincibility flag may suppress some).
        static unsigned long long comp_orders = 0;
        if (++comp_orders <= 60 && type != 37 /* Fidget -- floods */) {
            SC_LOG("order: companion type=%u%s", type,
                   IsReactionOrder(type) ? " [reaction]" : "");
        }
        if (type == 0) {
            g_last_swing_ms = GetTickCount();
            g_counter_until_ms = 0;
        } else if (IsReactionOrder(type)) {
            g_counter_until_ms = GetTickCount() + 900;
        }
        // Permanent hit telemetry: do ANY victim orders ever reach it?
        // (attack=0, combo-end=6 and fidget=37 filtered -- they flood.)
        static unsigned long long hit_orders = 0;
        if (type != 0 && type != 6 && type != 37 && ++hit_orders <= 200) {
            SC_LOG("order: companion VICTIM type=%u", type);
        }
        // Enemy swings now AIM at the companion (pinned attack-component
        // slot) but resolve "Avoided" -- the order-level hit test still
        // fails, same as SifuCoop's replica puppets that never take local
        // hits. Their fix is ours: fake the presentation. ApplyDamage runs
        // the real damage pipeline (may produce a genuine Hitted order and
        // hit-stop); CLast Hitted is the replica reaction presenter. Health
        // refills each tick anyway, so the damage itself is cosmetic.
        if (type == 5 /* Avoided */) {
            static DWORD last_fake_hit = 0;
            const DWORD now = GetTickCount();
            if (now - last_fake_hit > 250) {
                last_fake_hit = now;
                auto* victim = static_cast<ue::UObject*>(self);
                const Fighter f = ResolveFighter(victim);
                if (f.health) ApplyDamage(f, 5.f);
                // SifuCoop research ranked this "best candidate" for a REAL
                // local impact: three scalars, no structs, no pointers --
                // the victim's own pipeline picks the reaction. Signature
                // (float, bool, float); params swept live.
                struct ImpactParams { float a; bool b; float c; } ip = {15.f, false, 0.f};
                const bool impacted = ue::CallFunction(victim, L"BPF_LaunchImpact", &ip);
                struct HitParams { bool ClientReplicaFastDeath; } hp = {false};
                const bool presented = ue::CallFunction(victim, L"CLast Hitted", &hp);
                static unsigned long long fakes = 0;
                if (++fakes <= 10) {
                    SC_LOG("fight: avoided-swing on companion -> impact=%d presented=%d",
                           impacted ? 1 : 0, presented ? 1 : 0);
                }
            }
        }
    } else if (type == 0 && g_companion_actor && self == g_cached_enemy) {
        // The companion's duel partner throwing an attack also arms the
        // counter -- even when the hit itself produces no reaction order
        // (invincibility suppresses damage, possibly reactions too).
        g_counter_until_ms = GetTickCount() + 900;
    }
    // Victim retarget, on the ENEMY's own order: the attack-component slot
    // is pinned on the companion but the order payload still bakes the
    // player as victim, so the hit test resolves vs the player and whiffs
    // ("怪打不中"). Feed the original call a copy with every player-pointer
    // slot repointed at the companion. This is the enemy's own live order
    // -- every other pointer stays bound to the swinging enemy, which
    // outlives its own attack, so no dead-pointer risk (unlike the deleted
    // cross-actor mirror that replayed the payload on the companion).
    if (type == 0 && self != g_companion_actor && g_companion_actor &&
        net_order_struct && ue::RangeReadable(net_order_struct, kOrderPayloadCopy)) {
        ue::UObject* player = LocalPlayer();
        const Fighter ef = ResolveFighter(static_cast<ue::UObject*>(self));
        if (player && ef.attack &&
            AttackTargetIndexOf(ef.attack) == InternalIndexOf(g_companion_actor)) {
            std::memcpy(g_order_scratch, net_order_struct, kOrderPayloadCopy);
            int swapped = 0;
            for (std::size_t off = 0; off + sizeof(void*) <= kOrderPayloadCopy;
                 off += sizeof(void*)) {
                auto** slot = reinterpret_cast<ue::UObject**>(g_order_scratch + off);
                if (*slot == player) { *slot = g_companion_actor; ++swapped; }
            }
            // No raw player pointer: the victim may ride as a TWeakObjectPtr
            // {index, serial}. Find every int32 matching the player's
            // internal index and log the offsets -- one of them is the baked
            // victim; we patch it with the companion's live weak pair read
            // straight out of the pinned attack-component slot.
            const std::int32_t player_idx = InternalIndexOf(player);
            const std::int32_t comp_idx = InternalIndexOf(g_companion_actor);
            const std::int32_t self_idx = InternalIndexOf(
                static_cast<ue::UObject*>(self));
            const auto* raw = static_cast<const std::uint8_t*>(net_order_struct);
            static unsigned long long probed = 0;
            if (swapped == 0 && player_idx >= 0 && ++probed <= 8) {
                char hits[256] = {};
                int hn = 0;
                ue::FVector pp = {}, ep = {};
                ue::GetActorLocation(player, &pp);
                ue::GetActorLocation(static_cast<ue::UObject*>(self), &ep);
                for (std::size_t off = 0; off + 4 <= kOrderPayloadCopy; off += 4) {
                    std::int32_t v = -1;
                    std::memcpy(&v, raw + off, 4);
                    if (v == player_idx && hn < 60)
                        hn += snprintf(hits + hn, sizeof(hits) - hn, "P@%zX,", off);
                    else if (v == comp_idx && hn < 60)
                        hn += snprintf(hits + hn, sizeof(hits) - hn, "C@%zX,", off);
                    else if (v == self_idx && hn < 60)
                        hn += snprintf(hits + hn, sizeof(hits) - hn, "E@%zX,", off);
                    // Baked positions: the order may store the victim's
                    // world location, not a pointer. Float compare with an
                    // epsilon for transport quantization.
                    float fv = 0.f;
                    std::memcpy(&fv, raw + off, 4);
                    if (hn < 60 && ((fabsf(fv - pp.X) < 1.f && fv != 0.f) ||
                                    (fabsf(fv - pp.Z) < 1.f && fv != 0.f))) {
                        hn += snprintf(hits + hn, sizeof(hits) - hn, "Ppos@%zX,", off);
                    }
                }
                SC_LOG("fight: order victim probe -- p=%d c=%d e=%d at [%s]",
                       player_idx, comp_idx, self_idx, hits);
            }
            static unsigned long long retargeted = 0;
            if (++retargeted <= 15) {
                SC_LOG("fight: enemy attack order victim player->companion "
                       "(%d slots)", swapped);
            }
            return g_original_play_order(self, order_type, g_order_scratch,
                                         play_order_infos);
        }
    }
    // Order mirror DELETED (third and final time): every incarnation was a
    // clone by construction -- the enemy's timing AND the order's baked
    // attack data, so the companion visibly copied the enemy's swing and
    // the enemy-alliance damage dealt 0. The first version also crashed in
    // NotifyAttackHit through a dead actor pointer. The companion now
    // swings via director orders and the injected path only.
    return g_original_play_order(self, order_type, net_order_struct,
                                 play_order_infos);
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
    if (offsets::USCActorManager_RegisterTargetableActor != 0) {
        g_register_targetable = reinterpret_cast<RegisterTargetableFn>(
            base + offsets::USCActorManager_RegisterTargetableActor);
    }
    if (offsets::UAttackComponent_SetTarget != 0) {
        g_set_attack_target = reinterpret_cast<SetAttackTargetFn>(
            base + offsets::UAttackComponent_SetTarget);
    }
    if (offsets::UAIFightingComponent_StaticClass != 0) {
        g_ai_fighting_class = reinterpret_cast<StaticClassFn>(
            base + offsets::UAIFightingComponent_StaticClass);
    }
    if (offsets::AAIDirectorActor_RegisterOrRemoveForTarget != 0) {
        g_director_register = reinterpret_cast<DirectorRegisterFn>(
            base + offsets::AAIDirectorActor_RegisterOrRemoveForTarget);
    }
    if (offsets::AAIDirectorActor_RemoveActorFromCombatRolesForTarget != 0) {
        g_director_remove = reinterpret_cast<DirectorRemoveForTargetFn>(
            base + offsets::AAIDirectorActor_RemoveActorFromCombatRolesForTarget);
    }
    if (offsets::AAIDirectorActor_RequestCombatRoleRedistribution != 0) {
        g_director_redistribute = reinterpret_cast<DirectorRedistributeFn>(
            base + offsets::AAIDirectorActor_RequestCombatRoleRedistribution);
    }
    if (offsets::AAIDirectorActor_StaticClass != 0) {
        g_director_class = reinterpret_cast<StaticClassFn>(
            base + offsets::AAIDirectorActor_StaticClass);
    }
    if (offsets::UAttackBTTask_LaunchAttack != 0) {
        g_launch_ai_attack = reinterpret_cast<LaunchAIAttackFn>(
            base + offsets::UAttackBTTask_LaunchAttack);
    }
    if (offsets::UAIFightingComponent_GetAttackHandler != 0) {
        g_get_attack_handler = reinterpret_cast<GetAttackHandlerFn>(
            base + offsets::UAIFightingComponent_GetAttackHandler);
    }
    if (offsets::FAIAttackHandler_PrepareNextAttack != 0) {
        g_prepare_next_ai_attack = reinterpret_cast<PrepareNextAIAttackFn>(
            base + offsets::FAIAttackHandler_PrepareNextAttack);
    }
    SC_LOG("fight: enemy roster %s (targetable %s, ai-fighting %s, director %s)",
           g_get_all_actors && g_fighting_character_class ? "available"
                                                          : "UNAVAILABLE on this build",
           g_get_targetable ? "resolved" : "missing",
           g_ai_fighting_class ? "resolved" : "missing",
           g_director_register && g_director_class ? "resolved" : "missing");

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

    // Order mirror: replays live enemy attack orders on the companion so it
    // can strike before the player ever swings (and arms a real template in
    // passing). If this hook misses, the injected path still works once any
    // player-class component produces a template.
    auto* play_order =
        reinterpret_cast<void*>(base + offsets::AFightingCharacter_PlayOrder);
    if (offsets::AFightingCharacter_PlayOrder != 0 &&
        MH_CreateHook(play_order, reinterpret_cast<void*>(&PlayOrderHook),
                      reinterpret_cast<void**>(&g_original_play_order)) == MH_OK &&
        MH_EnableHook(play_order) == MH_OK) {
        SC_LOG("fight: PlayOrder hook ACTIVE at %p", play_order);
    } else {
        SC_LOG("fight: PlayOrder hook unavailable -- no enemy-order mirroring");
    }

    if (!hooks_ok) {
        SC_LOG("fight: incomplete -- companion will chase but not strike");
    }
}

void ResetFightForWorld() {
    g_have_template = false;
    g_move_count = 0;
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
    g_hostile_count = 0;
    g_next_marker_ms = 0;
    g_next_director_ms = 0;
    g_cached_enemy = nullptr;
    g_template_source = 0;
    g_load_attempted = false;
    g_companion_actor = nullptr;
    g_companion_attack = nullptr;
    g_player_actor = nullptr;
    g_counter_until_ms = 0;
    g_last_swing_ms = 0;
    g_director = nullptr;
    g_registered_count = 0;
    g_registered_reset_ms = 0;
    g_inject_until_ms = 0;
}

bool FightReady() {
    TryLoadSavedMove();
    return g_have_template && g_move_count > 0;
}

void SetCompanionActor(ue::UObject* actor) {
    g_companion_actor = actor;
    g_companion_attack = actor ? ResolveFighter(actor).attack : nullptr;
    // Variety at the root: give the companion's attack component the PLAYER's
    // combo tree. Orders then build native delayed actions out of the
    // player's own move set -- the full repertoire, correct damage faction,
    // no blobs required. Without this the order pipeline kept serving
    // archetype tables and we had to overwrite each action with a captured
    // blob, which could only replay moves the player threw THIS session
    // ("只会出一招" whenever the blob set was one move deep).
    ue::UObject* player = g_player_actor ? g_player_actor : LocalPlayer();
    if (g_companion_attack && player) {
        const Fighter pf = ResolveFighter(player);
        const Fighter cf = ResolveFighter(actor);
        ue::UObject* player_combo = pf.attack ? GetDefaultCombo(pf) : nullptr;
        if (player_combo && cf.attack) {
            ue::UObject* cur = GetDefaultCombo(cf);
            if (cur != player_combo && SetDefaultCombo(cf, player_combo)) {
                char old_path[256] = {}, new_path[256] = {};
                if (cur) ue::GetObjectPathName(cur, old_path, sizeof(old_path));
                ue::GetObjectPathName(player_combo, new_path, sizeof(new_path));
                SC_LOG("fight: companion combo tree %s -> %s",
                       old_path[0] ? old_path : "(null)", new_path);
            } else if (cur == player_combo) {
                SC_LOG("fight: companion combo tree already matches player");
            }
        }
    }
}

// SifuCoop's puppet trick: fetch the clone's TargetableActorComponent and
// register it with the actor manager so enemy AI/hit sweeps can select it.
void RegisterCompanionTargetable(ue::UObject* actor) {
    if (!actor || !g_get_targetable || !g_register_targetable) return;
    ue::UObject* targetable = g_get_targetable(actor);
    if (targetable) {
        g_register_targetable(targetable);
        SC_LOG("companion: targetable component registered for enemy AI");
    } else {
        SC_LOG("companion: targetable component MISSING -- enemies cannot aim it");
    }
}

// Pushed by the companion drive loop so the PlayOrder hot path never has to
// query the world for the local pawn.
void SetPlayerActor(ue::UObject* actor) { g_player_actor = actor; }

// The injected path launches once ANY safe template exists: player (2) or
// the companion's own component (3) -- both fresh, live structs. Enemy
// captures are dead-on-arrival and no longer touch the template, and the
// order mirror is gone entirely.
bool InjectReady() { return g_have_template && g_template_source >= 2; }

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

// Register the companion with the AI director every ~2s (the director may
// drop the target as roles churn, so re-assert). Once registered, the game
// itself assigns dormant pool enemies to fight it -- the companion gets
// opponents without the player engaging first.
void MaintainDirectorTarget(ue::UObject* actor) {
    if (!actor || !g_director_register || !g_director_class ||
        !g_get_all_actors || !g_ai_fighting_class) return;
    const DWORD now = GetTickCount();
    if (now < g_next_director_ms) return;
    g_next_director_ms = now + 4000;
    if (now > g_registered_reset_ms) {
        g_registered_count = 0; // periodic heal for dropped registrations
        g_registered_reset_ms = now + 30000;
    }

    ue::UObject* world = ue::GetWorld();
    if (!world) return;
    if (!g_director) {
        g_director_actors.num = 0;
        g_get_all_actors(world, g_director_class(), &g_director_actors);
        if (!g_director_actors.data || g_director_actors.num <= 0) return;
        g_director = static_cast<ue::UObject*>(g_director_actors.data[0]);
        if (!g_director) return;
    }

    // Only register fighters near the companion. Registering every dormant
    // AI in the LEVEL pulled other rooms into the encounter -- the arena
    // never flagged as cleared and the exit door stayed locked. The pick
    // scan's hostile roster is already marker-verified AI combatants, so
    // this pass needs no GetComponentByClass sweep of its own.
    ue::FVector anchor = {};
    if (!ue::GetActorLocation(actor, &anchor)) return;
    constexpr float kDirectorRadius = 1000.f; // 10m -- inside the duel bubble
    constexpr float kDirectorDZ = 50.f;       // step-height only per user

    int registered = 0, released = 0;
    for (int i = 0; i < g_hostile_count; ++i) {
        ue::UObject* cand = g_hostiles[i];
        if (!cand || cand == actor || !ue::IsValidObject(cand)) continue;
        int seen_at = -1;
        for (int j = 0; j < g_registered_count; ++j) {
            if (g_registered[j] == cand) { seen_at = j; break; }
        }
        ue::FVector cpos = {};
        bool in_range = false;
        if (ue::GetActorLocation(cand, &cpos)) {
            const float dx = cpos.X - anchor.X;
            const float dy = cpos.Y - anchor.Y;
            const float dz = fabsf(cpos.Z - anchor.Z);
            // XY bubble + floor gate: a squared 3D range used to register
            // enemies one floor up/down, which is how foreign encounters
            // stayed flagged and the door stayed locked.
            in_range = dx * dx + dy * dy <= kDirectorRadius * kDirectorRadius &&
                       dz <= kDirectorDZ;
        }
        if (!in_range) {
            // A stale registration from an earlier room keeps that room's
            // encounter flagged active (locked door). Give it back.
            if (seen_at >= 0 && g_director_remove) {
                g_director_remove(g_director, actor, cand);
                g_registered[seen_at] = g_registered[--g_registered_count];
                ++released;
            }
            continue;
        }
        if (seen_at >= 0) continue;
        if (g_registered_count < kRegisteredCap) {
            g_registered[g_registered_count++] = cand;
        }
        g_director_register(g_director, actor, kBehaviorAlerted, cand);
        ++registered;
    }
    if (released > 0) {
        if (g_director_redistribute) g_director_redistribute(actor, true, 2);
        SC_LOG("fight: director released %d out-of-range candidates", released);
    }
    if (registered == 0) return;
    if (g_director_redistribute) g_director_redistribute(actor, true, 2);
    static int last_logged = -1;
    if (registered != last_logged) {
        last_logged = registered;
        SC_LOG("fight: director assigned %d hostile candidates to companion",
               registered);
    }
}

// Hostility test at scan time. UAIFightingComponent is the strongest mark:
// every AI combatant carries one even while dormant, the player class never
// does. The lock-on TargetableActorComponent is the fallback (it may only
// exist on engaged enemies), then class identity. Faction is useless
// offline -- every actor reads 0.
bool IsHostileByMarker(ue::UObject* actor, ue::UObject* ex_a) {
    if (g_ai_fighting_class) {
        return GetAIFightingComponent(actor) != nullptr;
    }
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

// Cheap revalidation: hostility was proven at scan time and components do
// not detach, so this only re-checks identity + vitals -- no ProcessEvent
// calls, safe to run on the cached target every tick.
bool IsValidEnemy(ue::UObject* actor, ue::UObject* ex_a, ue::UObject* ex_b) {
    if (!actor || actor == ex_a || actor == ex_b) return false;
    if (!ue::IsValidObject(actor)) return false;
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

    g_next_roster_ms = now + 400;

    // Slow marker pass (~2s): proves AI-combatant-ness once per actor and
    // rebuilds the roster the fast path walks.
    if (now >= g_next_marker_ms) {
        g_next_marker_ms = now + 2000;
        ue::UObject* world = ue::GetWorld();
        if (!world) return nullptr;
        g_actors.num = 0; // engine appends; resetting reuses the buffer
        g_get_all_actors(world, g_fighting_character_class(), &g_actors);
        g_hostile_count = 0;
        if (g_actors.data && g_actors.num > 0) {
            const int count = g_actors.num < 128 ? g_actors.num : 128;
            for (int i = 0; i < count; ++i) {
                ue::UObject* actor = static_cast<ue::UObject*>(g_actors.data[i]);
                if (!actor || actor == ex_a || actor == ex_b ||
                    !ue::IsValidObject(actor)) {
                    continue;
                }
                if (!IsHostileByMarker(actor, ex_a)) continue;
                if (g_hostile_count < kHostileCap) {
                    g_hostiles[g_hostile_count++] = actor;
                }
            }
        }
    }

    // Fast path: keep the 5 nearest live hostiles out of the marked subset.
    // Cheap filters first: vitals are plain memory reads, distance needs one
    // location call.
    struct Candidate {
        ue::UObject* actor = nullptr;
        float dist = 0.f;
    };
    Candidate top[5] = {};
    int topn = 0;
    int dead = 0, pooled = 0, too_far = 0;
    for (int i = 0; i < g_hostile_count; ++i) {
        ue::UObject* actor = g_hostiles[i];
        if (!actor || !ue::IsValidObject(actor)) {
            g_hostiles[i] = g_hostiles[--g_hostile_count];
            --i;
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
        // Different floor (or past a gate the bodyguard cannot open): chasing
        // it presses into walls and -- worse -- keeps a foreign encounter
        // flagged active, which is what locked the exit door. 50cm tolerance
        // per user direction: step-height only, stairs/balconies excluded.
        if (fabsf(pos.Z - from.Z) > 50.f) continue;
        const float dx = pos.X - from.X;
        const float dy = pos.Y - from.Y;
        const float dist = sqrtf(dx * dx + dy * dy);
        if (dist >= max_dist) {
            ++too_far;
            continue;
        }
        if (topn < 5 || dist < top[topn - 1].dist) {
            const int slot = topn < 5 ? topn++ : 4;
            int at = slot;
            while (at > 0 && top[at - 1].dist > dist) {
                top[at] = top[at - 1];
                --at;
            }
            top[at] = {actor, dist};
        }
    }
    if (topn == 0) {
        static DWORD last_empty_log = 0;
        if (now - last_empty_log > 10000) {
            last_empty_log = now;
            SC_LOG("fight: scan empty -- hostiles=%d dead=%d pooled=%d far=%d",
                   g_hostile_count, dead, pooled, too_far);
        }
        g_cached_enemy = nullptr;
        return nullptr;
    }

    // Own-duel preference: among the nearest few, take the first one not
    // already fighting the player (dormant counts as free). Falls back to
    // the closest when every candidate shares the player's target anyway.
    ue::UObject* best = top[0].actor;
    for (int i = 0; i < topn; ++i) {
        ue::UObject* ai = GetAIFightingComponent(top[i].actor);
        if (!ai) break; // marker-less build: no aggro data to prefer on
        ue::UObject* foe = ReadAIEnemy(ai);
        if (foe != ex_a) {
            best = top[i].actor;
            break;
        }
    }
    if (best != g_cached_enemy) {
        ue::FVector bp = {};
        ue::GetActorLocation(best, &bp);
        const float ddx = bp.X - from.X, ddy = bp.Y - from.Y;
        SC_LOG("fight: target %p dist=%.0f dz=%.0f", static_cast<void*>(best),
               sqrtf(ddx * ddx + ddy * ddy), bp.Z - from.Z);
    }
    g_cached_enemy = best;
    return best;
}

// Give the companion its own duel: flip the victim's attention to the
// companion so it stops sharing the player's fight. The enemy's brain
// re-evaluates on its own cadence, so this re-asserts the moment the aim
// pointer drifts back to the player (400ms force floor, aim check is free).
// Pin the enemy's ATTACK component target on the companion: hit resolution
// reads this victim slot (component+0x6B4), not the AI's aggro pointer --
// this is why ForceEnemy alone never produced a single Hitted order.
void PinAttackTarget(ue::UObject* enemy, ue::UObject* actor) {
    static DWORD s_pin_ms = 0;
    const DWORD now = GetTickCount();
    if (static_cast<LONG>(now - s_pin_ms) < 1000) return;
    Fighter ef = ResolveFighter(enemy);
    if (!ef.attack) return;
    const std::int32_t want = InternalIndexOf(actor);
    const std::int32_t cur = AttackTargetIndexOf(ef.attack);
    if (cur == want) {
        s_pin_ms = now;
        return;
    }
    if (g_set_attack_target) g_set_attack_target(ef.attack, actor);
    struct Params {
        ue::UObject* current_attacked;
    } params = {};
    params.current_attacked = actor;
    ue::CallFunction(ef.attack, L"BPF_UpdateLockMoveTarget", &params);
    s_pin_ms = now;
    static int pin_logs = 0;
    if (++pin_logs <= 10) {
        SC_LOG("fight: enemy attack target pinned idx=%d -> %d (comp)",
               cur, want);
    }
}

void EngageTargetFor(ue::UObject* actor, ue::UObject* enemy) {
    if (!actor || !enemy || !g_ai_fighting_class) return;
    static DWORD s_last_force_ms = 0;
    const DWORD now = GetTickCount();
    ue::UObject* ai = GetAIFightingComponent(enemy);
    if (!ai) return;
    if (ReadAIEnemy(ai) == actor) {
        PinAttackTarget(enemy, actor); // aimed -- keep the victim slot too
        return;
    }
    // The enemy's brain re-flips its Enemy to the player within ~1s of a
    // force; re-assert on sight, with a 400ms spam floor.
    if (static_cast<LONG>(now - s_last_force_ms) < 400) return;
    s_last_force_ms = now;
    struct Empty {} none = {};
    ue::CallFunction(ai, L"ActivateEnemyDetectionTimer", &none);
    struct Params {
        ue::UObject* Actor;
        std::uint8_t eBehavior;
    } params = {};
    params.Actor = actor;
    params.eBehavior = kBehaviorAlerted;
    if (ue::CallFunction(ai, L"BPF_ForceEnemy", &params)) {
        PinAttackTarget(enemy, actor);
        static unsigned long long verified = 0;
        if (++verified <= 12) {
            ue::UObject* aimed = ReadAIEnemy(ai);
            SC_LOG("fight: hostile %p forced -> enemy-now=%p (comp=%p player=%p)",
                   static_cast<void*>(enemy), static_cast<void*>(aimed),
                   static_cast<void*>(actor), static_cast<void*>(g_player_actor));
        }
    }
}

bool CompanionAttack(ue::UObject* actor, ue::UObject* target) {
    // Sources 2 (player) and 3 (the companion's own component) both hold
    // fresh, live delayed-action structs that replay cleanly. Enemy
    // captures never write the template anymore -- their blobs were bound
    // to dead order objects and rejected 10/10. Bail before the per-swing
    // tree lookup so rejection loops stay cheap.
    if (!actor || !g_have_template || g_template_source < 2 ||
        g_move_count <= 0 || !g_prepare_attack_trampoline) return false;

    Fighter fighter = ResolveFighter(actor);
    if (!fighter.attack) return false;

    // Pick a move from the repertoire. Entries WITH a captured blob come
    // first: the blob carries that move's real animation payload, so replays
    // are faithful. Index-patched entries (no blob yet -- e.g. restored from
    // the save file but never thrown this session) replayed the template's
    // own montage every time -- that is the "只会出最后一招" bug.
    const int pick_i = [&]() -> int {
        int with_blob[kMaxMoves];
        int nb = 0;
        int taught[kMaxMoves];
        int nt = 0;
        int any[kMaxMoves];
        int na = 0;
        for (int i = 0; i < g_move_count; ++i) {
            if (g_move_fails[i] >= 2) continue;
            any[na++] = i;
            if (!g_move_from_player[i]) continue;
            taught[nt++] = i;
            if (g_moves[i].has_blob) with_blob[nb++] = i;
        }
        if (nb > 0) return with_blob[NextRand() % nb];
        if (nt > 0) return taught[NextRand() % nt];
        if (na > 0) return any[NextRand() % na];
        return -1;
    }();
    if (pick_i < 0) return false;
    MoveEntry& pick = g_moves[pick_i];
    const bool force_move = (NextRand() % 10) >= 3;

    // The tree the move was captured on owns the attack index; resolved once
    // per move and cached on the entry (FindObjectByPath walks the object
    // table -- too expensive to run every swing).
    ue::UObject* tree = pick.tree_obj;
    if (!tree && pick.tree[0]) {
        wchar_t wide_path[256] = {};
        MultiByteToWideChar(CP_UTF8, 0, pick.tree, -1, wide_path, 256);
        tree = pick.tree_obj = ue::FindObjectByPath(wide_path);
    }
    if (!tree) tree = GetDefaultCombo(fighter);
    if (!tree) return false;

    alignas(16) std::uint8_t rebuilt[kDelayedActionSize];
    if (pick.has_blob) {
        // The move's own captured action -- anim payload already correct.
        std::memcpy(rebuilt, pick.blob, kDelayedActionSize);
    } else {
        // Fallback: template + identity patch (plays the template's anim).
        std::memcpy(rebuilt, g_attack_template, kDelayedActionSize);
        *reinterpret_cast<ue::UObject**>(rebuilt + kOffsetTree) = tree;
        *reinterpret_cast<std::int32_t*>(rebuilt + kOffsetIndex) = pick.index;
        *reinterpret_cast<std::int32_t*>(rebuilt + kOffsetDepth) = pick.depth;
    }

    g_forced_character = actor;
    g_forced_attack_id = force_move ? pick.index : -1;
    g_inject_component = fighter.attack;
    g_inject_target = target;
    g_diag_attack_comp = fighter.attack;
    // The actual LaunchAttack fires a few ms after prepare succeeds; mark
    // the window so the launch watcher can attribute it.
    g_inject_until_ms = GetTickCount() + 800;

    static unsigned long long inject_logs = 0;
    if (++inject_logs <= 15) {
        SC_LOG("fight: inject pick index=0x%X depth=%d forced=%d",
               pick.index, pick.depth, force_move ? 1 : 0);
    }

    auto prepare = reinterpret_cast<PrepareAttackFn>(g_prepare_attack_trampoline);
    unsigned char ok = prepare(fighter.attack, rebuilt);
    bool used_synth = false;

    // Borrowed/restored blobs get rejected wholesale -- only player-fresh
    // bytes have launched so far. Probe whether the struct actually needs
    // more than tree/index/depth: retry once with a synthesized action.
    if (!ok) {
        alignas(16) std::uint8_t synth[kDelayedActionSize] = {};
        *reinterpret_cast<ue::UObject**>(synth + kOffsetTree) = tree;
        *reinterpret_cast<std::int32_t*>(synth + kOffsetIndex) = pick.index;
        *reinterpret_cast<std::int32_t*>(synth + kOffsetDepth) = pick.depth;

        g_forced_character = actor;
        g_forced_attack_id = force_move ? pick.index : -1;
        g_inject_component = fighter.attack;
        g_inject_target = target;
        g_inject_until_ms = GetTickCount() + 800;

        ok = prepare(fighter.attack, synth);
        used_synth = true;
    }

    g_forced_character = nullptr;
    g_forced_attack_id = -1;
    g_inject_component = nullptr;
    g_inject_target = nullptr;

    if (!ok) {
        // Deep combo links cannot launch cold -- strike the move so the pick
        // converges on entries that actually fire. Two strikes and it is
        // parked for the session (the counter is in-memory only).
        const int fails = ++g_move_fails[pick_i];
        static unsigned long long rejected = 0;
        if (++rejected <= 40) {
            SC_LOG("fight: prepare REJECTED #%llu (comp=%p index=0x%X depth=%d "
                   "fails=%d%s)", rejected, static_cast<void*>(fighter.attack),
                   pick.index, pick.depth, fails,
                   fails >= 2 ? " RETIRED" : "");
        }
        return false;
    }
    g_move_fails[pick_i] = 0; // launched -- clear any earlier strike
    if (used_synth) {
        SC_LOG("fight: synthesized delayed action LAUNCHED (index=0x%X) -- "
               "presets viable without a captured template", pick.index);
    }
    return true;
}

// Borrow the duel partner's AI attack handler: it picks + builds a real
// delayed action (its own archetype -- built-in variety), then the BT task
// launches it on the COMPANION's character/attack component so the order
// object is built fresh for the companion. The prepare hook still mutates
// the move toward a repertoire pick on the same tree when one exists.
bool CompanionAttackNative(ue::UObject* actor, ue::UObject* enemy) {
    if (!actor || !enemy || !g_launch_ai_attack || !g_get_attack_handler ||
        !g_prepare_next_ai_attack) {
        return false;
    }
    Fighter fighter = ResolveFighter(actor);
    if (!fighter.attack) return false;
    ue::UObject* ai = GetAIFightingComponent(enemy);
    if (!ai) return false;
    void* handler = g_get_attack_handler(ai);
    if (!handler) return false;

    g_inject_component = fighter.attack;
    g_inject_target = enemy; // SetNextAttackTarget hook keeps aim on our duel
    g_diag_attack_comp = fighter.attack;
    g_inject_until_ms = GetTickCount() + 800;

    const unsigned char prepared = g_prepare_next_ai_attack(handler);
    unsigned char ok = 0;
    if (prepared) {
        ok = g_launch_ai_attack(actor, fighter.attack, nullptr, ai);
    }

    g_inject_component = nullptr;
    g_inject_target = nullptr;

    if (ok) {
        g_last_swing_ms = GetTickCount();
        g_counter_until_ms = 0;
        static unsigned long long swings = 0;
        if (++swings <= 12) {
            SC_LOG("fight: native AI-attack launched on companion (handler=%p)",
                   handler);
        }
    } else {
        static unsigned long long failed = 0;
        if (++failed <= 12) {
            SC_LOG("fight: native AI-attack failed (prepared=%u handler=%p)",
                   prepared, handler);
        }
    }
    return ok != 0;
}

bool CounterWindow() {
    return static_cast<LONG>(GetTickCount() - g_counter_until_ms) < 0;
}

DWORD LastSwingMs() { return g_last_swing_ms; }

void NoteSwing() { g_last_swing_ms = GetTickCount(); g_counter_until_ms = 0; }

// Stall provoker: a duel partner circling defensively produces no orders to
// mirror and the director may have nothing queued -- prod it into attacking
// so the counter/mirror path gets a trigger again.
void ProdTarget(ue::UObject* actor, ue::UObject* enemy) {
    EngageTargetFor(actor, enemy); // internally gated to 2.5s/enemy
    if (g_director_redistribute) g_director_redistribute(actor, true, 2);
}

}
