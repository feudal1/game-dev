#include <windows.h>

#include <cstdio>

#include "bridge/bridge.h"
#include "core/hooks.h"
#include "core/log.h"
#include "core/offsets.g.h"
#include "game/actors.h"
#include "game/companion.h"
#include "game/fight.h"
#include "ue/reflection.h"

namespace sifucoop::proxy {
bool Init();
}

namespace offsets = sifucoop::offsets;

namespace {

struct PeIdentity {
    DWORD time_date_stamp;
    DWORD size_of_image;
};

bool ReadPeIdentity(HMODULE module, PeIdentity* out) {
    auto* base = reinterpret_cast<const BYTE*>(module);
    auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;
    auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;
    out->time_date_stamp = nt->FileHeader.TimeDateStamp;
    out->size_of_image = nt->OptionalHeader.SizeOfImage;
    return true;
}

bool VerifyGameBuild(HMODULE game, uintptr_t base) {
    PeIdentity id = {};
    if (!ReadPeIdentity(game, &id)) {
        SC_LOG("guard: could not parse exe headers -- refusing to hook");
        return false;
    }

    SC_LOG("guard: exe TimeDateStamp=0x%08lX SizeOfImage=0x%08lX", id.time_date_stamp,
           id.size_of_image);

    const char* build = offsets::SelectBuild(id.time_date_stamp, id.size_of_image);
    if (!build) {
        SC_LOG("guard: UNKNOWN BUILD -- no offsets for this executable.");
        for (const auto& entry : offsets::kBuilds) {
            SC_LOG("guard:   %-12s stamp=0x%08X size=0x%08X", entry.name,
                   entry.time_date_stamp, entry.size_of_image);
        }
        return false;
    }

    SC_LOG("guard: build '%s' matched. image base = 0x%llX", build,
           static_cast<unsigned long long>(base));

    struct Required {
        const char* name;
        std::uint32_t value;
    };
    const Required required[] = {
        {"UGameEngine::Tick", offsets::UGameEngine_Tick},
        {"GEngine", offsets::GEngine},
        {"GWorld", offsets::GWorld},
        {"FName ctor", offsets::FName_FromWide},
        {"UObject::FindFunction", offsets::UObject_FindFunction},
        {"UObject::ProcessEvent", offsets::UObject_ProcessEvent},
        {"UGameplayStatics::GetPlayerCharacter", offsets::UGameplayStatics_GetPlayerCharacter},
        {"UObjectBaseUtility::GetPathName", offsets::UObjectBaseUtility_GetPathName},
        {"StaticFindObjectSafe", offsets::StaticFindObjectSafe},
        {"UWorld::SpawnActor", offsets::UWorld_SpawnActor_VecRot},
        {"UCharacterHealthComponent::Get", offsets::UCharacterHealthComponent_Get},
        {"UHealthComponent::m_fHealth", offsets::M_UHealthComponent_fHealth},
        {"UHealthComponent::m_fMaxHealth", offsets::M_UHealthComponent_fMaxHealth},
    };
    int missing = 0;
    for (const Required& item : required) {
        if (item.value != 0) continue;
        ++missing;
        SC_LOG("guard: REQUIRED offset '%s' missing for build '%s'", item.name, build);
    }
    if (missing > 0) {
        SC_LOG("guard: %d required offsets missing -- staying inert", missing);
        return false;
    }
    return true;
}

DWORD WINAPI Bootstrap(LPVOID) {
    SC_LOG("=== GameBuddy Sifu companion (native, SifuCoop-derived) ===");

    HMODULE game = GetModuleHandleA(nullptr);
    const auto base = reinterpret_cast<uintptr_t>(game);

    if (!VerifyGameBuild(game, base)) {
        SC_LOG("bootstrap: aborted, mod is inert (the game will run normally)");
        return 0;
    }

    auto** gengine = reinterpret_cast<void**>(base + offsets::GEngine);
    void* engine = nullptr;
    for (int i = 0; i < 600; ++i) {
        engine = *gengine;
        if (engine) {
            SC_LOG("bootstrap: GEngine populated after ~%d.%ds", i / 2, (i % 2) * 5);
            break;
        }
        Sleep(500);
    }
    if (!engine) {
        SC_LOG("bootstrap: GEngine still null after 5 minutes -- offset is suspect");
        return 0;
    }

    // Startup asset loading first; touching UObjects too early is what used to
    // freeze the Lua version on the loading screen.
    Sleep(8000);

    if (!sifucoop::ue::InitReflection(base)) {
        SC_LOG("bootstrap: reflection unavailable -- stopping before hooking");
        return 0;
    }

    sifucoop::game::InitActors(base);
    if (!sifucoop::game::ActorsReady()) {
        SC_LOG("bootstrap: actor offsets incomplete -- companion will still try "
               "spawning but vitals won't be readable");
    }
    sifucoop::game::InitCompanion(base);
    sifucoop::game::InitFight(base);
    sifucoop::bridge::StartBridge();

    if (!sifucoop::hooks::InstallTickHook(base, engine)) {
        SC_LOG("bootstrap: tick hook not installed -- mod is inert");
        return 0;
    }

    SC_LOG("bootstrap: armed");
    return 0;
}

}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        sifucoop::log::Open();

        if (!sifucoop::proxy::Init()) {
            SC_LOG("proxy: init incomplete -- audio may misbehave");
        }

        HANDLE thread = CreateThread(nullptr, 0, Bootstrap, nullptr, 0, nullptr);
        if (thread) CloseHandle(thread);
    } else if (reason == DLL_PROCESS_DETACH) {
        sifucoop::bridge::StopBridge();
        sifucoop::log::Close();
    }
    return TRUE;
}
