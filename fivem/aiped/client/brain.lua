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

-- 大脑下发的指令 → 游戏动作
function handleCommands(commands)
    if type(commands) ~= 'table' then return end
    local p = PlayerPedId()
    for _, cmd in ipairs(commands) do
        local action = cmd and cmd.action
        if action == 'follow' then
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
        elseif action == 'say' and cmd.text then
            say(cmd.text)
        end
    end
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
