using System;

namespace ScriptHookVI.Net;

/// <summary>A game entity: a ped, a vehicle or an object. Wraps the int handle every native takes.</summary>
public class Entity : IEquatable<Entity>
{
    public int Handle { get; }
    public Entity(int handle) { Handle = handle; }

    public bool Exists => Handle != 0 && API.DoesEntityExist(Handle);
    public Vector3 Position { get => API.GetEntityCoords(Handle, true); set => API.SetEntityCoords(Handle, value.X, value.Y, value.Z, false, false, false, false, 0f); }
    /// <summary>Degrees (the game uses radians; the conversion is done here).</summary>
    public float Heading { get => API.GetEntityHeading(Handle) * 57.29578f; set => API.SetEntityHeading(Handle, value * 0.017453292f); }
    public int Health { get => API.GetEntityHealth(Handle); }
    public bool IsDead => API.IsEntityDead(Handle);
    public Vector3 ForwardVector => API.GetEntityForwardVector(Handle);
    public float Speed => API.GetEntitySpeed(Handle);
    public ulong Model => API.GetEntityModel(Handle);
    public bool IsInvincible { set => API.SetEntityInvincible(Handle, value); }

    public void Delete() { int h = Handle; API.DeleteEntity(ref h); }

    public bool Equals(Entity? o) => o is not null && o.Handle == Handle;
    public override bool Equals(object? obj) => Equals(obj as Entity);
    public override int GetHashCode() => Handle;
    public override string ToString() => $"{GetType().Name}({Handle})";
    public static implicit operator int(Entity e) => e.Handle;
}

public sealed class Ped : Entity
{
    public Ped(int handle) : base(handle) { }
    public bool IsInAnyVehicle => API.IsPedInAnyVehicle(Handle, false, false, false);
}

public sealed class Vehicle : Entity
{
    public Vehicle(int handle) : base(handle) { }
    public void Repair() => API.SetVehicleFixed(Handle);
}

public sealed class Prop : Entity
{
    public Prop(int handle) : base(handle) { }
}

/// <summary>Game-wide helpers.</summary>
public static class Game
{
    public static Ped PlayerPed => new(API.PlayerPedId());
    public static uint Build => API.GetGameBuild();
    public static long Time => API.GetNowMs();
    public static void Notify(string text, int ms = 0) => API.Notify(text, ms);
    public static void Wait(int ms) => Script.Wait(ms);
    public static bool IsKeyDown(Keys key) => API.IsKeyDown(key);
}

/// <summary>Creating and finding things in the world.</summary>
public static class World
{
    /// <summary>Creates a ped of <paramref name="modelName"/> (a model name such as "a_m_y_beach_01") and returns it, or null if the game refused.</summary>
    public static Ped? CreatePed(string modelName, Vector3 position, float heading = 0f)
    {
        ulong model = API.GetModelKey(modelName);
        API.RequestModel(model, false);
        for (int i = 0; i < 300 && !API.HasModelLoaded(model); i++) Script.Wait(0);
        int h = API.CreatePed(5, model, position.X, position.Y, position.Z, heading);
        return h != 0 ? new Ped(h) : null;
    }

    public static Vehicle? CreateVehicle(string modelName, Vector3 position, float heading = 0f)
    {
        ulong model = API.GetModelKey(modelName);
        API.RequestModel(model, false);
        for (int i = 0; i < 300 && !API.HasModelLoaded(model); i++) Script.Wait(0);
        int h = API.CreateVehicle(model, position.X, position.Y, position.Z, heading);
        return h != 0 ? new Vehicle(h) : null;
    }

    public static Ped[] GetAllPeds() => Array.ConvertAll(API.GetAllPeds(), h => new Ped(h));
    public static Vehicle[] GetAllVehicles() => Array.ConvertAll(API.GetAllVehicles(), h => new Vehicle(h));
    public static Prop[] GetAllProps() => Array.ConvertAll(API.GetAllObjects(), h => new Prop(h));
}
