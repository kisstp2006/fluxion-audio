// SPDX-License-Identifier: MIT OR Apache-2.0
<*
 Fluxion Audio for C3: clips, voices and submixes on one mixer graph, through
 its C core (../fluxion_audio.h). Link the static library (`zig build native`
 -> zig-out/lib/fluxion_audio_static.lib or libfluxion_audio_static.a; on
 Windows with ole32) or the shared one.

 ```c3
 import fluxion::audio;

 audio::Device device = audio::create({ .backend = audio::WASAPI })!;
 defer device.destroy();
 audio::Clip clip = device.load(audio::clip_bytes(audio::VORBIS, ogg))!;
 audio::Voice voice = device.play(clip, { .volume = 0.8f, .pitch = 1, .speed = 1 })!;
 ```

 A clip, a voice and a submix are generational handles: one let go of finds
 nothing for ever, and a call on it is INVALID_HANDLE.
*>
module fluxion::audio;

// ------------------------------------------------------------------- C ABI

const uint ABI_VERSION = 1;

alias Clip = ulong;
alias Voice = ulong;
<* Zero is the master bus. *>
alias Submix = ulong;
const ulong NONE = 0;

constset Status : inline CInt
{
	OK = 0, UNSUPPORTED, NO_DEVICE, DEVICE_LOST, DECODE_FAILED, INVALID_HANDLE, FAILED, OUT_OF_MEMORY,
}

excuse UNSUPPORTED, NO_DEVICE, DEVICE_LOST, DECODE_FAILED, INVALID_HANDLE, FAILED, OUT_OF_MEMORY, ABI_MISMATCH;

fn void? check(Status status)
{
	switch (status)
	{
		case Status.OK: return;
		case Status.UNSUPPORTED: return UNSUPPORTED~;
		case Status.NO_DEVICE: return NO_DEVICE~;
		case Status.DEVICE_LOST: return DEVICE_LOST~;
		case Status.DECODE_FAILED: return DECODE_FAILED~;
		case Status.INVALID_HANDLE: return INVALID_HANDLE~;
		case Status.OUT_OF_MEMORY: return OUT_OF_MEMORY~;
		default: return FAILED~;
	}
}

const uint NONE_BACKEND = 0;
const uint MIXER = 1;
const uint WASAPI = 2;
const uint ALSA = 3;
const uint OPENSL = 4;
const uint WEB = 5;
const uint OTHER = 6;

const uint PCM_S16 = 0;
const uint PCM_F32 = 1;
const uint WAV = 2;
const uint VORBIS = 3;
const uint MP3 = 4;

const uint SINE = 0;
const uint SQUARE = 1;
const uint SAWTOOTH = 2;
const uint TRIANGLE = 3;

const uint WAV_U8 = 0;
const uint WAV_S16 = 1;
const uint WAV_S24 = 2;
const uint WAV_S32 = 3;
const uint WAV_F32 = 4;
const uint WAV_F64 = 5;

struct DeviceDesc { uint backend, sample_rate, channels; }
struct Info { uint backend; ZString device_name, name; }
struct ClipDesc
{
	uint format, channels, sample_rate;
	void* bytes;
	usz size;
	float* samples;
	usz count;
}
struct ClipInfo { uint channels, sample_rate; ulong frames; }
struct OscillatorDesc { uint type; float frequency, amplitude, length; uint sample_rate; }
struct PlayDesc
{
	float volume, pan, pitch, speed;
	double start;
	Submix output;
	bool loop, paused;
}
struct VoiceStatus { double position; uint ends; bool playing; }
struct Wave { float* samples; usz frames; uint channels, sample_rate; }

<* A device. Make one with `create`, end it with `destroy`. *>
typedef Device = void*;

extern fn uint abi_version() @cname("fx_audio_abi_version");
extern fn void fx_audio_device_desc_init(DeviceDesc* desc);
extern fn void fx_audio_clip_desc_init(ClipDesc* desc, uint format);
extern fn void fx_audio_oscillator_desc_init(OscillatorDesc* desc);
extern fn void fx_audio_play_desc_init(PlayDesc* desc);
extern fn ulong oscillator_frames(OscillatorDesc* desc) @cname("fx_audio_oscillator_frames");
extern fn usz fx_audio_available(uint* out, usz capacity);
extern fn Status fx_audio_device_create(DeviceDesc* desc, Device* out);
extern fn Status fx_audio_clip_load(Device d, ClipDesc* desc, Clip* out);
extern fn Status fx_audio_oscillator_load(Device d, OscillatorDesc* desc, Clip* out);
extern fn bool fx_audio_clip_get_info(Device d, Clip clip, ClipInfo* out);
extern fn Status fx_audio_play(Device d, Clip clip, PlayDesc* desc, Voice* out);
extern fn void fx_audio_voice_get_status(Device d, Voice voice, VoiceStatus* out);
extern fn Status fx_audio_submix_create(Device d, float volume, Submix output, Submix* out);
extern fn Status fx_audio_wav_read(void* bytes, usz size, Wave* out);
extern fn Status fx_audio_wav_write(void* samples, usz count, uint encoding, ushort channels, uint sample_rate, void** file, usz* size);
extern fn void free(void* memory) @cname("fx_audio_free");
extern fn void Wave.free(&self) @cname("fx_audio_wave_free");

// ------------------------------------------------------------------- Descriptions

<* The none backend, 44100 Hz, two channels. *>
fn DeviceDesc device_desc()
{
	DeviceDesc d;
	fx_audio_device_desc_init(&d);
	return d;
}

fn ClipDesc clip_desc(uint format)
{
	ClipDesc d;
	fx_audio_clip_desc_init(&d, format);
	return d;
}

<* An encoded clip - WAV, VORBIS or MP3 - of `bytes`. *>
fn ClipDesc clip_bytes(uint format, char[] bytes)
{
	ClipDesc d = clip_desc(format);
	d.bytes = bytes.ptr;
	d.size = bytes.len;
	return d;
}

<* Planar floats, one channel's in full then the next's. *>
fn ClipDesc clip_samples(float[] samples, uint channels, uint sample_rate)
{
	ClipDesc d = clip_desc(PCM_F32);
	d.samples = samples.ptr;
	d.count = samples.len;
	d.channels = channels;
	d.sample_rate = sample_rate;
	return d;
}

fn OscillatorDesc oscillator_desc()
{
	OscillatorDesc d;
	fx_audio_oscillator_desc_init(&d);
	return d;
}

<* Volume 1, centred, pitch and speed 1, from the start into the master. *>
fn PlayDesc play_desc()
{
	PlayDesc d;
	fx_audio_play_desc_init(&d);
	return d;
}

<* The backends this build brings. *>
fn uint[] available(uint[] buffer) => buffer[:fx_audio_available(buffer.ptr, buffer.len)];

// ------------------------------------------------------------------- Device

fn Device? create(DeviceDesc desc = device_desc())
{
	if (abi_version() != ABI_VERSION) return ABI_MISMATCH~;
	Device d;
	check(fx_audio_device_create(&desc, &d))!;
	return d;
}

extern fn void Device.destroy(self) @cname("fx_audio_device_destroy");
extern fn void Device.info(self, Info* out) @cname("fx_audio_device_info");
<* Planar, each within -1 and 1; left as it is where a sound device pulls. *>
extern fn void fx_audio_device_mix(Device d, uint channels, uint sample_rate, float* out, usz count);
fn void Device.mix(self, uint channels, uint sample_rate, float[] out) => fx_audio_device_mix(self, channels, sample_rate, out.ptr, out.len);

fn Clip? Device.load(self, ClipDesc desc)
{
	Clip c;
	check(fx_audio_clip_load(self, &desc, &c))!;
	return c;
}

fn Clip? Device.load_oscillator(self, OscillatorDesc desc)
{
	Clip c;
	check(fx_audio_oscillator_load(self, &desc, &c))!;
	return c;
}

fn ClipInfo? Device.clip_info(self, Clip clip)
{
	ClipInfo i;
	if (!fx_audio_clip_get_info(self, clip, &i)) return INVALID_HANDLE~;
	return i;
}

<* Every voice playing it is stopped first. *>
extern fn void Device.unload(self, Clip clip) @cname("fx_audio_clip_unload");

fn Voice? Device.play(self, Clip clip, PlayDesc desc = play_desc())
{
	Voice v;
	check(fx_audio_play(self, clip, &desc, &v))!;
	return v;
}

extern fn void Device.stop(self, Voice voice) @cname("fx_audio_stop");
extern fn Status fx_audio_voice_set_paused(Device d, Voice voice, bool paused);
extern fn Status fx_audio_voice_seek(Device d, Voice voice, double seconds);
extern fn Status fx_audio_voice_set_looping(Device d, Voice voice, bool looping);
extern fn Status fx_audio_voice_set_output(Device d, Voice voice, Submix output);
extern fn Status fx_audio_voice_set_speed(Device d, Voice voice, float speed);
extern fn Status fx_audio_voice_set_volume(Device d, Voice voice, float volume);
extern fn Status fx_audio_voice_set_pan(Device d, Voice voice, float pan);
extern fn Status fx_audio_voice_set_pitch(Device d, Voice voice, float pitch);
fn void? Device.set_paused(self, Voice voice, bool paused) => check(fx_audio_voice_set_paused(self, voice, paused));
fn void? Device.seek(self, Voice voice, double seconds) => check(fx_audio_voice_seek(self, voice, seconds));
fn void? Device.set_looping(self, Voice voice, bool looping) => check(fx_audio_voice_set_looping(self, voice, looping));
fn void? Device.set_output(self, Voice voice, Submix output) => check(fx_audio_voice_set_output(self, voice, output));
fn void? Device.set_speed(self, Voice voice, float speed) => check(fx_audio_voice_set_speed(self, voice, speed));
fn void? Device.set_volume(self, Voice voice, float volume) => check(fx_audio_voice_set_volume(self, voice, volume));
fn void? Device.set_pan(self, Voice voice, float pan) => check(fx_audio_voice_set_pan(self, voice, pan));
fn void? Device.set_pitch(self, Voice voice, float pitch) => check(fx_audio_voice_set_pitch(self, voice, pitch));

<* A stale handle is not playing. *>
fn VoiceStatus Device.status(self, Voice voice)
{
	VoiceStatus s;
	fx_audio_voice_get_status(self, voice, &s);
	return s;
}

fn Submix? Device.create_submix(self, float volume = 1, Submix output = NONE)
{
	Submix s;
	check(fx_audio_submix_create(self, volume, output, &s))!;
	return s;
}

extern fn void Device.destroy_submix(self, Submix submix) @cname("fx_audio_submix_destroy");
extern fn Status fx_audio_submix_set_volume(Device d, Submix submix, float volume);
extern fn Status fx_audio_submix_set_output(Device d, Submix submix, Submix output);
fn void? Device.set_submix_volume(self, Submix submix, float volume) => check(fx_audio_submix_set_volume(self, submix, volume));
fn void? Device.set_submix_output(self, Submix submix, Submix output) => check(fx_audio_submix_set_output(self, submix, output));

// ------------------------------------------------------------------- WAVE files

<* Free the answer with `Wave.free`. *>
fn Wave? read_wav(char[] file)
{
	Wave w;
	check(fx_audio_wav_read(file.ptr, file.len, &w))!;
	return w;
}

<* `count` interleaved samples of `encoding`'s type; free the answer with `audio::free`. *>
fn char[]? write_wav(void* samples, usz count, uint encoding, ushort channels, uint sample_rate)
{
	void* file;
	usz size;
	check(fx_audio_wav_write(samples, count, encoding, channels, sample_rate, &file, &size))!;
	return ((char*)file)[:size];
}
