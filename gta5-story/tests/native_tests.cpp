// Uses generated SDK declarations without dllimport, never loads the real game.
#include "../src/main.cpp"
#include <cassert>
#include <vector>
#include <map>
#include <iostream>

static UINT64 currentHash;
static std::vector<UINT64> args;
static UINT64 result[8]{};
static int freeSeats = 7, selectedSeat = -99, enterCalls = 0;
static bool waypointActive = false, waypointExists = true, cutsceneActive = false;
static int teleports = 0, vehicleSpawns = 0, groundSpawns = 0;
static int warps = 0, warpSeat = -1;
static int companionVehicle = 0;   // vehicle id the companion sits in, 0 = on foot
static int driveTasks = 0, leaveCalls = 0, brakeCalls = 0;
static int driverPed = 0, vehicleClass = 0;
static bool driverSeatFree = true;
static int testVehicles[8] = {0}, testVehicleCount = 0;
static std::map<UINT64, Vector3> entCoords;
static bool playerInVehicle = true;
static int climbs = 0;
static bool mission = false;
static bool attacker = false, visible = true;
static int shots = 0, vehicleShots = 0;
static Ped lastShotTarget = 0, lastVehicleShotTarget = 0;
static bool pedHuman = true, aimHit = false;
static Entity aimEntity = 0;
static int ammoInWeapon = 500, maxClipInWeapon = 30, clipSets = 0;
static bool addonMissing = false;
static Hash spawnedModel = 0;
static int weaponGiven = 0, weaponEquipped = 0, healthSets = 0;
static UINT64 lastWeaponHash = 0;
static int lastAmmo = 0, lastHealthSet = 0;
static int pedHealth = 100, pedMaxHealth = 200;
static UINT64 selectedWeapon = 0;
static bool hasWeapon = false;
static UINT64 deadEntity = 0, pedKiller = 0;
static bool companionDamaged = false;
static int pedRelation = 0; // GET_RELATIONSHIP_BETWEEN_PEDS mock (0=Companion)
static int fleeCalls = 0;   // TASK_SMART_FLEE_PED auto-dodge counter
static std::map<UINT64,float> entSpeed; // GET_ENTITY_SPEED per entity (m/s)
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
    if (currentHash==0x08DA95E8298AE772) { assert(args.at(0)==9 && args.at(2)==2000); lastShotTarget=(Ped)args.at(1); ++shots; }
    if (currentHash==0x10AB107B887214D8) { assert(args.at(0)==9); lastVehicleShotTarget=(Ped)args.at(1); ++vehicleShots; } // TASK_VEHICLE_SHOOT_AT_PED
    if (currentHash==0x015A522136D7F951) result[0]=ammoInWeapon; // GET_AMMO_IN_PED_WEAPON
    if (currentHash==0xA38DCFFCEA8962FA) result[0]=maxClipInWeapon; // GET_MAX_AMMO_IN_CLIP
    if (currentHash==0xDCD2A934D65CB497) ++clipSets; // SET_AMMO_IN_CLIP
    if (currentHash==0xB980061DA992779D) result[0]=pedHuman; // IS_PED_HUMAN
    if (currentHash==0x2975C866E6713290) { result[0]=aimHit?1:0; if (aimHit) *reinterpret_cast<Entity*>(args.at(1))=aimEntity; }
    if (currentHash==0x524AC5ECEA15343E) result[0]=1; // IS_ENTITY_A_PED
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
    if (currentHash==0xD49F9B0955C367DE) { spawnedModel=static_cast<Hash>(args.at(1)); ++groundSpawns; result[0]=9; } // CREATE_PED
    if (currentHash==0xA33CDCCDA663159E) result[0]=mission;
    if (currentHash==0x991251AFC3981F84) result[0]=cutsceneActive;
    if (currentHash==0x06843DA7060A026B) ++teleports;
    if (currentHash==0xA3EE4A07279BB9DB) result[0]=(companionVehicle && (int)args.at(1)==companionVehicle)?1:0; // IS_PED_IN_VEHICLE
    if (currentHash==0xF75B0D629E1C063D) { ++warps; warpSeat=int(args.at(2)); } // SET_PED_INTO_VEHICLE
    if (currentHash==0x5F9532F3B5CC2551) result[0]=(args.at(0)==deadEntity)?1:0; // IS_ENTITY_DEAD
    if (currentHash==0xC86D67D52A707CF8) result[0]=(args.at(1)==9 && companionDamaged)?1:0; // HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY
    if (currentHash==0x93C8B64DEB84728C) result[0]=pedKiller; // _GET_PED_KILLER
    if (currentHash==0xEBA5AD3A0EAF7121) result[0]=pedRelation; // GET_RELATIONSHIP_BETWEEN_PEDS
    if (currentHash==0x997ABD671D25CA0B) result[0]=(args.at(0)==9 && companionVehicle)?1:0; // IS_PED_IN_ANY_VEHICLE
    if (currentHash==0x3FEF770D40960D5A) { Vector3 c{}; auto it=entCoords.find(args.at(0)); if (it!=entCoords.end()) c=it->second; memcpy(result,&c,sizeof(c)); } // GET_ENTITY_COORDS
    if (currentHash==0x29439776AAA00A62) result[0]=vehicleClass; // GET_VEHICLE_CLASS
    if (currentHash==0xBB40DD2270B65366) result[0]=((int)args.at(1)==-1) ? driverPed : 0; // GET_PED_IN_VEHICLE_SEAT
    if (currentHash==0xD3DBCE61A490BE02) ++leaveCalls; // TASK_LEAVE_VEHICLE
    if (currentHash==0xE2A2AA2F659D77A7) ++driveTasks; // TASK_VEHICLE_DRIVE_TO_COORD
    if (currentHash==0x684785568EF26A22) ++brakeCalls; // SET_VEHICLE_HANDBRAKE
    if (currentHash==0x89D9FCC2435112F1) { assert(args.at(0)==9 && args.at(1)==1); ++climbs; }
    if (currentHash==0x9A9112A0FE9A4713) result[0]=(args.at(0)==9 ? companionVehicle : (playerInVehicle ? 100 : 0));
    if (currentHash==0xA7C4F2C6E744A550) result[0]=3; // passenger count
    if (currentHash==0x22AC59A870E6A669) result[0]=((int)args.at(1)==-1 ? (driverSeatFree?1:0) : ((freeSeats & (1 << int(args.at(1)))) ? 1:0));
    if (currentHash==0xC20E50AA46D09CA8) { selectedSeat=int(args.at(3)); ++enterCalls; }
    if (currentHash==0x7239B21A38F536BA) result[0]=1;
    if (currentHash==0x9614299DCB53E54B) *reinterpret_cast<int*>(args.at(0))=0;
    if (currentHash==0xCD90657D4C30E1CA || currentHash==0xD0EF8A959B8A4CB9 || currentHash==0xB215AAC32D25D019 || currentHash==0x7CE1CCB9B293020E)
        result[0]=reinterpret_cast<UINT64>("TEST"); // zone, street, vehicle label, plate
    if (currentHash==0x1DD1F58F493F1DA5) result[0]=waypointActive;
    if (currentHash==0x1BEDE233E6CD2A1F) { assert(args.at(0)==8); result[0]=42; }
    if (currentHash==0xA6DB27D19ECBB7DA) result[0]=waypointExists;
    if (currentHash==0x586AFE3FF72D996E) {
        Vector3 point{}; point.x=300; point.y=400; point.z=0;
        memcpy(result,&point,sizeof(point));
    }
    if (currentHash==0xD5037BA82E12416F) { float s=0; auto it=entSpeed.find(args.at(0)); if (it!=entSpeed.end()) s=it->second; memcpy(result,&s,sizeof(s)); } // GET_ENTITY_SPEED
    if (currentHash==0x22B0D0E37CCB840D) ++fleeCalls; // TASK_SMART_FLEE_PED
    return result;
}
void scriptWait(DWORD) {}
void scriptRegister(HMODULE,void(*)()) {}
void scriptUnregister(HMODULE) {}
void keyboardHandlerRegister(KeyboardHandler) {}
void keyboardHandlerUnregister(KeyboardHandler) {}
int worldGetAllVehicles(int* out,int cap) { int n=testVehicleCount<cap?testVehicleCount:cap; for(int i=0;i<n;++i) out[i]=testVehicles[i]; return n; }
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
    // No HTTP worker or model response is needed to spawn beside the player.
    // Spawn always lands on foot — never auto-boards the player's vehicle.
    vehicleSpawns=0; groundSpawns=0;
    spawnCompanion(1); assert(companion==9 && vehicleSpawns==0 && groundSpawns==1);
    removeCompanion(); freeSeats=6;
    spawnCompanion(1); assert(companion==9 && vehicleSpawns==0 && groundSpawns==2);
    removeCompanion(); freeSeats=0;
    auto fullCar=spawnCompanion(1); assert(fullCar.ok && companion==9 && groundSpawns==3 && vehicleSpawns==0);
    removeCompanion(); playerInVehicle=false;
    spawnCompanion(1); assert(companion==9 && groundSpawns==4);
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
    assert(!execute({{"action","give_weapon"},{"weapon","WEAPON_NUKE"}},1).ok);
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
    // shoot_ped: any visible human ped, no combat required; player-aimed entity wins.
    shots=0; lastShotTarget=0; pedHuman=true; aimHit=false;
    execute({{"action","shoot_ped"}},1);
    assert(shots==1 && lastShotTarget==20 && mode=="shoot_ped");
    execute({{"action","stop"}},1);
    aimHit=true; aimEntity=30;
    execute({{"action","shoot_ped"}},1);
    assert(shots==2 && lastShotTarget==30);
    execute({{"action","stop"}},1);
    aimHit=false; aimEntity=0; pedHuman=false;
    int shotsBefore=shots;
    execute({{"action","shoot_ped"}},1); assert(shots==shotsBefore && mode=="shoot_ped"); // no target: mode persists, keeps scanning
    pedHuman=true;
    // shoot only picks red-dot hostiles: hate relationship counts without combat.
    pedRelation=5; shots=0; lastShotTarget=0;
    execute({{"action","shoot"}},1);
    assert(shots==1 && lastShotTarget==20 && mode=="shoot");
    execute({{"action","stop"}},1);
    pedRelation=0;
    // Persistent shoot mode + in-vehicle fire: shootStep re-engages on target
    // change/loss and uses TASK_VEHICLE_SHOOT_AT_PED while aboard.
    companionVehicle=200; attacker=true; visible=true;
    vehicleShots=0; lastVehicleShotTarget=0;
    execute({{"action","shoot"}},1);
    assert(mode=="shoot" && vehicleShots==1 && lastVehicleShotTarget==20);
    deadEntity=20; shootStep(1); // target dead: lock released, queue empty, no new task
    assert(vehicleShots==1 && shootTarget==0);
    deadEntity=0; shootRescanAt=0; shootStep(1); // rescan re-locks it: re-engage
    assert(vehicleShots==2 && lastVehicleShotTarget==20);
    execute({{"action","follow"}},1); assert(mode=="follow");
    companionVehicle=0; attacker=false;
    // Ammo top-up: low reserve ammo triggers a give + clip refill while engaging.
    selectedWeapon=joaat("WEAPON_ASSAULTRIFLE"); attacker=true; visible=true;
    ammoInWeapon=10; int givesBefore=weaponGiven, clipsBefore=clipSets, shotsBefore2=shots;
    execute({{"action","shoot"}},1);
    assert(weaponGiven==givesBefore+1 && clipSets==clipsBefore+1 && shots==shotsBefore2+1);
    ammoInWeapon=500; attacker=false; selectedWeapon=0;
    execute({{"action","stop"}},1);
    // Kill counter: engaged targets that die count only when the companion
    // dealt the damage or is recorded as killer; ped.kills is reported.
    companionKills=0; engagedPeds.clear(); deadEntity=0; companionDamaged=false; pedKiller=0;
    attacker=true; visible=true;
    execute({{"action","shoot"}},1); // engages ped 20
    deadEntity=20; companionDamaged=true;
    scanKills();
    assert(companionKills==1 && snapshot(1)["ped"]["kills"].get<int>()==1);
    engageTarget(30); deadEntity=30; companionDamaged=false; pedKiller=77;
    scanKills(); assert(companionKills==1); // killed by someone else: not counted
    engageTarget(40); deadEntity=40; pedKiller=9;
    scanKills(); assert(companionKills==2); // recorded killer is the companion
    deadEntity=0; companionDamaged=false; pedKiller=0; attacker=false;
    execute({{"action","stop"}},1);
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
    freeSeats=0; assert(!execute({{"action","enter_vehicle"}},1).ok && enterCalls==2); // never falls back to driver or any-seat
    execute({{"action","goto"},{"x",10.0},{"y",20.0},{"z",30.0}},1);
    assert(mode=="goto" && destination.x==10 && destination.y==20);
    execute({{"action","follow"}},1); assert(mode=="follow");
    execute({{"action","stop"}},1); assert(mode=="stop");
    execute({{"action","wander"}},1); assert(mode=="wander");
    // recall: teleport only while the player is in a MOVING vehicle (warp into
    // a free seat; a full car makes her chase in her own car) or when the
    // player is on foot and >=60m away. Parked car or <60m means no teleport.
    auto vec=[](float x,float y,float z){ Vector3 v{}; v.x=x; v.y=y; v.z=z; return v; };
    freeSeats=7; companionVehicle=0; warps=0; teleports=0; mode="follow"; driveToPlayer=false;
    entCoords[1]=vec(0,0,0); entCoords[9]=vec(0,50,0); entCoords[100]=vec(0,0,0);
    entSpeed[100]=5.0f; playerInVehicle=true;
    auto recalled=execute({{"action","recall"}},1);
    assert(recalled.ok && recalled.detail=="warped into seat 0" && warps==1 && warpSeat==0 && teleports==0);
    execute({{"action","teleport"}},1); assert(warps==2);
    mission=true;
    execute({{"action","recall"}},1); assert(warps==3); // missions don't block
    mission=false;
    mode="follow"; companionVehicle=100;
    auto aboard=execute({{"action","recall"}},1);
    assert(aboard.ok && aboard.detail=="already aboard" && mode=="follow" && warps==3);
    companionVehicle=0;
    entSpeed[100]=0.0f; entCoords[9]=vec(0,100,0); // parked car 100m away: drives over
    execute({{"action","recall"}},1); assert(mode=="drive" && driveToPlayer && warps==3 && teleports==0);
    mode="follow"; driveToPlayer=false;
    entCoords[9]=vec(0,10,0); // parked car 10m away: close -> comes on foot
    execute({{"action","recall"}},1); assert(mode=="follow" && teleports==0 && !driveToPlayer);
    entSpeed[100]=5.0f; freeSeats=0; entCoords[9]=vec(0,50,0); // moving but full: chases
    execute({{"action","recall"}},1); assert(mode=="drive" && warps==3 && teleports==0);
    mode="follow"; driveToPlayer=false; freeSeats=7;
    playerInVehicle=false; entCoords[9]=vec(0,100,0); // on foot 100m: ground teleport
    execute({{"action","recall"}},1); assert(teleports==1 && mode=="follow");
    entCoords[9]=vec(0,10,0); // on foot 10m: no teleport, walks over via follow
    execute({{"action","recall"}},1); assert(teleports==1 && mode=="follow");
    playerInVehicle=true; entCoords.clear(); entSpeed.clear();
    // drive: companion takes a nearby car's free driver seat, drives to coords, exits on arrival.
    entCoords[1]=vec(0,0,0); entCoords[200]=vec(10,0,0);
    testVehicles[0]=200; testVehicleCount=1; driverSeatFree=true; vehicleClass=0; driverPed=0;
    execute({{"action","drive"},{"x",500.0},{"y",0.0},{"z",0.0}},1);
    assert(mode=="drive" && driveUntil>GetTickCount64());
    int enterBefore=enterCalls;
    driveStep(1,vec(0,0,0)); // on foot: picks car 200, takes driver seat -1
    assert(enterCalls==enterBefore+1 && selectedSeat==-1 && mode=="drive");
    driveStep(1,vec(0,0,0)); // inside enter cooldown: no spam
    assert(enterCalls==enterBefore+1);
    companionVehicle=200; driverPed=9; // now behind the wheel of car 200
    driveStep(1,vec(100,0,0));
    assert(driveTasks==1 && brakeCalls>=1 && mode=="drive");
    driveStep(1,vec(495,0,0)); // within 12m of destination: handbrake + exit + follow
    assert(mode=="follow" && leaveCalls==1);
    // passenger (not driver) bails out instead of driving
    companionVehicle=200; driverPed=42; mode="drive"; driveUntil=GetTickCount64()+300000; driveDest=vec(500,0,0);
    driveStep(1,vec(100,0,0));
    assert(leaveCalls==2 && mode=="drive");
    companionVehicle=0;
    // no drivable car nearby -> reject back to follow
    testVehicleCount=0;
    driveStep(1,vec(0,0,0));
    assert(mode=="follow");
    // occupied driver seat also rejects
    testVehicleCount=1; driverSeatFree=false;
    execute({{"action","drive"},{"x",500.0},{"y",0.0},{"z",0.0}},1);
    driveStep(1,vec(0,0,0));
    assert(mode=="follow");
    // timeout gives up driving
    driverSeatFree=true;
    execute({{"action","drive"},{"x",500.0},{"y",0.0},{"z",0.0}},1);
    driveUntil=0; driveStep(1,vec(0,0,0));
    assert(mode=="follow");
    testVehicleCount=0; entCoords.clear(); mode="follow"; driveVehicle=0; companionVehicle=0; driverPed=0;
    // Proximity sensor: warns the AI on crowding/vehicle approach and auto-dodges
    // imminent hits; on-foot companion only, repeats debounced.
    pendingEvents=json::array(); lastTooCloseAt=lastVehCloseAt=dodgeUntil=0; fleeCalls=0; entSpeed.clear();
    entCoords[1]=vec(0,0,0); entCoords[9]=vec(0,5,0); entCoords[100]=vec(0,20,0);
    playerInVehicle=false; companionVehicle=0;
    proximitySensor(1); // 5m apart on foot: quiet
    assert(pendingEvents.empty() && fleeCalls==0);
    entCoords[1]=vec(0,4,0); // player crowds to 1m: too_close once, then debounced
    proximitySensor(1);
    assert(pendingEvents.size()==1 && pendingEvents[0]["type"]=="too_close"
        && pendingEvents[0]["meters"]==1.0);
    proximitySensor(1); assert(pendingEvents.size()==1);
    pendingEvents=json::array();
    playerInVehicle=true; entSpeed[100]=8.4f; // player vehicle ~30km/h
    entCoords[100]=vec(0,10,0); // 5m out: vehicle_close warning, not yet a dodge
    proximitySensor(1);
    assert(pendingEvents.size()==1 && pendingEvents[0]["type"]=="vehicle_close"
        && pendingEvents[0]["speed_kmh"]==30);
    entCoords[100]=vec(0,8,0); // 3m at 30km/h: imminent -> auto-dodge once
    proximitySensor(1);
    assert(fleeCalls==1 && dodgeUntil>GetTickCount64());
    proximitySensor(1); assert(fleeCalls==1); // dodge window suppresses re-issue
    companionVehicle=200; entCoords[100]=vec(0,8,0); entSpeed[100]=20.0f;
    pendingEvents=json::array(); lastVehCloseAt=0; dodgeUntil=0;
    proximitySensor(1); // companion aboard a vehicle: sensor idle
    assert(pendingEvents.empty() && fleeCalls==1);
    companionVehicle=0; playerInVehicle=true; entCoords.clear(); entSpeed.clear();
    pendingEvents=json::array(); mode="follow";
    // Driving catch-up: moving player vehicle + companion left behind on foot
    // warps into a free seat; a full car makes her take a car and chase beyond
    // 30m (debounced). Parked player car, close range, aboard, or non-follow
    // modes stay put.
    warps=0; companionVehicle=0; playerInVehicle=true; freeSeats=7; lastAutoChaseAt=0;
    entCoords[1]=vec(0,0,0); entCoords[9]=vec(0,50,0); entCoords[100]=vec(0,0,0);
    entSpeed[100]=0.0f; mode="follow";
    catchUpToPlayerVehicle(1,vec(0,50,0)); assert(warps==0 && mode=="follow"); // parked
    entSpeed[100]=5.0f;
    catchUpToPlayerVehicle(1,vec(0,5,0)); assert(warps==0 && mode=="follow"); // 5m: exit stays
    catchUpToPlayerVehicle(1,vec(0,50,0)); assert(warps==1 && warpSeat==0); // 50m: warped in
    companionVehicle=200; catchUpToPlayerVehicle(1,vec(0,50,0)); assert(warps==1); // aboard
    companionVehicle=0; freeSeats=0;
    catchUpToPlayerVehicle(1,vec(0,20,0)); assert(warps==1 && mode=="follow"); // full but close
    catchUpToPlayerVehicle(1,vec(0,50,0));
    assert(mode=="drive" && driveToPlayer && warps==1); // full & far: takes a car
    mode="follow"; driveToPlayer=false;
    catchUpToPlayerVehicle(1,vec(0,50,0)); assert(mode=="follow"); // debounced retry
    mode="stop"; lastAutoChaseAt=0;
    catchUpToPlayerVehicle(1,vec(0,50,0)); assert(mode=="stop"); // order kept
    mode="follow"; playerInVehicle=false;
    catchUpToPlayerVehicle(1,vec(0,50,0)); assert(mode=="follow"); // player on foot
    playerInVehicle=true; freeSeats=7; entCoords.clear(); entSpeed.clear(); companionVehicle=0;
    mode="follow"; driveToPlayer=false; driveUntil=0; driveVehicle=0; lastAutoChaseAt=0;
    // drive to=player: destination tracks the live player position and the
    // companion bails out once she closes within 15m of the player.
    entCoords[1]=vec(300,0,0); companionVehicle=200; driverPed=9; mode="drive";
    driveToPlayer=true; driveUntil=GetTickCount64()+300000; driveDest=vec(0,0,0);
    driveTaskAt=0; leaveCalls=0;
    driveStep(1,vec(100,0,0));
    assert(mode=="drive" && driveDest.x==300 && driveDest.y==0); // tracked player pos
    driveStep(1,vec(295,0,0)); // 5m from player: arrive -> handbrake + exit + follow
    assert(mode=="follow" && leaveCalls==1 && !driveToPlayer);
    driveToPlayer=false; companionVehicle=0; driverPed=0; entCoords.clear(); mode="follow"; driveVehicle=0;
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
