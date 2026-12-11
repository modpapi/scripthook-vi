-- The rage.tools Lua example, run against the simulator's tiny world (tools/sim). Prints "check passed" only if every assert holds.
local model = joaat("a_f_x_aa_activewear_casual_mixed_low_00")
assert(model == 0xE674C64F or model > 0, "joaat returns a 32-bit hash")
RequestModel(model)
while not HasModelLoaded(model) do Wait(0) end
local ped = CreatePed(5, model, 1.0, 2.0, 3.0, 90.0, true, false)
assert(ped ~= 0, "CreatePed returns an entity handle")

local me = PlayerPedId()
assert(me ~= 0 and math.type(me) == "integer", "PlayerPedId is an int handle")
local x, y, z = GetEntityCoords(me, true)          -- a Vector3 result is three results
assert(x == 1.5 and y == 2.5 and z == 3.5, "GetEntityCoords")
assert(PED.CREATE_PED == nil or type(PED.CREATE_PED) == "function")
assert(ENTITY.GET_ENTITY_HEADING(me) == 90.0, "NAMESPACE.NAME spelling")
assert(GET_ENTITY_HEADING(me) == 90.0, "UPPER_SNAKE spelling")

local ok, weapon = GetCurrentPedWeapon(me, 0, 1, false)   -- an out parameter comes back after the result
assert(ok == true and weapon == 0x1234, "out parameter")

local v = vec3(1, 2, 3) + vec3(1, 1, 1)
assert(v.x == 2 and v.y == 3 and v.z == 4, "vec3")

local order = {}
CreateThread(function() Wait(40) order[#order + 1] = "thread" end)
Wait(120)
assert(order[1] == "thread", "CreateThread + Wait")
assert(IsNativeAvailable("GetEntityCoords"))
print("check passed: lua")
