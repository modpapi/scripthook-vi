using System;
using System.Text;

namespace ScriptHookVI.Net;

/// <summary>
/// Every GTA VI native by its PascalCase name (<c>API.CreatePed</c>, <c>API.GetEntityCoords</c>), the way GTA V scripts and
/// CitizenFX write them. This file is the hand-written part: functions GTA V scripts expect that are not a VI native of
/// the same shape. The natives themselves are in Natives.g.cs (generated from the NativeDB by tools/script/gen_sigs.js).
/// </summary>
/// <remarks>
/// Entities are <see cref="int"/> handles. A Vector3 parameter is three floats (x, y, z); a Vector3 result is a
/// <see cref="Vector3"/>. A pointer parameter is <c>out</c> for natives that read a value (GET_, IS_, HAS_) and <c>ref</c> otherwise.
/// A model parameter is a <see cref="ulong"/>: pass what <see cref="GetHashKey"/> returned (cast to <see cref="uint"/>) or a
/// 64-bit key (<see cref="GetModelKey"/>).
/// </remarks>
public static unsafe partial class API
{
    private static ScriptThread Thread => ScriptThread.Current ?? throw new InvalidOperationException("Natives can only be called from a script thread.");

    /// <summary>The 32-bit joaat hash of a name, as GTA V's GET_HASH_KEY. A model name hashed here can be requested by that hash afterwards.</summary>
    public static int GetHashKey(string name)
    {
        Thread.NoteModel(name);  // lets RequestModel / CreatePed turn the 32-bit hash back into the model's 64-bit key
        return (int)Joaat(name);
    }

    /// <summary>Same as <see cref="GetHashKey"/>, as an unsigned value.</summary>
    public static uint Joaat(string name)
    {
        uint h = 0;
        foreach (byte c0 in Encoding.UTF8.GetBytes(name))
        {
            byte c = c0 is >= (byte)'A' and <= (byte)'Z' ? (byte)(c0 + 32) : c0;
            h += c; h += h << 10; h ^= h >> 6;
        }
        h += h << 3; h ^= h >> 11; h += h << 15;
        return h;
    }

    /// <summary>The 64-bit key GTA VI uses for a model name (MurmurHash3 of the lower-cased name). Natives that take a model accept it.</summary>
    public static ulong GetModelKey(string name) => Thread.NoteModel(name).key;

    /// <summary>Creates a ped and returns its handle, or 0 if the game refused. Blocks this script until the ped exists. The heading is in degrees.</summary>
    public static int CreatePed(int pedType, ulong model, float x, float y, float z, float heading, bool isNetwork = true, bool bScriptHostPed = false)
    {
        Thread.Spawn(Op.SpawnPed, ResolveSpawn(model), x, y, z, heading, out int h);
        return h;
    }

    /// <summary>Creates a vehicle and returns its handle, or 0. The heading is in degrees.</summary>
    public static int CreateVehicle(ulong model, float x, float y, float z, float heading, bool isNetwork = true, bool netMissionEntity = false)
    {
        Thread.Spawn(Op.SpawnVehicle, ResolveSpawn(model), x, y, z, heading, out int h);
        return h;
    }

    /// <summary>Creates an object and returns its handle, or 0.</summary>
    public static int CreateObject(ulong model, float x, float y, float z, bool isNetwork = true, bool netMissionEntity = false, bool doorFlag = false)
    {
        Thread.Spawn(Op.SpawnObject, ResolveSpawn(model), x, y, z, 0f, out int h);
        return h;
    }

    private static ulong ResolveSpawn(ulong model) => model >> 32 != 0 ? model : Thread.ResolveModel(model);

    public static int[] GetAllPeds() => Thread.WorldGetAll(0);
    public static int[] GetAllVehicles() => Thread.WorldGetAll(1);
    public static int[] GetAllObjects() => Thread.WorldGetAll(2);
    public static int[] GetAllPickups() => Thread.WorldGetAll(3);

    public static void Wait(int ms) => Thread.Wait(ms);
    public static bool IsKeyDown(Keys key) => Thread.KeyIsDown((uint)key);
    public static bool IsNativeAvailable(ulong engineHash) => Thread.NativeExists(engineHash);

    /// <summary>
    /// Calls a native by its 64-bit id with raw argument cells and returns its first result cell: for a native that has
    /// no name here yet. An int or a pointer is one cell, a float its bits, an entity two cells. Check
    /// <see cref="IsNativeAvailable"/> first: a native this game build does not have returns 0.
    /// </summary>
    public static ulong Invoke(ulong engineHash, params ulong[] cells)
    {
        var call = new NativeCall(engineHash);
        foreach (ulong cell in cells) call.Any((long)cell);
        return call.Invoke().ULong();
    }

    /// <summary>A short message in a corner of the screen.</summary>
    public static void Notify(string text, int ms = 0) => Thread.WithText(Op.Notify, text, ms, out _);
    /// <summary>The game's help box; returns an id for <see cref="ClearHelp"/>.</summary>
    public static ulong ShowHelp(string text, int ms = 5000) { Thread.WithText(Op.HelpShow, text, ms, out ulong id); return id; }
    public static void ClearHelp(ulong id) => Thread.HelpClear(id);
    public static void ShowSubtitle(string text, int ms = 5000) => Thread.WithText(Op.Subtitle, text, ms, out _);
    public static uint GetGameBuild() => Thread.GameBuild();
    /// <summary>Game-clock milliseconds, as GET_GAME_TIMER.</summary>
    public static long GetNowMs() => (long)Thread.NowMs();
}
