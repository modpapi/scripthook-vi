-- ScriptHook VI Lua: the rage.tools example. Copy to <shvi>\scripts\ and start the game.
local model = joaat("a_f_x_aa_activewear_casual_mixed_low_00")  -- 0xE674C64F
RequestModel(model)
while not HasModelLoaded(model) do Wait(0) end

local x, y, z = GetEntityCoords(PlayerPedId(), true)           -- a Vector3 result is three numbers
local ped = CreatePed(5, model, x + 2.0, y, z, 90.0, true, false)
Notify("Lua: spawned ped " .. ped)

OnKeyDown(0x75, function() DeleteEntity(ped) end)               -- F6 deletes it
