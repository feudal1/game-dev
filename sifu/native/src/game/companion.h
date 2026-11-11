#pragma once

#include <cstdint>

namespace sifucoop::game {

void InitCompanion(std::uintptr_t module_base);

// Runs on the game thread once per engine tick (installed by hooks).
void TickCompanion();

}
