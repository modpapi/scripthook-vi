using System;
using System.Collections.Generic;
using System.Runtime.InteropServices;
using System.Threading;

namespace ScriptHookVI.Net;

/// <summary>
/// One script's thread. GTA VI natives only work on the game's own thread, so a script thread never calls one: it posts a
/// request, the script's fiber on the game thread performs it and replies. Between two requests the game thread waits for
/// the script, the same one-at-a-time model ScriptHookVDotNet uses, so scripts never run in parallel with the game.
/// </summary>
internal sealed unsafe class ScriptThread
{
    [ThreadStatic] private static ScriptThread? _current;
    public static ScriptThread? Current => _current;

    public const int Yielded = 0, Finished = 1, Stuck = 2;
    private const int SliceTimeoutMs = 10_000;

    public readonly int Id;
    public readonly string Name;
    public Script? Script;
    private readonly Type _type;
    public readonly NetRequest* Request;
    public volatile bool AbortRequested;
    public volatile bool IsFinished;
    private readonly SemaphoreSlim _scriptWake = new(0), _hostWake = new(0);
    private readonly Thread _thread;
    private ulong _keyCursor;
    private bool _abandoned;

    public ScriptThread(int id, string name, Type scriptType)
    {
        Id = id;
        Name = name;
        _type = scriptType;
        Request = (NetRequest*)NativeMemory.AllocZeroed((nuint)sizeof(NetRequest));
        _thread = new Thread(Main) { IsBackground = true, Name = "shvi script " + name };
    }

    public void Start() => _thread.Start();

    private void Main()
    {
        _current = this;
        _scriptWake.Wait();  // the fiber's first Resume starts the script
        try
        {
            if (!AbortRequested)
            {
                Script = (Script)Activator.CreateInstance(_type)!;  // on the script thread: a constructor may call natives
                Script.Filename = Name;
                Script.RunInternal(this);
            }
        }
        catch (ScriptAbortedException) { }
        catch (Exception e)
        {
            HostLog($"{Name}: unhandled {e.GetType().Name}: {e.Message}\n{e.StackTrace}");
        }
        finally
        {
            try { Script?.RaiseAborted(); } catch { }
            IsFinished = true;
            _hostWake.Release();
        }
    }

    /// <summary>Game thread: lets the script run until its next request or its end.</summary>
    public int Resume()
    {
        if (_abandoned) return Finished;
        _scriptWake.Release();
        if (!_hostWake.Wait(SliceTimeoutMs))
        {
            _abandoned = true;
            AbortRequested = true;
            return Stuck;
        }
        return IsFinished ? Finished : Yielded;
    }

    /// <summary>Script thread: hands the request in <see cref="Request"/> to the game thread and waits for the reply.</summary>
    internal void Post()
    {
        if (AbortRequested) throw new ScriptAbortedException();
        _hostWake.Release();
        _scriptWake.Wait();
        if (AbortRequested) throw new ScriptAbortedException();
    }

    private ulong Simple(Op op, ulong a = 0, ulong b = 0, ulong c = 0)
    {
        Request->Op = (int)op;
        Request->N = 3;
        Request->Data[0] = a;
        Request->Data[1] = b;
        Request->Data[2] = c;
        Post();
        return Request->Ret[0];
    }

    public ulong ResolveModel(ulong v) => Simple(Op.ResolveModel, v);

    public void Wait(int ms) => Simple(Op.Wait, (ulong)Math.Max(0, ms));

    public ulong NowMs() => Simple(Op.NowMs);

    public bool NativeExists(ulong hash) => Simple(Op.NativeExists, hash) != 0;

    public (ulong key, uint joaat) NoteModel(string name)
    {
        IntPtr p = Marshal.StringToCoTaskMemUTF8(name);
        try
        {
            Request->Op = (int)Op.NoteModel;
            Request->N = 1;
            Request->Data[0] = (ulong)(nuint)p;
            Post();
            return (Request->Ret[0], (uint)Request->Ret[1]);
        }
        finally { Marshal.FreeCoTaskMem(p); }
    }

    public bool Spawn(Op op, ulong model, float x, float y, float z, float heading, out int handle)
    {
        Request->Op = (int)op;
        Request->N = 5;
        Request->Data[0] = model;
        Request->Data[1] = BitConverter.SingleToUInt32Bits(x);
        Request->Data[2] = BitConverter.SingleToUInt32Bits(y);
        Request->Data[3] = BitConverter.SingleToUInt32Bits(z);
        Request->Data[4] = BitConverter.SingleToUInt32Bits(heading);
        Post();
        handle = Request->Ret[2] != 0 ? Handles.Intern(Request->Ret[0], Request->Ret[1]) : 0;
        return Request->Ret[2] != 0;
    }

    public int[] WorldGetAll(uint kind)
    {
        const int cap = 2048;
        var refs = new ulong[cap * 2];
        fixed (ulong* p = refs)
        {
            Request->Op = (int)Op.WorldGetAll;
            Request->N = 3;
            Request->Data[0] = kind;
            Request->Data[1] = (ulong)(nuint)p;
            Request->Data[2] = cap;
            Post();
        }
        int n = (int)Math.Min((ulong)cap, Request->Ret[0]);
        var list = new List<int>(n);
        for (int i = 0; i < n; i++)
        {
            int h = Handles.Intern(refs[i * 2], refs[i * 2 + 1]);
            if (h != 0) list.Add(h);
        }
        return list.ToArray();
    }

    /// <summary>Key events since this script last asked.</summary>
    public (uint vk, bool down)[] PollKeys()
    {
        var buf = new uint[128];
        ulong cursor = _keyCursor;
        int n;
        fixed (uint* p = buf)
        {
            Request->Op = (int)Op.PollKeys;
            Request->N = 3;
            Request->Data[0] = (ulong)(nuint)p;
            Request->Data[1] = 64;
            Request->Data[2] = (ulong)(nuint)(&cursor);
            Post();
            n = (int)Request->Ret[0];
        }
        _keyCursor = cursor;
        var res = new (uint, bool)[n];
        for (int i = 0; i < n; i++) res[i] = (buf[i * 2], buf[i * 2 + 1] != 0);
        return res;
    }

    public bool KeyIsDown(uint vk) => Simple(Op.KeyIsDown, vk) != 0;

    public void WithText(Op op, string text, int ms, out ulong ret)
    {
        IntPtr p = Marshal.StringToCoTaskMemUTF8(text);
        try
        {
            Request->Op = (int)op;
            Request->N = 2;
            Request->Data[0] = (ulong)(nuint)p;
            Request->Data[1] = (ulong)(long)ms;
            Post();
            ret = Request->Ret[0];
        }
        finally { Marshal.FreeCoTaskMem(p); }
    }

    public uint GameBuild() => (uint)Simple(Op.GameInfo);

    public (nint address, long size) GameImage()
    {
        Simple(Op.GameImage);
        return ((nint)Request->Ret[0], (long)Request->Ret[1]);
    }

    public (nint address, int matches) GameFind(string pattern)
    {
        IntPtr p = Marshal.StringToCoTaskMemUTF8(pattern);
        try
        {
            Simple(Op.GameFind, (ulong)p);
            return ((nint)Request->Ret[0], (int)Request->Ret[1]);
        }
        finally { Marshal.FreeCoTaskMem(p); }
    }

    public (ulong result, int status) GameCall(nint function, uint flags, ReadOnlySpan<ulong> args)
    {
        if (args.Length > GameCode.MaxArguments) throw new ArgumentException($"At most {GameCode.MaxArguments} arguments.", nameof(args));
        Request->Op = (int)Op.GameCall;
        Request->N = 2 + args.Length;
        Request->Data[0] = (ulong)function;
        Request->Data[1] = flags;
        for (int i = 0; i < args.Length; i++) Request->Data[2 + i] = args[i];
        Post();
        return (Request->Ret[0], (int)(long)Request->Ret[1]);
    }

    public (nint original, int status) GameHook(nint target, nint detour)
    {
        Simple(Op.GameHook, (ulong)target, (ulong)detour);
        return ((nint)Request->Ret[0], (int)(long)Request->Ret[1]);
    }

    public int GameUnhook(nint target)
    {
        Simple(Op.GameUnhook, (ulong)target);
        return (int)(long)Request->Ret[1];
    }

    public void HelpClear(ulong id) => Simple(Op.HelpClear, id);

    /// <summary>Writes a line to shvi.log. Callable from any thread (it goes straight to the host).</summary>
    internal static void HostLog(string text) => Host.Log(text);

    public void ReleaseNative() { NativeMemory.Free(Request); }
}
