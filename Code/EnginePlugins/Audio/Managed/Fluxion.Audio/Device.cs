// SPDX-License-Identifier: MIT OR Apache-2.0
using System.Runtime.InteropServices;

namespace Fluxion.Audio;

/// <summary>A device: one backend, the clips loaded on it, the voices playing and the submixes they feed.
/// Used from the thread that made it; the sound is mixed on the backend's own thread, or by
/// <see cref="Mix"/> on the mixer backend. Every handle is checked: one let go of throws
/// <see cref="AudioStatus.InvalidHandle"/>.</summary>
public sealed unsafe class Device : IDisposable
{
    private void* _core;

    /// <summary>The version of the C ABI the library speaks.</summary>
    public static uint AbiVersion => Native.AbiVersionOf();

    /// <summary>The backends this build brings; <see cref="Backend.None"/> is always among them.</summary>
    public static Backend[] Available
    {
        get
        {
            var all = new Backend[8];
            fixed (Backend* p = all) return all[..(int)Native.Available(p, (nuint)all.Length)];
        }
    }

    public Device(DeviceDesc desc)
    {
        if (Native.AbiVersionOf() != Native.AbiVersion) throw new InvalidOperationException("fluxion_audio ABI mismatch");
        void* core;
        AudioException.Check(Native.DeviceCreate(&desc, &core));
        _core = core;
    }

    public Device(Backend backend = Backend.None) : this(DeviceDesc.Of(backend)) { }

    internal void* Core => _core != null ? _core : throw new ObjectDisposedException(nameof(Device));

    /// <summary>Every voice stopped, every submix and clip let go of, then the backend.</summary>
    public void Dispose()
    {
        if (_core == null) return;
        Native.DeviceDestroy(_core);
        _core = null;
    }

    public DeviceInfo Info
    {
        get
        {
            NativeInfo info;
            Native.DeviceInfo(Core, &info);
            return new(info.Backend, Marshal.PtrToStringUTF8((nint)info.DeviceName) ?? "", Marshal.PtrToStringUTF8((nint)info.Name) ?? "");
        }
    }

    /// <summary>Mixes <c>output.Length / channels</c> frames into <paramref name="output"/>, one channel's in full
    /// then the next's, each within -1 and 1. Left as it is where a sound device pulls.</summary>
    public void Mix(uint channels, uint sampleRate, Span<float> output)
    {
        fixed (float* p = output) Native.DeviceMix(Core, channels, sampleRate, p, (nuint)output.Length);
    }

    private Clip Load(ClipDesc desc)
    {
        ulong clip;
        AudioException.Check(Native.ClipLoad(Core, &desc, &clip));
        return new(clip);
    }

    /// <summary>Planar floats, one channel's in full then the next's.</summary>
    public Clip LoadSamples(ReadOnlySpan<float> samples, uint channels, uint sampleRate)
    {
        fixed (float* p = samples)
            return Load(new() { Format = ClipFormat.PcmF32, Channels = channels, SampleRate = sampleRate, Samples = p, Count = (nuint)samples.Length });
    }

    /// <summary>Interleaved signed 16-bit samples.</summary>
    public Clip LoadPcm16(ReadOnlySpan<short> samples, uint channels, uint sampleRate)
    {
        fixed (short* p = samples)
            return Load(new() { Format = ClipFormat.PcmS16, Channels = channels, SampleRate = sampleRate, Bytes = p, Size = (nuint)samples.Length * 2 });
    }

    /// <summary>A file: <see cref="ClipFormat.Wav"/>, <see cref="ClipFormat.Vorbis"/> or <see cref="ClipFormat.Mp3"/>.
    /// The bytes are copied as needed; they may go once this returns.</summary>
    public Clip LoadFile(ClipFormat format, ReadOnlySpan<byte> bytes)
    {
        fixed (byte* p = bytes) return Load(new() { Format = format, Channels = 2, SampleRate = 44100, Bytes = p, Size = (nuint)bytes.Length });
    }

    public Clip LoadOscillator(OscillatorDesc desc)
    {
        ulong clip;
        AudioException.Check(Native.OscillatorLoad(Core, &desc, &clip));
        return new(clip);
    }

    /// <summary>What a clip is, or null for a handle that is not one.</summary>
    public ClipInfo? InfoOf(Clip clip)
    {
        ClipInfo info;
        return Native.ClipGetInfo(Core, clip.Handle, &info) ? info : null;
    }

    /// <summary>Every voice playing it is stopped first.</summary>
    public void Unload(Clip clip) => Native.ClipUnload(Core, clip.Handle);

    public Voice Play(Clip clip, PlayDesc? desc = null)
    {
        var d = desc ?? PlayDesc.Default;
        ulong voice;
        AudioException.Check(Native.Play(Core, clip.Handle, &d, &voice));
        return new(voice);
    }

    public void Stop(Voice voice) => Native.Stop(Core, voice.Handle);
    public void SetPaused(Voice voice, bool paused) => AudioException.Check(Native.VoiceSetPaused(Core, voice.Handle, paused));
    public void Seek(Voice voice, double seconds) => AudioException.Check(Native.VoiceSeek(Core, voice.Handle, seconds));
    public void SetLooping(Voice voice, bool looping) => AudioException.Check(Native.VoiceSetLooping(Core, voice.Handle, looping));
    public void SetOutput(Voice voice, Submix output) => AudioException.Check(Native.VoiceSetOutput(Core, voice.Handle, output.Handle));
    public void SetSpeed(Voice voice, float speed) => AudioException.Check(Native.VoiceSetSpeed(Core, voice.Handle, speed));
    public void SetVolume(Voice voice, float volume) => AudioException.Check(Native.VoiceSetVolume(Core, voice.Handle, volume));
    public void SetPan(Voice voice, float pan) => AudioException.Check(Native.VoiceSetPan(Core, voice.Handle, pan));
    public void SetPitch(Voice voice, float pitch) => AudioException.Check(Native.VoiceSetPitch(Core, voice.Handle, pitch));

    /// <summary>How the voice is doing, read without waiting on the mix; a stale handle is not playing.</summary>
    public VoiceStatus Status(Voice voice)
    {
        VoiceStatus status;
        Native.VoiceGetStatus(Core, voice.Handle, &status);
        return status;
    }

    public Submix CreateSubmix(float volume = 1, Submix output = default)
    {
        ulong submix;
        AudioException.Check(Native.SubmixCreate(Core, volume, output.Handle, &submix));
        return new(submix);
    }

    public void DestroySubmix(Submix submix) => Native.SubmixDestroy(Core, submix.Handle);
    public void SetVolume(Submix submix, float volume) => AudioException.Check(Native.SubmixSetVolume(Core, submix.Handle, volume));
    public void SetOutput(Submix submix, Submix output) => AudioException.Check(Native.SubmixSetOutput(Core, submix.Handle, output.Handle));
}

/// <summary>RIFF WAVE files.</summary>
public static unsafe class Wav
{
    public static Wave Read(ReadOnlySpan<byte> file)
    {
        NativeWave wave;
        fixed (byte* p = file) AudioException.Check(Native.WavRead(p, (nuint)file.Length, &wave));
        try
        {
            return new(new ReadOnlySpan<float>(wave.Samples, checked((int)(wave.Frames * wave.Channels))).ToArray(), (int)wave.Frames, wave.Channels, wave.SampleRate);
        }
        finally
        {
            Native.WaveFree(&wave);
        }
    }

    /// <summary>A file of interleaved <paramref name="samples"/>, of the type <paramref name="encoding"/> names:
    /// byte, short, int (within 24 bits for S24), int, float or double.</summary>
    public static byte[] Write<T>(ReadOnlySpan<T> samples, WavEncoding encoding, ushort channels, uint sampleRate) where T : unmanaged
    {
        if (sizeof(T) != encoding switch { WavEncoding.U8 => 1, WavEncoding.S16 => 2, WavEncoding.F64 => 8, _ => 4 })
            throw new ArgumentException($"{typeof(T).Name} is not a sample of {encoding}", nameof(samples));
        void* file;
        nuint size;
        fixed (T* p = samples) AudioException.Check(Native.WavWrite(p, (nuint)samples.Length, encoding, channels, sampleRate, &file, &size));
        try
        {
            return new ReadOnlySpan<byte>(file, (int)size).ToArray();
        }
        finally
        {
            Native.Free(file);
        }
    }
}
