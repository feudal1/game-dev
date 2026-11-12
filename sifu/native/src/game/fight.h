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
// (player + companion) and same-faction allies. nullptr when none.
ue::UObject* PickNearestEnemy(const ue::FVector& from, ue::UObject* ex_a,
                              ue::UObject* ex_b, float max_dist);

// Replay the captured player attack on `actor`, retargeted at `target`.
bool CompanionAttack(ue::UObject* actor, ue::UObject* target);

}
