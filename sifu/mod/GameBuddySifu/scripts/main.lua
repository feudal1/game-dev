-- GameBuddySifu — Sifu AI companion bridge (UE4SS Lua mod)
--
-- Same 8809 brain contract as gta5-story (see game-dev/docs/architecture.md),
-- but delivered over files instead of in-process WinHTTP:
--   state.json    written by this mod   -> sifu_bridge.py -> POST /aiped/state
--   commands.lua  written by sifu_bridge.py ('return {...}') -> applied on game thread
--
-- Thread rule (same as ScriptHookV): UObject access only via ExecuteInGameThread
-- or UFunction hooks; the LoopAsync loops do file I/O and plain tables only.

local TAG = "[GameBuddySifu] "
local RUNTIME_DIR = (os.getenv("TEMP") or ".") .. "\\GameBuddySifu"
local STATE_FILE = RUNTIME_DIR .. "\\state.json"
local STATE_TMP = RUNTIME_DIR .. "\\state.json.tmp"
local CMD_FILE = RUNTIME_DIR .. "\\commands.lua"

-- ===== TODO(Sifu): discover real names in-game (press F9, read UE4SS log) =====
-- The sifu-modding project (github.com/sifu-modding/sifu-modding-project) ships
-- UE4SS-generated C++ headers; names there are the same class names usable here.
local PLAYER_CLASS = "BP_PlayerCharacter_C"        -- TODO: real player pawn class name
local COMPANION_ASSET = ""                          -- TODO: '/Game/...' enemy AI blueprint asset
local AI_BEHAVIOR_TAG = ""                          -- TODO: faction/team flip call or property
local HEALTH_PROP = "Health"                        -- TODO: real health property/component

local playerPawn = nil      -- UObject, game thread only
local companion = nil       -- UObject, game thread only
local companionDead = false
local mode = "follow"       -- follow | goto | stop | attack
local gotoTarget = nil
local attackTarget = nil
local lastPlayerHealth = nil
local lastPedHealth = nil
local lastActionResult = {} -- plain table, mirrors context.last_action
local pendingEvents = {}    -- plain table queue
local pendingCommands = {}  -- plain table queue, drained on game thread
local latestState = nil     -- plain table, serialized by async writer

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

-- ---------- game-thread helpers (UObject access below this line) ----------

local function pos(actor)
    if not actor or not actor:IsValid() then return nil end
    local ok, v = pcall(function() return actor:K2_GetActorLocation() end)
    if not ok or not v then return nil end
    return { x = math.floor(v.X + 0.5), y = math.floor(v.Y + 0.5), z = math.floor(v.Z + 0.5) }
end

local function healthOf(actor)
    if not actor or not actor:IsValid() then return nil end
    local ok, v = pcall(function() return actor[HEALTH_PROP] end)
    if ok and type(v) == "number" then return math.floor(v + 0.5) end
    return nil -- TODO: read real health component once HEALTH_PROP is known
end

local function findPlayer()
    local pawns = FindAllOf("Character") or FindAllOf("Pawn")
    if pawns then
        for _, p in pairs(pawns) do
            if p:IsValid() and p:IsPlayerControlled() then return p end
        end
    end
    local pc = FindFirstOf("PlayerController")
    if pc and pc:IsValid() and pc.Pawn and pc.Pawn:IsValid() then return pc.Pawn end
    return nil
end

local function spawnCompanion()
    -- TODO: pick a real enemy AI class asset (F9 dump lists live instances).
    -- Friendly faction: flip team/attitude after spawn (AI_BEHAVIOR_TAG) or the
    -- companion will aggro the player. Until class+team are known this refuses.
    if COMPANION_ASSET == "" then
        lastActionResult[#lastActionResult + 1] =
            { action = "spawn", ok = false, detail = "companion asset not configured" }
        return
    end
    local gs = StaticFindObject("/Script/Engine.Default__GameplayStatics")
    local world = playerPawn and playerPawn:GetWorld()
    local cls = LoadAsset(COMPANION_ASSET)
    if not (gs and world and cls and playerPawn) then
        lastActionResult[#lastActionResult + 1] =
            { action = "spawn", ok = false, detail = "missing world/class" }
        return
    end
    local p = playerPawn:K2_GetActorLocation()
    local transform = {
        Rotation = { X = 0.0, Y = 0.0, Z = 0.0, W = 1.0 },
        Translation = { X = p.X + 150.0, Y = p.Y, Z = p.Z },
        Scale3D = { X = 1.0, Y = 1.0, Z = 1.0 },
    }
    local ok, actor = pcall(function()
        -- BeginDeferredActorSpawnFromClass(WorldContext, Class, Transform, ESpawnActorCollisionHandlingMethod, Owner)
        local a = gs:BeginDeferredActorSpawnFromClass(world, cls, transform, 1, nil)
        if a then gs:FinishSpawningActor(a, transform) end
        return a
    end)
    if ok and actor and actor:IsValid() then
        companion = actor
        companionDead = false
        pendingEvents[#pendingEvents + 1] = { type = "spawned" }
        print(TAG .. "companion spawned: " .. actor:GetFullName() .. "\n")
    else
        lastActionResult[#lastActionResult + 1] =
            { action = "spawn", ok = false, detail = "spawn call failed" }
    end
end

local function despawnCompanion()
    if companion and companion:IsValid() then
        pcall(function() companion:K2_DestroyActor() end)
    end
    companion = nil
    mode = "follow"
    pendingEvents[#pendingEvents + 1] = { type = "despawned" }
end

local handlers = {}
function handlers.follow() mode = "follow" return { ok = true } end
function handlers.stop() mode = "stop" return { ok = true } end
function handlers.despawn() despawnCompanion() return { ok = true } end
function handlers.spawn() spawnCompanion() return { ok = companion ~= nil } end
function handlers.recall(c)
    if not (companion and companion:IsValid() and playerPawn) then
        return { ok = false, detail = "no companion" }
    end
    local p = playerPawn:K2_GetActorLocation()
    pcall(function() companion:K2_SetActorLocation({ X = p.X + 120.0, Y = p.Y, Z = p.Z }, false, nil, false) end)
    mode = "follow"
    return { ok = true }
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
    -- TODO: point companion AI at c.target / nearest hostile once AI class known
    mode = "attack"
    return { ok = false, detail = "attack not wired yet (TODO)" }
end
function handlers.anim(c)
    -- TODO: resolve anim asset by name + play montage on companion
    return { ok = false, detail = "anim not wired yet (TODO)" }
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
    -- Keep companion near player. Prefer AIController:MoveToActor when the
    -- spawned pawn has one; teleport-catchup past 25m as a floor.
    if not (companion and companion:IsValid() and playerPawn) then return end
    if mode ~= "follow" then return end
    local p = playerPawn:K2_GetActorLocation()
    local q = companion:K2_GetActorLocation()
    local dx, dy = p.X - q.X, p.Y - q.Y
    local dist = math.sqrt(dx * dx + dy * dy)
    local ctrl = companion.Controller
    if ctrl and ctrl:IsValid() and dist > 300 then
        pcall(function() ctrl:MoveToActor(playerPawn, 150.0, false, true, true, nil, true) end)
    elseif dist > 2500 then
        companion:K2_SetActorLocation({ X = p.X + 120.0, Y = p.Y, Z = p.Z }, false, nil, false)
    end
end

local function buildState()
    local state = {
        you = { health = healthOf(playerPawn), pos = pos(playerPawn) },
        context = {
            source = "sifu",
            sifu_help = "follow/goto{x,y,z}/stop/recall(spawn missing)/despawn; attack/anim stubbed",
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
    if not playerPawn or not playerPawn:IsValid() then
        playerPawn = findPlayer()
        if not playerPawn then return end
        print(TAG .. "player pawn: " .. playerPawn:GetFullName() .. "\n")
    end
    if companion and (not companion:IsValid()) then
        if not companionDead then
            pendingEvents[#pendingEvents + 1] = { type = "ped_down" }
        end
        companion = nil
        companionDead = false
    end
    if #pendingCommands > 0 then
        for _, c in ipairs(pendingCommands) do
            lastActionResult[#lastActionResult + 1] = applyCommand(c)
        end
        pendingCommands = {}
    end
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

-- F9: dump every pawn/character class name into UE4SS log — use this to fill
-- PLAYER_CLASS / COMPANION_ASSET. F10: spawn/recall. F11: despawn.
local VK_F9, VK_F10, VK_F11 = 0x78, 0x79, 0x7A
RegisterKeyBind(VK_F9, function()
    ExecuteInGameThread(function()
        print(TAG .. "---- pawn dump ----\n")
        for _, cls in ipairs({ "Character", "Pawn", "Controller", "AIController" }) do
            for _, o in pairs(FindAllOf(cls) or {}) do
                if o:IsValid() then print(TAG .. cls .. ": " .. o:GetFullName() .. "\n") end
            end
        end
    end)
end)
RegisterKeyBind(VK_F10, function()
    ExecuteInGameThread(function()
        if companion and companion:IsValid() then handlers.recall({}) else spawnCompanion() end
    end)
end)
RegisterKeyBind(VK_F11, function()
    ExecuteInGameThread(despawnCompanion)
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
