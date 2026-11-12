#pragma once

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

}
