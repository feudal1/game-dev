// Uses generated SDK declarations without dllimport, never loads the real game.
#include "../src/main.cpp"
#include <cassert>
#include <vector>
#include <iostream>

static UINT64 currentHash;
static std::vector<UINT64> args;
static UINT64 result[8]{};
static int freeSeats = 7, selectedSeat = -99, enterCalls = 0;
static bool waypointActive = false, waypointExists = true, cutsceneActive = false;
static int teleports = 0, vehicleSpawns = 0, groundSpawns = 0;
static int warps = 0, warpSeat = -1;
static bool companionInVehicle = false;
static bool playerInVehicle = true;
static int climbs = 0;
static bool mission = false;
static bool attacker = false, visible = true;
static int shots = 0;
static bool addonMissing = false;
static Hash spawnedModel = 0;
static int weaponGiven = 0, weaponEquipped = 0, healthSets = 0;
static UINT64 lastWeaponHash = 0;
static int lastAmmo = 0, lastHealthSet = 0;
static int pedHealth = 100, pedMaxHealth = 200;
static UINT64 selectedWeapon = 0;
static bool hasWeapon = false;
static UINT64 joaat(const char* s) {
    UINT32 h = 0;
    for (const char* p = s; *p; ++p) { h += (UINT8)*p; h += h << 10; h ^= h >> 6; }
    h += h << 3; h ^= h >> 11; h += h << 15;
    return h;
}
void nativeInit(UINT64 hash) { currentHash=hash; args.clear(); }
void nativePush64(UINT64 value) { args.push_back(value); }
PUINT64 nativeCall() {
    std::fill(std::begin(result),std::end(result),0);
    if (currentHash==0x4859F1FC66A6278E) result[0]=attacker;
    if (currentHash==0xFCDFF7B72D23A1AC) result[0]=visible;
    if (currentHash==0x08DA95E8298AE772) { assert(args.at(0)==9 && args.at(1)==20 && args.at(2)==3000); ++shots; }
    if (currentHash==0x35B9E0803292B641 || currentHash==0xC0296A2EDF545E92) result[0]=1;
    if (currentHash==0x98A4EB5D89A0C952) result[0]=(addonMissing && args.at(0)==joaat("rice_buddy")) ? 0 : 1; // HAS_MODEL_LOADED
    if (currentHash==0xD24D37CC275948CC) result[0]=joaat(reinterpret_cast<char*>(args.at(0))); // GET_HASH_KEY
    if (currentHash==0xBF0FD6E56C964FCB) { ++weaponGiven; lastWeaponHash=args.at(1); lastAmmo=int(args.at(2)); }
    if (currentHash==0xADF692B254977C0C) { ++weaponEquipped; }
    if (currentHash==0x8DECB02F88F428BC) result[0]=hasWeapon?1:0; // HAS_PED_GOT_WEAPON
    if (currentHash==0x0A6DB4965674D243) result[0]=selectedWeapon; // GET_SELECTED_PED_WEAPON
    if (currentHash==0x15D757606D170C3C) result[0]=pedMaxHealth; // GET_ENTITY_MAX_HEALTH
    if (currentHash==0x6B76DC1F3AE6E6A3) { lastHealthSet=int(args.at(1)); ++healthSets; } // SET_ENTITY_HEALTH
    if (currentHash==0xEEF059FAD016D209) result[0]=pedHealth; // GET_ENTITY_HEALTH
    if (currentHash==0x7DD959874C1FD534) {
        assert(args.at(0)==100 && int(args.at(3))>=0);
        spawnedModel=static_cast<Hash>(args.at(2));
        selectedSeat=int(args.at(3)); ++vehicleSpawns; result[0]=9;
    }
    if (currentHash==0xD49F9B0955C367DE) { ++groundSpawns; result[0]=9; }
    if (currentHash==0xA33CDCCDA663159E) result[0]=mission;
    if (currentHash==0x991251AFC3981F84) result[0]=cutsceneActive;
    if (currentHash==0x06843DA7060A026B) ++teleports;
    if (currentHash==0xA3EE4A07279BB9DB) result[0]=companionInVehicle?1:0; // IS_PED_IN_VEHICLE
    if (currentHash==0xF75B0D629E1C063D) { ++warps; warpSeat=int(args.at(2)); } // SET_PED_INTO_VEHICLE
    if (currentHash==0x89D9FCC2435112F1) { assert(args.at(0)==9 && args.at(1)==1); ++climbs; }
    if (currentHash==0x9A9112A0FE9A4713) result[0]=playerInVehicle ? 100 : 0; // player's current vehicle
    if (currentHash==0xA7C4F2C6E744A550) result[0]=3; // passenger count
    if (currentHash==0x22AC59A870E6A669) result[0]=(freeSeats & (1 << int(args.at(1)))) ? 1:0;
    if (currentHash==0xC20E50AA46D09CA8) { selectedSeat=int(args.at(3)); ++enterCalls; }
    if (currentHash==0x7239B21A38F536BA) result[0]=1;
    if (currentHash==0x9614299DCB53E54B) *reinterpret_cast<int*>(args.at(0))=0;
    if (currentHash==0xCD90657D4C30E1CA || currentHash==0xD0EF8A959B8A4CB9 || currentHash==0xB215AAC32D25D019)
        result[0]=reinterpret_cast<UINT64>("TEST"); // zone, street, vehicle label
    if (currentHash==0x1DD1F58F493F1DA5) result[0]=waypointActive;
    if (currentHash==0x1BEDE233E6CD2A1F) { assert(args.at(0)==8); result[0]=42; }
    if (currentHash==0xA6DB27D19ECBB7DA) result[0]=waypointExists;
    if (currentHash==0x586AFE3FF72D996E) {
        Vector3 point{}; point.x=300; point.y=400; point.z=0;
        memcpy(result,&point,sizeof(point));
    }
    return result;
}
void scriptWait(DWORD) {}
void scriptRegister(HMODULE,void(*)()) {}
void scriptUnregister(HMODULE) {}
void keyboardHandlerRegister(KeyboardHandler) {}
void keyboardHandlerUnregister(KeyboardHandler) {}
int worldGetAllVehicles(int*,int) { return 0; }
int worldGetAllPeds(int* peds,int) { peds[0]=1; peds[1]=9; peds[2]=20; return 3; }

int main(int argc,char** argv) {
    { std::ofstream ini("model-test.ini"); ini << "[Companion]\nModel=rice_buddy\n"; }
    loadCompanionModel(".\\model-test.ini"); assert(companionModel=="rice_buddy");
    spawnCompanion(1); assert(companion==9 && spawnedModel==joaat("rice_buddy")); removeCompanion();
    addonMissing=true;
    spawnCompanion(1); assert(companion==9 && spawnedModel==joaat("a_f_y_hipster_02")); removeCompanion();
    addonMissing=false; vehicleSpawns=0;
    DeleteFileA("model-test.ini");
    loadCompanionModel(".\\model-test.ini"); assert(companionModel=="a_f_y_hipster_02");
    recordSpeed(1000,120,true); recordSpeed(1500,999,true);
    recordSpeed(2000,60,true); recordSpeed(3000,0,false);
    auto history=speedTimeline(3000);
    assert(history["samples"].size()==3);
    assert(history["peak_kmh"]==120 && history["mean_kmh"]==60);
    assert(history["samples"][0]["seconds_ago"]==2);
    assert(history["samples"][2]["in_vehicle"]==false);
    for (ULONGLONG t=4000;t<=183000;t+=1000) recordSpeed(t,80,true);
    assert(speedHistory.size()==181 && speedHistory.front().at==3000);
    recordSpeed(190000,10,true); assert(speedHistory.size()==1);
    speedHistory.clear();
    // No HTTP worker or model response is needed to spawn in the player's car.
    spawnCompanion(1); assert(companion==9 && vehicleSpawns==1 && selectedSeat==0 && groundSpawns==0);
    removeCompanion(); freeSeats=6;
    spawnCompanion(1); assert(companion==9 && vehicleSpawns==2 && selectedSeat==1);
    removeCompanion(); freeSeats=0;
    spawnCompanion(1); assert(companion==0 && vehicleSpawns==2 && groundSpawns==0);
    playerInVehicle=false;
    spawnCompanion(1); assert(companion==9 && groundSpawns==1);
    playerInVehicle=true; freeSeats=7;
    companion=9;
    execute({{"action","shoot"}},1); assert(shots==0);
    attacker=true; visible=false;
    execute({{"action","shoot"}},1); assert(shots==0);
    visible=true;
    execute({{"action","shoot"}},1); assert(shots==1 && mode=="shoot");
    execute({{"action","stop"}},1); assert(mode=="stop");
    attacker=false;
    assert(snapshot(1)["context"]["cutscene"]==false);
    cutsceneActive=true;
    companion=0;
    auto cutsceneState=snapshot(1);
    assert(cutsceneState["context"]["cutscene"]==true);
    assert(cutsceneState["ped"]["mode"]=="paused" && cutsceneState["ped"]["dist"]==-1);
    companion=9;
    cutsceneActive=false;
    execute({{"action","climb"}},1); assert(climbs==1 && mode=="follow");
    execute({{"action","climb"}},1); assert(climbs==1);
    // give_weapon: whitelist enforced, weapon equipped, reported in snapshot.
    weaponGiven=0; weaponEquipped=0; healthSets=0; pedHealth=40; pedMaxHealth=200;
    execute({{"action","give_weapon"},{"weapon","WEAPON_NUKE"}},1);
    assert(weaponGiven==0);
    execute({{"action","give_weapon"},{"weapon","WEAPON_ASSAULTRIFLE"},{"ammo",300}},1);
    assert(weaponGiven==1 && weaponEquipped==1 && lastWeaponHash==joaat("WEAPON_ASSAULTRIFLE") && lastAmmo==300);
    assert(companionWeapon=="WEAPON_ASSAULTRIFLE");
    hasWeapon=true;
    assert(snapshot(1)["ped"]["weapon"]=="WEAPON_ASSAULTRIFLE");
    hasWeapon=false;
    assert(snapshot(1)["ped"]["weapon"].is_null());
    hasWeapon=true;
    selectedWeapon=joaat("WEAPON_ASSAULTRIFLE"); attacker=true; visible=true;
    int givenBefore=weaponGiven;
    execute({{"action","shoot"}},1);
    assert(shots==2 && weaponGiven==givenBefore); // issued weapon is kept, no pistol override
    attacker=false; selectedWeapon=0; companionWeapon.clear(); companionWeaponHash=0; hasWeapon=false;
    // heal: full restore by default, amount capped at max, full health rejected.
    pedHealth=200; execute({{"action","heal"}},1); assert(healthSets==0);
    pedHealth=40; execute({{"action","heal"}},1); assert(healthSets==1 && lastHealthSet==200);
    pedHealth=190; execute({{"action","heal"},{"amount",50}},1); assert(healthSets==2 && lastHealthSet==200);
    pedHealth=100; execute({{"action","heal"},{"amount",30}},1); assert(healthSets==3 && lastHealthSet==130);
    assert(snapshot(1)["context"]["waypoint"].is_null());
    waypointActive=true;
    auto mapState=snapshot(1);
    assert(mapState["context"]["waypoint"]["pos"]["x"]==300);
    assert(mapState["context"]["waypoint"]["distance_2d"]==500);
    assert(mapState["context"]["waypoint"]["z_verified"]==false);
    waypointExists=false;
    assert(snapshot(1)["context"]["waypoint"].is_null());
    waypointActive=false;
    execute({{"action","enter_vehicle"}},1);
    assert(selectedSeat==0 && enterCalls==1);
    freeSeats=6; execute({{"action","enter_vehicle"}},1);
    assert(selectedSeat==1 && enterCalls==2);
    freeSeats=0; execute({{"action","enter_vehicle"}},1);
    assert(enterCalls==2); // never falls back to driver or any-seat
    execute({{"action","goto"},{"x",10.0},{"y",20.0},{"z",30.0}},1);
    assert(mode=="goto" && destination.x==10 && destination.y==20);
    execute({{"action","follow"}},1); assert(mode=="follow");
    execute({{"action","stop"}},1); assert(mode=="stop");
    execute({{"action","wander"}},1); assert(mode=="wander");
    // recall warps into a free passenger seat; teleport alias works; missions no longer block.
    freeSeats=7; companionInVehicle=false;
    execute({{"action","recall"}},1); assert(mode=="follow" && warps==1 && warpSeat==0 && teleports==0);
    execute({{"action","teleport"}},1); assert(warps==2 && warpSeat==0);
    mission=true;
    execute({{"action","recall"}},1); assert(warps==3);
    mission=false;
    companionInVehicle=true;
    execute({{"action","recall"}},1); assert(warps==3 && teleports==0); // already aboard: no-op
    companionInVehicle=false;
    freeSeats=0;
    execute({{"action","recall"}},1); assert(teleports==1); // full car: ground fallback
    freeSeats=7; playerInVehicle=false;
    execute({{"action","recall"}},1); assert(teleports==2); // player on foot: ground teleport
    mission=true;
    execute({{"action","recall"}},1); assert(teleports==3);
    mission=false; playerInVehicle=true;
    // Removal invalidates in-flight replies and pending commands.
    responseCommands.push_back({{"action","follow"}}); unsigned before=epoch;
    bridgeActive=true; removeCompanion(false); assert(bridgeActive);
    responseCommands.push_back({{"action","follow"}}); before=epoch;
    removeCompanion(); assert(epoch==before+1 && !bridgeActive && responseCommands.empty());
    assert(argc==2); brainPort=static_cast<INTERNET_PORT>(std::stoi(argv[1]));
    latestState=mapState;
    pendingEvents.push_back({{"type","damage"},{"who","you"},{"amount",5}});
    bridgeActive=true;
    HANDLE worker=CreateThread(nullptr,0,httpWorker,nullptr,0,nullptr);
    assert(worker);
    bool received=false;
    for(int i=0;i<200;++i) {
        { std::lock_guard<std::mutex> guard(bridgeMutex); received=!responseCommands.empty(); }
        if(received) break;
        Sleep(25);
    }
    running=false;
    assert(WaitForSingleObject(worker,5000)==WAIT_OBJECT_0);
    CloseHandle(worker);
    assert(received && responseCommands[0]["action"]=="enter_vehicle");
    std::cout << "PASS: passenger seats, full car, commands, removal epoch, async HTTP roundtrip\n";
}
