#pragma once

#include <cstdint>

namespace sifucoop::game {

void InitCompanion(std::uintptr_t module_base);

// Runs on the game thread once per engine tick (installed by hooks).
void TickCompanion();

// Swing-cadence gate shared with fight.cpp's PlayOrder mirror: returns true
// (and consumes the window) when the companion is in combat and due to swing.
// (OrderReplayWindow removed with the order mirror.)

}
