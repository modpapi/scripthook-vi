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
print('check passed: js');
