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

-- The game's code (ABI 1.14). The simulator has no game image and cannot hook; memory and native ids work.
local base, size = GameImage()
assert(base == 0 and size == 0, "no game image in the simulator")
local at, matches = GameFind("48 8D 0D ? ? ? ? E8")
assert(at == 0 and matches == 0, "GameFind without an image")
local mem = MemoryAlloc(16)
MemoryWrite(mem, 0x11223344, 4)
assert(MemoryRead(mem, 4) == 0x11223344 and MemoryRead(mem, 2) == 0x3344, "MemoryRead / MemoryWrite")
MemoryWriteFloat(mem + 8, 2.5)
assert(MemoryReadFloat(mem + 8) == 2.5, "MemoryReadFloat")
MemoryFree(mem)
local text = MemoryAllocString("phone")
assert(MemoryReadString(text) == "phone", "MemoryReadString")
MemoryFree(text)
assert(InvokeNative(0x56490000FA92E226) ~= 0, "InvokeNative calls a native by its id (PLAYER_PED_ID)")
assert(not pcall(GameHook, 0x1000), "no hooks in the simulator")
assert(not pcall(GameCall, 0), "GameCall refuses a null function")
print("check passed: lua")
