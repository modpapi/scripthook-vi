namespace ScriptHookVI.Net;

/// <summary>Windows virtual-key codes, the values <see cref="Script.KeyDown"/> and <see cref="Script.KeyUp"/> report.</summary>
public enum Keys
{
    None = 0, LButton = 0x01, RButton = 0x02, Cancel = 0x03, MButton = 0x04,
    Back = 0x08, Tab = 0x09, Clear = 0x0C, Return = 0x0D, Enter = 0x0D, ShiftKey = 0x10, ControlKey = 0x11, Menu = 0x12,
    Pause = 0x13, CapsLock = 0x14, Escape = 0x1B, Space = 0x20, PageUp = 0x21, PageDown = 0x22, End = 0x23, Home = 0x24,
    Left = 0x25, Up = 0x26, Right = 0x27, Down = 0x28, PrintScreen = 0x2C, Insert = 0x2D, Delete = 0x2E,
    D0 = 0x30, D1, D2, D3, D4, D5, D6, D7, D8, D9,
    A = 0x41, B, C, D, E, F, G, H, I, J, K, L, M, N, O, P, Q, R, S, T, U, V, W, X, Y, Z,
    NumPad0 = 0x60, NumPad1, NumPad2, NumPad3, NumPad4, NumPad5, NumPad6, NumPad7, NumPad8, NumPad9,
    Multiply = 0x6A, Add = 0x6B, Subtract = 0x6D, Decimal = 0x6E, Divide = 0x6F,
    F1 = 0x70, F2, F3, F4, F5, F6, F7, F8, F9, F10, F11, F12,
    LShiftKey = 0xA0, RShiftKey = 0xA1, LControlKey = 0xA2, RControlKey = 0xA3, LMenu = 0xA4, RMenu = 0xA5,
    OemSemicolon = 0xBA, Oemplus = 0xBB, Oemcomma = 0xBC, OemMinus = 0xBD, OemPeriod = 0xBE, OemQuestion = 0xBF, Oemtilde = 0xC0,
    OemOpenBrackets = 0xDB, OemPipe = 0xDC, OemCloseBrackets = 0xDD, OemQuotes = 0xDE,
}
