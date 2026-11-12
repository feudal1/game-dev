-- AI 陪玩人物主逻辑：生成/删除、跟随、头顶说话、/aiped 指令
ped = nil            -- 当前 AI 人物句柄（state.lua / brain.lua 共用）
mode = 'follow'      -- follow | goto | wander | stop | veh | shoot | shoot_ped
gotoTarget = nil
pendingSay = nil     -- { text =, expires = }
pedWeaponName = nil  -- give_weapon 发放的武器名（brain.lua 维护，state.lua 上报）
pedWeaponHash = nil
pedKills = 0         -- 同伴击杀数（brain.lua 统计，state.lua 上报）
lastActionResult = nil -- 最近一次 AI 动作结果 {action,ok,detail}（brain.lua 写，state.lua 上报）
dodgeUntil = 0         -- 自动闪避窗口（state.lua 传感器写）：期间暂停 follow/shoot 任务

local function chatMsg(text)
    TriggerEvent('chat:addMessage', { color = { 255, 180, 80 }, args = { 'AI', text } })
end

local function loadModel(name)
    local hash = GetHashKey(name)
    if not IsModelInCdimage(hash) or not IsModelAPed(hash) then return nil end
    RequestModel(hash)
    local t0 = GetGameTimer()
    while not HasModelLoaded(hash) and GetGameTimer() - t0 < 5000 do Wait(10) end
    if not HasModelLoaded(hash) then return nil end
    return hash
end

function spawnPed(modelName)
    if ped and DoesEntityExist(ped) then deletePed() end
    local hash = loadModel(modelName or Config.PedModel)
    if not hash then
        chatMsg(('找不到模型 %s'):format(modelName or Config.PedModel))
        return
    end
    local p = PlayerPedId()
    local pos = GetOffsetFromEntityInWorldCoords(p, 0.0, Config.SpawnDistance, 0.0)
    ped = CreatePed(4, hash, pos.x, pos.y, pos.z - 1.0, GetEntityHeading(p), false, false)
    SetModelAsNoLongerNeeded(hash)
    if not ped or ped == 0 then
        chatMsg('人物生成失败')
        return
    end

    SetEntityInvincible(ped, Config.PedInvincible)
    SetPedCanBeTargetted(ped, false)
    SetPedCanBeDraggedOut(ped, false)
    SetBlockingOfNonTemporaryEvents(ped, true)
    SetPedDiesInWater(ped, false)
    SetPedSuffersCriticalHits(ped, false)
    SetPedDefaultComponentVariation(ped)
    SetPedRandomComponentVariation(ped, false)
    -- 保持纯本地实体：不要 NetworkRegisterEntityAsNetworked / SetEntityAsMissionEntity，
    -- 注册进网络会在会话里产生幽灵玩家条目（Dropping duplicate player），卡死整个出生流程

    mode = 'follow'
    pedWeaponName = nil
    pedWeaponHash = nil
    pedKills = 0
    lastActionResult = nil
    chatMsg('AI 人物已生成，用 /aiped 加内容 和 TA 聊天')
end

function deletePed()
    if ped and DoesEntityExist(ped) then
        DeletePed(ped)
    end
    ped = nil
    pendingSay = nil
    pedWeaponName = nil
    pedWeaponHash = nil
    pedKills = 0
    lastActionResult = nil
end

function respawnPed()
    local model = Config.PedModel
    deletePed()
    spawnPed(model)
end

-- 跟随/到达检测循环
CreateThread(function()
    while true do
        Wait(1000)
        if ped and DoesEntityExist(ped) and not IsEntityDead(ped) then
            local p = PlayerPedId()
            local d = #(GetEntityCoords(ped) - GetEntityCoords(p))
            if mode == 'follow' and GetGameTimer() >= (dodgeUntil or 0)
                and not IsPedInAnyVehicle(ped, true) then
                if d > 60.0 and Config.TeleportIfFar then
                    local pos = GetOffsetFromEntityInWorldCoords(p, 0.0, Config.SpawnDistance, 0.0)
                    SetEntityCoords(ped, pos.x, pos.y, pos.z)
                elseif d > 3.0 then
                    TaskGoToEntity(ped, p, -1, 2.5, 2.0, 1074530367, 0)
                end
            elseif mode == 'goto' and gotoTarget then
                if d < 2.0 then
                    gotoTarget = nil
                    mode = 'follow'
                end
            end
            -- 开车兜底：玩家车在动且同伴被甩在 >10m 外 → 直接瞬移进空座。
            -- 距离门槛避免刚执行 exit_vehicle（人在车旁）被立刻拽回去。
            local pv = GetVehiclePedIsIn(p, false)
            if pv ~= 0 and not IsPedInAnyVehicle(ped, false)
                and GetEntitySpeed(pv) > 0.1
                and #(GetEntityCoords(ped) - GetEntityCoords(pv)) > 10.0 then
                for s = 0, GetVehicleMaxNumberOfPassengers(pv) - 1 do
                    if IsVehicleSeatFree(pv, s, true) then
                        SetPedIntoVehicle(ped, pv, s)
                        break
                    end
                end
            end
        end
    end
end)

-- 头顶说话
local function DrawText3D(x, y, z, text)
    SetTextScale(0.35, 0.35)
    SetTextFont(4)
    SetTextProportional(1)
    SetTextColour(255, 200, 120, 215)
    SetTextOutline()
    SetTextEntry('STRING')
    SetTextCentre(true)
    AddTextComponentString(text)
    SetDrawOrigin(x, y, z, 0)
    EndTextCommandDisplayText(0.0, 0.0)
    ClearDrawOrigin()
end

function say(text)
    if not ped or not DoesEntityExist(ped) then return end
    pendingSay = { text = text, expires = GetGameTimer() + Config.SayDuration }
    TriggerEvent('chat:addMessage', { color = { 255, 180, 80 }, args = { 'AI', text } })
end

CreateThread(function()
    while true do
        if Config.ShowHeadText and pendingSay and ped and DoesEntityExist(ped) and GetGameTimer() < pendingSay.expires then
            local c = GetEntityCoords(ped)
            DrawText3D(c.x, c.y, c.z + Config.SayHeight, pendingSay.text)
            Wait(0)
        else
            Wait(300)
        end
    end
end)

-- /aiped 指令
RegisterCommand('aiped', function(_, args)
    local first = args[1]
    if not first then
        if ped and DoesEntityExist(ped) then
            mode = 'follow'
            chatMsg('AI 人物归队跟随')
        else
            spawnPed()
        end
        return
    end

    if first == 'del' then
        deletePed()
        chatMsg('AI 人物已删除')
    elseif first == 'model' then
        if args[2] then
            spawnPed(args[2])
        else
            chatMsg(('当前模型 %s'):format(Config.PedModel))
        end
    else
        if not (ped and DoesEntityExist(ped)) then
            spawnPed()
        end
        local text = table.concat(args, ' ')
        queueEvent({ type = 'user_text', text = text })
        chatMsg(('你：~y~%s'):format(text))
    end
end, false)

RegisterKeyMapping('aiped', '生成/跟随 AI 陪玩人物', 'keyboard', 'F10')

-- 进游戏自动生成（剧情模式 / 进服都生效）
CreateThread(function()
    if not Config.AutoSpawn then return end
    while not IsPlayerPlaying(PlayerId()) do Wait(500) end
    Wait(Config.AutoSpawnDelayMs)
    if not (ped and DoesEntityExist(ped)) then
        spawnPed()
    end
end)

-- F9 呼出说话框（NUI）：剧情模式没有聊天框也能聊
RegisterCommand('aipedtalk', function()
    if not (ped and DoesEntityExist(ped)) then
        spawnPed()
    end
    SetNuiFocus(true, true)
    SendNUIMessage({ action = 'open' })
end, false)

RegisterKeyMapping('aipedtalk', '和 AI 陪玩人物说话', 'keyboard', 'F9')

RegisterNUICallback('say', function(data, cb)
    SetNuiFocus(false, false)
    SendNUIMessage({ action = 'close' })
    local text = tostring((data and data.text) or '')
    if text ~= '' then
        queueEvent({ type = 'user_text', text = text })
    end
    cb({})
end)

RegisterNUICallback('close', function(_, cb)
    SetNuiFocus(false, false)
    cb({})
end)
