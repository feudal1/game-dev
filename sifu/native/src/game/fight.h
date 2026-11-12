#pragma once

#include <windows.h>

#include <cstdint>

#include "../ue/reflection.h"

namespace sifucoop::game {

// Resolve fight offsets and install the attack hooks. Every piece is
// optional: missing offsets just leave combat disabled, movement still works.
void InitFight(std::uintptr_t module_base);

// Drop the captured attack template (call on world change -- stale tree
// pointers must never reach the combo selector again).
void ResetFightForWorld();

// True once a move template is available this world: the player's own last
// swing, a move restored from the on-disk save (persists across sessions --
// teaching once teaches forever), or a struct borrowed from any character
// that attacked first. The save is lazily loaded on first call.
bool FightReady();

// Per-tick housekeeping: flushes a newly captured player move to
// %LOCALAPPDATA%\Sifu\Saved\Logs\gamebuddy_move.bin so the body remembers the
// move next session without being taught again.
void TickFight();

// Nearest live hostile FightingCharacter to `from`, excluding `ex_a`/`ex_b`
// (player + companion). Among the closest candidates prefers one that is
// not already fighting the player, so the companion gets its own duel.
ue::UObject* PickNearestEnemy(const ue::FVector& from, ue::UObject* ex_a,
                              ue::UObject* ex_b, float max_dist);

// Steer `enemy`'s aggro onto `actor` (BPF_ForceEnemy + perception wake).
// Rate-limited internally -- safe to call every tick while a target is held.
void EngageTargetFor(ue::UObject* actor, ue::UObject* enemy);

// Register the companion so the hooks can tell its component apart:
// game-driven prepares/launches on it are input mirroring, not our replays,
// and its external swings get retargeted at the current hostile.
void SetCompanionActor(ue::UObject* actor);

// Pushed by the companion drive loop every tick -- the PlayOrder hook's
// self-classification must not re-query the world per order.
void SetPlayerActor(ue::UObject* actor);

// True only once the delayed-action template was captured from the LOCAL
// PLAYER this session. Order-built or restored blobs replay-reject every
// time; the order mirror + AI director carry combat until then.
bool InjectReady();

// Re-assert the companion as an AI-director combat target (~2s cadence
// internally) so the game assigns dormant enemies to it on its own.
void MaintainDirectorTarget(ue::UObject* actor);

// Replay the captured player attack on `actor`, retargeted at `target`.
bool CompanionAttack(ue::UObject* actor, ue::UObject* target);

// Borrow `enemy`'s AI attack handler to build a real delayed action and
// launch it on `actor`'s attack component -- the native attack path, no
// captured template required.
bool CompanionAttackNative(ue::UObject* actor, ue::UObject* enemy);

// Counter window: open for ~900ms after a hit/defense order lands on the
// companion or its duel partner throws an attack -- the next swing may
// bypass the regular cadence so it visibly answers being attacked.
bool CounterWindow();

// Last time any companion swing fired (mirror, own attack order, inject).
// 0 = nothing this world.
DWORD LastSwingMs();

// Mark a swing fired from outside fight.cpp (inject path in companion.cpp).
void NoteSwing();

// Stall provoker: re-steer the duel partner's aggro + ask the director to
// redistribute so a defensively circling enemy starts feeding orders again.
void ProdTarget(ue::UObject* actor, ue::UObject* enemy);

// Register the clone's TargetableActorComponent with the actor manager so
// enemy AI and attack sweeps can actually select it as a victim.
void RegisterCompanionTargetable(ue::UObject* actor);

}
