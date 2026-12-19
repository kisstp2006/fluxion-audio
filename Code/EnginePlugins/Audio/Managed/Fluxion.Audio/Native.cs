// SPDX-License-Identifier: MIT OR Apache-2.0
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace Fluxion.Audio;

/// <summary>The C core's API, as Code/EnginePlugins/Audio/fluxion_audio.h declares it.</summary>
internal static unsafe partial class Native
{
    private const string Library = "fluxion_audio";
    internal const uint AbiVersion = 1;

    [LibraryImport(Library, EntryPoint = "fx_audio_abi_version")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial uint AbiVersionOf();

    [LibraryImport(Library, EntryPoint = "fx_audio_available")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial nuint Available(Backend* output, nuint capacity);

    [LibraryImport(Library, EntryPoint = "fx_audio_oscillator_frames")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial ulong OscillatorFrames(OscillatorDesc* desc);

    [LibraryImport(Library, EntryPoint = "fx_audio_device_create")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial AudioStatus DeviceCreate(DeviceDesc* desc, void** output);

    [LibraryImport(Library, EntryPoint = "fx_audio_device_destroy")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void DeviceDestroy(void* device);

    [LibraryImport(Library, EntryPoint = "fx_audio_device_info")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void DeviceInfo(void* device, NativeInfo* output);

    [LibraryImport(Library, EntryPoint = "fx_audio_device_mix")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void DeviceMix(void* device, uint channels, uint sampleRate, float* output, nuint count);

    [LibraryImport(Library, EntryPoint = "fx_audio_clip_load")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial AudioStatus ClipLoad(void* device, ClipDesc* desc, ulong* output);

    [LibraryImport(Library, EntryPoint = "fx_audio_oscillator_load")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial AudioStatus OscillatorLoad(void* device, OscillatorDesc* desc, ulong* output);

    [LibraryImport(Library, EntryPoint = "fx_audio_clip_get_info")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    [return: MarshalAs(UnmanagedType.U1)]
    internal static partial bool ClipGetInfo(void* device, ulong clip, ClipInfo* output);

    [LibraryImport(Library, EntryPoint = "fx_audio_clip_unload")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void ClipUnload(void* device, ulong clip);

    [LibraryImport(Library, EntryPoint = "fx_audio_play")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial AudioStatus Play(void* device, ulong clip, PlayDesc* desc, ulong* output);

    [LibraryImport(Library, EntryPoint = "fx_audio_stop")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void Stop(void* device, ulong voice);

    [LibraryImport(Library, EntryPoint = "fx_audio_voice_set_paused")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial AudioStatus VoiceSetPaused(void* device, ulong voice, [MarshalAs(UnmanagedType.U1)] bool paused);

    [LibraryImport(Library, EntryPoint = "fx_audio_voice_seek")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial AudioStatus VoiceSeek(void* device, ulong voice, double seconds);

    [LibraryImport(Library, EntryPoint = "fx_audio_voice_set_looping")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial AudioStatus VoiceSetLooping(void* device, ulong voice, [MarshalAs(UnmanagedType.U1)] bool looping);

    [LibraryImport(Library, EntryPoint = "fx_audio_voice_set_output")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial AudioStatus VoiceSetOutput(void* device, ulong voice, ulong output);

    [LibraryImport(Library, EntryPoint = "fx_audio_voice_set_speed")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial AudioStatus VoiceSetSpeed(void* device, ulong voice, float speed);

    [LibraryImport(Library, EntryPoint = "fx_audio_voice_set_volume")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial AudioStatus VoiceSetVolume(void* device, ulong voice, float volume);

    [LibraryImport(Library, EntryPoint = "fx_audio_voice_set_pan")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial AudioStatus VoiceSetPan(void* device, ulong voice, float pan);

    [LibraryImport(Library, EntryPoint = "fx_audio_voice_set_pitch")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial AudioStatus VoiceSetPitch(void* device, ulong voice, float pitch);

    [LibraryImport(Library, EntryPoint = "fx_audio_voice_get_status")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void VoiceGetStatus(void* device, ulong voice, VoiceStatus* output);

    [LibraryImport(Library, EntryPoint = "fx_audio_submix_create")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial AudioStatus SubmixCreate(void* device, float volume, ulong output, ulong* submix);

    [LibraryImport(Library, EntryPoint = "fx_audio_submix_destroy")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void SubmixDestroy(void* device, ulong submix);

    [LibraryImport(Library, EntryPoint = "fx_audio_submix_set_volume")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial AudioStatus SubmixSetVolume(void* device, ulong submix, float volume);

    [LibraryImport(Library, EntryPoint = "fx_audio_submix_set_output")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial AudioStatus SubmixSetOutput(void* device, ulong submix, ulong output);

    [LibraryImport(Library, EntryPoint = "fx_audio_wav_read")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial AudioStatus WavRead(void* bytes, nuint size, NativeWave* output);

    [LibraryImport(Library, EntryPoint = "fx_audio_wave_free")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void WaveFree(NativeWave* wave);

    [LibraryImport(Library, EntryPoint = "fx_audio_wav_write")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial AudioStatus WavWrite(void* samples, nuint count, WavEncoding encoding, ushort channels, uint sampleRate, void** file, nuint* size);

    [LibraryImport(Library, EntryPoint = "fx_audio_free")]
    [UnmanagedCallConv(CallConvs = [typeof(CallConvCdecl)])]
    internal static partial void Free(void* memory);
}
