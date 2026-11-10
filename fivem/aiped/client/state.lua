-- 状态采集：组装上报给大脑的 JSON（不含动作，动作在 brain.lua / main.lua）
local lastPlayerHealth = nil
local lastPedHealth = nil
local lastPlayerVehicle = nil
local lastVehicleEventAt = 0
local lastExitEventAt = 0
local lastTooCloseAt = 0
local lastVehCloseAt = 0
local curVehicleName = nil

local function zoneName(x, y, z)
    local ok, label = pcall(GetLabelText, GetNameOfZone(x, y, z))
    if ok and label and label ~= '' and label ~= 'NULL' then
        return label
    end
    return '未知区域'
end

local function streetName(x, y, z)
    local ok, street = pcall(GetStreetNameAtCoord, x, y, z)
    if not ok then return '' end
    local ok2, name = pcall(GetStreetNameFromHashKey, street)
    return (ok2 and name) and name or ''
end

local function countPool(pool, coords, radius)
    local ok, list = pcall(GetGamePool, pool)
    if not ok or not list then return 0 end
    local n = 0
    for _, h in ipairs(list) do
        if DoesEntityExist(h) and #(GetEntityCoords(h) - coords) <= radius then
            n = n + 1
        end
    end
    return n
end

-- 车辆身份：车型名 + 车牌 + 座位（-1=驾驶座，0=副驾，1起后排）；不在车内返回 nil
local function vehicleInfo(who)
    local veh = GetVehiclePedIsIn(who, false)
    if veh == 0 then return nil end
    local ok, name = pcall(GetLabelText, GetDisplayNameFromVehicleModel(GetEntityModel(veh)))
    local okp, plate = pcall(GetVehicleNumberPlateText, veh)
    local seat = nil
    for s = -1, GetVehicleMaxNumberOfPassengers(veh) - 1 do
        if GetPedInVehicleSeat(veh, s) == who then seat = s break end
    end
    return {
        name = (ok and name and name ~= 'NULL') and name or '载具',
        plate = (okp and plate) and plate or '',
        seat = seat,
    }
end

function BuildState()
    local pid = PlayerId()
    local p = PlayerPedId()
    local pc = GetEntityCoords(p)

    local st = {}

    st.you = {
        pos = { x = pc.x, y = pc.y, z = pc.z },
        health = math.floor(GetEntityHealth(p) / 2),
        speed = math.floor(GetEntitySpeed(p) * 3.6),
        wanted = GetPlayerWantedLevel(pid),
        players_online = #GetActivePlayers(),
    }

    if IsPedInAnyVehicle(p, false) then
        local veh = GetVehiclePedIsIn(p, false)
        local ok, model = pcall(GetLabelText, GetDisplayNameFromVehicleModel(GetEntityModel(veh)))
        st.you.in_vehicle = (ok and model and model ~= 'NULL') and model or '载具'
        st.you.vehicle_speed = math.floor(GetEntitySpeed(veh) * 3.6)
    end
    st.you.vehicle = vehicleInfo(p)

    if ped and DoesEntityExist(ped) then
        local qc = GetEntityCoords(ped)
        st.ped = {
            pos = { x = qc.x, y = qc.y, z = qc.z },
            health = math.floor(GetEntityHealth(ped) / 2),
            dist = math.floor(#(qc - pc) * 10) / 10,
            mode = mode,
        }
        if IsPedInAnyVehicle(ped, false) then
            st.ped.in_vehicle = true
        end
        if pedWeaponHash and HasPedGotWeapon(ped, pedWeaponHash, false) then
            st.ped.weapon = pedWeaponName
        end
        st.ped.shooting = IsPedShooting(ped)
        st.ped.kills = pedKills
        st.ped.vehicle = vehicleInfo(ped)
    end

    st.context = {
        source = 'fivem',
        weapon_help = 'give_weapon: 给同伴发放白名单枪械并立即手持，车内也能发；参数 weapon=武器名（WEAPON_PISTOL/COMBATPISTOL/REVOLVER/APPISTOL/SMG/ASSAULTSMG/MICROSMG/PUMPSHOTGUN/ASSAULTSHOTGUN/ASSAULTRIFLE/CARBINERIFLE/SPECIALCARBINE/BULLPUPRIFLE/COMPACTRIFLE/SNIPERRIFLE/HEAVYSNIPER/MARKSMANRIFLE/RPG/GRENADELAUNCHER/MINIGUN/RAILGUN/HOMINGLAUNCHER/STUNGUN 等），ammo=弹药量可选默认250；重复下发同一把枪=补充弹药，名单外武器会被拒绝。ped.weapon 为当前持枪名，null 表示未持枪。',
        shoot_help = 'shoot: 持续射击模式，只打红点敌人——60米内视线可见、正与玩家或你交战或仇视玩家的敌对 ped，不打路人平民；一个个击杀，队列由游戏端补充；徒步和乘车都行（车内扫射），找不到目标时待机继续找，stop/follow/goto等移动指令退出。支持带weapon参数一步拿枪开枪。ped.shooting表示实际开火状态，指令不代表命中。',
        shoot_ped_help = 'shoot_ped: 持续射击模式，全都射——打60米内视线可见的所有行人，不限交战状态，平民也打；玩家用枪瞄准某个行人时优先打他。不会打玩家、动物和尸体，但可能误伤任务 NPC、惊动路人触发通缉；找不到目标待机继续找，stop/follow退出。车内也能打。空手自动补手枪，弹药耗尽自动补充。支持带weapon参数一步拿枪开枪。',
        last_action = lastActionResult,
        street = streetName(pc.x, pc.y, pc.z),
        zone = zoneName(pc.x, pc.y, pc.z),
        time = string.format('%02d:%02d', GetClockHours(), GetClockMinutes()),
        weather = GetPrevWeatherTypeHashName(),
        nearby_peds = countPool('CPed', pc, 30.0),
        nearby_vehicles = countPool('CVehicle', pc, 30.0),
        same_vehicle = (function()
            local pv = GetVehiclePedIsIn(p, false)
            local cv = (ped and DoesEntityExist(ped)) and GetVehiclePedIsIn(ped, false) or 0
            return pv ~= 0 and pv == cv
        end)(),
    }

    return st
end

-- 事件采集：扣血 / 人物倒地 → 排队待上报（brain.lua 消费）
function PollEvents()
    local p = PlayerPedId()
    local ph = GetEntityHealth(p)
    if lastPlayerHealth ~= nil and lastPlayerHealth - ph >= Config.DamageMinAmount then
        queueEvent({ type = 'damage', who = 'you', amount = lastPlayerHealth - ph })
    end
    lastPlayerHealth = ph

    -- 玩家上车/换车 → board_vehicle；下车 → exit_vehicle（各 30s 去抖，首次观测只记录不触发）
    local pv = GetVehiclePedIsIn(p, false)
    local function vehName(v)
        local ok, name = pcall(GetLabelText, GetDisplayNameFromVehicleModel(GetEntityModel(v)))
        return (ok and name and name ~= 'NULL') and name or '载具'
    end
    if lastPlayerVehicle == nil then
        lastPlayerVehicle = pv
        if pv ~= 0 then curVehicleName = vehName(pv) end
    elseif pv ~= lastPlayerVehicle then
        local oldV = lastPlayerVehicle
        lastPlayerVehicle = pv
        local now = GetGameTimer()
        if pv ~= 0 then
            curVehicleName = vehName(pv)
            if now - lastVehicleEventAt >= 30000 then
                lastVehicleEventAt = now
                queueEvent({ type = 'board_vehicle', who = 'you', vehicle = curVehicleName })
            end
        elseif oldV ~= 0 then
            local exitName = curVehicleName or ''
            curVehicleName = nil
            if now - lastExitEventAt >= 30000 then
                lastExitEventAt = now
                queueEvent({ type = 'exit_vehicle', who = 'you', vehicle = exitName })
            end
        end
    end

    if ped and DoesEntityExist(ped) then
        local qh = GetEntityHealth(ped)
        if lastPedHealth ~= nil and lastPedHealth - qh >= Config.DamageMinAmount then
            queueEvent({ type = 'damage', who = 'ped', amount = lastPedHealth - qh })
        end
        lastPedHealth = qh
        if IsEntityDead(ped) then
            queueEvent({ type = 'ped_down' })
            respawnPed()
        end
    else
        lastPedHealth = nil
    end
end

-- 距离传感器（10Hz，独立于状态心跳）：玩家贴脸 / 车辆冲撞 → 事件给 AI；
-- 危急时自动 TASK_SMART_FLEE_PED 闪避防被压。dodgeUntil 是全局，
-- main.lua 跟随循环和 brain.lua shootTick 在闪避窗口内暂停常规任务。
CreateThread(function()
    while true do
        Wait(100)
        if ped and DoesEntityExist(ped) and not IsEntityDead(ped)
            and not IsPedInAnyVehicle(ped, false) then
            local p = PlayerPedId()
            local now = GetGameTimer()
            local sq = GetEntityCoords(ped)
            local pd = #(GetEntityCoords(p) - sq)
            if pd < 2.0 and now - lastTooCloseAt >= 15000 then
                lastTooCloseAt = now
                queueEvent({ type = 'too_close', who = 'you',
                             meters = math.floor(pd * 10 + 0.5) / 10 })
            end
            local pv = GetVehiclePedIsIn(p, false)
            if pv ~= 0 then
                local vm = #(GetEntityCoords(pv) - sq)
                local kmh = GetEntitySpeed(pv) * 3.6
                if vm < 6.0 and kmh > 10 and now - lastVehCloseAt >= 15000 then
                    lastVehCloseAt = now
                    queueEvent({ type = 'vehicle_close', who = 'you',
                                 meters = math.floor(vm * 10 + 0.5) / 10,
                                 speed_kmh = math.floor(kmh + 0.5) })
                end
                if vm < 3.5 and kmh > 15 and now >= (dodgeUntil or 0) then
                    dodgeUntil = now + 3000
                    if TaskSmartFleePed then
                        TaskSmartFleePed(ped, p, 30.0, -1, false, false)
                    end
                    print(('[aiped] auto-dodge player vehicle %.0fkm/h @%.1fm'):format(kmh, vm))
                end
            end
        end
    end
end)
