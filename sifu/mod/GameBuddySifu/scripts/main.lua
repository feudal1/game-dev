-- GameBuddySifu — Sifu AI companion bridge (UE4SS Lua mod)
--
-- Same 8809 brain contract as gta5-story (see game-dev/docs/architecture.md),
-- but delivered over files instead of in-process WinHTTP:
--   state.json    written by this mod   -> sifu_bridge.py -> POST /aiped/state
--   commands.lua  written by sifu_bridge.py ('return {...}') -> applied on game thread
--
-- Thread rule (same as ScriptHookV): UObject access only via ExecuteInGameThread
-- or UFunction hooks; the LoopAsync loops do file I/O and plain tables only.
--
-- Discovery is fully runtime-driven (no F9 needed): the companion is spawned by
-- the game's own AAISpawner cloned from a live enemy's class, then flipped to an
-- ally with UAIFightingComponent:BPF_SwitchToFriendly.

local TAG = "[GameBuddySifu] "
local RUNTIME_DIR = (os.getenv("TEMP") or ".") .. "\\GameBuddySifu"
local STATE_FILE = RUNTIME_DIR .. "\\state.json"
local STATE_TMP = RUNTIME_DIR .. "\\state.json.tmp"
local CMD_FILE = RUNTIME_DIR .. "\\commands.lua"

local CLS_FIGHTING_CHAR = "FightingCharacter"   -- AFightingCharacter (Source/Sifu)
local CLS_AI_SPAWNER = "/Script/Sifu.AISpawner" -- AAISpawner, game-native spawner
local CLS_FIGHTING_COMP = "AIFightingComponent" -- UAIFightingComponent
local CLS_STATS_COMP = "StatsComponent"         -- UStatsComponent
local ENUM_STAT = "/Script/Sifu.ECharacterStat"
local ENUM_BEHAVIOR = "/Script/Sifu.EGlobalBehaviors"
local ENUM_FACTION = "/Script/Sifu.EFactionsEnums"

local playerPawn = nil      -- UObject, game thread only
local companion = nil       -- UObject, game thread only
local companionSpawner = nil
local enemyTemplateClass = nil -- UClass captured from a live enemy
local statHealthIndex = nil    -- ECharacterStat value whose name contains Health
local statProbeLast = {}       -- per-index last stat value, self-calibrating health idx
local behaviorCombat = nil     -- EGlobalBehaviors value for combat/fight
local factionAlly = nil        -- EFactionsEnums value for player/ally faction
local enabled = true        -- F11 toggles; off = despawn + no auto-spawn
local autoSpawnAt = nil     -- tick when auto-spawn is due (nil = not scheduled)
local AUTO_SPAWN_DELAY = 20 -- ~5s after player found, at 250ms ticks
local RESPAWN_DELAY = 32    -- ~8s after companion lost
local mode = "follow"       -- follow | goto | stop | attack
local gotoTarget = nil
local lastPlayerHealth = nil
local lastPedHealth = nil
local lastActionResult = {} -- plain table, mirrors context.last_action
local pendingEvents = {}    -- plain table queue
local pendingCommands = {}  -- plain table queue, drained on game thread
local latestState = nil     -- plain table, serialized by async writer
local moveReissueAt = 0     -- throttle MoveToActor/MoveToLocation calls
local tickCount = 0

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
        print(TAG .. "bad commands.lua: " .. tostring(cmds) .. "\n")
        return nil
    end
    return cmds
end

-- ---------- runtime discovery helpers (game thread only) ----------

local function enumValueByName(enumPath, fragments)
    -- Resolve an enum integer by display-name fragment, e.g. "Health" in
    -- ECharacterStat. ForEachName callback arg order differs across UE4SS
    -- builds, so detect which arg is the string.
    local e = StaticFindObject(enumPath)
    if not e then return nil end
    local found = nil
    local ok = pcall(function()
        e:ForEachName(function(a, b)
            local name, value = a, b
            if type(a) == "number" then name, value = b, a end
            name = tostring(name)
            for _, frag in ipairs(fragments) do
                if name:find(frag, 1, true) then
                    found = tonumber(value) or value
                end
            end
        end)
    end)
    if not ok then print(TAG .. "enum scan failed: " .. enumPath .. "\n") end
    return found
end

local function findComponent(owner, classShortName)
    -- Components have no class-name wildcarding, so match by GetOwner.
    for _, c in pairs(FindAllOf(classShortName) or {}) do
        if c:IsValid() then
            local ok, o = pcall(function() return c:GetOwner() end)
            if ok and o == owner then return c end
        end
    end
    return nil
end

local function isFightingChar(o)
    local ok, r = pcall(function() return o:IsA(CLS_FIGHTING_CHAR) or o:IsA("/Script/Sifu.FightingCharacter") end)
    return ok and r
end

local function findPlayer()
    local found = nil
    ForEachUObject(function(o)
        if found then return end
        local ok, isp = pcall(function() return o:IsPlayerControlled() end)
        if ok and isp and o:IsValid() then found = o end
    end)
    if found then return found end
    local pc = FindFirstOf("PlayerController")
    if pc and pc:IsValid() and pc.Pawn and pc.Pawn:IsValid() then return pc.Pawn end
    return nil
end

local function eachEnemy(fn)
    ForEachUObject(function(o)
        if not o:IsValid() then return end
        if o == playerPawn or o == companion then return end
        local ok, isChar = pcall(function()
            return (o:IsA("Character") or o:IsA("/Script/Engine.Character") or isFightingChar(o))
                and not o:IsPlayerControlled()
        end)
        if ok and isChar then fn(o) end
    end)
end

local function findLiveSpawner()
    for _, s in pairs(FindAllOf("AISpawner") or {}) do
        if s:IsValid() then return s end
    end
    return nil
end

-- ---------- state readers ----------

local function pos(actor)
    if not actor or not actor:IsValid() then return nil end
    local ok, v = pcall(function() return actor:K2_GetActorLocation() end)
    if not ok or not v then return nil end
    return { x = math.floor(v.X + 0.5), y = math.floor(v.Y + 0.5), z = math.floor(v.Z + 0.5) }
end

local function statIndex(actor, idx)
    local stats = findComponent(actor, CLS_STATS_COMP)
    if not stats then return nil end
    local ok, v = pcall(function() return stats:BPF_GetStat(idx) end)
    if ok and type(v) == "number" then return math.floor(v + 0.5) end
    return nil
end

local function healthOf(actor)
    if not actor or not actor:IsValid() then return nil end
    if statHealthIndex then
        return statIndex(actor, statHealthIndex)
    end
    return nil
end

local function probeStats(actor)
    -- Scan ECharacterStat indices; if statHealthIndex is still unknown, lock
    -- onto the first index whose value *drops* over time (damage
    -- self-identifies the health stat).
    if statHealthIndex then return end
    local stats = findComponent(actor, CLS_STATS_COMP)
    if not stats then return end
    for i = 0, 15 do
        local ok, v = pcall(function() return stats:BPF_GetStat(i) end)
        if ok and type(v) == "number" then
            v = math.floor(v + 0.5)
            local prev = statProbeLast[i]
            if prev and prev - v >= 1 then
                statHealthIndex = i
                print(TAG .. "health stat locked: ECharacterStat index " .. i .. "\n")
            end
            statProbeLast[i] = v
        end
    end
end

-- ---------- companion lifecycle ----------

local function captureTemplates()
    -- Grab a live enemy's class as the spawn template + copy faction/spawner
    -- defaults from a live AISpawner.
    if not enemyTemplateClass then
        eachEnemy(function(o)
            if not enemyTemplateClass then enemyTemplateClass = o:GetClass() end
        end)
    end
    local spawner = findLiveSpawner()
    if spawner then
        pcall(function()
            if not enemyTemplateClass and spawner.m_SpawningClass then
                enemyTemplateClass = spawner.m_SpawningClass
            end
        end)
        pcall(function()
            if factionAlly == nil and playerPawn and playerPawn.m_eFaction ~= nil then
                factionAlly = playerPawn.m_eFaction
            end
        end)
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
    local comp = findComponent(pawn, CLS_FIGHTING_COMP)
    if comp then
        local ok, err = pcall(function() comp:BPF_SwitchToFriendly(false) end)
        print(TAG .. "BPF_SwitchToFriendly ok=" .. tostring(ok) .. " " .. tostring(err) .. "\n")
        return ok
    end
    print(TAG .. "no fighting component on companion yet\n")
    return false
end

local function spawnCompanion(quiet)
    captureTemplates()
    local function fail(detail)
        if not quiet then
            lastActionResult[#lastActionResult + 1] = { action = "spawn", ok = false, detail = detail }
        end
    end
    if not (playerPawn and playerPawn:IsValid()) then
        fail("no player pawn")
        return
    end
    if not enemyTemplateClass then
        fail("no enemy alive to clone class from")
        return
    end
    local gs = StaticFindObject("/Script/Engine.Default__GameplayStatics")
    local world = playerPawn:GetWorld()
    local p = playerPawn:K2_GetActorLocation()
    local transform = {
        Rotation = { X = 0.0, Y = 0.0, Z = 0.0, W = 1.0 },
        Translation = { X = p.X + 150.0, Y = p.Y, Z = p.Z },
        Scale3D = { X = 1.0, Y = 1.0, Z = 1.0 },
    }
    -- Path 1: the game's own AAISpawner (correct brain init via AiSpawned hook).
    local spawnerCls = StaticFindObject(CLS_AI_SPAWNER)
    if gs and world and spawnerCls then
        local ok, spawner = pcall(function()
            local s = gs:BeginDeferredActorSpawnFromClass(world, spawnerCls, transform, 1, nil)
            if s then gs:FinishSpawningActor(s, transform) end
            return s
        end)
        if ok and spawner and spawner:IsValid() then
            companionSpawner = spawner
            pcall(function() spawner.m_SpawningClass = enemyTemplateClass end)
            if factionAlly ~= nil then pcall(function() spawner.m_eFaction = factionAlly end) end
            pcall(function() spawner:BPF_WantsSpawn() end)
            if not quiet then
                lastActionResult[#lastActionResult + 1] = { action = "spawn", ok = true, detail = "spawner queued" }
            end
            print(TAG .. "AISpawner queued, waiting for pawn\n")
            return
        end
    end
    -- Path 2: deferred spawn of the enemy class itself + default controller.
    local ok, actor = pcall(function()
        local a = gs:BeginDeferredActorSpawnFromClass(world, enemyTemplateClass, transform, 1, nil)
        if a then gs:FinishSpawningActor(a, transform) end
        return a
    end)
    if ok and actor and actor:IsValid() then
        pcall(function() actor:SpawnDefaultController() end)
        companion = actor
        flipToAlly(companion)
        pendingEvents[#pendingEvents + 1] = { type = "spawned" }
        if not quiet then
            lastActionResult[#lastActionResult + 1] = { action = "spawn", ok = true, detail = "direct spawn" }
        end
        print(TAG .. "companion spawned: " .. companion:GetFullName() .. "\n")
    else
        fail("spawn call failed")
    end
end

local function pollSpawner()
    -- A queued AAISpawner produces the pawn asynchronously; pick it up.
    if companion or not (companionSpawner and companionSpawner:IsValid()) then return end
    local ok, pawn = pcall(function() return companionSpawner:BPF_GetSpawnedAI() end)
    if ok and pawn and pawn:IsValid() then
        companion = pawn
        flipToAlly(companion)
        pendingEvents[#pendingEvents + 1] = { type = "spawned" }
        print(TAG .. "companion picked from spawner: " .. pawn:GetFullName() .. "\n")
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
    companion, companionSpawner = nil, nil
    mode = "follow"
    pendingEvents[#pendingEvents + 1] = { type = "despawned" }
end

-- ---------- commands ----------

local function nearestEnemy(maxDist)
    local best, bestD = nil, maxDist or math.huge
    if not playerPawn then return nil end
    local p = pos(playerPawn)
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
    -- Restore companion health via StatsComponent BPF_SetStat (same enum as read).
    if not (companion and companion:IsValid() and statHealthIndex) then
        return { ok = false, detail = "no companion or health stat unknown" }
    end
    local stats = findComponent(companion, CLS_STATS_COMP)
    local amount = tonumber(c.amount) or 100
    local ok = pcall(function() stats:BPF_SetStat(statHealthIndex, amount) end)
    return { ok = ok }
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
    -- Re-issue AIController move orders on a slow cadence; the fighting brain
    -- keeps combat decisions, we just steer where it stands.
    if not (companion and companion:IsValid() and playerPawn) then return end
    local p = playerPawn:K2_GetActorLocation()
    local q = companion:K2_GetActorLocation()
    local dx, dy = p.X - q.X, p.Y - q.Y
    local dist = math.sqrt(dx * dx + dy * dy)
    if mode == "follow" and dist > 2500 then
        companion:K2_SetActorLocation({ X = p.X + 120.0, Y = p.Y, Z = p.Z }, false, nil, false)
        return
    end
    if tickCount < moveReissueAt then return end
    moveReissueAt = tickCount + 6 -- ~1.5s at 250ms ticks
    local ctrl = companion.Controller
    if not (ctrl and ctrl:IsValid()) then return end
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

local function buildState()
    local state = {
        you = { health = healthOf(playerPawn), pos = pos(playerPawn) },
        context = {
            source = "sifu",
            sifu_help = "follow/goto{x,y,z}/stop/recall/teleport(spawn missing)/despawn/attack{max_dist?}/heal{amount?}; anim stubbed",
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
        if not playerPawn then return end
        print(TAG .. "player pawn: " .. playerPawn:GetFullName() .. "\n")
        captureTemplates()
        print(TAG .. "enemy template: " .. tostring(enemyTemplateClass and enemyTemplateClass:GetFullName()) ..
            " healthIdx=" .. tostring(statHealthIndex) ..
            " combatBehavior=" .. tostring(behaviorCombat) ..
            " allyFaction=" .. tostring(factionAlly) .. "\n")
    end
    if companion and not companion:IsValid() then
        companion = nil
        pendingEvents[#pendingEvents + 1] = { type = "ped_down" }
        if enabled then autoSpawnAt = tickCount + RESPAWN_DELAY end
    end
    pollSpawner()
    -- Auto-summon: a few seconds after the player pawn appears, and again after
    -- the companion is lost (same behavior as the GTA bridge). F11/commands
    -- turn it off via `enabled`.
    if enabled and not companion and not companionSpawner then
        if not autoSpawnAt then autoSpawnAt = tickCount + AUTO_SPAWN_DELAY end
        if tickCount >= autoSpawnAt then
            autoSpawnAt = nil
            spawnCompanion(true)
        end
    end
    if companion then autoSpawnAt = nil end
    if #pendingCommands > 0 then
        for _, c in ipairs(pendingCommands) do
            lastActionResult[#lastActionResult + 1] = applyCommand(c)
        end
        pendingCommands = {}
    end
    probeStats(playerPawn)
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
    followStep()
    latestState = buildState()
end

-- Keybinds: F9 dumps fighting chars/spawners/stats into the UE4SS log
-- (debug only, not needed for normal use). F10 spawn/recall, F11 despawn.
local VK_F9, VK_F10, VK_F11 = 0x78, 0x79, 0x7A
RegisterKeyBind(VK_F9, function()
    ExecuteInGameThread(function()
        print(TAG .. "---- dump ----\n")
        eachEnemy(function(o) print(TAG .. "enemy: " .. o:GetFullName() .. "\n") end)
        local s = findLiveSpawner()
        if s then print(TAG .. "spawner: " .. s:GetFullName() .. "\n") end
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
        print(TAG .. (enabled and "enabled" or "disabled") .. "\n")
    end)
end)

-- Game-thread pump: applies queued commands + refreshes the plain-table state.
LoopAsync(250, function()
    ExecuteInGameThread(function()
        local ok, err = pcall(gameTick)
        if not ok then print(TAG .. "gameTick: " .. tostring(err) .. "\n") end
    end)
    return true
end)

-- Async pump: serializes latestState and picks up commands.lua. File I/O only —
-- no UObject access on this thread.
LoopAsync(1000, function()
    local cmds = readCommandFile()
    if cmds then pendingCommands = cmds end
    local snap = latestState
    if snap then
        local ok, body = pcall(encode, snap)
        if ok and writeFile(STATE_TMP, body) then os.rename(STATE_TMP, STATE_FILE) end
    end
    return true
end)

os.execute('mkdir "' .. RUNTIME_DIR .. '" 2>nul')
print(TAG .. "loaded; runtime dir: " .. RUNTIME_DIR .. "\n")
