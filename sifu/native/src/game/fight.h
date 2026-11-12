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

// True once the local player has thrown at least one attack this world; the
// companion replays that move ("learn by watching Sifu").
bool FightReady();

// Nearest live hostile FightingCharacter to `from`, excluding `ex_a`/`ex_b`
// (player + companion) and same-faction allies. nullptr when none.
ue::UObject* PickNearestEnemy(const ue::FVector& from, ue::UObject* ex_a,
                              ue::UObject* ex_b, float max_dist);

// Replay the captured player attack on `actor`, retargeted at `target`.
bool CompanionAttack(ue::UObject* actor, ue::UObject* target);

}
