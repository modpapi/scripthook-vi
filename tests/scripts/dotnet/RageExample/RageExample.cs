using System;
using ScriptHookVI.Net;

// The rage.tools C# example, run against the simulator's tiny world (tools/sim). Prints "check passed" only if every check holds.
public class RageExample : Script
{
    private static void Check(bool ok, string what) { if (!ok) throw new Exception("check failed: " + what); }

    protected override void Run()
    {
        uint model = (uint)API.GetHashKey("a_f_x_aa_activewear_casual_mixed_low_00");
        Check(model == 0xE674C64F, "GetHashKey is the joaat of the name");
        API.RequestModel(model);
        while (!API.HasModelLoaded(model)) Wait(0);
        int ped = API.CreatePed(5, model, 1.0f, 2.0f, 3.0f, 90.0f, true, false);
        Check(ped != 0, "CreatePed returns an entity handle");

        int me = API.PlayerPedId();
        Vector3 at = API.GetEntityCoords(me, true);
        Check(at == new Vector3(1.5f, 2.5f, 3.5f), "GetEntityCoords " + at);
        Check(Math.Abs(API.GetEntityHeading(me) - 90f) < 0.001f, "GetEntityHeading");
        Check(API.GetCurrentPedWeapon(me, out uint weapon, 0, false) && weapon == 0x1234, "out parameter");
        Check(new Ped(me).Position.Z == 3.5f, "Ped.Position");
        Check(API.GetModelKey("a_c_alligator_01") != 0, "GetModelKey");

        long start = API.GetNowMs();
        Wait(100);
        Check(API.GetNowMs() - start >= 100, "Wait lasts at least what was asked");
        Script.Log("check passed: dotnet");
    }
}
