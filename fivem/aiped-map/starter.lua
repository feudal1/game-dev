-- Local freeroam starter kit; no external economy framework is installed.
local starterCar = nil
local carBlip = nil
local cash = 10000
local spawnGeneration = 0

local function deleteStarterCar()
    if carBlip then RemoveBlip(carBlip) end
    carBlip = nil
    if starterCar and DoesEntityExist(starterCar) then
        SetEntityAsMissionEntity(starterCar, true, true)
        DeleteVehicle(starterCar)
    end
    starterCar = nil
end

AddEventHandler('playerSpawned', function()
    spawnGeneration = spawnGeneration + 1
    local generation = spawnGeneration
    local player = PlayerPedId()
    GiveWeaponToPed(player, GetHashKey('WEAPON_PISTOL'), 120, false, true)
    cash = 10000
    SetPedMoney(player, cash)

    CreateThread(function()
        local model = GetHashKey('asea') -- four seats, including front passenger
        RequestModel(model)
        local deadline = GetGameTimer() + 10000
        while not HasModelLoaded(model) and GetGameTimer() < deadline do
            Wait(50)
        end
        if generation ~= spawnGeneration then return end
        if not HasModelLoaded(model) then
            print('[aiped-map] Starter car model timed out; reconnect to retry.')
            return
        end
        deleteStarterCar()
        -- Fixed outdoor parking spot beside the map spawn, never offset into a house.
        local pos = vector3(220.0, -806.0, 30.5)
        RequestCollisionAtCoord(pos.x, pos.y, pos.z)
        starterCar = CreateVehicle(model, pos.x, pos.y, pos.z,
            160.0, false, false)
        if starterCar ~= 0 then
            SetEntityAsMissionEntity(starterCar, true, true)
            local collisionDeadline = GetGameTimer() + 5000
            while not HasCollisionLoadedAroundEntity(starterCar)
                and GetGameTimer() < collisionDeadline do
                if generation ~= spawnGeneration then return end
                RequestCollisionAtCoord(pos.x, pos.y, pos.z)
                Wait(50)
            end
            SetVehicleOnGroundProperly(starterCar)
            SetVehicleDoorsLocked(starterCar, 1)
            carBlip = AddBlipForEntity(starterCar)
            SetBlipSprite(carBlip, 225)
            SetBlipColour(carBlip, 3)
            BeginTextCommandSetBlipName('STRING')
            AddTextComponentSubstringPlayerName('Starter car')
            EndTextCommandSetBlipName(carBlip)
        end
        SetModelAsNoLongerNeeded(model)
    end)
end)

-- A freeroam cash display, not a claim of an installed shop/bank system.
CreateThread(function()
    while true do
        if IsPlayerPlaying(PlayerId()) then
            SetTextFont(0)
            SetTextScale(0.0, 0.38)
            SetTextColour(120, 220, 140, 230)
            SetTextOutline()
            BeginTextCommandDisplayText('STRING')
            AddTextComponentSubstringPlayerName(('Cash $%s'):format(cash))
            EndTextCommandDisplayText(0.84, 0.08)
        end
        Wait(0)
    end
end)

AddEventHandler('onResourceStop', function(resource)
    if resource == GetCurrentResourceName() then
        spawnGeneration = spawnGeneration + 1
        deleteStarterCar()
    end
end)
