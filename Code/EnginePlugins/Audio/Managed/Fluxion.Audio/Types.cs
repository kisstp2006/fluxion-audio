// SPDX-License-Identifier: MIT OR Apache-2.0
using System.Runtime.InteropServices;

namespace Fluxion.Audio;

public enum AudioStatus
{
    Ok = 0,
    Unsupported = 1,
    NoDevice = 2,
    DeviceLost = 3,
    DecodeFailed = 4,
    InvalidHandle = 5,
    Failed = 6,
    OutOfMemory = 7,
}

/// <summary>A status of the core that is not <see cref="AudioStatus.Ok"/>.</summary>
public sealed class AudioException(AudioStatus status) : Exception(status switch
{
    AudioStatus.Unsupported => "not in this build, or a WAVE encoding not read here",
    AudioStatus.NoDevice => "the backend made no device",
    AudioStatus.DeviceLost => "the driver stopped answering",
    AudioStatus.DecodeFailed => "the bytes do not decode as the format asked for",
    AudioStatus.InvalidHandle => "a handle let go of, or never made here",
    AudioStatus.OutOfMemory => "out of memory",
    _ => $"fluxion_audio status {(int)status}",
})
{
    /// <summary>The core's status.</summary>
    public AudioStatus Status { get; } = status;

    internal static void Check(AudioStatus status)
    {
        if (status != AudioStatus.Ok) throw new AudioException(status);
    }
}

public enum Backend : uint
{
    /// <summary>Opens everywhere and plays nothing: for tests and servers.</summary>
    None = 0,
    /// <summary>The graph, mixing into what <see cref="Device.Mix"/> is handed.</summary>
    Mixer = 1,
    Wasapi = 2,
    Alsa = 3,
    OpenSl = 4,
    Web = 5,
    Other = 6,
}

public enum ClipFormat : uint
{
    PcmS16 = 0,
    PcmF32 = 1,
    Wav = 2,
    Vorbis = 3,
    Mp3 = 4,
}

public enum OscillatorType : uint
{
    Sine = 0,
    Square = 1,
    Sawtooth = 2,
    Triangle = 3,
}

public enum WavEncoding : uint
{
    U8 = 0,
    S16 = 1,
    /// <summary>Each an int within 24 bits.</summary>
    S24 = 2,
    S32 = 3,
    F32 = 4,
    F64 = 5,
}

/// <summary>A clip: zero is none.</summary>
public readonly record struct Clip(ulong Handle);

/// <summary>A voice playing a clip: zero is none.</summary>
public readonly record struct Voice(ulong Handle);

/// <summary>A bus voices and other submixes feed instead of the master: zero is the master.</summary>
public readonly record struct Submix(ulong Handle)
{
    public static Submix Master => default;
}

[StructLayout(LayoutKind.Sequential)]
public struct DeviceDesc
{
    public Backend Backend;
    public uint SampleRate, Channels;

    /// <summary>The none backend, 44100 Hz, two channels.</summary>
    public static DeviceDesc Default => new() { Backend = Backend.None, SampleRate = 44100, Channels = 2 };

    public static DeviceDesc Of(Backend backend) => Default with { Backend = backend };
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct ClipDesc
{
    public ClipFormat Format;
    public uint Channels, SampleRate;
    public void* Bytes;
    public nuint Size;
    public float* Samples;
    public nuint Count;
}

[StructLayout(LayoutKind.Sequential)]
public struct ClipInfo
{
    public uint Channels, SampleRate;
    /// <summary>0 for a clip with no end, and one the backend does not decode.</summary>
    public ulong Frames;

    public readonly double Seconds => SampleRate == 0 ? 0 : (double)Frames / SampleRate;
}

[StructLayout(LayoutKind.Sequential)]
public struct OscillatorDesc
{
    public OscillatorType Type;
    public float Frequency, Amplitude;
    /// <summary>Seconds before it ends on its own; 0 plays for ever.</summary>
    public float Length;
    public uint SampleRate;

    /// <summary>A sine of 440 Hz at half, for ever, at 44100 Hz.</summary>
    public static OscillatorDesc Default => new() { Type = OscillatorType.Sine, Frequency = 440, Amplitude = 0.5f, SampleRate = 44100 };

    /// <summary>Its length in frames, to the nearest; 0 for ever.</summary>
    public readonly unsafe ulong Frames
    {
        get
        {
            var self = this;
            return Native.OscillatorFrames(&self);
        }
    }
}

[StructLayout(LayoutKind.Sequential)]
public struct PlayDesc
{
    public float Volume;
    /// <summary>-1 left, 0 the middle, 1 right.</summary>
    public float Pan;
    /// <summary>1 unchanged, 2 an octave up keeping the time: a phase vocoder, not cheap.</summary>
    public float Pitch;
    /// <summary>1 as recorded, 2 twice as fast and an octave up: resampled, cheap.</summary>
    public float Speed;
    /// <summary>Seconds into the clip.</summary>
    public double Start;
    public Submix Output;
    [MarshalAs(UnmanagedType.U1)] public bool Loop;
    /// <summary>Made, and held until <see cref="Device.SetPaused"/> lets it go.</summary>
    [MarshalAs(UnmanagedType.U1)] public bool Paused;

    /// <summary>Volume 1, centred, pitch and speed 1, from the start into the master.</summary>
    public static PlayDesc Default => new() { Volume = 1, Pitch = 1, Speed = 1 };
}

[StructLayout(LayoutKind.Sequential)]
public struct VoiceStatus
{
    /// <summary>Seconds into its clip.</summary>
    public double Position;
    /// <summary>How many times it came to its end and stopped.</summary>
    public uint Ends;
    [MarshalAs(UnmanagedType.U1)] public bool Playing;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeInfo
{
    public Backend Backend;
    public byte* DeviceName, Name;
}

[StructLayout(LayoutKind.Sequential)]
internal unsafe struct NativeWave
{
    public float* Samples;
    public nuint Frames;
    public uint Channels, SampleRate;
}

/// <summary>Which backend a device is on, and what it calls its device.</summary>
public readonly record struct DeviceInfo(Backend Backend, string DeviceName, string Name);

/// <summary>A WAVE file read: <see cref="Frames"/> of channel 0, then of channel 1, and so on.</summary>
public sealed record Wave(float[] Samples, int Frames, uint Channels, uint SampleRate);
