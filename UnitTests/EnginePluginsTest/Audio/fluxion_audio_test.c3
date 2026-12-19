// SPDX-License-Identifier: MIT OR Apache-2.0
// The C3 module against the C core: the backends, a voice through the
// mixer, submixes, oscillators and WAVE files. Run with
// `zig build test-c3 -Dc3c=<path to c3c>`.
module fluxion::audio::tests;
import fluxion::audio;
import std::math;

fn void backends() @test
{
	uint[8] buffer;
	uint[] all = audio::available(&buffer);
	assert(all.len == 3 && all[0] == audio::NONE_BACKEND && all[1] == audio::MIXER);
	audio::DeviceDesc desc = audio::device_desc();
	desc.backend = audio::OTHER;
	assert(@catch(audio::create(desc)) == audio::UNSUPPORTED);
	assert(audio::abi_version() == audio::ABI_VERSION);
	audio::Device d = audio::create()!!;
	audio::Info info;
	d.info(&info);
	assert(info.backend == audio::NONE_BACKEND && info.name.str_view() == "none");
	d.destroy();
}

fn audio::Device mixer()
{
	audio::DeviceDesc desc = audio::device_desc();
	desc.backend = audio::MIXER;
	return audio::create(desc)!!;
}

fn void voices_and_submixes() @test
{
	audio::Device d = mixer();
	defer d.destroy();
	float[4] tone = { 0.5f, 0.5f, 0.5f, 0.5f };
	audio::Clip clip = d.load(audio::clip_samples(&tone, 1, 44100))!!;
	assert(d.clip_info(clip)!!.frames == 4);
	audio::Submix music = d.create_submix(0.5f)!!;
	audio::PlayDesc p = audio::play_desc();
	p.output = music;
	audio::Voice v = d.play(clip, p)!!;
	float[1] out;
	d.mix(1, 44100, &out);
	assert(math::abs(out[0] - 0.25f) < 1e-3);
	d.set_output(v, audio::NONE)!!;
	d.mix(1, 44100, &out);
	assert(math::abs(out[0] - 0.5f) < 1e-3);
	assert(d.status(v).playing);
	d.stop(v);
	assert(@catch(d.set_volume(v, 1)) == audio::INVALID_HANDLE);
	d.destroy_submix(music);
	assert(@catch(d.set_submix_volume(music, 1)) == audio::INVALID_HANDLE);
}

fn void oscillators() @test
{
	audio::Device d = mixer();
	defer d.destroy();
	audio::OscillatorDesc o = audio::oscillator_desc();
	o.length = 1.0f / 44100;
	assert(audio::oscillator_frames(&o) == 1);
	audio::Voice v = d.play(d.load_oscillator(o)!!)!!;
	float[1] out;
	d.mix(1, 44100, &out);
	assert(!d.status(v).playing && d.status(v).ends == 1);
}

fn void wav_files() @test
{
	short[4] samples = { 16384, -16384, 8192, 0 };
	char[] file = audio::write_wav(&samples, 4, audio::WAV_S16, 2, 22050)!!;
	defer audio::free(file.ptr);
	audio::Wave wave = audio::read_wav(file)!!;
	defer wave.free();
	assert(wave.channels == 2 && wave.frames == 2 && wave.sample_rate == 22050);
	assert(wave.samples[0] == 0.5f && wave.samples[1] == 0.25f && wave.samples[2] == -0.5f);
	assert(@catch(audio::read_wav("not a wave")) == audio::DECODE_FAILED);
	audio::Device d = audio::create()!!;
	defer d.destroy();
	assert(d.clip_info(d.load(audio::clip_bytes(audio::WAV, file))!!)!!.channels == 2);
}
