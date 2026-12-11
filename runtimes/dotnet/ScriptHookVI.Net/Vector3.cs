using System;
using System.Globalization;

namespace ScriptHookVI.Net;

/// <summary>A world position or direction. GTA VI Vector3 natives return and take x, y, z floats.</summary>
public readonly struct Vector3 : IEquatable<Vector3>
{
    public readonly float X, Y, Z;

    public Vector3(float x, float y, float z) { X = x; Y = y; Z = z; }

    public static readonly Vector3 Zero = new(0, 0, 0);
    public static readonly Vector3 Up = new(0, 0, 1);

    public float Length() => MathF.Sqrt(X * X + Y * Y + Z * Z);
    public float DistanceTo(Vector3 other) => (this - other).Length();
    public Vector3 Normalized() { float l = Length(); return l > 0 ? this / l : Zero; }
    public static float Dot(Vector3 a, Vector3 b) => a.X * b.X + a.Y * b.Y + a.Z * b.Z;
    public static Vector3 Cross(Vector3 a, Vector3 b) => new(a.Y * b.Z - a.Z * b.Y, a.Z * b.X - a.X * b.Z, a.X * b.Y - a.Y * b.X);

    public static Vector3 operator +(Vector3 a, Vector3 b) => new(a.X + b.X, a.Y + b.Y, a.Z + b.Z);
    public static Vector3 operator -(Vector3 a, Vector3 b) => new(a.X - b.X, a.Y - b.Y, a.Z - b.Z);
    public static Vector3 operator -(Vector3 a) => new(-a.X, -a.Y, -a.Z);
    public static Vector3 operator *(Vector3 a, float s) => new(a.X * s, a.Y * s, a.Z * s);
    public static Vector3 operator *(float s, Vector3 a) => a * s;
    public static Vector3 operator /(Vector3 a, float s) => new(a.X / s, a.Y / s, a.Z / s);
    public static bool operator ==(Vector3 a, Vector3 b) => a.Equals(b);
    public static bool operator !=(Vector3 a, Vector3 b) => !a.Equals(b);

    public void Deconstruct(out float x, out float y, out float z) { x = X; y = Y; z = Z; }
    public bool Equals(Vector3 o) => X == o.X && Y == o.Y && Z == o.Z;
    public override bool Equals(object? obj) => obj is Vector3 v && Equals(v);
    public override int GetHashCode() => HashCode.Combine(X, Y, Z);
    public override string ToString() => string.Create(CultureInfo.InvariantCulture, $"({X}, {Y}, {Z})");
}
