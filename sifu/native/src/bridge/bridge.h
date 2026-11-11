#pragma once

#include "../ue/reflection.h"

namespace sifucoop::bridge {

// Snapshot the companion module fills on the game thread; the worker thread
// serializes it to state.json. Plain data only -- no UObject calls off-thread.
struct Snapshot {
    bool has_player = false;
    float px = 0, py = 0, pz = 0;
    float player_health = 0;
    bool has_companion = false;
    float cx = 0, cy = 0, cz = 0;
    float companion_health = 0;
    char mode[16] = "follow";
    char debug[128] = "";
    char last_action[128] = "";
};

void StartBridge();
void StopBridge();

// Game thread: publish the current snapshot (cheap copy under a lock).
void PublishSnapshot(const Snapshot& snap);

// Game thread: pop the next pending command. Returns false when none.
// action is one of "follow","stop","goto","spawn","despawn","recall".
struct Command {
    char action[24] = "";
    double x = 0, y = 0, z = 0;
};
bool PopCommand(Command* out);

}
