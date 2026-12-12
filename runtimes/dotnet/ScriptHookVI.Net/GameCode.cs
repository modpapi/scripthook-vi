using System;
using System.Runtime.InteropServices;
using System.Text;

namespace ScriptHookVI.Net;

/// <summary>What a game-code call returned when it did not work. The values are the SDK's SHVI_E_* codes.</summary>
public enum GameCodeStatus
{
    Ok = 0,
    InvalidArgument = -1,
    NotReady = -2,
    Blocked = -3,
    /// <summary>This host, platform or game build cannot do it (the simulator, PS5, a flag it does not know).</summary>
    Unsupported = -4,
    /// <summary>The game refused, the code could not be hooked, or the call faulted.</summary>
    Failed = -6,
}

/// <summary>Thrown when a game function could not be called or hooked.</summary>
public sealed class GameCodeException : Exception
{
    public GameCodeStatus Status { get; }
    public GameCodeException(string what, GameCodeStatus status) : base($"{what}: {status}") { Status = status; }
}

/// <summary>
/// The game's own code, for what has no native: find a function by its bytes, call it on the game's script thread, or
/// run your code in its place. All of it depends on one game build's code: check <see cref="Game.Build"/>, and find
/// code with a pattern (<see cref="Find(string)"/>) so the script still finds it after a patch. Call these from a script thread.
/// </summary>
public static unsafe class GameCode
{
    /// <summary>The most arguments <see cref="Call(nint, ulong[])"/> passes.</summary>
    public const int MaxArguments = 12;

    private static ScriptThread Thread => ScriptThread.Current ?? throw new InvalidOperationException("Game code can only be reached from a script thread.");

    /// <summary>The first byte of the game's executable as it is mapped, or 0 where the host has none (the simulator, PS5).</summary>
    public static nint ImageBase => Thread.GameImage().address;

    /// <summary>The size in bytes of the game's mapped executable, or 0.</summary>
    public static long ImageSize => Thread.GameImage().size;

    /// <summary>
    /// The address of a byte pattern in the game's code: hex bytes separated by spaces, <c>?</c> for a byte that may be
    /// anything (<c>"48 8D 0D ? ? ? ? E8"</c>). 0 unless exactly one place matches. A scan reads the whole code:
    /// do it once and keep the address.
    /// </summary>
    public static nint Find(string pattern) => Thread.GameFind(pattern).address;

    /// <summary>As <see cref="Find(string)"/>; <paramref name="matches"/> is how many places matched, counted up to 8 (0: not there, 2 or more: not unique).</summary>
    public static nint Find(string pattern, out int matches)
    {
        var (address, n) = Thread.GameFind(pattern);
        matches = n;
        return address;
    }

    /// <summary>
    /// The address a 4-byte relative operand points at: for <c>call rel32</c>, <c>jmp rel32</c> and <c>lea reg, [rip+rel32]</c>
    /// found with a pattern. <paramref name="operand"/> is the address of the operand; <paramref name="after"/> is how many
    /// instruction bytes follow it (0 for call, jmp and lea; 1 for <c>cmp [rip+x], imm8</c>).
    /// </summary>
    public static nint Relative(nint operand, int after = 0) => operand == 0 ? 0 : operand + 4 + after + *(int*)operand;

    /// <summary>
    /// Calls the game function at <paramref name="function"/> on the game's script thread with integer or pointer
    /// arguments and returns its integer result. No float arguments or results. Throws <see cref="GameCodeException"/>
    /// when the host cannot make the call or the call faulted.
    /// </summary>
    public static ulong Call(nint function, params ulong[] args) => CallWith(function, 0, args);

    /// <summary>As <see cref="Call"/>, inside the game's script heap: for functions that create script objects.</summary>
    public static ulong CallInScriptHeap(nint function, params ulong[] args) => CallWith(function, 1, args);

    private static ulong CallWith(nint function, uint flags, ReadOnlySpan<ulong> args)
    {
        if (function == 0) throw new ArgumentNullException(nameof(function));
        var (result, status) = Thread.GameCall(function, flags, args);
        if (status != 0) throw new GameCodeException($"call of 0x{function:X}", (GameCodeStatus)status);
        return result;
    }

    /// <summary>As <see cref="Call"/> without an exception: false, and the reason in <paramref name="status"/>, when it did not work.</summary>
    public static bool TryCall(nint function, out ulong result, out GameCodeStatus status, params ulong[] args)
    {
        var (r, st) = Thread.GameCall(function, 0, args);
        result = r;
        status = (GameCodeStatus)st;
        return st == 0;
    }

    /// <summary>
    /// Makes the game run <paramref name="detour"/> in place of the function at <paramref name="target"/> and returns a
    /// function to call for the game's own code. <paramref name="detour"/> is the address of a static method marked
    /// <c>[UnmanagedCallersOnly]</c> with the target's signature (<c>(nint)(delegate* unmanaged&lt;...&gt;)&amp;Method</c>).
    /// It runs on the game's own threads, at any time: keep it short, do not call natives or wait in it, and leave
    /// the work to the script. The hook is removed when the script ends or is reloaded.
    /// </summary>
    public static nint Hook(nint target, nint detour)
    {
        if (target == 0) throw new ArgumentNullException(nameof(target));
        if (detour == 0) throw new ArgumentNullException(nameof(detour));
        var (original, status) = Thread.GameHook(target, detour);
        if (status != 0) throw new GameCodeException($"hook of 0x{target:X}", (GameCodeStatus)status);
        return original;
    }

    /// <summary>Removes a hook this script made. False when it had none on <paramref name="target"/>.</summary>
    public static bool Unhook(nint target) => Thread.GameUnhook(target) == 0;
}

/// <summary>Reading and writing the game's memory at an address. A wrong address stops the script, or the game.</summary>
public static unsafe class Memory
{
    public static T Read<T>(nint address) where T : unmanaged => *(T*)address;
    public static void Write<T>(nint address, T value) where T : unmanaged => *(T*)address = value;
    public static nint ReadPointer(nint address) => *(nint*)address;
    public static byte[] ReadBytes(nint address, int count) => new ReadOnlySpan<byte>((void*)address, count).ToArray();

    /// <summary>The NUL-terminated UTF-8 text at <paramref name="address"/>, at most <paramref name="max"/> bytes.</summary>
    public static string ReadString(nint address, int max = 512)
    {
        if (address == 0) return "";
        byte* p = (byte*)address;
        int n = 0;
        while (n < max && p[n] != 0) n++;
        return Encoding.UTF8.GetString(p, n);
    }

    /// <summary>Unmanaged memory holding <paramref name="text"/> as NUL-terminated UTF-8, for a game function's argument. Free it with <see cref="Free"/>.</summary>
    public static nint AllocString(string text) => Marshal.StringToCoTaskMemUTF8(text);

    /// <summary><paramref name="size"/> zeroed bytes the game may keep a pointer to. Free it with <see cref="Free"/>.</summary>
    public static nint Alloc(int size)
    {
        nint p = Marshal.AllocCoTaskMem(size);
        new Span<byte>((void*)p, size).Clear();
        return p;
    }

    public static void Free(nint memory) => Marshal.FreeCoTaskMem(memory);
}
