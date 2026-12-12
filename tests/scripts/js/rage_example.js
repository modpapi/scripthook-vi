// The rage.tools JavaScript example, run against the simulator's tiny world (tools/sim). Prints "check passed" only if every check holds.
const check = (c, what) => { if (!c) throw new Error('check failed: ' + what); };

const model = GetHashKey('a_f_x_aa_activewear_casual_mixed_low_00');
check(model > 0 && model <= 0xFFFFFFFF, 'GetHashKey is a 32-bit hash');
RequestModel(model);
while (!HasModelLoaded(model)) Wait(0);
const ped = CreatePed(5, model, 1.0, 2.0, 3.0, 90.0, true, false);
check(ped !== 0, 'CreatePed returns an entity handle');

const me = PlayerPedId();
const [x, y, z] = GetEntityCoords(me, true);       // a Vector3 result is [x, y, z]
check(x === 1.5 && y === 2.5 && z === 3.5, 'GetEntityCoords');
check(ENTITY.GET_ENTITY_HEADING(me) === 90, 'NAMESPACE.NAME spelling');
const [ok, weapon] = GetCurrentPedWeapon(me, 0, 1, false);   // an out parameter comes back after the result
check(ok === true && weapon === 0x1234, 'out parameter');
check(typeof GetModelKey('a_c_alligator_01') === 'bigint', '64-bit model keys are BigInts');

let ticks = 0;
const tick = setTick(() => { ticks++; });
await Delay(60);
clearTick(tick);
check(ticks > 1, 'setTick runs every frame');
check(IsNativeAvailable('GetEntityCoords'));

// The game's code (ABI 1.14). The simulator has no game image and cannot hook; memory and native ids work.
const [base, size] = GameImage();
check(base === 0 && size === 0, 'no game image in the simulator');
const [at, matches] = GameFind('48 8D 0D ? ? ? ? E8');
check(at === 0 && matches === 0, 'GameFind without an image');
const mem = MemoryAlloc(16);
MemoryWrite(mem, 0x11223344, 4);
check(MemoryRead(mem, 4) === 0x11223344 && MemoryRead(mem, 2) === 0x3344, 'MemoryRead / MemoryWrite');
MemoryWriteFloat(mem + 8, 2.5);
check(MemoryReadFloat(mem + 8) === 2.5, 'MemoryReadFloat');
MemoryFree(mem);
const text = MemoryAllocString('phone');
check(MemoryReadString(text) === 'phone', 'MemoryReadString');
MemoryFree(text);
check(InvokeNative(0x56490000FA92E226n) != 0, 'InvokeNative calls a native by its id (PLAYER_PED_ID)');
let threw = 0;
try { GameHook(0x1000); } catch (e) { threw++; }
try { GameCall(0); } catch (e) { threw++; }
check(threw === 2, 'no hooks in the simulator, and GameCall refuses a null function');
print('check passed: js');
