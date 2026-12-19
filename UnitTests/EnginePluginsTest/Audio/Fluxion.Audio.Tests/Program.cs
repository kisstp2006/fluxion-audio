// SPDX-License-Identifier: MIT OR Apache-2.0
// The C# layer against the C core: layouts, the backends, voices, submixes,
// oscillators, WAVE files, and the Zig library's voices scene made again from
// C# to the bit. Run with `zig build test-managed`.
using System.Runtime.CompilerServices;
using Fluxion.Audio;

static class Program
{
    static int checks;

    static void Check(bool condition, string what)
    {
        checks++;
        if (!condition) throw new Exception("check failed: " + what);
    }

    static AudioStatus Fails(Action call)
    {
        try { call(); }
        catch (AudioException e) { return e.Status; }
        return AudioStatus.Ok;
    }

    static bool Near(double a, double b, double tolerance = 1e-3) => Math.Abs(a - b) <= tolerance;

    static void Layouts()
    {
        Check(Device.AbiVersion == 1, "the ABI");
        Check(Unsafe.SizeOf<DeviceDesc>() == 12 && Unsafe.SizeOf<ClipInfo>() == 16 && Unsafe.SizeOf<OscillatorDesc>() == 20, "description layouts");
        Check(Unsafe.SizeOf<PlayDesc>() == 40 && Unsafe.SizeOf<VoiceStatus>() == 16, "voice layouts");
    }

    static void Backends()
    {
        var all = Device.Available;
        Check(all.Length == 3 && all[0] == Backend.None && all[1] == Backend.Mixer, "what this build brings");
        Check(Fails(() => new Device(Backend.Other)) == AudioStatus.Unsupported, "no opener for another's backend");
        using var none = new Device();
        Check(none.Info == new DeviceInfo(Backend.None, "nothing at all", "none"), "the none backend");
        var voice = none.Play(none.LoadPcm16([], 2, 44100));
        Check(!none.Status(voice).Playing, "nothing plays on it");
        none.Stop(voice);
        Check(Fails(() => none.SetVolume(voice, 0.5f)) == AudioStatus.InvalidHandle, "a stopped voice is refused");
    }

    static void Mixing()
    {
        using var d = new Device(Backend.Mixer);
        Check(d.Info.DeviceName == "mixer graph, no sound device", "the mixer");
        var music = d.CreateSubmix(0.5f);
        var voice = d.Play(d.LoadPcm16([16384, 16384, 16384, 16384], 1, 44100), PlayDesc.Default with { Output = music });
        var one = new float[1];
        d.Mix(1, 44100, one);
        Check(Near(one[0], 0.25), "through a submix at half");
        d.SetOutput(voice, Submix.Master);
        d.Mix(1, 44100, one);
        Check(Near(one[0], 0.5), "into the master");
        d.SetPaused(voice, true);
        d.Mix(1, 44100, one);
        Check(one[0] == 0 && !d.Status(voice).Playing, "held");
        d.DestroySubmix(music);
        Check(Fails(() => d.SetVolume(music, 1)) == AudioStatus.InvalidHandle, "a submix let go of is refused");
        var tone = d.LoadOscillator(OscillatorDesc.Default with { Type = OscillatorType.Square, Frequency = 100, Length = 1f / 44100 });
        Check(d.InfoOf(tone)!.Value.Frames == 1, "a frame of oscillator");
        var beep = d.Play(tone);
        d.Mix(1, 44100, one);
        Check(Near(Math.Abs(one[0]), 0.5) && d.Status(beep).Ends == 1, "it plays out and ends");
        Check(Fails(() => d.LoadFile(ClipFormat.Mp3, "not an mp3 at all"u8)) == AudioStatus.DecodeFailed, "what is not an MP3");
    }

    static void WaveFiles()
    {
        var wave = Wav.Read(Wav.Write<short>([16384, -16384, 8192, 0], WavEncoding.S16, 2, 22050));
        Check(wave.Channels == 2 && wave.Frames == 2 && wave.SampleRate == 22050, "what a file says of itself");
        Check(wave.Samples.SequenceEqual(new[] { 0.5f, 0.25f, -0.5f, 0f }), "planar floats");
        Check(Fails(() => Wav.Read("OggS nothing like it"u8)) == AudioStatus.DecodeFailed, "what is no WAVE file");
        using var d = new Device();
        var clip = d.LoadFile(ClipFormat.Wav, Wav.Write<double>([0.5, -0.5], WavEncoding.F64, 1, 8000));
        Check(d.InfoOf(clip)!.Value.Frames == 2, "a WAVE clip on any backend");
    }

    // ---- The voices scene, against the Zig library's trace

    static ulong state = 0xF1A0A0D100000001;
    static uint Next()
    {
        state = unchecked(state * 6364136223846793005 + 1442695040888963407);
        return (uint)(state >> 32);
    }
    static float Unit() => (Next() >> 8) * (1.0f / 16777216.0f);

    static float[] Sound(int frames, uint channels, uint rate, float freq)
    {
        var s = new float[frames * channels];
        for (var c = 0; c < channels; c++)
            for (var f = 0; f < frames; f++)
            {
                var x = (float)f * freq * (float)(c + 1) / (float)rate;
                s[c * frames + f] = (x - MathF.Floor(x)) * 0.6f - 0.3f + (Unit() - 0.5f) * 0.2f;
            }
        return s;
    }

    static void TheVoicesToTheBit(string data)
    {
        var want = File.ReadAllBytes(Path.Combine(data, "zig_trace.bin"));
        // Past the trigonometry's table: its PRNG draws, and its words.
        for (var i = 0; i < 4 * 20000; i++) Next();
        var at = 1 + 3 * (2 + 20000);
        var words = new List<uint>();
        void Put(uint w) => words.Add(w);
        void Status(Device d, Voice v)
        {
            var s = d.Status(v);
            var bits = BitConverter.DoubleToUInt64Bits(s.Position);
            Put(2); Put(s.Playing ? 1u : 0u); Put((uint)bits); Put((uint)(bits >> 32)); Put(s.Ends);
        }

        using var d = new Device(Backend.Mixer);
        var clips = new[]
        {
            d.LoadSamples(Sound(96000, 2, 48000, 220), 2, 48000),
            d.LoadSamples(Sound(50000, 1, 44100, 330), 1, 44100),
            d.LoadPcm16(Enumerable.Range(0, 60000).Select(_ => (short)(ushort)Next()).ToArray(), 2, 22050),
        };
        foreach (var clip in clips)
        {
            var info = d.InfoOf(clip)!.Value;
            Put(3); Put(info.Channels); Put(info.SampleRate); Put((uint)info.Frames);
        }
        var v = new Voice[20];
        for (var i = 0; i < 20; i++)
        {
            var volume = 0.2f + Unit() * 0.6f;
            var pan = Unit() * 2 - 1;
            var speed = i % 4 == 0 ? 1 : 0.85f + Unit() * 0.3f;
            var start = (double)Unit() * d.InfoOf(clips[i % 3])!.Value.Seconds * 0.9;
            v[i] = d.Play(clips[i % 3], PlayDesc.Default with { Volume = volume, Pan = pan, Speed = speed, Loop = i % 5 != 0, Start = start, Paused = i == 7 });
        }
        for (var k = 0; k < 30; k++)
        {
            switch (k)
            {
                case 5: d.Stop(v[3]); d.SetPaused(v[7], false); break;
                case 8: d.Seek(v[1], 0.5); d.SetVolume(v[2], 0.1f); d.SetPan(v[4], -0.7f); break;
                case 12: d.SetSpeed(v[5], 1.5f); d.SetLooping(v[6], false); break;
                case 15: d.SetPaused(v[8], true); break;
                case 20: d.SetPaused(v[8], false); break;
            }
            var block = new float[(k % 7 == 3 ? 333 : 1024) * 2];
            d.Mix(2, 48000, block);
            Put(1); Put((uint)block.Length);
            foreach (var sample in block) Put(BitConverter.SingleToUInt32Bits(sample));
            foreach (var voice in v) Status(d, voice);
        }
        var first = -1;
        for (var i = 0; i < words.Count && first < 0; i++)
            if (BitConverter.ToUInt32(want, (at + i) * 4) != words[i]) first = i;
        Check(first < 0, $"the voices are the Zig library's to the bit (first difference at word {first})");
    }

    static int Main(string[] args)
    {
        Layouts();
        Backends();
        Mixing();
        WaveFiles();
        if (args.Length > 0) TheVoicesToTheBit(args[0]);
        Console.WriteLine($"Fluxion.Audio: all {checks} checks passed");
        return 0;
    }
}
