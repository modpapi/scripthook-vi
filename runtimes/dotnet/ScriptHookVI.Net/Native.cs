using System;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using System.Text;

namespace ScriptHookVI.Net;

/// <summary>What a script thread asks the game thread to do. Must match src/script/net_ops.h.</summary>
internal enum Op : int
{
    Native = 1,       // data[0] = engine hash, data[1..n-1] = argument cells; ret = the result cells
    Wait = 2,         // data[0] = ms
    NativeExists = 3, // data[0] = hash; ret[0]
    NoteModel = 4,    // data[0] = utf-8 name; ret[0] = 64-bit key, ret[1] = joaat
    ResolveModel = 5, // data[0] = joaat or key; ret[0] = key
    SpawnPed = 6,     // data[0] = model key, data[1..3] = x y z (float bits), data[4] = heading (degrees); ret[0..1] = reference, ret[2] = 1 when made
    SpawnVehicle = 7,
    SpawnObject = 8,
    WorldGetAll = 9,  // data[0] = kind, data[1] = buffer of references, data[2] = capacity; ret[0] = count
    PollKeys = 10,    // data[0] = buffer of (vk, down) uint pairs, data[1] = capacity, data[2] = cursor (in/out ulong*); ret[0] = count
    KeyIsDown = 11,   // data[0] = vk; ret[0]
    Notify = 12,      // data[0] = utf-8 text, data[1] = ms
    HelpShow = 13,    // data[0] = utf-8 text, data[1] = ms; ret[0] = id
    HelpClear = 14,   // data[0] = id
    Subtitle = 15,    // data[0] = utf-8 text, data[1] = ms
    NowMs = 16,       // ret[0]
    GameInfo = 17,    // ret[0] = build
    Log = 18,         // data[0] = utf-8 text
    GameImage = 19,   // ret[0] = base, ret[1] = size
    GameFind = 20,    // data[0] = utf-8 pattern; ret[0] = address, ret[1] = matches
    GameCall = 21,    // data[0] = function, data[1] = flags, data[2..n-1] = arguments; ret[0] = result, ret[1] = status
    GameHook = 22,    // data[0] = target, data[1] = detour; ret[0] = original, ret[1] = status
    GameUnhook = 23,  // data[0] = target; ret[1] = status
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NetRequest
{
    public int Op;
    public int N;
    public fixed ulong Data[48];
    public fixed ulong Ret[16];
}

/// <summary>Thrown inside a script thread when its script is being stopped (reload, unload, online guard).</summary>
public sealed class ScriptAbortedException : Exception
{
    public ScriptAbortedException() : base("The script was stopped.") { }
}

/// <summary>The entity references behind the int handles scripts hold (GTA VI references are 16 bytes).</summary>
internal static class Handles
{
    private static readonly object Lock = new();
    private static readonly System.Collections.Generic.List<(ulong lo, ulong hi)> Refs = new();
    private static readonly System.Collections.Generic.Dictionary<(ulong, ulong), int> Index = new();

    public static int Intern(ulong lo, ulong hi)
    {
        if (lo == 0 && hi == 0) return 0;
        lock (Lock)
        {
            if (Index.TryGetValue((lo, hi), out int id)) return id;
            Refs.Add((lo, hi));
            id = Refs.Count;
            Index[(lo, hi)] = id;
            return id;
        }
    }

    public static (ulong lo, ulong hi) Lookup(int handle)
    {
        lock (Lock) return handle > 0 && handle <= Refs.Count ? Refs[handle - 1] : (0, 0);
    }
}

/// <summary>The result cells of a native call: valid until the calling script's next native call.</summary>
public readonly unsafe ref struct NativeResult
{
    private readonly ulong* _r;
    internal NativeResult(ulong* r) { _r = r; }
    public int Int() => (int)_r[0];
    public uint UInt() => (uint)_r[0];
    public long Long() => (long)_r[0];
    public ulong ULong() => _r[0];
    public float Float() => BitConverter.UInt32BitsToSingle((uint)_r[0]);
    public bool Bool() => (_r[0] & 0xFF) != 0;
    public int Entity() => Handles.Intern(_r[0], _r[1]);
    public Vector3 Vec() => new(BitConverter.UInt32BitsToSingle((uint)_r[0]), BitConverter.UInt32BitsToSingle((uint)(_r[0] >> 32)), BitConverter.UInt32BitsToSingle((uint)_r[1]));
    public ulong[] Cells(int n) { var a = new ulong[n]; for (int i = 0; i < n; i++) a[i] = _r[i]; return a; }
}

/// <summary>Builds one native call from a script thread. Use through the generated <see cref="API"/> methods.</summary>
public unsafe ref struct NativeCall
{
    private readonly NetRequest* _req;
    private int _n;
    private IntPtr _s0, _s1, _s2, _s3;  // utf-8 copies of string arguments, freed by Invoke

    internal NativeCall(ulong hash)
    {
        var t = ScriptThread.Current ?? throw new InvalidOperationException("Natives can only be called from a script thread.");
        _req = t.Request;
        _req->Op = (int)Op.Native;
        _req->Data[0] = hash;
        _n = 1;
        _s0 = _s1 = _s2 = _s3 = IntPtr.Zero;
    }

    [MethodImpl(MethodImplOptions.AggressiveInlining)] private void P(ulong v) { if (_n >= 48) throw new InvalidOperationException("Too many native arguments."); _req->Data[_n++] = v; }
    public void Int(int v) => P((ulong)(long)v);
    public void UInt(uint v) => P(v);
    public void Any(long v) => P((ulong)v);
    public void Float(float v) => P(BitConverter.SingleToUInt32Bits(v));
    public void Bool(bool v) => P(v ? 1UL : 0UL);
    public void Entity(int handle) { var (lo, hi) = Handles.Lookup(handle); P(lo); P(hi); }
    public void Vec(float x, float y, float z) { P((ulong)BitConverter.SingleToUInt32Bits(x) | ((ulong)BitConverter.SingleToUInt32Bits(y) << 32)); P(BitConverter.SingleToUInt32Bits(z)); }
    public void Ptr(void* p) => P((ulong)(nuint)p);
    /// <summary>A model: a 64-bit key stays, a 32-bit joaat (GetHashKey) becomes the key of the model name it was made from.</summary>
    public void Model(ulong v) => P(v >> 32 != 0 ? v : ScriptThread.Current!.ResolveModel(v));
    public void Str(string? s)
    {
        if (s is null) { P(0); return; }
        IntPtr p = Marshal.StringToCoTaskMemUTF8(s);
        if (_s0 == IntPtr.Zero) _s0 = p; else if (_s1 == IntPtr.Zero) _s1 = p; else if (_s2 == IntPtr.Zero) _s2 = p; else if (_s3 == IntPtr.Zero) _s3 = p; else { Marshal.FreeCoTaskMem(p); throw new InvalidOperationException("Too many string arguments."); }
        P((ulong)(nuint)p);
    }

    public NativeResult Invoke()
    {
        _req->N = _n;
        try { ScriptThread.Current!.Post(); }
        finally
        {
            if (_s0 != IntPtr.Zero) Marshal.FreeCoTaskMem(_s0);
            if (_s1 != IntPtr.Zero) Marshal.FreeCoTaskMem(_s1);
            if (_s2 != IntPtr.Zero) Marshal.FreeCoTaskMem(_s2);
            if (_s3 != IntPtr.Zero) Marshal.FreeCoTaskMem(_s3);
        }
        return new NativeResult(_req->Ret);
    }
}

