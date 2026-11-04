// Uses generated SDK declarations without dllimport, never loads the real game.
#include "../src/main.cpp"
#include <cassert>
#include <vector>
#include <iostream>

static UINT64 currentHash;
static std::vector<UINT64> args;
static UINT64 result[8]{};
static int freeSeats = 7, selectedSeat = -99, enterCalls = 0;
void nativeInit(UINT64 hash) { currentHash=hash; args.clear(); }
void nativePush64(UINT64 value) { args.push_back(value); }
PUINT64 nativeCall() {
    std::fill(std::begin(result),std::end(result),0);
    if (currentHash==0x9A9112A0FE9A4713) result[0]=100; // player's current vehicle
    if (currentHash==0xA7C4F2C6E744A550) result[0]=3; // passenger count
    if (currentHash==0x22AC59A870E6A669) result[0]=(freeSeats & (1 << int(args.at(1)))) ? 1:0;
    if (currentHash==0xC20E50AA46D09CA8) { selectedSeat=int(args.at(3)); ++enterCalls; }
    if (currentHash==0x7239B21A38F536BA) result[0]=1;
    if (currentHash==0x9614299DCB53E54B) *reinterpret_cast<int*>(args.at(0))=0;
    return result;
}
void scriptWait(DWORD) {}
void scriptRegister(HMODULE,void(*)()) {}
void scriptUnregister(HMODULE) {}
void keyboardHandlerRegister(KeyboardHandler) {}
void keyboardHandlerUnregister(KeyboardHandler) {}
int worldGetAllVehicles(int*,int) { return 0; }

int main(int argc,char** argv) {
    companion=9;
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
    // Removal invalidates in-flight replies and pending commands.
    responseCommands.push_back({{"action","follow"}}); unsigned before=epoch;
    removeCompanion(); assert(epoch==before+1 && !bridgeActive && responseCommands.empty());
    assert(argc==2); brainPort=static_cast<INTERNET_PORT>(std::stoi(argv[1]));
    latestState={{"you",{{"health",100}}},{"context",{{"source","gta5-story"}}}};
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
