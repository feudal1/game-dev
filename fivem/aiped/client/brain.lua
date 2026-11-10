-- 与大脑服务的 HTTP 通信 + 指令执行
local events = {}
local sendNow = false

function queueEvent(ev)
    events[#events + 1] = ev
    sendNow = true
end

local function chatMsg(text)
    TriggerEvent('chat:addMessage', { color = { 255, 180, 80 }, args = { 'AI', text } })
end

local function playAnim(dict, name, duration)
    RequestAnimDict(dict)
    local t0 = GetGameTimer()
    while not HasAnimDictLoaded(dict) and GetGameTimer() - t0 < 3000 do Wait(10) end
    if not HasAnimDictLoaded(dict) then return end
    TaskPlayAnim(ped, dict, name, 8.0, -8.0, duration or 4000, 1, 0, false, false, false)
end

local function nearestVehicle(coords, radius)
    local best, bd = nil, radius
    local ok, list = pcall(GetGamePool, 'CVehicle')
    if not ok then return nil end
    for _, v in ipairs(list) do
        if DoesEntityExist(v) then
            local d = #(GetEntityCoords(v) - coords)
            if d < bd then best, bd = v, d end
        end
    end
    return best
end

-- 与 gta5-story 插件同一份白名单；WEAPON_* 名不区分大小写，裸名自动补前缀。
local WEAPON_WHITELIST = {
    WEAPON_PISTOL = true, WEAPON_COMBATPISTOL = true, WEAPON_APPISTOL = true,
    WEAPON_STUNGUN = true, WEAPON_FLAREGUN = true, WEAPON_GADGETPISTOL = true,
    WEAPON_MARKSMANPISTOL = true, WEAPON_REVOLVER = true, WEAPON_DOUBLEACTION = true,
    WEAPON_CERAMICPISTOL = true, WEAPON_NAVYREVOLVER = true, WEAPON_GOLDENREVOLVER = true,
    WEAPON_MICROSMG = true, WEAPON_SMG = true, WEAPON_ASSAULTSMG = true,
    WEAPON_COMBATPDW = true, WEAPON_MACHINEPISTOL = true, WEAPON_MINISMG = true,
    WEAPON_GUSENBERG = true,
    WEAPON_PUMPSHOTGUN = true, WEAPON_SAWNOFFSHOTGUN = true, WEAPON_ASSAULTSHOTGUN = true,
    WEAPON_BULLPUPSHOTGUN = true, WEAPON_HEAVYSHOTGUN = true, WEAPON_DBSHOTGUN = true,
    WEAPON_AUTOSHOTGUN = true, WEAPON_COMBATSHOTGUN = true,
    WEAPON_ASSAULTRIFLE = true, WEAPON_CARBINERIFLE = true, WEAPON_ADVANCEDRIFLE = true,
    WEAPON_SPECIALCARBINE = true, WEAPON_BULLPUPRIFLE = true, WEAPON_COMPACTRIFLE = true,
    WEAPON_MACHINEGUN = true,
    WEAPON_SNIPERRIFLE = true, WEAPON_HEAVYSNIPER = true, WEAPON_MARKSMANRIFLE = true,
    WEAPON_RPG = true, WEAPON_GRENADELAUNCHER = true, WEAPON_MINIGUN = true,
    WEAPON_RAILGUN = true, WEAPON_HOMINGLAUNCHER = true,
}

local function normalizeWeaponName(name)
    local raw = tostring(name or ''):upper()
    if raw:sub(1, 7) == 'WEAPON_' then return raw end
    return 'WEAPON_' .. raw
end

local function giveWeapon(name, ammo)
    if not (ped and DoesEntityExist(ped)) then return false, 'no ped' end
    local wname = normalizeWeaponName(name)
    local hash = GetHashKey(wname)
    if not WEAPON_WHITELIST[wname] or not IsWeaponValid(hash) then
        chatMsg(('没有这把枪：%s'):format(tostring(name)))
        return false, 'weapon not whitelisted'
    end
    ammo = math.max(1, math.min(9999, math.floor(tonumber(ammo) or 250)))
    GiveWeaponToPed(ped, hash, ammo, false, true)
    SetCurrentPedWeapon(ped, hash, true)
    pedWeaponName, pedWeaponHash = wname, hash
    return true, wname
end

local shootTarget = nil
local shootTaskAt = 0
local shootRescanAt = 0
local shootQueue = {} -- 已锁定、排在当前目标后面依次击杀的目标
local engagedTargets = {}

local function noteEngaged(t)
    for _, v in ipairs(engagedTargets) do
        if v == t then return end
    end
    if #engagedTargets >= 64 then table.remove(engagedTargets, 1) end
    engagedTargets[#engagedTargets + 1] = t
end

-- 统计开过火的目标里死掉的：被同伴打死或同伴伤过都算击杀。
local function scanKills()
    for i = #engagedTargets, 1, -1 do
        local t = engagedTargets[i]
        if not DoesEntityExist(t) then
            table.remove(engagedTargets, i)
        elseif IsEntityDead(t) then
            table.remove(engagedTargets, i)
            local ok, damaged = pcall(HasEntityBeenDamagedByEntity, t, ped, true)
            if ok and damaged then
                pedKills = pedKills + 1
                print(('[aiped] kill #%d'):format(pedKills))
            end
        end
    end
end

local function ensureArmed()
    -- 空手才补一把手枪；弹药见底自动补，持续开火不会打空。
    local unarmed = GetHashKey('WEAPON_UNARMED')
    if GetSelectedPedWeapon(ped) == unarmed then
        GiveWeaponToPed(ped, GetHashKey('WEAPON_PISTOL'), 60, false, true)
        if not pedWeaponHash then
            pedWeaponName, pedWeaponHash = 'WEAPON_PISTOL', GetHashKey('WEAPON_PISTOL')
        end
    end
    local cur = GetSelectedPedWeapon(ped)
    if cur ~= 0 and cur ~= unarmed then
        local ammo = GetAmmoInPedWeapon(ped, cur)
        if ammo >= 0 and ammo < 30 then
            GiveWeaponToPed(ped, cur, 300, false, false)
        end
    end
end

local function engageTarget(target)
    ensureArmed()
    noteEngaged(target)
    if IsPedInAnyVehicle(ped, false) then
        TaskVehicleShootAtPed(ped, target, 20.0)
    else
        TaskShootAtEntity(ped, target, 2000, GetHashKey('FIRING_PATTERN_BURST_FIRE_PISTOL'))
    end
end

local function targetValid(t)
    return t and t ~= 0 and DoesEntityExist(t) and not IsEntityDead(t)
end

local function queuePush(t)
    for _, v in ipairs(shootQueue) do
        if v == t then return end
    end
    if #shootQueue >= 4 then table.remove(shootQueue, 1) end
    shootQueue[#shootQueue + 1] = t
end

-- anyPed=false 只收集与玩家/同伴交战的敌人（shoot）；true 连路人也收（shoot_ped），
-- 玩家 ped、动物和尸体一律排除。玩家瞄准的目标排最前，其余按距离升序。
local function collectShootTargets(anyPed, limit)
    limit = limit or 4
    local p = PlayerPedId()
    local pc = GetEntityCoords(ped)
    local list = {}
    local function consider(c, aimed, needsCombat)
        if not c or c == 0 or c == ped or c == p then return end
        if not DoesEntityExist(c) or IsEntityDead(c) or IsPedAPlayer(c) then return end
        if anyPed and not IsPedHuman(c) then return end
        if needsCombat then
            -- 红点敌人：交战中，或与玩家/同伴关系为仇恨(5)+（Pedestrians=255 除外）
            local hostile = IsPedInCombat(c, p) or IsPedInCombat(c, ped)
            if not hostile then
                local r1 = GetRelationshipBetweenPeds(c, p)
                local r2 = GetRelationshipBetweenPeds(p, c)
                hostile = (r1 >= 5 and r1 ~= 255) or (r2 >= 5 and r2 ~= 255)
            end
            if not hostile then return end
        end
        local d = #(GetEntityCoords(c) - pc)
        if d >= 60.0 or not HasEntityClearLosToEntity(ped, c, 17) then return end
        list[#list + 1] = { ped = c, dist = d, aimed = aimed }
    end
    if anyPed then
        local hit, aimedEnt = GetEntityPlayerIsFreeAimingAt(PlayerId())
        if hit and aimedEnt and aimedEnt ~= 0 and IsEntityAPed(aimedEnt) then
            consider(aimedEnt, true, false)
        end
    end
    local ok, peds = pcall(GetGamePool, 'CPed')
    if ok and peds then
        for _, c in ipairs(peds) do
            consider(c, false, not anyPed)
        end
    end
    table.sort(list, function(a, b)
        if a.aimed ~= b.aimed then return a.aimed end
        return a.dist < b.dist
    end)
    local out = {}
    for i = 1, math.min(limit, #list) do out[i] = list[i].ped end
    return out
end

-- 持续射击模式：锁定的目标一个个击杀，队列由周期重扫补充，
-- 直到 follow/stop/goto 等指令退出。
local function shootTick()
    if not (ped and DoesEntityExist(ped)) then return end
    local now = GetGameTimer()
    if shootTarget and not targetValid(shootTarget) then shootTarget = nil end
    if not shootTarget then
        while #shootQueue > 0 do
            local t = table.remove(shootQueue, 1)
            if targetValid(t) then shootTarget = t; shootTaskAt = 0; break end
        end
        if not shootTarget and now >= shootRescanAt then
            shootRescanAt = now + 3000
            for _, t in ipairs(collectShootTargets(mode == 'shoot_ped', 4)) do
                queuePush(t)
            end
            while #shootQueue > 0 do
                local t = table.remove(shootQueue, 1)
                if targetValid(t) then shootTarget = t; shootTaskAt = 0; break end
            end
        end
    end
    if shootTarget then
        if now >= shootTaskAt then
            engageTarget(shootTarget)
            shootTaskAt = now + 1500
        end
    elseif now >= shootTaskAt then
        if not IsPedInAnyVehicle(ped, false) then
            ClearPedTasks(ped)
            TaskStandStill(ped, -1)
        end
        shootTaskAt = now + 1500
    end
end

local function pedShoot(anyPed)
    if not (ped and DoesEntityExist(ped)) then return false, 'no ped' end
    mode = anyPed and 'shoot_ped' or 'shoot'
    shootTarget = nil
    shootQueue = {}
    shootRescanAt = 0
    shootTaskAt = 0
    ClearPedTasks(ped) -- 射击模式只管开枪，不跟随
    shootTick()
    if not shootTarget and not IsPedInAnyVehicle(ped, false) then
        TaskStandStill(ped, -1)
    end
    if shootTarget then
        local n = 1 + #shootQueue
        return true, n > 1 and ('engaging ' .. n .. ' targets') or 'engaging'
    end
    return true, 'watching for target'
end

-- 大脑下发的指令 → 游戏动作；lastActionResult 记录最近一批动作结果（数组）供 state.lua 上报
function handleCommands(commands)
    if type(commands) ~= 'table' then return end
    local p = PlayerPedId()
    local results = {}
    for _, cmd in ipairs(commands) do
        local action = cmd and cmd.action
        local res = action and { action = action, ok = true } or nil
        if res then results[#results + 1] = res end
        if action == 'follow' then
            if mode == 'shoot' or mode == 'shoot_ped' then ClearPedTasks(ped) end
            mode = 'follow'
        elseif action == 'goto' and cmd.x and cmd.y and cmd.z then
            mode = 'goto'
            gotoTarget = vector3(cmd.x + 0.0, cmd.y + 0.0, cmd.z + 0.0)
            ClearPedTasks(ped)
            TaskGoStraightToCoord(ped, gotoTarget.x, gotoTarget.y, gotoTarget.z, 2.0, -1, 0.0, 0.5)
        elseif action == 'wander' then
            mode = 'wander'
            ClearPedTasks(ped)
            TaskWanderStandard(ped, 10.0, 10.0)
        elseif action == 'stop' then
            mode = 'stop'
            ClearPedTasks(ped)
            TaskStandStill(ped, -1)
        elseif action == 'enter_vehicle' then
            local veh = GetVehiclePedIsIn(p, false)
            if veh == 0 then veh = nearestVehicle(GetEntityCoords(p), 20.0) end
            if veh and veh ~= 0 then
                if IsPedInVehicle(ped, veh, false) then
                    mode = 'veh'
                else
                    local seat = nil
                    -- 0 = front passenger; never use -1 (driver) or -2 (any seat).
                    for i = 0, GetVehicleMaxNumberOfPassengers(veh) - 1 do
                        if IsVehicleSeatFree(veh, i, true) then
                            seat = i
                            break
                        end
                    end
                    if seat ~= nil then
                        mode = 'veh'
                        SetPedConfigFlag(ped, 184, true) -- prevent automatic shuffling to driver
                        TaskEnterVehicle(ped, veh, 15000, seat, 2.0, 1, 0)
                    else
                        chatMsg('车里没有空的乘客座位，我先在外面等你。')
                        if res then
                            res.ok = false
                            res.detail = 'no empty passenger seat'
                        end
                    end
                end
            end
        elseif action == 'exit_vehicle' then
            if IsPedInAnyVehicle(ped, false) then
                TaskLeaveVehicle(ped, GetVehiclePedIsIn(ped, false), 0)
            end
            mode = 'follow'
        elseif action == 'anim' and cmd.dict and cmd.name then
            playAnim(cmd.dict, cmd.name, cmd.duration)
        elseif action == 'give_weapon' and cmd.weapon then
            local ok, detail = giveWeapon(cmd.weapon, cmd.ammo)
            if res then res.ok = ok; res.detail = detail end
        elseif action == 'shoot' or action == 'shoot_ped' then
            local anyPed = action == 'shoot_ped'
            local armed = true
            if cmd.weapon then
                local okw, dw = giveWeapon(cmd.weapon, cmd.ammo)
                if not okw then
                    armed = false
                    if res then res.ok = false; res.detail = dw end
                end
            end
            if armed then
                local ok, detail = pedShoot(anyPed)
                if res then res.ok = ok; res.detail = detail end
            end
        elseif action == 'say' and cmd.text then
            say(cmd.text)
        end
    end
    if #results > 0 then lastActionResult = results end
end

-- 大脑响应：FXServer 中继 game-buddy 的返回（客户端没有 PerformHttpRequest，那是服务器专用 API）
RegisterNetEvent('aiped:httpResponse', function(resp)
    local status = resp and resp.status or 0
    local body = resp and resp.body or ''
    if status ~= 200 then
        print(('[aiped] 大脑服务异常 http %s'):format(status))
        return
    end
    local ok, data = pcall(json.decode, body or '{}')
    if not ok then
        print('[aiped] 大脑返回不是合法 JSON')
        return
    end
    handleCommands(data.commands)
    if data.say and data.say ~= '' then
        say(data.say)
    end
end)

-- 射击模式维持：每 0.8s 重选目标续火 + 扫描击杀，直到 follow/stop 等指令退出模式
CreateThread(function()
    while true do
        Wait(800)
        if ped and DoesEntityExist(ped) then
            scanKills()
            if (mode == 'shoot' or mode == 'shoot_ped')
                and GetGameTimer() >= (dodgeUntil or 0) then
                shootTick()
            end
        end
    end
end)

-- 主循环：上报状态 → 事件中继给 FXServer → FXServer POST game-buddy → 回传指令
CreateThread(function()
    while true do
        Wait(sendNow and Config.TriggerWaitMs or Config.HeartbeatMs)
        if not (ped and DoesEntityExist(ped)) then goto continue end
        sendNow = false
        PollEvents()

        local payload = BuildState()
        payload.events = events
        events = {}

        TriggerServerEvent('aiped:http', payload)

        ::continue::
    end
end)
