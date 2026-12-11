// ScriptHook VI JavaScript (QuickJS-ng, ES2023+, top-level await): the rage.tools example.
const model = GetHashKey('a_f_x_aa_activewear_casual_mixed_low_00'); // 0xE674C64F
RequestModel(model);
while (!HasModelLoaded(model)) await Delay(0);

const [x, y, z] = GetEntityCoords(PlayerPedId(), true);              // a Vector3 result is an array
const ped = CreatePed(5, model, x + 2.0, y, z, 90.0, true, false);
Notify(`JS: spawned ped ${ped}`);

OnKeyDown(0x75, () => DeleteEntity(ped));                            // F6 deletes it
