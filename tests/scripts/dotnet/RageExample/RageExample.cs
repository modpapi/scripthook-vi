using System;
using System.Runtime.InteropServices;
using ScriptHookVI.Net;

// The rage.tools C# example, run against the simulator's tiny world (tools/sim). Prints "check passed" only if every check holds.
public class RageExample : Script
{
    private static void Check(bool ok, string what) { if (!ok) throw new Exception("check failed: " + what); }

    // Stands in for a game function: GameCode.Call reaches it through the host, on the game thread.
    [UnmanagedCallersOnly]
    private static ulong AddThree(ulong a, ulong b, ulong c) => a + b + c;

    // ABI 1.14 in the simulator: there is no game image to search or hook, and a call still goes through.
    private static unsafe void GameCodeChecks()
    {
        nint add = (nint)(delegate* unmanaged<ulong, ulong, ulong, ulong>)&AddThree;
        Check(GameCode.Call(add, 40, 1, 1) == 42, "GameCode.Call passes the arguments and returns the result");
        Check(GameCode.TryCall(add, out ulong sum, out GameCodeStatus status) && sum == 0 && status == GameCodeStatus.Ok, "GameCode.TryCall without arguments");
        Check(GameCode.ImageBase == 0 && GameCode.ImageSize == 0, "no game image in the simulator");
        Check(GameCode.Find("48 8D 0D ? ? ? ? E8", out int matches) == 0 && matches == 0, "GameCode.Find without an image");
        try { GameCode.CallInScriptHeap(add, 1, 2, 3); Check(false, "no script heap in the simulator"); }
        catch (GameCodeException e) { Check(e.Status == GameCodeStatus.Unsupported, "script heap status " + e.Status); }
        try { GameCode.Hook(add, add); Check(false, "no hooks in the simulator"); }
        catch (GameCodeException e) { Check(e.Status == GameCodeStatus.Unsupported, "hook status " + e.Status); }
        Check(!GameCode.Unhook(add), "Unhook of a hook that was never made");
        int cell = 5;
        Memory.Write((nint)(&cell), 7);
        Check(cell == 7 && Memory.Read<int>((nint)(&cell)) == 7, "Memory.Read / Write");
        nint text = Memory.AllocString("phone");
        Check(Memory.ReadString(text) == "phone", "Memory.ReadString");
        Memory.Free(text);
        int rel = 0x10;
        Check(GameCode.Relative((nint)(&rel)) == (nint)(&rel) + 4 + 0x10, "GameCode.Relative");
    }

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
        Check(API.Invoke(0x56490000FA92E226UL) != 0, "API.Invoke calls a native by its id (PLAYER_PED_ID)");
        GameCodeChecks();
        Script.Log("check passed: dotnet");
    }
}
