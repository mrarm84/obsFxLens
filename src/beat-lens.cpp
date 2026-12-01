// Beat Lens — OBS video filter: photographic defocus with up to 4 focus lenses that pull focus to the beat.
#include <obs-module.h>
#include <graphics/vec2.h>
#include <graphics/vec4.h>
#include <media-io/audio-io.h>
#include <util/platform.h>

#include "beat-detector.hpp"

#include <algorithm>
#include <cmath>
#include <mutex>
#include <string>

OBS_DECLARE_MODULE()
MODULE_EXPORT const char *obs_module_description(void)
{
	return "Beat Lens: bokeh defocus with focus lenses that pull focus to the music";
}

#define LOG(level, fmt, ...) blog(level, "[beat-lens] " fmt, ##__VA_ARGS__)

namespace {

constexpr int NUM_LENSES = 4;

enum AudioMode { AUDIO_MIX = 0, AUDIO_SOURCE, AUDIO_BPM };
enum Reaction { REACT_STATIC = 0, REACT_PULSE, REACT_TOGGLE, REACT_LEVEL };
enum LensShape { SHAPE_CIRCLE = 0, SHAPE_ELLIPSE, SHAPE_BAND };
enum LensMode { MODE_FOCUS = 0, MODE_BLUR };

struct LensCfg {
	bool on = false;
	int shape = SHAPE_CIRCLE;
	float cx = 0.5f, cy = 0.5f, radius = 0.3f, aspect = 1.f, angle = 0.f, feather = 0.35f;
	int mode = MODE_FOCUS;
	float mag = 1.f, distort = 0.f, ca = 0.f, rim = 0.f;
	int react = REACT_PULSE, band = BAND_BASS, every = 1, offset = 0;
	float rest = 0.f, peak = 1.f;
	float attack = 0.04f, hold = 0.06f, release = 0.35f;
	float grow = 0.f;
	float drift = 0.f; // orbit radius on beat, frame heights
};

struct LensState {
	float p = 0.f;         // envelope 0..1
	double trig = -1e9;    // last trigger time
	bool toggle = false;
	uint32_t hits = 0;     // triggers taken (drives orbit)
};

struct BeatLens {
	obs_source_t *source = nullptr;
	gs_effect_t *effect = nullptr;
	gs_texrender_t *input_tr = nullptr, *half_tr = nullptr, *bokeh_tr = nullptr;

	// settings
	LensCfg lens[NUM_LENSES];
	float max_coc = 24.f, bg_defocus = 1.f;
	int bokeh_shape = 1, blades = 6, samples = 64;
	float blade_rot = 0.f, shape_amt = 0.5f, highlight = 0.6f, highlight_thr = 0.6f;
	bool show_overlay = false;

	int audio_mode = AUDIO_MIX;
	int mix_track = 0;
	std::string audio_source;
	float fixed_bpm = 120.f;

	// audio
	BeatDetector det;
	std::mutex audio_mtx;
	bool mix_connected = false;
	size_t mix_idx_connected = 0;
	obs_weak_source_t *cap_weak = nullptr;
	std::string cap_name;
	float reattach_timer = 0.f;

	// beat state (video thread)
	uint32_t seen[BAND_COUNT] = {};
	uint32_t beat_index[BAND_COUNT] = {};
	float flash[BAND_COUNT] = {};
	double bpm_t0 = 0;
	uint32_t bpm_seen = 0;
	double now = 0;
	LensState st[NUM_LENSES];
	float level_view[BAND_COUNT] = {};
	float log_timer = 0.f;
};

std::string key(int i, const char *name)
{
	return "l" + std::to_string(i) + "_" + name;
}

// ---------------------------------------------------------------- audio
void on_mix_audio(void *param, size_t, struct audio_data *data)
{
	BeatLens *f = (BeatLens *)param;
	const float *pl[1] = {(const float *)data->data[0]};
	f->det.process(pl, 1, data->frames);
}

void on_source_audio(void *param, obs_source_t *, const struct audio_data *data, bool)
{
	BeatLens *f = (BeatLens *)param;
	const float *pl[MAX_AV_PLANES] = {};
	int ch = (int)audio_output_get_channels(obs_get_audio());
	ch = std::clamp(ch, 1, (int)MAX_AV_PLANES);
	for (int c = 0; c < ch; c++)
		pl[c] = (const float *)data->data[c];
	f->det.process(pl, ch, data->frames);
}

void detach_audio(BeatLens *f)
{
	std::lock_guard<std::mutex> lk(f->audio_mtx);
	if (f->mix_connected) {
		audio_output_disconnect(obs_get_audio(), f->mix_idx_connected, on_mix_audio, f);
		f->mix_connected = false;
	}
	if (f->cap_weak) {
		obs_source_t *s = obs_weak_source_get_source(f->cap_weak);
		if (s) {
			obs_source_remove_audio_capture_callback(s, on_source_audio, f);
			obs_source_release(s);
		}
		obs_weak_source_release(f->cap_weak);
		f->cap_weak = nullptr;
	}
	f->cap_name.clear();
}

void attach_audio(BeatLens *f)
{
	audio_t *audio = obs_get_audio();
	if (!audio)
		return;
	if (f->audio_mode == AUDIO_MIX) {
		std::lock_guard<std::mutex> lk(f->audio_mtx);
		if (f->mix_connected && f->mix_idx_connected == (size_t)f->mix_track)
			return;
		if (f->mix_connected)
			audio_output_disconnect(audio, f->mix_idx_connected, on_mix_audio, f);
		audio_convert_info conv = {};
		conv.samples_per_sec = audio_output_get_sample_rate(audio);
		conv.format = AUDIO_FORMAT_FLOAT_PLANAR;
		conv.speakers = SPEAKERS_MONO;
		f->det.set_sample_rate(conv.samples_per_sec);
		f->mix_connected = audio_output_connect(audio, (size_t)f->mix_track, &conv, on_mix_audio, f);
		f->mix_idx_connected = (size_t)f->mix_track;
		if (!f->mix_connected)
			LOG(LOG_WARNING, "could not connect to audio track %d", f->mix_track + 1);
	} else if (f->audio_mode == AUDIO_SOURCE) {
		if (!f->cap_name.empty() && f->cap_name == f->audio_source && f->cap_weak) {
			obs_source_t *s = obs_weak_source_get_source(f->cap_weak);
			if (s) {
				obs_source_release(s);
				return; // still attached
			}
		}
		detach_audio(f);
		if (f->audio_source.empty())
			return;
		obs_source_t *s = obs_get_source_by_name(f->audio_source.c_str());
		if (!s)
			return;
		f->det.set_sample_rate(audio_output_get_sample_rate(audio));
		std::lock_guard<std::mutex> lk(f->audio_mtx);
		obs_source_add_audio_capture_callback(s, on_source_audio, f);
		f->cap_weak = obs_source_get_weak_source(s);
		f->cap_name = f->audio_source;
		obs_source_release(s);
	}
}

// ---------------------------------------------------------------- settings
const char *beat_lens_name(void *)
{
	return "Beat Lens";
}

struct LensDefaults {
	float cx, cy, r, mag, dist, ca, rim;
	int shape, react, band, every, offset;
};
const LensDefaults LENS_DEF[NUM_LENSES] = {
	{0.50f, 0.50f, 0.30f, 1.00f, 0.00f, 0.0f, 0.0f, SHAPE_CIRCLE, REACT_PULSE, BAND_BASS, 1, 0},
	{0.28f, 0.38f, 0.16f, 1.60f, 0.00f, 0.4f, 0.5f, SHAPE_CIRCLE, REACT_PULSE, BAND_BASS, 2, 0},
	{0.72f, 0.38f, 0.16f, 1.20f, 0.60f, 0.6f, 0.3f, SHAPE_CIRCLE, REACT_PULSE, BAND_BASS, 2, 1},
	{0.50f, 0.72f, 0.10f, 1.00f, 0.00f, 0.0f, 0.0f, SHAPE_BAND, REACT_LEVEL, BAND_HIGH, 1, 0},
};

void beat_lens_defaults(obs_data_t *s)
{
	obs_data_set_default_int(s, "audio_mode", AUDIO_MIX);
	obs_data_set_default_int(s, "mix_track", 1);
	obs_data_set_default_double(s, "fixed_bpm", 120.0);
	obs_data_set_default_double(s, "sensitivity", 50.0);
	obs_data_set_default_int(s, "min_interval", 180);
	obs_data_set_default_double(s, "gate_db", -50.0);

	obs_data_set_default_double(s, "max_coc", 24.0);
	obs_data_set_default_double(s, "bg_defocus", 100.0);
	obs_data_set_default_int(s, "bokeh_shape", 1);
	obs_data_set_default_int(s, "blades", 6);
	obs_data_set_default_double(s, "blade_rot", 15.0);
	obs_data_set_default_double(s, "shape_amt", 50.0);
	obs_data_set_default_double(s, "highlight", 60.0);
	obs_data_set_default_double(s, "highlight_thr", 60.0);
	obs_data_set_default_int(s, "samples", 64);
	obs_data_set_default_bool(s, "show_overlay", false);

	for (int i = 0; i < NUM_LENSES; i++) {
		const LensDefaults &d = LENS_DEF[i];
		obs_data_set_default_bool(s, key(i, "on").c_str(), i == 0);
		obs_data_set_default_int(s, key(i, "shape").c_str(), d.shape);
		obs_data_set_default_double(s, key(i, "cx").c_str(), d.cx * 100.0);
		obs_data_set_default_double(s, key(i, "cy").c_str(), d.cy * 100.0);
		obs_data_set_default_double(s, key(i, "radius").c_str(), d.r * 100.0);
		obs_data_set_default_double(s, key(i, "aspect").c_str(), 1.5);
		obs_data_set_default_double(s, key(i, "angle").c_str(), 0.0);
		obs_data_set_default_double(s, key(i, "feather").c_str(), 35.0);
		obs_data_set_default_int(s, key(i, "mode").c_str(), MODE_FOCUS);
		obs_data_set_default_double(s, key(i, "mag").c_str(), d.mag);
		obs_data_set_default_double(s, key(i, "distort").c_str(), d.dist);
		obs_data_set_default_double(s, key(i, "ca").c_str(), d.ca);
		obs_data_set_default_double(s, key(i, "rim").c_str(), d.rim);
		obs_data_set_default_int(s, key(i, "react").c_str(), d.react);
		obs_data_set_default_int(s, key(i, "band").c_str(), d.band);
		obs_data_set_default_int(s, key(i, "every").c_str(), d.every);
		obs_data_set_default_int(s, key(i, "offset").c_str(), d.offset);
		obs_data_set_default_double(s, key(i, "rest").c_str(), 0.0);
		obs_data_set_default_double(s, key(i, "peak").c_str(), 100.0);
		obs_data_set_default_int(s, key(i, "attack").c_str(), 40);
		obs_data_set_default_int(s, key(i, "hold").c_str(), 60);
		obs_data_set_default_int(s, key(i, "release").c_str(), 350);
		obs_data_set_default_double(s, key(i, "grow").c_str(), 0.0);
		obs_data_set_default_double(s, key(i, "drift").c_str(), 0.0);
	}
}

void beat_lens_update(void *data, obs_data_t *s)
{
	BeatLens *f = (BeatLens *)data;
	f->audio_mode = (int)obs_data_get_int(s, "audio_mode");
	f->mix_track = std::clamp((int)obs_data_get_int(s, "mix_track") - 1, 0, MAX_AUDIO_MIXES - 1);
	f->audio_source = obs_data_get_string(s, "audio_source");
	f->fixed_bpm = std::max(20.f, (float)obs_data_get_double(s, "fixed_bpm"));
	f->det.sensitivity = (float)obs_data_get_double(s, "sensitivity") / 100.f;
	f->det.min_interval = (float)obs_data_get_int(s, "min_interval") / 1000.f;
	f->det.gate_db = (float)obs_data_get_double(s, "gate_db");

	f->max_coc = (float)obs_data_get_double(s, "max_coc");
	f->bg_defocus = (float)obs_data_get_double(s, "bg_defocus") / 100.f;
	f->bokeh_shape = (int)obs_data_get_int(s, "bokeh_shape");
	f->blades = (int)obs_data_get_int(s, "blades");
	f->blade_rot = (float)obs_data_get_double(s, "blade_rot") * 3.14159265f / 180.f;
	f->shape_amt = (float)obs_data_get_double(s, "shape_amt") / 100.f;
	f->highlight = (float)obs_data_get_double(s, "highlight") / 100.f;
	f->highlight_thr = (float)obs_data_get_double(s, "highlight_thr") / 100.f;
	f->samples = (int)obs_data_get_int(s, "samples");
	f->show_overlay = obs_data_get_bool(s, "show_overlay");

	for (int i = 0; i < NUM_LENSES; i++) {
		LensCfg &l = f->lens[i];
		l.on = obs_data_get_bool(s, key(i, "on").c_str());
		l.shape = (int)obs_data_get_int(s, key(i, "shape").c_str());
		l.cx = (float)obs_data_get_double(s, key(i, "cx").c_str()) / 100.f;
		l.cy = (float)obs_data_get_double(s, key(i, "cy").c_str()) / 100.f;
		l.radius = (float)obs_data_get_double(s, key(i, "radius").c_str()) / 100.f;
		l.aspect = (float)obs_data_get_double(s, key(i, "aspect").c_str());
		l.angle = (float)obs_data_get_double(s, key(i, "angle").c_str()) * 3.14159265f / 180.f;
		l.feather = (float)obs_data_get_double(s, key(i, "feather").c_str()) / 100.f;
		l.mode = (int)obs_data_get_int(s, key(i, "mode").c_str());
		l.mag = (float)obs_data_get_double(s, key(i, "mag").c_str());
		l.distort = (float)obs_data_get_double(s, key(i, "distort").c_str());
		l.ca = (float)obs_data_get_double(s, key(i, "ca").c_str());
		l.rim = (float)obs_data_get_double(s, key(i, "rim").c_str());
		l.react = (int)obs_data_get_int(s, key(i, "react").c_str());
		l.band = std::clamp((int)obs_data_get_int(s, key(i, "band").c_str()), 0, BAND_COUNT - 1);
		l.every = std::max(1, (int)obs_data_get_int(s, key(i, "every").c_str()));
		l.offset = (int)obs_data_get_int(s, key(i, "offset").c_str());
		l.rest = (float)obs_data_get_double(s, key(i, "rest").c_str()) / 100.f;
		l.peak = (float)obs_data_get_double(s, key(i, "peak").c_str()) / 100.f;
		l.attack = (float)obs_data_get_int(s, key(i, "attack").c_str()) / 1000.f;
		l.hold = (float)obs_data_get_int(s, key(i, "hold").c_str()) / 1000.f;
		l.release = (float)obs_data_get_int(s, key(i, "release").c_str()) / 1000.f;
		l.grow = (float)obs_data_get_double(s, key(i, "grow").c_str()) / 100.f;
		l.drift = (float)obs_data_get_double(s, key(i, "drift").c_str()) / 100.f;
	}

	if (f->audio_mode == AUDIO_BPM)
		detach_audio(f);
	else {
		if (f->audio_mode == AUDIO_MIX && f->cap_weak)
			detach_audio(f);
		if (f->audio_mode == AUDIO_SOURCE && f->mix_connected)
			detach_audio(f);
		attach_audio(f);
	}
}

bool add_audio_source(void *param, obs_source_t *src)
{
	obs_property_t *list = (obs_property_t *)param;
	if (obs_source_get_output_flags(src) & OBS_SOURCE_AUDIO) {
		const char *n = obs_source_get_name(src);
		if (n && *n)
			obs_property_list_add_string(list, n, n);
	}
	return true;
}

bool audio_mode_changed(obs_properties_t *props, obs_property_t *, obs_data_t *s)
{
	int m = (int)obs_data_get_int(s, "audio_mode");
	obs_property_set_visible(obs_properties_get(props, "mix_track"), m == AUDIO_MIX);
	obs_property_set_visible(obs_properties_get(props, "audio_source"), m == AUDIO_SOURCE);
	obs_property_set_visible(obs_properties_get(props, "fixed_bpm"), m == AUDIO_BPM);
	return true;
}

bool bokeh_shape_changed(obs_properties_t *props, obs_property_t *, obs_data_t *s)
{
	int b = (int)obs_data_get_int(s, "bokeh_shape");
	obs_property_set_visible(obs_properties_get(props, "blades"), b == 1);
	obs_property_set_visible(obs_properties_get(props, "blade_rot"), b == 1);
	obs_property_set_visible(obs_properties_get(props, "shape_amt"), b == 2 || b == 3);
	return true;
}

bool lens_shape_changed(obs_properties_t *props, obs_property_t *p, obs_data_t *s)
{
	const char *name = obs_property_name(p); // l<i>_shape
	int i = name[1] - '0';
	int sh = (int)obs_data_get_int(s, name);
	obs_properties_t *g = obs_property_group_content(obs_properties_get(props, key(i, "on").c_str()));
	obs_property_set_visible(obs_properties_get(g, key(i, "aspect").c_str()), sh == SHAPE_ELLIPSE);
	obs_property_set_visible(obs_properties_get(g, key(i, "angle").c_str()), sh != SHAPE_CIRCLE);
	return true;
}

obs_properties_t *beat_lens_properties(void *)
{
	obs_properties_t *props = obs_properties_create();
	obs_property_t *p;

	// ---- beat source
	obs_properties_t *ga = obs_properties_create();
	p = obs_properties_add_list(ga, "audio_mode", "Beat from", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, "All playing audio (mix of an output track)", AUDIO_MIX);
	obs_property_list_add_int(p, "One audio source", AUDIO_SOURCE);
	obs_property_list_add_int(p, "Fixed BPM (no audio)", AUDIO_BPM);
	obs_property_set_modified_callback(p, audio_mode_changed);
	obs_properties_add_int(ga, "mix_track", "Audio track", 1, MAX_AUDIO_MIXES, 1);
	p = obs_properties_add_list(ga, "audio_source", "Audio source", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_STRING);
	obs_enum_sources(add_audio_source, p);
	obs_properties_add_float_slider(ga, "fixed_bpm", "BPM", 40.0, 220.0, 0.5);
	p = obs_properties_add_float_slider(ga, "sensitivity", "Sensitivity", 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, " %");
	p = obs_properties_add_int_slider(ga, "min_interval", "Min. time between beats", 60, 1000, 10);
	obs_property_int_set_suffix(p, " ms");
	p = obs_properties_add_float_slider(ga, "gate_db", "Silence gate", -80.0, -10.0, 1.0);
	obs_property_float_set_suffix(p, " dB");
	obs_properties_add_bool(ga, "show_overlay", "Show lens outlines + beat lights (for setup)");
	obs_properties_add_group(props, "grp_audio", "Beat", OBS_GROUP_NORMAL, ga);

	// ---- defocus / bokeh
	obs_properties_t *gb = obs_properties_create();
	p = obs_properties_add_float_slider(gb, "max_coc", "Max blur radius", 1.0, 80.0, 0.5);
	obs_property_float_set_suffix(p, " px");
	p = obs_properties_add_float_slider(gb, "bg_defocus", "Background defocus", 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, " %");
	p = obs_properties_add_list(gb, "bokeh_shape", "Bokeh", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, "Round (disc)", 0);
	obs_property_list_add_int(p, "Aperture blades", 1);
	obs_property_list_add_int(p, "Anamorphic oval", 2);
	obs_property_list_add_int(p, "Swirly vintage (cat-eye)", 3);
	obs_property_list_add_int(p, "Mirror lens (donut)", 4);
	obs_property_list_add_int(p, "Soft (gaussian)", 5);
	obs_property_set_modified_callback(p, bokeh_shape_changed);
	obs_properties_add_int_slider(gb, "blades", "Blades", 3, 12, 1);
	p = obs_properties_add_float_slider(gb, "blade_rot", "Blade rotation", 0.0, 90.0, 1.0);
	obs_property_float_set_suffix(p, "°");
	p = obs_properties_add_float_slider(gb, "shape_amt", "Squeeze / swirl", 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, " %");
	p = obs_properties_add_float_slider(gb, "highlight", "Bokeh highlights", 0.0, 100.0, 1.0);
	obs_property_float_set_suffix(p, " %");
	p = obs_properties_add_float_slider(gb, "highlight_thr", "Highlight threshold", 0.0, 95.0, 1.0);
	obs_property_float_set_suffix(p, " %");
	p = obs_properties_add_list(gb, "samples", "Quality", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
	obs_property_list_add_int(p, "Low (24)", 24);
	obs_property_list_add_int(p, "Medium (40)", 40);
	obs_property_list_add_int(p, "High (64)", 64);
	obs_property_list_add_int(p, "Ultra (128)", 128);
	obs_properties_add_group(props, "grp_bokeh", "Defocus / bokeh", OBS_GROUP_NORMAL, gb);

	// ---- lenses
	for (int i = 0; i < NUM_LENSES; i++) {
		obs_properties_t *g = obs_properties_create();
		auto K = [i](const char *n) { return key(i, n); };
		p = obs_properties_add_list(g, K("shape").c_str(), "Shape", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
		obs_property_list_add_int(p, "Circle", SHAPE_CIRCLE);
		obs_property_list_add_int(p, "Ellipse", SHAPE_ELLIPSE);
		obs_property_list_add_int(p, "Band (tilt-shift)", SHAPE_BAND);
		obs_property_set_modified_callback(p, lens_shape_changed);
		p = obs_properties_add_list(g, K("mode").c_str(), "Type", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
		obs_property_list_add_int(p, "Focus spot (sharp inside)", MODE_FOCUS);
		obs_property_list_add_int(p, "Blur spot (defocused inside)", MODE_BLUR);
		p = obs_properties_add_float_slider(g, K("cx").c_str(), "Center X", -20.0, 120.0, 0.1);
		obs_property_float_set_suffix(p, " %");
		p = obs_properties_add_float_slider(g, K("cy").c_str(), "Center Y", -20.0, 120.0, 0.1);
		obs_property_float_set_suffix(p, " %");
		p = obs_properties_add_float_slider(g, K("radius").c_str(), "Radius (of frame height)", 1.0, 120.0, 0.1);
		obs_property_float_set_suffix(p, " %");
		obs_properties_add_float_slider(g, K("aspect").c_str(), "Ellipse width/height", 0.2, 5.0, 0.01);
		p = obs_properties_add_float_slider(g, K("angle").c_str(), "Angle", -180.0, 180.0, 0.5);
		obs_property_float_set_suffix(p, "°");
		p = obs_properties_add_float_slider(g, K("feather").c_str(), "Edge softness", 0.0, 100.0, 1.0);
		obs_property_float_set_suffix(p, " %");
		obs_properties_add_float_slider(g, K("mag").c_str(), "Magnification", 0.5, 4.0, 0.01);
		obs_properties_add_float_slider(g, K("distort").c_str(), "Fisheye (- pincushion / + barrel)", -1.0, 2.0,
						0.01);
		obs_properties_add_float_slider(g, K("ca").c_str(), "Chromatic aberration", 0.0, 3.0, 0.01);
		obs_properties_add_float_slider(g, K("rim").c_str(), "Glass rim", 0.0, 1.0, 0.01);

		p = obs_properties_add_list(g, K("react").c_str(), "Beat reaction", OBS_COMBO_TYPE_LIST,
					    OBS_COMBO_FORMAT_INT);
		obs_property_list_add_int(p, "None (stay at rest focus)", REACT_STATIC);
		obs_property_list_add_int(p, "Pulse: rest → beat focus → rest", REACT_PULSE);
		obs_property_list_add_int(p, "Toggle: switch focus every beat", REACT_TOGGLE);
		obs_property_list_add_int(p, "Follow loudness of band", REACT_LEVEL);
		p = obs_properties_add_list(g, K("band").c_str(), "Listen to", OBS_COMBO_TYPE_LIST, OBS_COMBO_FORMAT_INT);
		obs_property_list_add_int(p, "Full range", BAND_FULL);
		obs_property_list_add_int(p, "Bass / kick (< 140 Hz)", BAND_BASS);
		obs_property_list_add_int(p, "Mids / snare (300 Hz - 2.5 kHz)", BAND_MID);
		obs_property_list_add_int(p, "Highs / hats (> 5 kHz)", BAND_HIGH);
		obs_properties_add_int_slider(g, K("every").c_str(), "React on every Nth beat", 1, 16, 1);
		obs_properties_add_int_slider(g, K("offset").c_str(), "Beat offset (take turns with other lenses)", 0,
					      15, 1);
		p = obs_properties_add_float_slider(g, K("rest").c_str(), "Focus at rest", 0.0, 100.0, 1.0);
		obs_property_float_set_suffix(p, " %");
		p = obs_properties_add_float_slider(g, K("peak").c_str(), "Focus on beat", 0.0, 100.0, 1.0);
		obs_property_float_set_suffix(p, " %");
		p = obs_properties_add_int_slider(g, K("attack").c_str(), "Focus-in time", 0, 2000, 5);
		obs_property_int_set_suffix(p, " ms");
		p = obs_properties_add_int_slider(g, K("hold").c_str(), "Hold", 0, 2000, 5);
		obs_property_int_set_suffix(p, " ms");
		p = obs_properties_add_int_slider(g, K("release").c_str(), "Fade-out time", 0, 4000, 5);
		obs_property_int_set_suffix(p, " ms");
		p = obs_properties_add_float_slider(g, K("grow").c_str(), "Radius pulse on beat", -50.0, 100.0, 1.0);
		obs_property_float_set_suffix(p, " %");
		p = obs_properties_add_float_slider(g, K("drift").c_str(), "Jump to new spot on beat (orbit)", 0.0, 50.0,
						    0.5);
		obs_property_float_set_suffix(p, " %");

		std::string title = "Lens " + std::to_string(i + 1);
		obs_properties_add_group(props, K("on").c_str(), title.c_str(), OBS_GROUP_CHECKABLE, g);
	}
	return props;
}

// ---------------------------------------------------------------- lifecycle
void *beat_lens_create(obs_data_t *settings, obs_source_t *source)
{
	BeatLens *f = new BeatLens();
	f->source = source;
	char *path = obs_module_file("effects/beat-lens.effect");
	obs_enter_graphics();
	if (path) {
		char *errors = nullptr;
		f->effect = gs_effect_create_from_file(path, &errors);
		if (!f->effect)
			LOG(LOG_ERROR, "effect load failed: %s", errors ? errors : "(no log)");
		bfree(errors);
	}
	f->input_tr = gs_texrender_create(GS_RGBA, GS_ZS_NONE);
	f->half_tr = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	f->bokeh_tr = gs_texrender_create(GS_RGBA16F, GS_ZS_NONE);
	obs_leave_graphics();
	bfree(path);
	beat_lens_update(f, settings);
	return f;
}

void beat_lens_destroy(void *data)
{
	BeatLens *f = (BeatLens *)data;
	detach_audio(f);
	obs_enter_graphics();
	gs_effect_destroy(f->effect);
	gs_texrender_destroy(f->input_tr);
	gs_texrender_destroy(f->half_tr);
	gs_texrender_destroy(f->bokeh_tr);
	obs_leave_graphics();
	delete f;
}

// ---------------------------------------------------------------- beat → lens envelopes
void trigger(BeatLens *f, int band, uint32_t idx)
{
	for (int i = 0; i < NUM_LENSES; i++) {
		LensCfg &l = f->lens[i];
		LensState &s = f->st[i];
		if (!l.on || l.band != band)
			continue;
		if ((int)(idx % (uint32_t)l.every) != l.offset % l.every)
			continue;
		s.trig = f->now;
		s.toggle = !s.toggle;
		s.hits++;
	}
}

void beat_lens_tick(void *data, float dt)
{
	BeatLens *f = (BeatLens *)data;
	f->now += dt;

	if (f->audio_mode != AUDIO_BPM) {
		f->reattach_timer -= dt;
		if (f->reattach_timer <= 0.f) {
			f->reattach_timer = 1.f;
			attach_audio(f); // source may appear later / be recreated
		}
	}

	// collect new beats
	if (f->audio_mode == AUDIO_BPM) {
		uint32_t n = (uint32_t)std::floor(f->now * f->fixed_bpm / 60.0);
		if (n != f->bpm_seen) {
			f->bpm_seen = n;
			for (int b = 0; b < BAND_COUNT; b++) {
				f->flash[b] = 1.f;
				trigger(f, b, f->beat_index[b]++);
			}
		}
		for (int b = 0; b < BAND_COUNT; b++) {
			// synthetic level: decaying saw per beat
			double ph = f->now * f->fixed_bpm / 60.0;
			f->level_view[b] = (float)std::exp(-4.0 * (ph - std::floor(ph)));
		}
	} else {
		for (int b = 0; b < BAND_COUNT; b++) {
			uint32_t c = f->det.beats[b].load();
			uint32_t d = c - f->seen[b];
			f->seen[b] = c;
			if (d > 4)
				d = 1; // after a stall don't fire a burst
			for (uint32_t k = 0; k < d; k++) {
				f->flash[b] = 1.f;
				trigger(f, b, f->beat_index[b]++);
			}
			f->level_view[b] = f->det.level[b].load();
		}
	}
	for (float &fl : f->flash)
		fl *= std::exp(-dt / 0.12f);

	// envelopes
	for (int i = 0; i < NUM_LENSES; i++) {
		LensCfg &l = f->lens[i];
		LensState &s = f->st[i];
		float target = 0.f;
		switch (l.react) {
		case REACT_STATIC:
			target = 0.f;
			break;
		case REACT_PULSE:
			target = (f->now - s.trig) < (double)(l.attack + l.hold) ? 1.f : 0.f;
			break;
		case REACT_TOGGLE:
			target = s.toggle ? 1.f : 0.f;
			break;
		case REACT_LEVEL:
			target = f->level_view[l.band];
			break;
		}
		float tau = target > s.p ? std::max(l.attack, 0.001f) / 3.f : std::max(l.release, 0.001f) / 3.f;
		s.p += (target - s.p) * (1.f - std::exp(-dt / tau));
		s.p = std::clamp(s.p, 0.f, 1.f);
	}

	f->log_timer += dt;
	if (f->log_timer > 10.f) {
		f->log_timer = 0.f;
		if (f->audio_mode != AUDIO_BPM)
			LOG(LOG_INFO, "beats full/bass/mid/high = %u/%u/%u/%u, bass tempo ~%.0f BPM", f->beat_index[0],
			    f->beat_index[1], f->beat_index[2], f->beat_index[3], f->det.bpm.load());
	}
}

// ---------------------------------------------------------------- render
gs_eparam_t *P(gs_effect_t *e, const char *name)
{
	gs_eparam_t *p = gs_effect_get_param_by_name(e, name);
	if (!p) {
		static int warned = 0;
		if (warned++ < 20)
			LOG(LOG_WARNING, "effect has no parameter '%s'", name);
	}
	return p;
}

void clear_target()
{
	vec4 c;
	vec4_zero(&c);
	gs_clear(GS_CLEAR_COLOR, &c, 0.f, 0);
}

void draw_tech(gs_effect_t *e, const char *tech, gs_texture_t *tex, uint32_t w, uint32_t h)
{
	gs_technique_t *t = gs_effect_get_technique(e, tech);
	size_t passes = gs_technique_begin(t);
	for (size_t i = 0; i < passes; i++) {
		if (gs_technique_begin_pass(t, i)) {
			gs_draw_sprite(tex, 0, w, h);
			gs_technique_end_pass(t);
		}
	}
	gs_technique_end(t);
}

bool capture_input(BeatLens *f, uint32_t cx, uint32_t cy)
{
	obs_source_t *target = obs_filter_get_target(f->source);
	obs_source_t *parent = obs_filter_get_parent(f->source);
	if (!target || !parent)
		return false;
	gs_texrender_reset(f->input_tr);
	if (!gs_texrender_begin(f->input_tr, cx, cy))
		return false;
	uint32_t flags = obs_source_get_output_flags(target);
	bool custom_draw = (flags & OBS_SOURCE_CUSTOM_DRAW) != 0;
	bool async = (flags & OBS_SOURCE_ASYNC) != 0;
	gs_ortho(0.f, (float)cx, 0.f, (float)cy, -100.f, 100.f);
	clear_target();
	if (target == parent && !custom_draw && !async)
		obs_source_default_render(target);
	else
		obs_source_video_render(target);
	gs_texrender_end(f->input_tr);
	return true;
}

void set_lens_params(BeatLens *f, float aspect)
{
	gs_effect_t *e = f->effect;
	for (int i = 0; i < NUM_LENSES; i++) {
		const LensCfg &l = f->lens[i];
		const LensState &s = f->st[i];
		float focus = l.react == REACT_STATIC ? l.rest : l.rest + (l.peak - l.rest) * s.p;
		float r = l.radius * (1.f + l.grow * s.p);
		float cx = l.cx, cy = l.cy;
		if (l.drift > 0.f && s.hits > 0) {
			// golden-angle hops around the base position, one hop per triggered beat
			float ang = (float)s.hits * 2.39996323f + (float)i * 1.3f;
			float rad = l.drift * std::sqrt((float)((s.hits * 7 + i * 3) % 11 + 1) / 11.f);
			cx += std::cos(ang) * rad / aspect;
			cy += std::sin(ang) * rad;
		}
		vec4 a, b, c, d;
		vec4_set(&a, cx, cy, std::max(r, 0.001f), l.feather);
		vec4_set(&b, l.aspect, l.angle, l.on ? (l.shape == SHAPE_BAND ? 2.f : 1.f) : 0.f,
			 l.mode == MODE_FOCUS ? 1.f : -1.f);
		vec4_set(&c, std::clamp(focus, 0.f, 1.f), l.mag, l.distort, l.ca);
		vec4_set(&d, l.rim, 0.13f + 0.27f * (float)i, 0.f, 0.f);
		if (l.shape == SHAPE_CIRCLE) {
			b.x = 1.f;
			b.y = 0.f;
		}
		std::string base = "L" + std::to_string(i);
		gs_effect_set_vec4(P(e, (base + "a").c_str()), &a);
		gs_effect_set_vec4(P(e, (base + "b").c_str()), &b);
		gs_effect_set_vec4(P(e, (base + "c").c_str()), &c);
		gs_effect_set_vec4(P(e, (base + "d").c_str()), &d);
	}
}

// gs_technique_end() clears every effect parameter, so this runs before each pass
void set_uniforms(BeatLens *f, uint32_t cx, uint32_t cy)
{
	gs_effect_t *e = f->effect;
	vec2 sz;
	vec2_set(&sz, (float)cx, (float)cy);
	gs_effect_set_vec2(P(e, "size"), &sz);
	gs_effect_set_float(P(e, "max_coc"), f->max_coc * (float)cy / 1080.f);
	gs_effect_set_float(P(e, "bg_defocus"), f->bg_defocus);
	gs_effect_set_int(P(e, "bokeh_shape"), f->bokeh_shape);
	gs_effect_set_float(P(e, "blades"), (float)f->blades);
	gs_effect_set_float(P(e, "blade_rot"), f->blade_rot);
	gs_effect_set_float(P(e, "shape_amt"), f->shape_amt);
	gs_effect_set_float(P(e, "highlight"), f->highlight);
	gs_effect_set_float(P(e, "highlight_thr"), f->highlight_thr);
	gs_effect_set_int(P(e, "samples"), f->samples);
	gs_effect_set_float(P(e, "show_overlay"), f->show_overlay ? 1.f : 0.f);
	vec4 fl;
	vec4_set(&fl, f->flash[0], f->flash[1], f->flash[2], f->flash[3]);
	gs_effect_set_vec4(P(e, "flash"), &fl);
	set_lens_params(f, (float)cx / (float)cy);
}

void beat_lens_render(void *data, gs_effect_t *)
{
	BeatLens *f = (BeatLens *)data;
	obs_source_t *target = obs_filter_get_target(f->source);
	uint32_t cx = target ? obs_source_get_base_width(target) : 0;
	uint32_t cy = target ? obs_source_get_base_height(target) : 0;
	if (!f->effect || !cx || !cy) {
		obs_source_skip_video_filter(f->source);
		return;
	}
	gs_effect_t *e = f->effect;
	uint32_t hw = std::max<uint32_t>(1, cx / 2), hh = std::max<uint32_t>(1, cy / 2);

	gs_blend_state_push();
	gs_reset_blend_state();
	gs_enable_blending(false);
	gs_texture_t *input = capture_input(f, cx, cy) ? gs_texrender_get_texture(f->input_tr) : nullptr;
	if (!input) {
		gs_blend_state_pop();
		obs_source_skip_video_filter(f->source);
		return;
	}

	// half-res linear copy
	gs_texrender_reset(f->half_tr);
	if (gs_texrender_begin(f->half_tr, hw, hh)) {
		gs_ortho(0.f, (float)hw, 0.f, (float)hh, -100.f, 100.f);
		clear_target();
		gs_effect_set_texture(P(e, "image"), input);
		draw_tech(e, "Downsample", input, hw, hh);
		gs_texrender_end(f->half_tr);
	}
	gs_texture_t *half = gs_texrender_get_texture(f->half_tr);

	// variable-radius bokeh gather (half res)
	gs_texrender_reset(f->bokeh_tr);
	if (half && gs_texrender_begin(f->bokeh_tr, hw, hh)) {
		gs_ortho(0.f, (float)hw, 0.f, (float)hh, -100.f, 100.f);
		clear_target();
		set_uniforms(f, cx, cy);
		gs_effect_set_texture(P(e, "half_tex"), half);
		draw_tech(e, "Bokeh", half, hw, hh);
		gs_texrender_end(f->bokeh_tr);
	}
	gs_texture_t *bokeh = gs_texrender_get_texture(f->bokeh_tr);
	gs_blend_state_pop();

	// composite straight to the output
	set_uniforms(f, cx, cy);
	gs_effect_set_texture(P(e, "image"), input);
	gs_effect_set_texture(P(e, "blur_tex"), bokeh ? bokeh : input);
	draw_tech(e, "Composite", input, cx, cy);
}

struct obs_source_info make_info()
{
	struct obs_source_info i = {};
	i.id = "beat_lens_filter";
	i.type = OBS_SOURCE_TYPE_FILTER;
	i.output_flags = OBS_SOURCE_VIDEO;
	i.get_name = beat_lens_name;
	i.create = beat_lens_create;
	i.destroy = beat_lens_destroy;
	i.update = beat_lens_update;
	i.get_defaults = beat_lens_defaults;
	i.get_properties = beat_lens_properties;
	i.video_tick = beat_lens_tick;
	i.video_render = beat_lens_render;
	return i;
}

struct obs_source_info beat_lens_info;

} // namespace

bool obs_module_load(void)
{
	beat_lens_info = make_info();
	obs_register_source(&beat_lens_info);
	LOG(LOG_INFO, "loaded");
	return true;
}
