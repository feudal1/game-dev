-- GameBuddySifu �?Sifu AI companion bridge (UE4SS Lua mod)
--
-- Same 8809 brain contract as gta5-story (see game-dev/docs/architecture.md),
-- but delivered over files instead of in-process WinHTTP:
--   state.json    written by this mod   -> sifu_bridge.py -> POST /aiped/state
--   commands.lua  written by sifu_bridge.py ('return {...}') -> applied on game thread
--
-- Thread rule (same as ScriptHookV): UObject access only via ExecuteInGameThread
-- or UFunction hooks; the LoopAsync loops do file I/O and plain tables only.
--
-- Everything is runtime-discovered: companion = enemy class cloned into the
-- game's own AAISpawner, flipped ally via BPF_SwitchToFriendly, made
-- invincible + zero-damage via StatsComponent stats resolved by enum name.
-- Player hitscan: G fires at the debug-dot aim point, ApplyDamage on hit.
-- Companion skin: BPF_SetMesh with the pak-mod mesh (LoadAsset path below).

local TAG = "[GameBuddySifu] "
local RUNTIME_DIR = (os.getenv("TEMP") or ".") .. "\\GameBuddySifu"
local STATE_FILE = RUNTIME_DIR .. "\\state.json"
local STATE_TMP = RUNTIME_DIR .. "\\state.json.tmp"
local CMD_FILE = RUNTIME_DIR .. "\\commands.lua"
local LOG_FILE = RUNTIME_DIR .. "\\mod.log"

local CLS_FIGHTING_CHAR = "FightingCharacter"
local CLS_AI_SPAWNER = "/Script/Sifu.AISpawner"
local CLS_FIGHTING_COMP = "AIFightingComponent"
local CLS_STATS_COMP = "StatsComponent"
local ENUM_STAT = "/Script/Sifu.ECharacterStat"
local ENUM_BEHAVIOR = "/Script/Sifu.EGlobalBehaviors"
local ENUM_FACTION = "/Script/Sifu.EFactionsEnums"
-- Pak-mod mesh (挽昼). Resolves only when pakchunk99-XXX-P.pak is installed;
-- LoadAsset fails gracefully and the companion keeps its enemy look.
local COMPANION_MESH = "/Game/Characters/MainChar/W/Meshes/SK_W_MainChar_01"
-- Megascans gun prop cooked into the same pak (static mesh).
local GUN_MESH = "/Game/Characters/MainChar/W/Props/SM_Gun"
local GUN_SOCKETS = { "weapon_r", "hand_r", "RightHand", "WeaponSocket", "hand_ik_r" }

local SHOT_DAMAGE = 50.0
local SHOT_RANGE = 6000.0   -- cm
local INVINCIBLE_HP = 100000
local AUTO_SPAWN_DELAY = 20 -- ~5s after player found, at ~120ms ticks
local RESPAWN_DELAY = 64    -- ~8s after companion lost
local VK_F9, VK_F10, VK_F11, VK_G = 0x78, 0x79, 0x7A, 0x47

local playerPawn = nil      -- UObject, game thread only
local companion = nil       -- UObject, game thread only
local companionSpawner = nil
local companionTuned = false
local spawnDiagLogged = false
local templateClassPath = nil
local adoptIgnore = nil -- set of pre-existing enemies; new actor -> companion
local adoptSince = 0
local playerClassForClone = nil -- playerPawn:GetClass(), for clone detection
local secondController = nil -- GameplayStatics:CreatePlayer result (SifuCoop path)
local createPlayerTried = false -- one-shot per level; retrying every 15s hitched the game
local spawnTricksTried = false -- summon+spawner probe loop, same reason
local enemyTemplateClass = nil -- UClass captured from a live enemy
local statHealthIndex = nil
local statNameByIndex = {}     -- ECharacterStat value -> display name
local statProbeLast = {}
local behaviorCombat = nil
local factionAlly = nil
local companionMesh = nil      -- cached LoadAsset result (false = tried, missing)
local camera = nil
local gunActor = nil           -- cosmetic gun prop attached to the player's hand
local gunMesh = nil            -- cached LoadAsset result (false = tried, missing)
local lastAimPoint = nil       -- FVector table, for logging/shoot origin check
local lastAimTarget = nil      -- AActor under the dot right now
local aimLogged = false
local drawLogged = false
local rtLogged = falselocal enabled = true
local autoSpawnAt = nil
local settleAt = nil          -- post-pawn quiet period (no scans/loads while level streams)
local initStage = 0           -- staged post-settle init (one risky call per tick)
local templatesCaptured = false
local mode = "follow"       -- follow | goto | stop | attack
local gotoTarget = nil
local lastPlayerHealth = nil
local lastPedHealth = nil
local lastActionResult = {} -- plain table, mirrors context.last_action
local pendingEvents = {}    -- plain table queue
local pendingCommands = {}  -- plain table queue, drained on game thread
local latestState = nil     -- plain table, serialized by async writer
local moveReissueAt = 0
local tickCount = 0
local nextPlayerScanAt = 0    -- throttle ForEachUObject scans (full GUObjectArray = expensive)
local statsByOwner = setmetatable({}, { __mode = "k" }) -- actor -> StatsComponent cache
local kslObj, gsObj = nil, nil -- cached CDO lookups
local debugInfo = {}          -- plain table surfaced into state.context.debug

-- ---------- log / file helpers (async-safe: plain strings only) ----------

local function log(s)
    print(TAG .. s .. "\n")
    local f = io.open(LOG_FILE, "a")
    if f then f:write(os.date("%H:%M:%S ") .. s .. "\n") f:close() end
end

local function writeFile(path, text)
    local f = io.open(path, "w")
    if not f then return false end
    f:write(text)
    f:close()
    return true
end

local function readCommandFile()
    local f = io.open(CMD_FILE, "r")
    if not f then return nil end
    local body = f:read("*a")
    f:close()
    os.remove(CMD_FILE)
    local ok, cmds = pcall(load(body))
    if not ok or type(cmds) ~= "table" then
        log("bad commands.lua: " .. tostring(cmds))
        return nil
    end
    return cmds
end

-- ---------- tiny JSON encoder (strings/numbers/bools/tables; no cycles) ----------
local function encode(v, out)
    out = out or {}
    local t = type(v)
    if t == "string" then
        out[#out + 1] = string.format("%q", v):gsub("\\\n", "\\n")
    elseif t == "number" or t == "boolean" then
        out[#out + 1] = tostring(v)
    elseif t == "table" then
        local isArr = #v > 0 or next(v) == nil
        out[#out + 1] = isArr and "[" or "{"
        local first = true
        for k, item in pairs(v) do
            if not first then out[#out + 1] = "," end
            first = false
            if isArr then
                encode(item, out)
            else
                encode(tostring(k), out)
                out[#out + 1] = ":"
                encode(item, out)
            end
        end
        out[#out + 1] = isArr and "]" or "}"
    else
        out[#out + 1] = "null"
    end
    return table.concat(out)
end

-- ---------- runtime discovery helpers (game thread only) ----------

local function sName(o)
    local ok, n = pcall(function() return o:GetFullName() end)
    return ok and n or tostring(o)
end

local function fnameStr(n)
    local ok, s = pcall(function() return n:ToString() end)
    return (ok and s) or tostring(n)
end

local function enumValueByName(enumPath, fragments)
    local e = StaticFindObject(enumPath)
    if not e then return nil end
    local found = nil
    pcall(function()
        e:ForEachName(function(a, b)
            local name, value = a, b
            if type(a) == "number" then name, value = b, a end
            name = fnameStr(name)
            for _, frag in ipairs(fragments) do
                if name:find(frag, 1, true) then found = tonumber(value) or value end
            end
        end)
    end)
    return found
end

local function buildStatNameMap()
    if next(statNameByIndex) then return end
    local e = StaticFindObject(ENUM_STAT)
    if not e then return end
    for i = 0, 31 do
        local ok, n = pcall(function() return e:GetNameByValue(i) end)
        if ok and n then
            local s = fnameStr(n)
            if s ~= "None" then statNameByIndex[i] = s end
        end
    end
    if next(statNameByIndex) then
        local parts = {}
        for i, n in pairs(statNameByIndex) do parts[#parts + 1] = i .. "=" .. n end
        log("ECharacterStat map: " .. table.concat(parts, " "))
    end
end

local compByOwner = {}
local function findComponent(owner, classShortName)
    -- NB: IsValid() is the ONLY member call that's safe on a bad UObject
    -- (others can hard-AV on a null this). Gate with it before anything else.
    if not owner then return nil end
    local byClass = compByOwner[owner]
    if byClass and byClass[classShortName] then return byClass[classShortName] end
    for _, c in pairs(FindAllOf(classShortName) or {}) do
        local okV, valid = pcall(function() return c:IsValid() end)
        if okV and valid then
            local ok, o = pcall(function() return c:GetOwner() end)
            if ok and o == owner then
                byClass = compByOwner[owner] or {}
                compByOwner[owner] = byClass
                byClass[classShortName] = c
                return c
            end
        end
    end
    return nil
end

local function isFightingChar(o)
    local ok, r = pcall(function() return o:IsA(CLS_FIGHTING_CHAR) or o:IsA("/Script/Sifu.FightingCharacter") end)
    return ok and r
end

local charUClass = nil
local function isRealCharacter(pawn)
    -- Menu/boot maps contain a bare "Pawn" that is NOT the actual Sifu
    -- character �?gating on ACharacter avoids running any heavy work (asset
    -- loads, object scans) against the startup puppet.
    if not charUClass then charUClass = StaticFindObject("/Script/Engine.Character") end
    if not charUClass then return true end
    local ok, isa = pcall(function() return pawn:IsA(charUClass) end)
    return ok and isa
end

local function findPlayer()
    -- Cheap path first: PlayerController.Pawn �?no full-object scan.
    for _, pcName in ipairs({ "PlayerController", "SCPlayerController" }) do
        local pc = FindFirstOf(pcName)
        if pc and pc:IsValid() and pc.Pawn and pc.Pawn:IsValid()
            and isRealCharacter(pc.Pawn) then return pc.Pawn end
    end
    -- Expensive fallback (only when the controller path fails): a full
    -- GUObjectArray scan takes seconds on the game thread, so cap it at one
    -- scan per ~60s or menus/loading will freeze solid.
    if tickCount < nextPlayerScanAt then return nil end
    nextPlayerScanAt = tickCount + 480
    local found = nil
    ForEachUObject(function(o)
        if found then return end
        local ok, isp = pcall(function() return o:IsPlayerControlled() end)
        if ok and isp and o:IsValid() and isRealCharacter(o) then found = o end
    end)
    return found
end

local actorUClass = nil
local function eachEnemy(fn)
    -- GetAllActorsOfClass is engine-native (no GUObjectArray walk by UE4SS �?    -- ForEachUObject deadlocked the game thread here).
    if not actorUClass then actorUClass = StaticFindObject("/Script/Engine.Actor") end
    if not charUClass then charUClass = StaticFindObject("/Script/Engine.Character") end
    if not gsObj then gsObj = StaticFindObject("/Script/Engine.Default__GameplayStatics") end
    local world = playerPawn and playerPawn:IsValid() and playerPawn:GetWorld()
    if not (actorUClass and gsObj and world) then return end
    -- Character class only: enumerating ALL actors costs thousands of
    -- marshalled calls per scan (visible hitch every 15s in real levels).
    local ok, actors = pcall(function() return gsObj:GetAllActorsOfClass(world, charUClass) end)
    if not (ok and actors) then return end
    for _, o in pairs(actors) do
        if o and o:IsValid() and o ~= playerPawn and o ~= companion then
            local ok2, isChar = pcall(function() return not o:IsPlayerControlled() end)
            if ok2 and isChar then fn(o) end
        end
    end
end

local cachedSpawner, spawnerCachedAt = nil, -9999
local function findLiveSpawner()
    if tickCount - spawnerCachedAt < 500 then return cachedSpawner end -- ~60s cache
    spawnerCachedAt = tickCount
    cachedSpawner = nil
    if not actorUClass then actorUClass = StaticFindObject("/Script/Engine.Actor") end
    for _, s in pairs(FindAllOf("AISpawner") or {}) do
        -- FindAllOf can match non-actor objects (menu widgets named
        -- "*AISpawner*"); calling BPF_* on a widget = wild-pointer crash.
        local okV, valid = pcall(function()
            return s:IsValid() and (not actorUClass or s:IsA(actorUClass))
        end)
        if okV and valid then cachedSpawner = s break end
    end
    return cachedSpawner
end

-- ---------- stats / state readers ----------

local function pos(actor)
    if not actor or not actor:IsValid() then return nil end
    local ok, v = pcall(function() return actor:K2_GetActorLocation() end)
    if not ok or not v then return nil end
    return { x = math.floor(v.X + 0.5), y = math.floor(v.Y + 0.5), z = math.floor(v.Z + 0.5) }
end

local function statComp(actor)
    if not actor or not actor:IsValid() then return nil end
    local cached = statsByOwner[actor]
    if cached and cached:IsValid() then return cached end
    cached = findComponent(actor, CLS_STATS_COMP)
    if cached then statsByOwner[actor] = cached end
    return cached
end

local function statValue(stats, idx)
    local ok, v = pcall(function() return stats:BPF_GetStat(idx) end)
    if ok and type(v) == "number" then return math.floor(v + 0.5) end
    return nil
end

local function healthComp(actor)
    -- Real vitals live on UCharacterHealthComponent (fHealth/fMaxHealth,
    -- IsDead/IsDown) — per SifuCoop source. ECharacterStat is XP/age, not HP.
    return findComponent(actor, "CharacterHealthComponent")
end

local function healthOf(actor)
    local hc = actor and healthComp(actor)
    if hc then
        local ok, v = pcall(function() return hc.fHealth end)
        if ok and type(v) == "number" then return v end
    end
    if statHealthIndex then
        local stats = statComp(actor)
        return stats and statValue(stats, statHealthIndex) or nil
    end
    return nil
end

local function probeStats(actor)
    -- Resolve the health stat by enum display name first; if the name lookup
    -- failed, lock onto the first index whose value *drops* over time
    -- (damage self-identifies the health stat).
    if statHealthIndex then return end
    buildStatNameMap()
    for i, name in pairs(statNameByIndex) do
        if name:find("Health") or name:find("Life") then
            statHealthIndex = i
            log("health stat resolved by name: index " .. i .. " (" .. name .. ")")
            return
        end
    end
    local stats = statComp(actor)
    if not stats then return end
    for i = 0, 15 do
        local v = statValue(stats, i)
        if v then
            local prev = statProbeLast[i]
            if prev and prev - v >= 1 then
                statHealthIndex = i
                log("health stat locked by drop: index " .. i)
            end
            statProbeLast[i] = v
        end
    end
end

local function setStat(actor, idx, value)
    local stats = statComp(actor)
    if not stats then return false end
    return pcall(function() stats:BPF_SetStat(idx, value) end)
end

-- ---------- companion tuning: invincible + zero damage ----------

local invincibleLogged = false
local function tuneCompanion()
    if not (companion and companion:IsValid()) then return end
    -- Native invincibility flag (SifuCoop: AFightingCharacter::BPF_SetInvincibility)
    local okI, errI = pcall(function() companion:BPF_SetInvincibility(true) end)
    if not invincibleLogged then
        invincibleLogged = true
        log("BPF_SetInvincibility ok=" .. tostring(okI) .. " " .. tostring(errI))
    end
    if statHealthIndex then
        local hp = healthOf(companion)
        if not hp or hp < INVINCIBLE_HP then setStat(companion, statHealthIndex, INVINCIBLE_HP) end
    end
    -- Belt&braces health top-up via the real health component.
    local hc = healthComp(companion)
    if hc then pcall(function() if hc.fHealth and hc.fMaxHealth then hc.fHealth = hc.fMaxHealth end end) end
    if not companionTuned then
        companionTuned = true
        local zeroed = {}
        for i, name in pairs(statNameByIndex) do
            if name:find("Damage") or name:find("Attack") or name:find("Strength") or name:find("Power") then
                if setStat(companion, i, 0) then zeroed[#zeroed + 1] = name end
            end
        end
        log("companion tuned: zeroed stats = " .. (#zeroed > 0 and table.concat(zeroed, ",") or "none found"))
    end
end

-- ---------- companion lifecycle ----------

local nextTemplateScanAt = 0
local function captureTemplates()
    -- Object scans are heavy; cache results and rescan at most every ~10s.
    local allowScan = tickCount >= nextTemplateScanAt
    if allowScan then nextTemplateScanAt = tickCount + 80 end
    if not enemyTemplateClass and allowScan then
        eachEnemy(function(o)
            if not enemyTemplateClass then enemyTemplateClass = o:GetClass() end
        end)
    end
    local spawner = allowScan and findLiveSpawner() or nil
    if spawner then
        pcall(function()
            if not enemyTemplateClass and spawner.m_SpawningClass then
                local sc = spawner.m_SpawningClass
                if sc and sc:GetAddress() ~= 0 then enemyTemplateClass = sc end
            end
        end)
        pcall(function()
            if factionAlly == nil and playerPawn and playerPawn.m_eFaction ~= nil then
                factionAlly = playerPawn.m_eFaction
            end
        end)
        debugInfo.liveSpawner = sName(spawner)
    else
        debugInfo.liveSpawner = false
    end
    if statHealthIndex == nil then
        statHealthIndex = enumValueByName(ENUM_STAT, { "Health", "Life", "HP" })
    end
    if behaviorCombat == nil then
        behaviorCombat = enumValueByName(ENUM_BEHAVIOR, { "Combat", "Fight", "Attack" }) or 0
    end
    if factionAlly == nil then
        factionAlly = enumValueByName(ENUM_FACTION, { "Ally", "Player", "Friendly" })
    end
end

local function flipToAlly(pawn)
    -- Three-layer alliance: faction id on the character, social relationship
    -- component, and the AI fighting brain's friendly switch (SifuCoop names).
    if factionAlly ~= nil then
        log("calling BPF_SetFaction")
        local okF, errF = pcall(function() pawn:BPF_SetFaction(factionAlly) end)
        log("BPF_SetFaction(" .. tostring(factionAlly) .. ") ok=" .. tostring(okF) .. " " .. tostring(errF))
    end
    local social = findComponent(pawn, "SocialComponent")
    if social then
        log("calling SetRelationship")
        local okS, errS = pcall(function() social:SetRelationship(playerPawn, 0) end)
        log("SocialComponent:SetRelationship ok=" .. tostring(okS) .. " " .. tostring(errS))
    end
    local comp = findComponent(pawn, CLS_FIGHTING_COMP)
    if comp then
        log("calling BPF_SwitchToFriendly")
        local ok, err = pcall(function() comp:BPF_SwitchToFriendly(false) end)
        log("BPF_SwitchToFriendly ok=" .. tostring(ok) .. " " .. tostring(err))
        return ok
    end
    log("no fighting component on companion yet")
    return false
end

local function applyMesh(pawn)
    if companionMesh == nil then
        local ok, m = pcall(function() return LoadAsset(COMPANION_MESH) end)
        companionMesh = (ok and m) or false
        log("mesh asset " .. COMPANION_MESH .. " -> " .. tostring(companionMesh ~= false))
    end
    if companionMesh then
        local ok, err = pcall(function() pawn:BPF_SetMesh(companionMesh, true) end)
        log("BPF_SetMesh ok=" .. tostring(ok) .. " " .. tostring(err))
    end
end

-- Cosmetic gun in the player's right hand. Pure prop �?damage comes from the
-- G-key hitscan, not the mesh. Socket name tries a list and logs the winner.
local function ensureGunProp()
    if not (playerPawn and playerPawn:IsValid()) then return end
    if gunMesh == nil then
        local ok, m = pcall(function() return LoadAsset(GUN_MESH) end)
        gunMesh = (ok and m) or false
        log("gun asset " .. GUN_MESH .. " -> " .. tostring(gunMesh ~= false))
    end
    if not gunMesh then return end
    if gunActor and gunActor:IsValid() then return end
    local gs = StaticFindObject("/Script/Engine.Default__GameplayStatics")
    local world = playerPawn:GetWorld()
    local cls = StaticFindObject("/Script/Engine.StaticMeshActor")
    if not (gs and world and cls) then return end
    local p = playerPawn:K2_GetActorLocation()
    local t = {
        Rotation = { X = 0.0, Y = 0.0, Z = 0.0, W = 1.0 },
        Translation = { X = p.X, Y = p.Y, Z = p.Z },
        Scale3D = { X = 1.0, Y = 1.0, Z = 1.0 },
    }
    local ok, actor = pcall(function()
        return world:SpawnActor(cls, { X = p.X, Y = p.Y, Z = p.Z },
            { Pitch = 0.0, Yaw = 0.0, Roll = 0.0 })
    end)
    if not (ok and actor and actor:IsValid()) then
        log("gun prop spawn failed (invalid)")
        return
    end
    local smc = actor.StaticMeshComponent
    if smc and smc:IsValid() then
        pcall(function() smc:SetStaticMesh(gunMesh) end)
        pcall(function() smc:SetCollisionEnabled(0) end)
    end
    local mesh = playerPawn.Mesh
    local socket = nil
    if mesh and mesh:IsValid() then
        for _, s in ipairs(GUN_SOCKETS) do
            local okS, has = pcall(function() return mesh:DoesSocketExist(s) end)
            if okS and has then socket = s break end
        end
    end
    if socket then
        local okA, errA = pcall(function()
            actor:K2_AttachToComponent(mesh, socket, 2, 2, 2, true)
        end)
        log("gun attached to socket " .. socket .. " ok=" .. tostring(okA) .. " " .. tostring(errA))
    else
        local okA, errA = pcall(function()
            actor:K2_AttachToActor(playerPawn, nil, 2, 2, 2, true)
        end)
        log("gun attached to actor (no socket found) ok=" .. tostring(okA) .. " " .. tostring(errA))
    end
    gunActor = actor
end

local function spawnCompanion(quiet)
    captureTemplates()
    local function fail(detail)
        debugInfo.lastFail = detail
        if not quiet then
            lastActionResult[#lastActionResult + 1] = { action = "spawn", ok = false, detail = detail }
        end
        log("spawn fail: " .. detail)
    end
    if not (playerPawn and playerPawn:IsValid()) then fail("no player pawn") return end
    local p = playerPawn:K2_GetActorLocation()
    -- Plan A: adopt a live enemy if the level has one right now.
    local best, bestD, seen = nil, math.huge, 0
    adoptIgnore = {}
    eachEnemy(function(o)
        adoptIgnore[o] = true
        seen = seen + 1
        local q = pos(o)
        if not q then return end
        local d = (q.x - p.X) ^ 2 + (q.y - p.Y) ^ 2 + (q.z - p.Z) ^ 2
        if d < bestD then best, bestD = o, d end
    end)
    log("enemies seen=" .. seen .. " best=" .. tostring(best and sName(best)))
    if best then
        adoptIgnore = nil
        companion = best
        pcall(function()
            companion:K2_SetActorLocation({ X = p.X + 150.0, Y = p.Y, Z = p.Z }, false, nil, false)
        end)
        flipToAlly(companion)
        applyMesh(companion)
        pendingEvents[#pendingEvents + 1] = { type = "spawned" }
        if not quiet then
            lastActionResult[#lastActionResult + 1] = { action = "spawn", ok = true, detail = "adopted enemy" }
        end
        log("companion adopted enemy: " .. sName(companion))
        return
    end
    -- No live enemy (safe room): spawn a PLAYER CLONE — SifuCoop's proven
    -- route (SpawnPlayerClone). enemyTemplateClass is a nullptr here anyway
    -- (hideout spawner's m_SpawningClass is empty). GetAddress()/IsValid() are
    -- the only member calls safe on a nullptr wrapper; everything else AVs.
    adoptSince = tickCount
    local playerCls = playerClassForClone
    if not playerCls then
        pcall(function()
            local c = playerPawn:GetClass()
            if c and c:GetAddress() ~= 0 then playerCls = c end
        end)
        playerClassForClone = playerCls
    end
    -- Resolve a class name string for `summon` (probe getters on the VALID
    -- player class once — the nullptr template crashed here before).
    local cname = nil
    if playerCls then
        for _, g in ipairs({ "GetName", "GetFullName", "GetPathName" }) do
            local okG, v = pcall(function() return playerCls[g](playerCls) end)
            if okG and v then
                if type(v) ~= "string" then
                    local okS, s = pcall(function() return v:ToString() end)
                    v = okS and s or nil
                end
                if v then
                    cname = tostring(v):gsub("^%S+%s+", ""):gsub(".*[./]", "")
                    if not spawnDiagLogged then
                        spawnDiagLogged = true
                        log("class getter " .. g .. " -> " .. tostring(v) .. " (cname=" .. cname .. ")")
                    end
                    break
                end
            end
        end
    end
    -- One-shot tricks per spawnCompanion call → per level: CreatePlayer,
    -- `summon` and the spawner-probe loop each cost a visible hitch, and they
    -- either work the first time or never. The armed spawner stays armed.
    if spawnTricksTried then return end
    spawnTricksTried = true
    local pc = FindFirstOf("PlayerController")
    -- SifuCoop's PROVEN route on this exact build: GameplayStatics:CreatePlayer
    -- makes a real second PlayerController + a full BP_FightingPlayer_C body.
    -- (real_second_player=1 in the PVP pack). gs: must be the CDO
    -- (Default__GameplayStatics) — earlier gs:* "function:" errors were from
    -- calling on the wrong object or functions this build lacks.
    if not secondController and not createPlayerTried then
        createPlayerTried = true
        local gs = gsObj or StaticFindObject("/Script/Engine.Default__GameplayStatics")
        if gs then
            pcall(function() gs:SetForceDisableSplitscreen(playerPawn, true) end)
            log("calling gs:CreatePlayer(world, 1, true)")
            local okCP, pc2 = pcall(function() return gs:CreatePlayer(playerPawn, 1, true) end)
            log("CreatePlayer ok=" .. tostring(okCP) .. " pc2=" .. tostring(pc2))
            -- SifuCoop checks GetPlayerController(index=1), not the return
            -- value — the returned wrapper may be dead even on success.
            local okV, pc1 = pcall(function() return gs:GetPlayerController(playerPawn, 1) end)
            log("GetPlayerController(1) ok=" .. tostring(okV) .. " -> " .. tostring(pc1))
            local cand = (okV and pc1) or (okCP and pc2) or nil
            if cand then
                local okA, addr = pcall(function() return cand:GetAddress() end)
                if okA and addr ~= 0 then
                    secondController = cand
                    log("second controller live at 0x" .. string.format("%x", addr))
                else
                    log("second controller candidate dead addr=" .. tostring(addr))
                end
            end
        end
    end
    if pc and cname then
        local okS, errS = pcall(function() pc:ConsoleCommand("summon " .. cname) end)
        log("console summon " .. cname .. " ok=" .. tostring(okS) .. " " .. tostring(errS))
    else
        log("console summon skipped pc=" .. tostring(pc ~= nil) .. " cname=" .. tostring(cname))
    end
    local spawner = findLiveSpawner()
    if spawner then
        log("arming live spawner " .. sName(spawner))
        if playerCls then
            local okSet, errSet = pcall(function() spawner.m_SpawningClass = playerCls end)
            log("set m_SpawningClass=playerCls ok=" .. tostring(okSet) .. " " .. tostring(errSet))
        end
        if factionAlly ~= nil then pcall(function() spawner.m_eFaction = factionAlly end) end
        log("calling BPF_WantsSpawn")
        local okW, errW = pcall(function() spawner:BPF_WantsSpawn() end)
        log("BPF_WantsSpawn ok=" .. tostring(okW) .. " " .. tostring(errW))
        -- Fire every spawn-trigger-looking UFunction that exists.
        for _, n in ipairs({ "BPF_SpawnAI", "BPF_TriggerSpawn", "BPF_ForceSpawn", "BPF_SpawnNow", "BPF_RequestSpawn", "SpawnAI" }) do
            local okT, t = pcall(function() return type(spawner[n]) end)
            if okT and t ~= "nil" then
                log("calling " .. n)
                local okS, errS = pcall(function() return spawner[n](spawner) end)
                log(n .. " ok=" .. tostring(okS) .. " " .. tostring(errS))
            end
        end
    else
        log("no live spawner either")
        adoptIgnore = nil
        fail("no enemy and no spawner")
    end
end

-- After spawn attempts (summon/armed spawner), watch for a NEW enemy actor
-- that wasn't in the pre-attempt snapshot and adopt it as the companion.
local function pollForNewEnemy()
    if not adoptIgnore and not (secondController and not companion) then return end
    if tickCount % 16 ~= 0 then return end -- ~2s cadence
    if adoptIgnore and tickCount > (adoptSince or 0) + 80 then
        adoptIgnore = nil
        log("no fresh enemy appeared; giving up this round")
    end
    local found = nil
    if secondController then
        local okP, pawn2 = pcall(function() return secondController:K2_GetPawn() end)
        if okP and pawn2 and pawn2 ~= playerPawn then
            local okA, addr = pcall(function() return pawn2:GetAddress() end)
            if okA and addr ~= 0 then found = pawn2 end
        end
    end
    if adoptIgnore then
        eachEnemy(function(o)
            if not found and not adoptIgnore[o] then found = o end
        end)
    end
    if not found and playerClassForClone then
        -- A second player-class pawn (CreatePlayer body or armed-spawner
        -- clone) is NOT an "enemy" — scan the player's own class. Cheap:
        -- GetAllActorsOfClass on a class with ~1-2 instances. Runs past the
        -- adopt window since the GameMode may deliver the pawn late.
        local gs = gsObj or StaticFindObject("/Script/Engine.Default__GameplayStatics")
        local w = playerPawn and playerPawn:IsValid() and playerPawn:GetWorld()
        if gs and w then
            local okA, actors = pcall(function() return gs:GetAllActorsOfClass(w, playerClassForClone) end)
            if okA and actors then
                for _, o in pairs(actors) do
                    if o ~= playerPawn and not (adoptIgnore and adoptIgnore[o]) and not found then
                        local okA2, addr = pcall(function() return o:GetAddress() end)
                        if okA2 and addr ~= 0 then found = o end
                    end
                end
            end
        end
    end
    if found then
        adoptIgnore = nil
        companion = found
        local p = playerPawn and playerPawn:K2_GetActorLocation()
        if p then
            pcall(function()
                companion:K2_SetActorLocation({ X = p.X + 150.0, Y = p.Y, Z = p.Z }, false, nil, false)
            end)
        end
        flipToAlly(companion)
        applyMesh(companion)
        pendingEvents[#pendingEvents + 1] = { type = "spawned" }
        log("companion adopted fresh spawn: " .. sName(companion))
    end
end

local function despawnCompanion()
    if companion and companion:IsValid() then
        local comp = findComponent(companion, CLS_FIGHTING_COMP)
        if comp then pcall(function() comp:BPF_UnspawnCarriedProps() end) end
        pcall(function() companion:K2_DestroyActor() end)
    end
    if companionSpawner and companionSpawner:IsValid() then
        pcall(function() companionSpawner:BPF_UnSpawnAIDelayed() end)
        pcall(function() companionSpawner:K2_DestroyActor() end)
    end
    companion, companionSpawner, companionTuned = nil, nil, false
    mode = "follow"
    pendingEvents[#pendingEvents + 1] = { type = "despawned" }
end

-- ---------- commands ----------

local function nearestEnemy(maxDist)
    local best, bestD = nil, maxDist or math.huge
    if not playerPawn then return nil end
    local p = pos(playerPawn)
    if not p then return nil end
    eachEnemy(function(o)
        local q = pos(o)
        if not q then return end
        local h = healthOf(o)
        if h ~= nil and h <= 0 then return end
        local dx, dy, dz = q.x - p.x, q.y - p.y, q.z - p.z
        local d = math.sqrt(dx * dx + dy * dy + dz * dz)
        if d < bestD then best, bestD = o, d end
    end)
    return best, bestD
end

local handlers = {}
function handlers.follow() mode = "follow" return { ok = true } end
function handlers.stop() mode = "stop" return { ok = true } end
function handlers.despawn() enabled = false despawnCompanion() return { ok = true } end
function handlers.dismiss() enabled = false despawnCompanion() return { ok = true } end
function handlers.spawn() enabled = true spawnCompanion() return { ok = true } end
function handlers.recall()
    enabled = true
    if companion and companion:IsValid() and playerPawn then
        local p = playerPawn:K2_GetActorLocation()
        pcall(function() companion:K2_SetActorLocation({ X = p.X + 120.0, Y = p.Y, Z = p.Z }, false, nil, false) end)
        mode = "follow"
        return { ok = true }
    end
    spawnCompanion()
    return { ok = companion ~= nil or companionSpawner ~= nil, detail = companion and "spawned" or "queued" }
end
handlers.teleport = handlers.recall
function handlers.go(c)
    if not c.x then return { ok = false, detail = "missing x/y/z" } end
    gotoTarget = { X = tonumber(c.x), Y = tonumber(c.y or 0), Z = tonumber(c.z or 0) }
    mode = "goto"
    return { ok = true }
end
handlers["goto"] = handlers.go
function handlers.attack(c)
    local target, dist = nearestEnemy(c.max_dist or 30000)
    if not target then return { ok = false, detail = "no hostile in range" } end
    local comp = companion and findComponent(companion, CLS_FIGHTING_COMP)
    if comp then
        local ok = pcall(function() comp:BPF_ForceEnemy(target, behaviorCombat or 0) end)
        if ok then mode = "attack" return { ok = true, detail = "target locked at " .. math.floor(dist) .. "cm" } end
    end
    return { ok = false, detail = "no fighting component" }
end
function handlers.anim(c)
    return { ok = false, detail = "anim not wired yet (need montage/sequence asset names)" }
end
function handlers.heal(c)
    if not (companion and companion:IsValid() and statHealthIndex) then
        return { ok = false, detail = "no companion or health stat unknown" }
    end
    local amount = tonumber(c.amount) or INVINCIBLE_HP
    return { ok = setStat(companion, statHealthIndex, amount) }
end

local function applyCommand(c)
    local h = type(c) == "table" and handlers[c.action]
    if not h then return { action = tostring(c and c.action), ok = false, detail = "unknown action" } end
    local ok, r = pcall(h, c)
    if not ok then return { action = tostring(c.action), ok = false, detail = tostring(r) } end
    r.action = c.action
    return r
end

local function followStep()
    if not (companion and companion:IsValid() and playerPawn) then return end
    local okP, p = pcall(function() return playerPawn:K2_GetActorLocation() end)
    local okQ, q = pcall(function() return companion:K2_GetActorLocation() end)
    if not (okP and okQ and p and q) then return end
    local dx, dy = p.X - q.X, p.Y - q.Y
    local dist = math.sqrt(dx * dx + dy * dy)
    if mode == "follow" and dist > 2500 then
        pcall(function()
            companion:K2_SetActorLocation({ X = p.X + 120.0, Y = p.Y, Z = p.Z }, false, nil, false)
        end)
        return
    end
    if tickCount < moveReissueAt then return end
    moveReissueAt = tickCount + 12 -- ~1.5s at ~120ms ticks
    local okC, ctrl = pcall(function() return companion.Controller end)
    if not (okC and ctrl) then return end
    if mode == "stop" then
        pcall(function() ctrl:StopMovement() end)
    elseif mode == "follow" and dist > 300 then
        pcall(function() ctrl:MoveToActor(playerPawn, 150.0, true, true, false, nil, true) end)
    elseif mode == "goto" and gotoTarget then
        local gd = math.sqrt((gotoTarget.X - q.X) ^ 2 + (gotoTarget.Y - q.Y) ^ 2)
        if gd < 250 then
            mode = "follow"
        else
            pcall(function() ctrl:MoveToLocation(gotoTarget, 150.0, true, true, true, false, nil, true) end)
        end
    end
end

-- ---------- player hitscan: aim dot + G to shoot ----------

local function cameraVectors()
    if not (camera and camera:IsValid()) then camera = FindFirstOf("PlayerCameraManager") end
    if not (camera and camera:IsValid()) then return nil end
    local okLoc, loc = pcall(function() return camera:GetCameraLocation() end)
    if not okLoc or not loc then return nil end
    local okF, fwd = pcall(function() return camera:GetActorForwardVector() end)
    if not okF or not fwd then
        local okR, rot = pcall(function() return camera:GetCameraRotation() end)
        if not okR or not rot then return nil end
        local p, y = math.rad(rot.Pitch or 0), math.rad(rot.Yaw or 0)
        fwd = { X = math.cos(p) * math.cos(y), Y = math.cos(p) * math.sin(y), Z = math.sin(p) }
    end
    return loc, fwd
end

local function aimStep()
    -- Dot at the camera-center aim point via LineTraceSingle + DrawDebugSphere.
    local loc, fwd = cameraVectors()
    if not loc then return end
    if not kslObj then kslObj = StaticFindObject("/Script/Engine.Default__KismetSystemLibrary") end
    if not gsObj then gsObj = StaticFindObject("/Script/Engine.Default__GameplayStatics") end
    local ksl = kslObj
    if not ksl then return end
    local world = gsObj and gsObj:GetWorld() or (playerPawn and playerPawn:GetWorld())
    local stop = { X = loc.X + fwd.X * SHOT_RANGE, Y = loc.Y + fwd.Y * SHOT_RANGE, Z = loc.Z + fwd.Z * SHOT_RANGE }
    lastAimTarget = nil
    local point = { X = loc.X + fwd.X * 1500.0, Y = loc.Y + fwd.Y * 1500.0, Z = loc.Z + fwd.Z * 1500.0 }
    local ignore, hit = {}, {}
    local white = { R = 1, G = 1, B = 1, A = 1 }
    local ok, rets = pcall(function()
        -- stock LineTraceMod signature: out params must be tables, colors too
        return { ksl:LineTraceSingle(world, loc, stop, 0, false, ignore, 0, hit, true, white, white, 0.0) }
    end)
    if not aimLogged then
        aimLogged = true
        local kinds = {}
        if type(rets) == "table" then
            for _, r in ipairs(rets) do kinds[#kinds + 1] = type(r) end
        end
        log("aim trace ok=" .. tostring(ok) .. " returns=" .. table.concat(kinds, ","))
    end
    if ok and rets then
        -- Out params come back after the return value; find the HitResult table.
        local hitR = nil
        for _, r in ipairs(rets) do
            if type(r) == "table" and (r.ImpactPoint or r.HitActor or r.Actor) then hitR = r break end
        end
        if not hitR and hit and hit.ImpactPoint then hitR = hit end
        if hitR and hitR.ImpactPoint then
            point = hitR.ImpactPoint
            local okA, actor = pcall(function() return hitR.Actor:Get() end)
            lastAimTarget = (okA and actor) or hitR.HitActor or hitR.Actor
        end
    end
    lastAimPoint = point
    local okDraw, errDraw = pcall(function()
        ksl:DrawDebugSphere(world, point, 3.0, 8,
            { R = 1.0, G = 0.0, B = 0.0, A = 1.0 }, 0.25, 0.0)
    end)
    if not drawLogged then
        drawLogged = true
        log("DrawDebugSphere ok=" .. tostring(okDraw) .. " " .. tostring(errDraw))
    end
end

local function shootStep()
    aimStep()
    if not (lastAimTarget and lastAimTarget:IsValid()) then
        if lastAimTarget then log("shot: nothing under dot") end
        return
    end
    if lastAimTarget == playerPawn or lastAimTarget == companion then return end
    local gs = StaticFindObject("/Script/Engine.Default__GameplayStatics")
    local pc = FindFirstOf("PlayerController")
    local ok, err = pcall(function()
        gs:ApplyDamage(lastAimTarget, SHOT_DAMAGE, pc, playerPawn, nil)
    end)
    if not ok then
        -- Fallback: subtract the health stat directly.
        local stats = statComp(lastAimTarget)
        if stats and statHealthIndex then
            local hp = statValue(stats, statHealthIndex)
            if hp then ok = pcall(function() stats:BPF_AddStat(statHealthIndex, -SHOT_DAMAGE) end) end
        end
    end
    log("shot " .. tostring(lastAimTarget and sName(lastAimTarget)) .. " ok=" .. tostring(ok) .. " " .. tostring(err))
end

-- ---------- fire key: G / mouse XButton1 -> hitscan (RT dropped per user) ----------

-- ---------- state / tick ----------

local function buildState()
    local state = {
        you = { health = healthOf(playerPawn), pos = pos(playerPawn) },
        context = {
            source = "sifu",
            sifu_help = "follow/goto{x,y,z}/stop/recall|teleport(spawn missing)/despawn/attack{max_dist?}/heal{amount?}; companion is invincible and deals no damage",
            debug = debugInfo,
        },
    }
    if companion and companion:IsValid() then
        state.ped = { health = healthOf(companion), pos = pos(companion), mode = mode }
    end
    if #lastActionResult > 0 then
        state.context.last_action = lastActionResult
        lastActionResult = {}
    end
    if #pendingEvents > 0 then
        state.events = pendingEvents
        pendingEvents = {}
    end
    return state
end

local function gameTick()
    tickCount = tickCount + 1
    if not playerPawn or not playerPawn:IsValid() then
        playerPawn = findPlayer()
        debugInfo.player = false
        if not playerPawn then
            -- Still emit a heartbeat so the bridge/log prove the mod is alive
            -- at menus/loading (state.json exists but has no you/ped).
            latestState = { context = { source = "sifu", debug = debugInfo } }
            return
        end
        debugInfo.player = sName(playerPawn)
        log("player pawn: " .. debugInfo.player)
        settleAt = tickCount + 40 -- ~10s quiet period while the level streams
        templatesCaptured = false
        createPlayerTried = false
        spawnTricksTried = false
        secondController = nil
    end
    if settleAt then
        if tickCount < settleAt then
            -- Blocking calls during level streaming (LoadAsset, FindAllOf,
            -- actor spawn) can deadlock on the async-loading lock �?stay quiet.
            debugInfo.settle = settleAt - tickCount
            latestState = { context = { source = "sifu", debug = debugInfo } }
            return
        end
        settleAt = nil
    end
    -- Staged post-settle init: ONE risky call family per tick, each bracketed
    -- by log lines �?a freeze names its culprit as the last "initN begin".
    initStage = initStage + 1
    if initStage < 5 then
        if initStage == 1 then
            log("init1 captureTemplates")
            captureTemplates()
            log("init1 done template=" .. tostring(enemyTemplateClass and sName(enemyTemplateClass)) ..
                " allyFaction=" .. tostring(factionAlly))
        elseif initStage == 2 then
            log("init2 probeStats")
            probeStats(playerPawn)
            log("init2 done healthIdx=" .. tostring(statHealthIndex) ..
                " combatBehavior=" .. tostring(behaviorCombat))
        elseif initStage == 3 then
            log("init3 gun prop")
            ensureGunProp()
            log("init3 done")
        elseif initStage == 4 then
            log("init4 healthOf")
            healthOf(playerPawn)
            log("init4 done")
        end
        latestState = { context = { source = "sifu", debug = debugInfo } }
        return
    end
    -- Death/gone check: IsValid is the one safe call even on stale objects.
    if companion then
        local okV, valid = pcall(function() return companion:IsValid() end)
        local dead = not (okV and valid)
        if not dead then
            local hc = healthComp(companion)
            local okD, d = hc and pcall(function() return hc:IsDead() end)
            dead = okD and d == true
        end
        if dead then
            companion = nil
            companionTuned = false
            pendingEvents[#pendingEvents + 1] = { type = "ped_down" }
            if enabled then autoSpawnAt = tickCount + RESPAWN_DELAY end
        end
    end
    local prof = {}
    local function mark(name, t0)
        local ms = (os.clock() - t0) * 1000
        if ms > 30 then prof[#prof + 1] = name .. "=" .. math.floor(ms) end
        return os.clock()
    end
    local t = os.clock()
    pollForNewEnemy()
    t = mark("poll", t)
    if enabled and not companion and not companionSpawner then
        if not autoSpawnAt then autoSpawnAt = tickCount + AUTO_SPAWN_DELAY end
        if tickCount >= autoSpawnAt then
            -- On failure (e.g. no enemy in a safe room) wait ~15s, not 2s —
            -- the world scan per attempt was causing visible stutter.
            autoSpawnAt = tickCount + 60
            spawnCompanion(true)
            if companion then autoSpawnAt = nil end
        end
    end
    t = mark("autoSpawn", t)
    if companion then
        autoSpawnAt = nil
        tuneCompanion()
    end
    t = mark("tune", t)
    ensureGunProp()
    t = mark("gun", t)
    if #pendingCommands > 0 then
        for _, c in ipairs(pendingCommands) do
            lastActionResult[#lastActionResult + 1] = applyCommand(c)
        end
        pendingCommands = {}
    end
    if tickCount % 60 == 0 then probeStats(playerPawn) end -- rare: stat probing is 16 BPF calls
    t = mark("probe", t)
    local hp = healthOf(playerPawn)
    if hp and lastPlayerHealth and lastPlayerHealth - hp >= 3 then
        pendingEvents[#pendingEvents + 1] = { type = "damage", who = "you", amount = lastPlayerHealth - hp }
    end
    lastPlayerHealth = hp or lastPlayerHealth
    local chp = healthOf(companion)
    if chp and lastPedHealth and lastPedHealth - chp >= 3 then
        pendingEvents[#pendingEvents + 1] = { type = "damage", who = "ped", amount = lastPedHealth - chp }
    end
    lastPedHealth = chp or lastPedHealth
    t = mark("health", t)
    followStep()
    t = mark("follow", t)
    if tickCount % 8 == 0 then aimStep() end -- ~1Hz dot refresh; trace+debug draw per tick cost FPS
    t = mark("aim", t)
    debugInfo.template = enemyTemplateClass and true or false
    debugInfo.spawnerQueued = companionSpawner ~= nil
    debugInfo.companion = companion and sName(companion) or false
    debugInfo.enabled = enabled
    latestState = buildState()
    mark("state", t)
    if #prof > 0 then
        log("slow tick #" .. tickCount .. ": " .. table.concat(prof, " "))
    end
end

-- Keybinds: F9 dumps debug info to mod.log. F10 spawn/recall, F11 master
-- toggle (off = despawn + no auto-spawn). G = hitscan shot at the aim dot.
RegisterKeyBind(VK_F9, function()
    ExecuteInGameThread(function()
        log("---- dump ---- player=" .. tostring(debugInfo.player) ..
            " template=" .. tostring(enemyTemplateClass and sName(enemyTemplateClass)) ..
            " spawner=" .. tostring(debugInfo.liveSpawner) ..
            " healthIdx=" .. tostring(statHealthIndex))
        eachEnemy(function(o) log("enemy: " .. sName(o)) end)
    end)
end)
RegisterKeyBind(VK_F10, function()
    ExecuteInGameThread(function()
        if companion and companion:IsValid() then handlers.recall({})
        else enabled = true spawnCompanion() end
    end)
end)
RegisterKeyBind(VK_F11, function()
    ExecuteInGameThread(function()
        enabled = not enabled
        if not enabled then despawnCompanion() else autoSpawnAt = tickCount + AUTO_SPAWN_DELAY end
        log(enabled and "enabled" or "disabled")
    end)
end)
RegisterKeyBind(VK_G, function()
    ExecuteInGameThread(shootStep)
end)
RegisterKeyBind(0x05, function() -- mouse XButton1 (side button) also fires
    ExecuteInGameThread(shootStep)
end)

-- Loading/transition gate: queueing ExecuteInGameThread callbacks while the
-- engine streams a map appears to deadlock the load (freeze exactly at level
-- entry). ClientRestart is a UFunction the stock CheatManagerEnablerMod hooks
-- successfully �?use it as the "level entered" signal, plus an 8s margin.
local levelReadyAt = math.huge
local okHook = pcall(RegisterHook, "/Script/Engine.PlayerController:ClientRestart", function()
    levelReadyAt = os.time() + 8
    log("ClientRestart -> game-thread pump armed (+8s)")
end)
log("ClientRestart hook ok=" .. tostring(okHook))

-- Game-thread pump: commands, state collection, follow steering, aim dot.
-- NB: LoopAsync STOPS when the callback returns true �?must return false.
LoopAsync(250, function()
    if os.time() >= levelReadyAt then
        ExecuteInGameThread(function()
            local ok, err = pcall(gameTick)
            if not ok then log("gameTick: " .. tostring(err)) end
        end)
    end
    return false
end)

-- Async pump: serializes latestState and picks up commands.lua. File I/O only �?-- no UObject access on this thread.
LoopAsync(1000, function()
    local cmds = readCommandFile()
    if cmds then pendingCommands = cmds end
    local snap = latestState
    if snap then
        local ok, body = pcall(encode, snap)
        if ok and writeFile(STATE_TMP, body) then os.rename(STATE_TMP, STATE_FILE) end
    end
    return false
end)

os.execute('mkdir "' .. RUNTIME_DIR .. '" 2>nul')
os.remove(LOG_FILE)
latestState = { context = { source = "sifu", debug = { boot = true } } }
log("loaded; runtime dir: " .. RUNTIME_DIR)
