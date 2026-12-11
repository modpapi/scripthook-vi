using System;
using System.Threading;

namespace ScriptHookVI.Net;

public delegate void KeyEventHandler(object? sender, KeyEventArgs e);

public sealed class KeyEventArgs : EventArgs
{
    public KeyEventArgs(Keys key) { KeyCode = key; }
    public Keys KeyCode { get; }
}

/// <summary>
/// Base class of a .NET mod, in the style of ScriptHookVDotNet: derive from it in a class library placed in
/// <c>shvi\scripts</c>, subscribe to <see cref="Tick"/> / <see cref="KeyDown"/> in the constructor, or override
/// <see cref="Run"/> for a script that waits with <see cref="Wait"/>. Each script has a thread of its own, but only
/// one thing runs at a time: a script never runs in parallel with the game or with another script.
/// </summary>
public abstract class Script
{
    private ScriptThread? _thread;

    /// <summary>Milliseconds between two <see cref="Tick"/> calls; 0 means every frame.</summary>
    public int Interval { get; set; }
    /// <summary>Name of the script file (its assembly), for log lines.</summary>
    public string Filename { get; internal set; } = "";

    public event EventHandler? Tick;
    public event KeyEventHandler? KeyDown;
    public event KeyEventHandler? KeyUp;
    /// <summary>Raised on the script thread when the script ends: reload, unload, or an unhandled error.</summary>
    public event EventHandler? Aborted;

    /// <summary>
    /// The script's main body, on its own thread. The default runs the SHVDN loop: key events, then <see cref="Tick"/>, then
    /// <see cref="Wait"/>(<see cref="Interval"/>), until the script is stopped.
    /// </summary>
    protected virtual void Run() => DefaultLoop();

    /// <summary>Pauses this script (not the game) for <paramref name="ms"/> milliseconds; 0 resumes next frame.</summary>
    public static void Wait(int ms)
    {
        var t = ScriptThread.Current ?? throw new InvalidOperationException("Wait can only be called from a script thread.");
        t.Wait(ms);
    }

    /// <summary>Writes a line to shvi.log.</summary>
    public static void Log(string message) => Host.Log(message);

    internal void RunInternal(ScriptThread thread)
    {
        _thread = thread;
        Run();
    }

    internal void RaiseAborted() => Aborted?.Invoke(this, EventArgs.Empty);

    private void DefaultLoop()
    {
        var t = _thread!;
        if (Tick is null && KeyDown is null && KeyUp is null) return;  // nothing to run: end
        long next = 0;
        while (!t.AbortRequested)
        {
            if (KeyDown is not null || KeyUp is not null)
            {
                foreach (var (vk, down) in t.PollKeys())
                {
                    var args = new KeyEventArgs((Keys)vk);
                    Guard(() => (down ? KeyDown : KeyUp)?.Invoke(this, args));
                }
            }
            long now = (long)t.NowMs();
            if (Tick is not null && now >= next)
            {
                next = now + Interval;
                Guard(() => Tick?.Invoke(this, EventArgs.Empty));
            }
            Wait(0);
        }
    }

    private void Guard(Action a)
    {
        try { a(); }
        catch (ScriptAbortedException) { throw; }
        catch (Exception e) { Host.Log($"{Filename}: {e.GetType().Name}: {e.Message}\n{e.StackTrace}"); }
    }
}
