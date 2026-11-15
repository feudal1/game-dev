#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include <winhttp.h>
#include <atomic>
#include <mutex>
#include <string>
#include <fstream>
#include <cmath>
#include <algorithm>
#include <deque>
#include <vector>
#include "main.h"
#include "natives.h"
#include "json.hpp"

using json = nlohmann::json;
static std::mutex bridgeMutex;
static json latestState, responseCommands = json::array(), pendingEvents = json::array();
static std::atomic<bool> running{true};
static std::atomic<bool> workerStarted{false};
static INTERNET_PORT brainPort = 8809;
static std::atomic<int> keyRequest{0};
static unsigned epoch = 0;
static bool bridgeActive = false;
static Ped companion = 0;
static Blip companionBlip = 0;
static std::string companionModel = "a_f_y_hipster_02";
static void loadCompanionModel(const char* iniPath) {
    char name[128]{};
    GetPrivateProfileStringA("Companion", "Model", "a_f_y_hipster_02", name, sizeof(name), iniPath);
    std::string value(name);
    bool valid=!value.empty() && value.size()<sizeof(name)-1 && std::all_of(value.begin(),value.end(),[](unsigned char c) {
        return (c>='a' && c<='z') || (c>='A' && c<='Z') || (c>='0' && c<='9') || c=='_';
    });
    companionModel=valid?value:"a_f_y_hipster_02";
}
static std::string mode = "follow";
static Vector3 destination{};
static Vector3 driveDest{};
static Vehicle driveVehicle = 0;
static bool driveToPlayer = false; // drive "to":"player" tracks the live player position
static ULONGLONG driveUntil = 0, driveEnterAt = 0, driveTaskAt = 0, driveLeaveAt = 0;
static ULONGLONG lastAutoChaseAt = 0;    // debounce for the follow-mode car chase
static bool enabled = true;
static bool cutscenePaused = false;
static ULONGLONG climbUntil = 0;
static Ped shootTarget = 0;
static ULONGLONG shootTaskAt = 0;
static ULONGLONG shootRescanAt = 0;
static std::vector<Ped> shootQueue; // locked targets waiting behind shootTarget
static const char* const kWeaponWhitelist[] = {
    "WEAPON_PISTOL","WEAPON_COMBATPISTOL","WEAPON_APPISTOL","WEAPON_STUNGUN","WEAPON_FLAREGUN",
    "WEAPON_GADGETPISTOL","WEAPON_MARKSMANPISTOL","WEAPON_REVOLVER","WEAPON_DOUBLEACTION",
    "WEAPON_CERAMICPISTOL","WEAPON_NAVYREVOLVER","WEAPON_GOLDENREVOLVER",
    "WEAPON_MICROSMG","WEAPON_SMG","WEAPON_ASSAULTSMG","WEAPON_COMBATPDW","WEAPON_MACHINEPISTOL",
    "WEAPON_MINISMG","WEAPON_GUSENBERG",
    "WEAPON_PUMPSHOTGUN","WEAPON_SAWNOFFSHOTGUN","WEAPON_ASSAULTSHOTGUN","WEAPON_BULLPUPSHOTGUN",
    "WEAPON_HEAVYSHOTGUN","WEAPON_DBSHOTGUN","WEAPON_AUTOSHOTGUN","WEAPON_COMBATSHOTGUN",
    "WEAPON_ASSAULTRIFLE","WEAPON_CARBINERIFLE","WEAPON_ADVANCEDRIFLE","WEAPON_SPECIALCARBINE",
    "WEAPON_BULLPUPRIFLE","WEAPON_COMPACTRIFLE","WEAPON_MACHINEGUN",
    "WEAPON_SNIPERRIFLE","WEAPON_HEAVYSNIPER","WEAPON_MARKSMANRIFLE",
    "WEAPON_RPG","WEAPON_GRENADELAUNCHER","WEAPON_MINIGUN","WEAPON_RAILGUN","WEAPON_HOMINGLAUNCHER"
};
static std::string companionWeapon;
static Hash companionWeaponHash = 0;
struct CmdResult { bool ok=false; std::string detail; };
static json lastActionResult = json::array(); // per-command results of the latest batch
static int companionKills = 0;
static std::vector<Ped> engagedPeds; // recent shoot targets scanned for deaths
static Vehicle lastPlayerVehicle = 0;
static bool vehicleTracked = false;
static ULONGLONG lastVehicleEventAt = 0; // board_vehicle events debounced to 30s
static ULONGLONG lastExitEventAt = 0;    // exit_vehicle events debounced to 30s
static std::string curVehicleName;       // 车型名：board 时记录、下车事件复用
static ULONGLONG lastTooCloseAt = 0;     // too_close events debounced to 15s
static ULONGLONG lastVehCloseAt = 0;     // vehicle_close events debounced to 15s
static ULONGLONG lastProxAt = 0;         // proximity sensor poll (~10Hz, faster than the 1s state tick)
static ULONGLONG dodgeUntil = 0;         // auto-dodge window: pause follow/shoot/drive tasks
struct SpeedSample { ULONGLONG at; int kmh; bool inVehicle; };
static std::deque<SpeedSample> speedHistory;
static void recordSpeed(ULONGLONG now, int kmh, bool inVehicle) {
    // A pause/loading gap is not a continuous driving record.
    if (!speedHistory.empty() && now-speedHistory.back().at>5000) speedHistory.clear();
    while (!speedHistory.empty() && now-speedHistory.front().at>180000) speedHistory.pop_front();
    if (speedHistory.empty() || now-speedHistory.back().at>=1000)
        speedHistory.push_back({now,kmh,inVehicle});
}
static json speedTimeline(ULONGLONG now) {
    json samples=json::array();
    int peak=0, total=0;
    for (const auto& s:speedHistory) {
        samples.push_back({{"seconds_ago",(now-s.at)/1000.0},{"kmh",s.kmh},{"in_vehicle",s.inVehicle}});
        peak=std::max(peak,s.kmh); total+=s.kmh;
    }
    return {{"unit","km/h"},{"order","oldest_to_newest"},{"samples",samples},
        {"span_sec",speedHistory.empty()?0.0:(now-speedHistory.front().at)/1000.0},
        {"peak_kmh",peak},{"mean_kmh",speedHistory.empty()?0.0:double(total)/speedHistory.size()},
        {"interpretation","最近180秒实际采样，均速/峰值含步行，请按in_vehicle区分；根据序列判断加减速和持续高速，不要仅凭当前速度评价，也不要推断未记录时段。"}};
}
static char* str(const std::string& s) { return const_cast<char*>(s.c_str()); }
static void log(const std::string& s) {
    std::ofstream f("GameBuddyStory.log", std::ios::app);
    f << GetTickCount64() << " " << s << "\n";
}
static json position(Vector3 p) { return {{"x",p.x},{"y",p.y},{"z",p.z}}; }
static float distance(Vector3 a, Vector3 b) {
    return std::sqrt((a.x-b.x)*(a.x-b.x)+(a.y-b.y)*(a.y-b.y)+(a.z-b.z)*(a.z-b.z));
}
static float round1(float v) { return std::lround(v*10.0f)/10.0f; }

// No game natives may run in this thread. One outstanding request at a time.
static DWORD WINAPI httpWorker(void*) {
    HINTERNET session = WinHttpOpen(L"GameBuddyStory/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY,
                                    WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) { log("WinHttpOpen failed"); return 1; }
    WinHttpSetTimeouts(session, 3000, 3000, 5000, 120000);
    while (running) {
        json payload; unsigned requestEpoch;
        {
            std::lock_guard<std::mutex> guard(bridgeMutex);
            if (bridgeActive && !latestState.is_null()) {
                payload = latestState;
                payload["events"] = pendingEvents;
                pendingEvents = json::array();
            }
            requestEpoch = epoch;
        }
        if (payload.is_null()) { Sleep(250); continue; }
        HINTERNET connect = WinHttpConnect(session, L"127.0.0.1", brainPort, 0);
        HINTERNET request = connect ? WinHttpOpenRequest(connect, L"POST", L"/aiped/state",
            nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0) : nullptr;
        std::string body = payload.dump();
        bool ok = request && WinHttpSendRequest(request, L"Content-Type: application/json\r\n", -1,
                    body.data(), (DWORD)body.size(), (DWORD)body.size(), 0)
                    && WinHttpReceiveResponse(request, nullptr);
        DWORD status = 0, size = sizeof(status);
        if (ok) ok = WinHttpQueryHeaders(request, WINHTTP_QUERY_STATUS_CODE|WINHTTP_QUERY_FLAG_NUMBER,
                         WINHTTP_HEADER_NAME_BY_INDEX, &status, &size, WINHTTP_NO_HEADER_INDEX) && status == 200;
        std::string reply;
        while (ok) {
            char buf[8192]; DWORD got = 0;
            if (!WinHttpReadData(request, buf, sizeof(buf), &got)) { ok = false; break; }
            if (!got) break;
            reply.append(buf, got);
            if (reply.size() > 1024*1024) { ok = false; break; }
        }
        if (ok) {
            try {
                auto data = json::parse(reply);
                auto commands = data.value("commands", json::array());
                std::lock_guard<std::mutex> guard(bridgeMutex);
                bool cutscene = payload.value("context", json::object()).value("cutscene", false);
                if (bridgeActive && requestEpoch == epoch && !cutscene && commands.is_array())
                    for (auto& command : commands) responseCommands.push_back(command);
            } catch (const std::exception& e) { log(std::string("Invalid response: ")+e.what()); }
        } else log("Brain unavailable, HTTP="+std::to_string(status));
        if (request) WinHttpCloseHandle(request);
        if (connect) WinHttpCloseHandle(connect);
        for (int i=0; i<30 && running; ++i) Sleep(100);
    }
    WinHttpCloseHandle(session);
    return 0;
}

static void removeCompanion(bool deactivateBridge = true) {
    if (companionBlip) UI::REMOVE_BLIP(&companionBlip);
    companionBlip = 0;
    if (companion && ENTITY::DOES_ENTITY_EXIST(companion)) PED::DELETE_PED(&companion);
    companion = 0;
    climbUntil = 0;
    companionWeapon.clear();
    companionWeaponHash = 0;
    shootTarget = 0;
    shootTaskAt = 0;
    shootRescanAt = 0;
    shootQueue.clear();
    std::lock_guard<std::mutex> guard(bridgeMutex);
    if (deactivateBridge) bridgeActive = false;
    ++epoch;
    responseCommands = pendingEvents = json::array();
    latestState = nullptr;
    lastActionResult = json::array();
}
static CmdResult spawnCompanion(Ped player) {
    Hash model = GAMEPLAY::GET_HASH_KEY(str(companionModel));
    // Streamed DLC peds may report in_cdimage=false; try loading first.
    STREAMING::REQUEST_MODEL(model);
    auto deadline = GetTickCount64()+5000;
    while (!STREAMING::HAS_MODEL_LOADED(model) && GetTickCount64()<deadline) WAIT(50);
    if (!STREAMING::HAS_MODEL_LOADED(model)) {
        log("Companion model unavailable: "+companionModel+"; in_cdimage="+
            (STREAMING::IS_MODEL_IN_CDIMAGE(model) ? "true" : "false")+" valid="+
            (STREAMING::IS_MODEL_VALID(model) ? "true" : "false")+
            "; falling back to a_f_y_hipster_02");
        model=GAMEPLAY::GET_HASH_KEY(str("a_f_y_hipster_02"));
        STREAMING::REQUEST_MODEL(model);
        deadline = GetTickCount64()+5000;
        while (!STREAMING::HAS_MODEL_LOADED(model) && GetTickCount64()<deadline) WAIT(50);
    }
    if (!STREAMING::HAS_MODEL_LOADED(model)) { log("Model load timed out"); return {false,"model load timed out"}; }
    // Local spawning must work even when the brain is unavailable.
    // Always spawn on foot beside the player — never auto-board the player's
    // vehicle (occupying a story vehicle can softlock missions); boarding is
    // only via the explicit enter_vehicle command.
    auto p = ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(player, 1.5f, 1.5f, 0);
    float gz=0;
    if (GAMEPLAY::GET_GROUND_Z_FOR_3D_COORD(p.x,p.y,p.z+2.0f,&gz,0)) p.z=gz;
    companion = PED::CREATE_PED(4, model, p.x,p.y,p.z,ENTITY::GET_ENTITY_HEADING(player), false,false);
    STREAMING::SET_MODEL_AS_NO_LONGER_NEEDED(model);
    if (!companion) { log("Companion creation failed"); return {false,"companion creation failed"}; }
    ENTITY::SET_ENTITY_AS_MISSION_ENTITY(companion,true,true);
    ENTITY::SET_ENTITY_INVINCIBLE(companion,true);
    PED::SET_BLOCKING_OF_NON_TEMPORARY_EVENTS(companion,true);
    PED::SET_PED_CAN_BE_DRAGGED_OUT(companion,false);
    PED::SET_PED_CONFIG_FLAG(companion,184,true);
    PED::SET_PED_DEFAULT_COMPONENT_VARIATION(companion);
    companionBlip = UI::ADD_BLIP_FOR_ENTITY(companion);
    UI::SET_BLIP_SPRITE(companionBlip,1);
    UI::SET_BLIP_COLOUR(companionBlip,3);
    UI::SET_BLIP_SCALE(companionBlip,0.85f);
    UI::SET_BLIP_AS_SHORT_RANGE(companionBlip,false);
    UI::BEGIN_TEXT_COMMAND_SET_BLIP_NAME(str("STRING"));
    UI::_ADD_TEXT_COMPONENT_STRING(str("AI Companion"));
    UI::END_TEXT_COMMAND_SET_BLIP_NAME(companionBlip);
    mode = "follow";
    companionKills = 0;
    engagedPeds.clear();
    shootQueue.clear();
    log("Companion spawned");
    return {true,""};
}

static Vehicle vehicleFor(Ped player) {
    auto current = PED::GET_VEHICLE_PED_IS_IN(player,false);
    if (current) return current;
    Vehicle vehicles[128]; int count = worldGetAllVehicles(vehicles,128);
    auto p = ENTITY::GET_ENTITY_COORDS(player,true); float best = 20;
    Vehicle found = 0;
    for (int i=0;i<count;++i) {
        float d = distance(p,ENTITY::GET_ENTITY_COORDS(vehicles[i],true));
        if (d<best) { best=d; found=vehicles[i]; }
    }
    return found;
}
static bool driveClassOk(int cls) {
    switch (cls) {
        case 0: case 1: case 2: case 3: case 4: case 5: case 6: case 7:
        case 9: case 10: case 11: case 12: return true;
        default: return false;
    }
}
// Nearest car within 45m of the companion that she can actually take:
// free driver seat, drivable class, never the vehicle the player is riding in.
static Vehicle drivableVehicleFor(Ped player) {
    auto p=ENTITY::GET_ENTITY_COORDS(companion,true);
    auto playerVeh=PED::GET_VEHICLE_PED_IS_IN(player,false);
    Vehicle vehicles[128]; int count=worldGetAllVehicles(vehicles,128);
    Vehicle best=0; float bestD=45;
    for (int i=0;i<count;++i) {
        Vehicle v=vehicles[i];
        if (!v || v==playerVeh || !ENTITY::DOES_ENTITY_EXIST(v) || ENTITY::IS_ENTITY_DEAD(v)) continue;
        if (!driveClassOk(VEHICLE::GET_VEHICLE_CLASS(v)) || !VEHICLE::IS_VEHICLE_SEAT_FREE(v,-1)) continue;
        float d=distance(p,ENTITY::GET_ENTITY_COORDS(v,true));
        if (d<bestD) { bestD=d; best=v; }
    }
    return best;
}
// Companion is driving: pull the handbrake; bail also gets them out on foot.
static void haltDriving(bool bail) {
    driveToPlayer=false;
    if (!companion || !ENTITY::DOES_ENTITY_EXIST(companion)) return;
    auto v=PED::GET_VEHICLE_PED_IS_IN(companion,false);
    if (!v || VEHICLE::GET_PED_IN_VEHICLE_SEAT(v,-1)!=companion) return;
    VEHICLE::SET_VEHICLE_HANDBRAKE(v,true);
    if (bail) AI::TASK_LEAVE_VEHICLE(companion,v,0);
}
static void driveStep(Ped player, Vector3 q) {
    auto dv=PED::GET_VEHICLE_PED_IS_IN(companion,false);
    ULONGLONG now=GetTickCount64();
    if (now>=driveUntil) { haltDriving(true); mode="follow"; log("Drive timed out"); return; }
    if (driveToPlayer) driveDest=ENTITY::GET_ENTITY_COORDS(player,true); // chase the live player
    if (!dv) {
        if (driveVehicle && (!ENTITY::DOES_ENTITY_EXIST(driveVehicle) || !VEHICLE::IS_VEHICLE_SEAT_FREE(driveVehicle,-1)))
            driveVehicle=0;
        if (!driveVehicle) driveVehicle=drivableVehicleFor(player);
        if (!driveVehicle) { log("Drive rejected: no car with free driver seat near player"); mode="follow"; driveToPlayer=false; return; }
        if (now>=driveEnterAt) {
            AI::TASK_ENTER_VEHICLE(companion,driveVehicle,20000,-1,2.0f,1,0);
            driveEnterAt=now+4000;
        }
        return;
    }
    driveVehicle=0;
    if (VEHICLE::GET_PED_IN_VEHICLE_SEAT(dv,-1)!=companion) {
        if (now>=driveLeaveAt) { AI::TASK_LEAVE_VEHICLE(companion,dv,0); driveLeaveAt=now+3000; }
        return;
    }
    if (distance(q,driveDest)<(driveToPlayer?15.0f:12.0f)) { haltDriving(true); mode="follow"; log("Drive arrived"); return; }
    if (now>=driveTaskAt) {
        VEHICLE::SET_VEHICLE_HANDBRAKE(dv,false);
        AI::TASK_VEHICLE_DRIVE_TO_COORD(companion,dv,driveDest.x,driveDest.y,driveDest.z,15.0f,0,
            ENTITY::GET_ENTITY_MODEL(dv),786603,8.0f,0.0f);
        driveTaskAt=now+3000;
    }
}
// "Come to me" is always a drive, never a teleport: she takes a nearby car
// and tracks the live player position (driveStep retargets it each tick).
static void startDriveToPlayer(Ped player) {
    driveToPlayer=true;
    driveDest=ENTITY::GET_ENTITY_COORDS(player,true);
    mode="drive";
    driveUntil=GetTickCount64()+300000;
    driveEnterAt=driveTaskAt=driveLeaveAt=0;
    driveVehicle=0;
}
// Teleport is allowed in exactly two cases: the player's car is moving (warp
// into a free seat — a parked car never warps), or the player is on foot and
// >=60m away (drop beside them). Everything else comes by car or on foot.
// A missing/dead body still respawns beside the player.
static CmdResult recallCompanion(Ped player) {
    if (!companion || !ENTITY::DOES_ENTITY_EXIST(companion) || ENTITY::IS_ENTITY_DEAD(companion)) {
        removeCompanion();
        return spawnCompanion(player);
    }
    auto pv=PED::GET_VEHICLE_PED_IS_IN(player,false);
    if (pv && PED::IS_PED_IN_VEHICLE(companion,pv,false)) {
        mode="follow"; driveToPlayer=false;
        return {true,"already aboard"};
    }
    auto p=ENTITY::GET_ENTITY_COORDS(player,true), q=ENTITY::GET_ENTITY_COORDS(companion,true);
    if (pv && ENTITY::GET_ENTITY_SPEED(pv)>=1.0f) {
        for (int seat=0;seat<VEHICLE::GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS(pv);++seat) {
            if (VEHICLE::IS_VEHICLE_SEAT_FREE(pv,seat)) {
                AI::CLEAR_PED_TASKS(companion);
                PED::SET_PED_INTO_VEHICLE(companion,pv,seat);
                mode="follow"; driveToPlayer=false;
                log("Companion warped into moving vehicle seat "+std::to_string(seat));
                return {true,"warped into seat "+std::to_string(seat)};
            }
        }
        // Car moving but full: she takes her own car and chases.
        AI::CLEAR_PED_TASKS(companion);
        startDriveToPlayer(player);
        log("Player car full, companion chases in another car");
        return {true,"car full, chasing in another car"};
    }
    if (!pv && distance(p,q)>=60.0f) {
        mode="follow"; driveToPlayer=false;
        AI::CLEAR_PED_TASKS_IMMEDIATELY(companion);
        auto nearby=ENTITY::GET_OFFSET_FROM_ENTITY_IN_WORLD_COORDS(player,1.5f,1.5f,0);
        ENTITY::SET_ENTITY_COORDS(companion,nearby.x,nearby.y,nearby.z,false,false,false,true);
        log("Companion teleported to player on foot");
        return {true,"teleported"};
    }
    if (distance(p,q)>=60.0f) {
        // Parked car and far away: no teleport, she drives over.
        AI::CLEAR_PED_TASKS(companion);
        startDriveToPlayer(player);
        log("Companion coming by car");
        return {true,"driving to player"};
    }
    // Close by: just come over on foot.
    mode="follow"; driveToPlayer=false;
    AI::CLEAR_PED_TASKS(companion);
    return {true,"following"};
}
static bool isShootMode() { return mode=="shoot" || mode=="shoot_ped"; }
struct ShootCand { Ped ped; float dist; bool aimed; };
// shoot = visible combatants only; shoot_ped = any visible human ped. The
// player's aimed ped sorts first, then nearest within 60m; returns up to
// `limit` locked targets, killed one by one.
static std::vector<Ped> pickShootTargets(Ped player, bool anyPed, int limit) {
    Ped peds[128]; int count=worldGetAllPeds(peds,128);
    std::vector<ShootCand> cands;
    auto origin=ENTITY::GET_ENTITY_COORDS(companion,true);
    // Red-dot hostiles: in combat, or relationship Hate(5)+ toward either side
    // (Pedestrians=255 excluded). Dislike(4) and below stay untouched.
    auto relHostile=[](int r){ return r>=5 && r!=255; };
    auto consider=[&](Ped candidate,bool aimed) {
        if (!candidate || candidate==player || candidate==companion || ENTITY::IS_ENTITY_DEAD(candidate)) return;
        if (anyPed && !PED::IS_PED_HUMAN(candidate)) return;
        if (!anyPed) {
            bool hostile=PED::IS_PED_IN_COMBAT(candidate,player)||PED::IS_PED_IN_COMBAT(candidate,companion)
                ||relHostile(PED::GET_RELATIONSHIP_BETWEEN_PEDS(candidate,player))
                ||relHostile(PED::GET_RELATIONSHIP_BETWEEN_PEDS(player,candidate));
            if (!hostile) return;
        }
        float d=distance(origin,ENTITY::GET_ENTITY_COORDS(candidate,true));
        if (d<60 && ENTITY::HAS_ENTITY_CLEAR_LOS_TO_ENTITY(companion,candidate,17))
            cands.push_back({candidate,d,aimed});
    };
    if (anyPed) {
        Entity aimed=0;
        if (PLAYER::GET_ENTITY_PLAYER_IS_FREE_AIMING_AT(PLAYER::PLAYER_ID(),&aimed) && aimed
            && aimed!=player && aimed!=companion && ENTITY::IS_ENTITY_A_PED(aimed))
            consider((Ped)aimed,true);
    }
    for (int i=0;i<count;++i) consider(peds[i],false);
    std::sort(cands.begin(),cands.end(),[](const ShootCand&a,const ShootCand&b){
        if (a.aimed!=b.aimed) return a.aimed;
        return a.dist<b.dist;
    });
    std::vector<Ped> out;
    for (auto& c:cands) { out.push_back(c.ped); if ((int)out.size()>=limit) break; }
    return out;
}
// Keep a weapon the AI asked for; only arm a pistol when completely unarmed,
// and top up ammo so sustained fire does not stall.
static void ensureArmed() {
    Hash unarmed=GAMEPLAY::GET_HASH_KEY(str("WEAPON_UNARMED"));
    if (WEAPON::GET_SELECTED_PED_WEAPON(companion)==unarmed) {
        Hash pistol=GAMEPLAY::GET_HASH_KEY(str("WEAPON_PISTOL"));
        WEAPON::GIVE_WEAPON_TO_PED(companion,pistol,60,false,true);
        if (!companionWeaponHash) { companionWeapon="WEAPON_PISTOL"; companionWeaponHash=pistol; }
    }
    Hash cur=WEAPON::GET_SELECTED_PED_WEAPON(companion);
    int ammo=cur&&cur!=unarmed?WEAPON::GET_AMMO_IN_PED_WEAPON(companion,cur):-1;
    if (ammo>=0 && ammo<30) {
        WEAPON::GIVE_WEAPON_TO_PED(companion,cur,300,false,false);
        int maxClip=WEAPON::GET_MAX_AMMO_IN_CLIP(companion,cur,true);
        if (maxClip>0) WEAPON::SET_AMMO_IN_CLIP(companion,cur,maxClip);
    }
}
static void noteEngaged(Ped target) {
    for (auto p:engagedPeds) if (p==target) return;
    if (engagedPeds.size()>=64) engagedPeds.erase(engagedPeds.begin());
    engagedPeds.push_back(target);
}
static void engageTarget(Ped target) {
    ensureArmed();
    noteEngaged(target);
    if (PED::IS_PED_IN_ANY_VEHICLE(companion,false))
        AI::TASK_VEHICLE_SHOOT_AT_PED(companion,target,20.0f);
    else
        AI::TASK_SHOOT_AT_ENTITY(companion,target,2000,GAMEPLAY::GET_HASH_KEY(str("FIRING_PATTERN_BURST_FIRE_PISTOL")));
}
static CmdResult giveWeaponCmd(const json& c) {
    if (!companion || !ENTITY::DOES_ENTITY_EXIST(companion)) return {false,"no companion"};
    std::string w=c.value("weapon","");
    Hash wh=0;
    for (const char* name:kWeaponWhitelist) if (w==name) { wh=GAMEPLAY::GET_HASH_KEY(const_cast<char*>(name)); break; }
    if (!wh) { log("give_weapon rejected: weapon not whitelisted: "+w); return {false,"weapon not whitelisted: "+w}; }
    int ammo=std::clamp(c.value("ammo",250),1,9999);
    WEAPON::GIVE_WEAPON_TO_PED(companion,wh,ammo,false,false);
    int maxClip=WEAPON::GET_MAX_AMMO_IN_CLIP(companion,wh,true);
    if (maxClip>0) WEAPON::SET_AMMO_IN_CLIP(companion,wh,maxClip);
    WEAPON::SET_CURRENT_PED_WEAPON(companion,wh,true);
    companionWeapon=w; companionWeaponHash=wh;
    log("Gave "+w+" ammo="+std::to_string(ammo));
    return {true,w};
}
// Count engaged targets that died; killer or companion damage both count.
static void scanKills() {
    if (!companion) { engagedPeds.clear(); return; }
    for (size_t i=engagedPeds.size(); i-->0;) {
        Ped t=engagedPeds[i];
        if (!t || !ENTITY::DOES_ENTITY_EXIST(t)) { engagedPeds.erase(engagedPeds.begin()+i); continue; }
        if (!ENTITY::IS_ENTITY_DEAD(t)) continue;
        engagedPeds.erase(engagedPeds.begin()+i);
        if (PED::_GET_PED_KILLER(t)==companion
            || ENTITY::HAS_ENTITY_BEEN_DAMAGED_BY_ENTITY(t,companion,true)) {
            ++companionKills;
            log("Companion kill #"+std::to_string(companionKills));
        }
    }
}
static bool shootTargetAlive(Ped t) {
    return t && ENTITY::DOES_ENTITY_EXIST(t) && !ENTITY::IS_ENTITY_DEAD(t);
}
// Persistent shoot mode: locked targets are killed one by one. The queue is
// refilled by rescans; a movement command (follow/stop/goto/...) leaves it.
static void shootStep(Ped player) {
    if (!isShootMode()) { shootTarget=0; shootTaskAt=0; shootRescanAt=0; shootQueue.clear(); return; }
    if (!companion || !ENTITY::DOES_ENTITY_EXIST(companion) || ENTITY::IS_ENTITY_DEAD(companion)) {
        mode="follow"; shootTarget=0; shootQueue.clear(); return;
    }
    ULONGLONG now=GetTickCount64();
    if (shootTarget && !shootTargetAlive(shootTarget)) {
        shootQueue.erase(std::remove(shootQueue.begin(),shootQueue.end(),shootTarget),shootQueue.end());
        shootTarget=0;
    }
    if (!shootTarget) {
        while (!shootQueue.empty()) {
            Ped t=shootQueue.front(); shootQueue.erase(shootQueue.begin());
            if (shootTargetAlive(t)) { shootTarget=t; shootTaskAt=0; break; }
        }
        if (!shootTarget && now>=shootRescanAt) {
            shootRescanAt=now+3000;
            for (auto t:pickShootTargets(player,mode=="shoot_ped",4)) {
                if (t!=shootTarget && std::find(shootQueue.begin(),shootQueue.end(),t)==shootQueue.end())
                    shootQueue.push_back(t);
            }
            if (!shootQueue.empty()) { shootTarget=shootQueue.front(); shootQueue.erase(shootQueue.begin()); shootTaskAt=0; }
        }
    }
    if (shootTarget) {
        if (now>=shootTaskAt) { engageTarget(shootTarget); shootTaskAt=now+1500; }
    } else if (now>=shootTaskAt) {
        if (!PED::IS_PED_IN_ANY_VEHICLE(companion,false)) { AI::CLEAR_PED_TASKS(companion); AI::TASK_STAND_STILL(companion,-1); }
        shootTaskAt=now+1500;
    }
}
static CmdResult execute(const json& c, Ped player) {
    if (!c.is_object()) return {false,"bad command"};
    std::string action = c.value("action", "");
    auto reject=[&](const std::string& why) { log(action+" rejected: "+why); return CmdResult{false,why}; };
    if (action=="recall" || action=="spawn" || action=="respawn" || action=="teleport") return recallCompanion(player);
    if (action=="climb") {
        if (PED::IS_PED_IN_ANY_VEHICLE(companion,false)) return {false,"in vehicle"};
        if (GetTickCount64()<climbUntil) return {true,"cooldown"};
        AI::TASK_CLIMB(companion,true);
        climbUntil=GetTickCount64()+3000;
        mode="follow";
        return {true,""};
    }
    if (action=="shoot" || action=="shoot_ped") {
        if (!companion || !ENTITY::DOES_ENTITY_EXIST(companion)) return {false,"no companion"};
        if (mode=="drive") haltDriving(false);
        if (c.contains("weapon")) { auto gw=giveWeaponCmd(c); if (!gw.ok) return gw; }
        bool anyPed=action=="shoot_ped";
        mode=anyPed?"shoot_ped":"shoot";
        auto found=pickShootTargets(player,anyPed,4);
        shootQueue.clear();
        if (!found.empty()) {
            shootTarget=found.front();
            shootQueue.assign(found.begin()+1,found.end());
        } else shootTarget=0;
        shootRescanAt=GetTickCount64()+3000;
        shootTaskAt=GetTickCount64()+1500;
        AI::CLEAR_PED_TASKS(companion); // drop any follow/walk task: shoot mode holds position
        if (shootTarget) {
            engageTarget(shootTarget);
            log(anyPed?"Shooting at ped":"Shooting at visible attacker");
            return {true,found.size()>1?"engaging "+std::to_string(found.size())+" targets":"engaging"};
        }
        if (!PED::IS_PED_IN_ANY_VEHICLE(companion,false)) AI::TASK_STAND_STILL(companion,-1);
        log("Shoot mode: no target yet, keeps scanning");
        return {true,"watching for target"};
    }
    if (action=="give_weapon") return giveWeaponCmd(c);
    if (action=="heal") {
        int max=ENTITY::GET_ENTITY_MAX_HEALTH(player), cur=ENTITY::GET_ENTITY_HEALTH(player);
        int amount=std::clamp(c.value("amount",0),0,100000);
        int target=amount?std::min(max,cur+amount):max;
        if (target<=cur) return reject("already at full health");
        ENTITY::SET_ENTITY_HEALTH(player,target);
        log("Healed player "+std::to_string(cur)+"->"+std::to_string(target));
        return {true,""};
    }
    if (action=="follow") { if (isShootMode()) AI::CLEAR_PED_TASKS(companion); if (mode=="drive") haltDriving(true); mode="follow"; return {true,""}; }
    if (action=="stop") { if (mode=="drive") haltDriving(false); mode="stop"; AI::CLEAR_PED_TASKS(companion); AI::TASK_STAND_STILL(companion,-1); return {true,""}; }
    if (action=="wander") { if (mode=="drive") haltDriving(true); mode="wander"; AI::TASK_WANDER_STANDARD(companion,10,10); return {true,""}; }
    if (action=="goto") {
        if (!c.contains("x") || !c.contains("y") || !c.contains("z")) return reject("missing coords");
        destination.x=c.at("x").get<float>(); destination.y=c.at("y").get<float>(); destination.z=c.at("z").get<float>();
        if (!std::isfinite(destination.x)||!std::isfinite(destination.y)||!std::isfinite(destination.z)) return reject("bad coords");
        if (mode=="drive") haltDriving(true);
        mode="goto";
        AI::TASK_GO_STRAIGHT_TO_COORD(companion,destination.x,destination.y,destination.z,2,-1,0,0.5f);
        return {true,""};
    }
    if (action=="drive") {
        if (c.value("to","")=="player") {
            startDriveToPlayer(player);
        } else {
            if (!c.contains("x") || !c.contains("y") || !c.contains("z")) return reject("missing coords");
            driveDest.x=c.at("x").get<float>(); driveDest.y=c.at("y").get<float>(); driveDest.z=c.at("z").get<float>();
            if (!std::isfinite(driveDest.x)||!std::isfinite(driveDest.y)||!std::isfinite(driveDest.z)) return reject("bad coords");
            driveToPlayer=false;
            mode="drive";
            driveUntil=GetTickCount64()+300000;
            driveEnterAt=driveTaskAt=driveLeaveAt=0;
            driveVehicle=0;
        }
        log("Drive requested");
        return {true,""};
    }
    if (action=="enter_vehicle") {
        auto v=vehicleFor(player);
        if (!v) return {false,"no vehicle nearby"};
        if (PED::IS_PED_IN_VEHICLE(companion,v,false)) { mode="veh"; return {true,"already aboard"}; }
        for (int seat=0;seat<VEHICLE::GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS(v);++seat) {
            if (VEHICLE::IS_VEHICLE_SEAT_FREE(v,seat)) {
                mode="veh"; AI::TASK_ENTER_VEHICLE(companion,v,15000,seat,2,1,0);
                return {true,""};
            }
        }
        return {false,"no empty passenger seat"};
    }
    if (action=="exit_vehicle") {
        if (PED::IS_PED_IN_ANY_VEHICLE(companion,false)) AI::TASK_LEAVE_VEHICLE(companion,PED::GET_VEHICLE_PED_IS_IN(companion,false),0);
        mode="follow";
        return {true,""};
    }
    if (action=="anim") {
        auto dict=c.value("dict", ""), name=c.value("name", "");
        if (dict.empty()||name.empty()) return reject("missing dict/name");
        STREAMING::REQUEST_ANIM_DICT(str(dict)); auto deadline=GetTickCount64()+2000;
        while (!STREAMING::HAS_ANIM_DICT_LOADED(str(dict)) && GetTickCount64()<deadline) WAIT(50);
        if (!STREAMING::HAS_ANIM_DICT_LOADED(str(dict))) return {false,"anim dict failed to load"};
        AI::TASK_PLAY_ANIM(companion,str(dict),str(name),8,-8,std::clamp(c.value("duration",4000),0,30000),1,0,false,false,false);
        STREAMING::REMOVE_ANIM_DICT(str(dict));
        return {true,""};
    }
    return {false,"unknown action"};
}

static json snapshot(Ped player) {
    auto p=ENTITY::GET_ENTITY_COORDS(player,true);
    bool hasCompanion=companion && ENTITY::DOES_ENTITY_EXIST(companion);
    auto q=hasCompanion?ENTITY::GET_ENTITY_COORDS(companion,true):p;
    auto now=GetTickCount64();
    int speed=int(ENTITY::GET_ENTITY_SPEED(player)*3.6f);
    auto v=PED::GET_VEHICLE_PED_IS_IN(player,false);
    recordSpeed(now,speed,bool(v));
    json weaponJson=nullptr;
    if (hasCompanion && companionWeaponHash && WEAPON::HAS_PED_GOT_WEAPON(companion,companionWeaponHash,false))
        weaponJson=companionWeapon;
    // Vehicle identity for both peds: model name, plate, seat (-1=driver).
    auto vehInfo=[&](Ped who)->json {
        auto veh=PED::GET_VEHICLE_PED_IS_IN(who,false);
        if (!veh) return nullptr;
        Hash model=ENTITY::GET_ENTITY_MODEL(veh);
        char* plate=VEHICLE::GET_VEHICLE_NUMBER_PLATE_TEXT(veh);
        int seat=-99;
        for (int s=-1;s<VEHICLE::GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS(veh) && seat==-99;++s)
            if (VEHICLE::GET_PED_IN_VEHICLE_SEAT(veh,s)==who) seat=s;
        json info={{"name",VEHICLE::GET_DISPLAY_NAME_FROM_VEHICLE_MODEL(model)},{"plate",plate?plate:""}};
        info["seat"]=seat==-99?json(nullptr):json(seat);
        return info;
    };
    auto cv=hasCompanion?PED::GET_VEHICLE_PED_IS_IN(companion,false):(Vehicle)0;
    json state={{"you",{{"pos",position(p)},{"health",ENTITY::GET_ENTITY_HEALTH(player)/2},
        {"speed",speed},{"speed_history",speedTimeline(now)},{"wanted",PLAYER::GET_PLAYER_WANTED_LEVEL(PLAYER::PLAYER_ID())}}},
        {"ped",{{"pos",position(q)},{"health",hasCompanion?ENTITY::GET_ENTITY_HEALTH(companion)/2:0},
            {"dist",hasCompanion?distance(p,q):-1},{"mode",hasCompanion?mode:"paused"},
            {"in_vehicle",hasCompanion && bool(PED::IS_PED_IN_ANY_VEHICLE(companion,false))},
            {"vehicle",hasCompanion?vehInfo(companion):json(nullptr)},
            {"weapon",weaponJson},
            {"shooting",hasCompanion && bool(PED::IS_PED_SHOOTING(companion))},
            {"kills",companionKills}}},
        {"context",{{"source","gta5-story"},{"game","GTA5 Legacy story mode"},
            {"cutscene",bool(CUTSCENE::IS_CUTSCENE_ACTIVE())},
            {"last_action",lastActionResult},
            {"shoot_help","shoot: 持续射击模式，只打红点敌人——60米内视线可见、正与玩家/同伴交战或仇视玩家的敌对 ped，不打路人平民；一个个击杀，队列由游戏端补充；徒步和乘车都行（车内扫射），找不到目标时待机继续找，stop/follow/goto等移动指令退出。支持带weapon参数一步拿枪开枪。ped.shooting表示实际开火状态，指令不代表命中。"},
            {"shoot_ped_help","shoot_ped: 持续射击模式，全都射——打60米内视线可见的所有行人，不限交战状态，平民也打；玩家用枪瞄准某个行人时优先打他。不会打玩家、动物和尸体，但可能误伤任务 NPC、惊动路人触发通缉；找不到目标待机继续找，stop/follow退出。车内也能打。空手自动补手枪，弹药耗尽自动补充。支持带weapon参数一步拿枪开枪。"},
            {"climb_help","支持动：[{\"action\":\"climb\"}]，在人物靠近可攀爬矮墙/栏杆时尝试翻越；不是穿墙，不能翻任意高墙，动作是否成功以之后状态为准。"},
            {"weapon_help","give_weapon: 给同伴发放白名单枪械并立即手持，车内也能发；参数 weapon=武器名（WEAPON_PISTOL/COMBATPISTOL/REVOLVER/APPISTOL/SMG/ASSAULTSMG/MICROSMG/PUMPSHOTGUN/ASSAULTSHOTGUN/ASSAULTRIFLE/CARBINERIFLE/SPECIALCARBINE/BULLPUPRIFLE/COMPACTRIFLE/SNIPERRIFLE/HEAVYSNIPER/MARKSMANRIFLE/RPG/GRENADELAUNCHER/MINIGUN/RAILGUN/HOMINGLAUNCHER/STUNGUN 等），ammo=弹药量可选默认250；重复下发同一把枪=补充弹药并装满弹匣，名单外武器会被拒绝。ped.weapon 为当前持枪名，null 表示未持枪。"},
            {"heal_help","heal: 给玩家回血；不带参数回满生命，amount 可指定回血点数不超过上限；玩家死亡或过场时不可用。"},
            {"recall_help","recall: 叫同伴来找玩家。允许瞬移只有两种：玩家在行驶的车里→直接坐进空副驾驶/后座（车满则她自己找车开来追）；玩家徒步且相距≥60米→落在身边。其余不能瞬移：玩家车停着且相距≥60米→她自己开车过来；相距<60米→步行过来跟随。已坐在玩家车内时不动作；人物缺失时重新生成。"},
            {"drive_help","drive: 同伴找自己45米内驾驶位空闲的普通车开车；to=player 时开车来找玩家（实时跟随玩家位置，接近15米后下车转跟随），也可给 x,y,z 坐标开去指定地点，到达或约5分钟超时后下车；不抢玩家当前乘坐的车，摩托/船/飞机/急救等车型不参与；任务中也可用。"},
            {"zone",ZONE::GET_NAME_OF_ZONE(p.x,p.y,p.z)}, {"mission",bool(GAMEPLAY::GET_MISSION_FLAG())},
            {"same_vehicle",bool(v&&cv&&v==cv)}}}};
    if (v) state["you"]["in_vehicle"]=VEHICLE::GET_DISPLAY_NAME_FROM_VEHICLE_MODEL(ENTITY::GET_ENTITY_MODEL(v));
    state["you"]["vehicle"]=vehInfo(player);
    Hash street=0,crossing=0; PATHFIND::GET_STREET_NAME_AT_COORD(p.x,p.y,p.z,&street,&crossing);
    state["context"]["street"]=UI::GET_STREET_NAME_FROM_HASH_KEY(street);
    state["context"]["hour"]=TIME::GET_CLOCK_HOURS();
    // Read the user's purple map waypoint on the game fiber, never in HTTP.
    state["context"]["waypoint"] = nullptr;
    if (UI::IS_WAYPOINT_ACTIVE()) {
        auto blip = UI::GET_FIRST_BLIP_INFO_ID(8);
        if (UI::DOES_BLIP_EXIST(blip)) {
            auto target = UI::GET_BLIP_COORDS(blip);
            state["context"]["waypoint"] = {
                {"pos",position(target)},
                {"distance_2d",std::hypot(target.x-p.x,target.y-p.y)},
                {"zone",ZONE::GET_NAME_OF_ZONE(target.x,target.y,target.z)},
                {"z_verified",false}
            };
        }
    }
    return state;
}

// Proximity sensor (on-foot companion only — a seated ped cannot be run over).
// Queues too_close / vehicle_close events for the AI and auto-dodges with
// TASK_SMART_FLEE_PED when the player's vehicle is about to hit us. Called at
// ~10Hz from ScriptMain so a fast car cannot close the gap between state ticks.
static void proximitySensor(Ped player) {
    if (!companion || !ENTITY::DOES_ENTITY_EXIST(companion)) return;
    ULONGLONG now=GetTickCount64();
    if (PED::IS_PED_IN_ANY_VEHICLE(companion,false)) return;
    auto sq=ENTITY::GET_ENTITY_COORDS(companion,true);
    float pd=distance(ENTITY::GET_ENTITY_COORDS(player,true),sq);
    if (pd<2.0f && now-lastTooCloseAt>=15000) {
        lastTooCloseAt=now;
        std::lock_guard<std::mutex> guard(bridgeMutex);
        pendingEvents.push_back({{"type","too_close"},{"who","you"},{"meters",round1(pd)}});
    }
    auto pv=PED::GET_VEHICLE_PED_IS_IN(player,false);
    if (!pv) return;
    float vm=distance(ENTITY::GET_ENTITY_COORDS(pv,true),sq);
    int kmh=(int)(ENTITY::GET_ENTITY_SPEED(pv)*3.6f+0.5f);
    if (vm<6.0f && kmh>10 && now-lastVehCloseAt>=15000) {
        lastVehCloseAt=now;
        std::lock_guard<std::mutex> guard(bridgeMutex);
        pendingEvents.push_back({{"type","vehicle_close"},{"who","you"},{"meters",round1(vm)},{"speed_kmh",kmh}});
    }
    if (vm<3.5f && kmh>15 && now>=dodgeUntil) {
        dodgeUntil=now+3000;
        AI::TASK_SMART_FLEE_PED(companion,player,30.0f,-1,false,false);
        log("Auto-dodge: player vehicle "+std::to_string(kmh)+"km/h at "+std::to_string((int)vm)+"m");
    }
}

// Driving catch-up: the player's vehicle is moving and the companion was left
// on foot >10m behind -> warp straight into a free passenger seat. A full car
// instead makes her take a nearby car and chase once >30m behind (debounced so
// a failed "no car" search does not retry every tick). Follow mode only, so
// explicit orders are not overridden, and the >10m gate keeps a deliberate
// exit_vehicle from yanking her straight back in.
static void catchUpToPlayerVehicle(Ped player, Vector3 q) {
    if (mode!="follow" || !companion || !ENTITY::DOES_ENTITY_EXIST(companion)) return;
    if (PED::IS_PED_IN_ANY_VEHICLE(companion,false)) return;
    auto pv=PED::GET_VEHICLE_PED_IS_IN(player,false);
    if (!pv || ENTITY::GET_ENTITY_SPEED(pv)<=1.0f) return;
    float d=distance(q,ENTITY::GET_ENTITY_COORDS(pv,true));
    if (d<=10.0f) return;
    for (int seat=0;seat<VEHICLE::GET_VEHICLE_MAX_NUMBER_OF_PASSENGERS(pv);++seat) {
        if (VEHICLE::IS_VEHICLE_SEAT_FREE(pv,seat)) {
            PED::SET_PED_INTO_VEHICLE(companion,pv,seat);
            log("Companion warped into moving vehicle seat "+std::to_string(seat));
            return;
        }
    }
    if (d<=30.0f) return;
    ULONGLONG now=GetTickCount64();
    if (now-lastAutoChaseAt<20000) return;
    lastAutoChaseAt=now;
    AI::CLEAR_PED_TASKS(companion);
    startDriveToPlayer(player);
    log("Player car full, companion takes a car to chase");
}

static void ScriptMain() {
    loadCompanionModel(".\\GameBuddyStory.ini");
    log("Configured companion model: "+companionModel);
    // Background worker must never outlive this module; pin for process lifetime.
    HMODULE self; GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS|GET_MODULE_HANDLE_EX_FLAG_PIN,
                                  reinterpret_cast<LPCWSTR>(&httpWorker), &self);
    if (!workerStarted.exchange(true)) {
        HANDLE worker=CreateThread(nullptr,0,httpWorker,nullptr,0,nullptr);
        if (worker) CloseHandle(worker);
        else { workerStarted=false; log("Cannot start HTTP worker"); }
    }
    log("Loaded: F10 spawn/call, F11 toggle. Chat: Ctrl+Alt+G");
    // One-shot registration probe: distinguishes DLC mechanism failure from a bad pack.
    for (const char* probe : {"rice_buddy", "superman", "vito_mafia", "a_f_y_hipster_02"}) {
        Hash h = GAMEPLAY::GET_HASH_KEY(const_cast<char*>(probe));
        log(std::string("Probe ") + probe + ": in_cdimage=" +
            (STREAMING::IS_MODEL_IN_CDIMAGE(h) ? "true" : "false") + " valid=" +
            (STREAMING::IS_MODEL_VALID(h) ? "true" : "false"));
    }
    ULONGLONG readyAt=GetTickCount64()+5000, lastTick=0;
    Ped lastPlayer=0; int lastHealth=0;
    while (true) {
        WAIT(0);
        Ped player=PLAYER::PLAYER_PED_ID();
        bool inCutscene=CUTSCENE::IS_CUTSCENE_ACTIVE();
        bool suspended=!PLAYER::IS_PLAYER_PLAYING(PLAYER::PLAYER_ID()) || !ENTITY::DOES_ENTITY_EXIST(player)
            || ENTITY::IS_ENTITY_DEAD(player)
            || STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS();
        if (suspended || player!=lastPlayer) {
            speedHistory.clear();
            if (companion || cutscenePaused) removeCompanion();
            cutscenePaused=false;
            lastPlayer=player; lastHealth=0; readyAt=GetTickCount64()+3000;
            continue;
        }
        if (inCutscene) {
            if (!cutscenePaused) {
                removeCompanion(false);
                std::lock_guard<std::mutex> guard(bridgeMutex);
                bridgeActive=true;
                cutscenePaused=true;
            }
            if (GetTickCount64()-lastTick>=1000) {
                lastTick=GetTickCount64();
                auto state=snapshot(player);
                std::lock_guard<std::mutex> guard(bridgeMutex);
                latestState=std::move(state);
            }
            continue;
        }
        cutscenePaused=false;
        int key=keyRequest.exchange(0);
        if (key==VK_F11) { enabled=!enabled; speedHistory.clear(); removeCompanion(); log(enabled?"Enabled":"Disabled"); }
        if (key==VK_F10) { enabled=true; readyAt=0; recallCompanion(player); }
        if (!enabled || GetTickCount64()<readyAt) continue;
        if (!companion || !ENTITY::DOES_ENTITY_EXIST(companion) || ENTITY::IS_ENTITY_DEAD(companion)) {
            removeCompanion(); spawnCompanion(player); readyAt=GetTickCount64()+5000;
            if (!companion) continue;
        }
        json commands;
        { std::lock_guard<std::mutex> guard(bridgeMutex); commands=std::move(responseCommands); responseCommands=json::array(); }
        json batch=json::array();
        for (auto& c:commands) {
            try {
                auto r=execute(c,player);
                std::string a=c.is_object()?c.value("action",""):"";
                if (!a.empty()) {
                    json item={{"action",a},{"ok",r.ok}};
                    if (!r.detail.empty()) item["detail"]=r.detail;
                    batch.push_back(std::move(item));
                }
            } catch(const std::exception& e) { log(std::string("Rejected command: ")+e.what()); }
        }
        if (!batch.empty()) lastActionResult=std::move(batch);
        // Proximity sensor runs faster than the 1s state tick: a car at 60km/h
        // covers ~16m per tick, which would miss the dodge window entirely.
        if (GetTickCount64()-lastProxAt>=100) { lastProxAt=GetTickCount64(); proximitySensor(player); }
        if (GetTickCount64()-lastTick<1000) continue;
        lastTick=GetTickCount64();
        auto p=ENTITY::GET_ENTITY_COORDS(player,true), q=ENTITY::GET_ENTITY_COORDS(companion,true);
        bool dodging=GetTickCount64()<dodgeUntil;
        if (!dodging) shootStep(player);
        scanKills();
        if (mode=="follow" && !dodging && GetTickCount64()>=climbUntil && !PED::IS_PED_IN_ANY_VEHICLE(companion,true)) {
            if (distance(p,q)>60) {
                // Wait for the player to come back rather than teleporting after them.
                AI::TASK_STAND_STILL(companion,-1);
            } else if (distance(p,q)>3) AI::TASK_FOLLOW_TO_OFFSET_OF_ENTITY(companion,player,1.5f,-1.5f,0,2,-1,2,true);
        } else if (mode=="goto" && distance(q,destination)<2) mode="follow";
        else if (mode=="drive" && !dodging) driveStep(player,q);
        catchUpToPlayerVehicle(player,q);
        auto state=snapshot(player); int health=ENTITY::GET_ENTITY_HEALTH(player);
        auto pvNow=PED::GET_VEHICLE_PED_IS_IN(player,false);
        bool boardEvent=false, exitEvent=false; std::string boardName, exitName;
        auto vehName=[](Vehicle v){ char* vn=VEHICLE::GET_DISPLAY_NAME_FROM_VEHICLE_MODEL(ENTITY::GET_ENTITY_MODEL(v)); return vn?vn:""; };
        if (!vehicleTracked) { lastPlayerVehicle=pvNow; vehicleTracked=true; if (pvNow) curVehicleName=vehName(pvNow); }
        else if (pvNow!=lastPlayerVehicle) {
            Vehicle oldV=lastPlayerVehicle; lastPlayerVehicle=pvNow;
            ULONGLONG now=GetTickCount64();
            if (pvNow!=0) {
                curVehicleName=vehName(pvNow);
                if (now-lastVehicleEventAt>=30000) { lastVehicleEventAt=now; boardEvent=true; boardName=curVehicleName; }
            } else if (oldV!=0) {
                exitName=curVehicleName; curVehicleName.clear();
                if (now-lastExitEventAt>=30000) { lastExitEventAt=now; exitEvent=true; }
            }
        }
        { std::lock_guard<std::mutex> guard(bridgeMutex);
          latestState=std::move(state); bridgeActive=true;
          if (lastHealth && lastHealth-health>=3) pendingEvents.push_back({{"type","damage"},{"who","you"},{"amount",lastHealth-health}});
          if (boardEvent) { pendingEvents.push_back({{"type","board_vehicle"},{"who","you"},{"vehicle",boardName}}); log("Player boarded vehicle"); }
          if (exitEvent) { pendingEvents.push_back({{"type","exit_vehicle"},{"who","you"},{"vehicle",exitName}}); log("Player exited vehicle"); }
        }
        lastHealth=health;
    }
}
static void OnKey(DWORD key, WORD, BYTE, BOOL, BOOL, BOOL wasDown, BOOL isUp) {
    if (!isUp && !wasDown && (key==VK_F10||key==VK_F11)) keyRequest=key;
}
BOOL APIENTRY DllMain(HMODULE module,DWORD reason,LPVOID) {
    if (reason==DLL_PROCESS_ATTACH) { DisableThreadLibraryCalls(module); scriptRegister(module,ScriptMain); keyboardHandlerRegister(OnKey); }
    if (reason==DLL_PROCESS_DETACH) { running=false; scriptUnregister(module); keyboardHandlerUnregister(OnKey); }
    return TRUE;
}
