using ScriptHookVI.Net;

// ScriptHook VI C#: the rage.tools example, in the ScriptHookVDotNet shape (a Script with Tick/KeyDown events).
public class HelloScript : Script
{
    private int _ped;

    public HelloScript()
    {
        KeyDown += (_, e) => { if (e.KeyCode == Keys.F6 && _ped != 0) API.DeleteEntity(ref _ped); };
    }

    protected override void Run()
    {
        uint model = (uint)API.GetHashKey("a_f_x_aa_activewear_casual_mixed_low_00"); // 0xE674C64F
        API.RequestModel(model);
        while (!API.HasModelLoaded(model)) Wait(0);

        Vector3 p = API.GetEntityCoords(API.PlayerPedId(), true);
        _ped = API.CreatePed(5, model, p.X + 2f, p.Y, p.Z, 90f, true, false);
        API.Notify($"C#: spawned ped {_ped}");
        base.Run(); // the default loop: Tick / KeyDown / Interval events until the script is stopped
    }
}
