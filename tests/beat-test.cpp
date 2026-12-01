// Offline check of BeatDetector: synthetic 4-on-the-floor kick + offbeat hats + noise, 128 BPM.
#define _USE_MATH_DEFINES
#include "../src/beat-detector.hpp"
#include <cmath>
#include <cstdio>
#include <random>
#include <vector>

static void write_wav(const char *path, const std::vector<float> &x, uint32_t sr)
{
	FILE *f = fopen(path, "wb");
	if (!f)
		return;
	uint32_t n = (uint32_t)x.size(), bytes = n * 2, v32;
	uint16_t v16;
	fwrite("RIFF", 1, 4, f);
	v32 = 36 + bytes;
	fwrite(&v32, 4, 1, f);
	fwrite("WAVEfmt ", 1, 8, f);
	v32 = 16;
	fwrite(&v32, 4, 1, f);
	v16 = 1;
	fwrite(&v16, 2, 1, f); // PCM
	fwrite(&v16, 2, 1, f); // mono
	fwrite(&sr, 4, 1, f);
	v32 = sr * 2;
	fwrite(&v32, 4, 1, f);
	v16 = 2;
	fwrite(&v16, 2, 1, f);
	v16 = 16;
	fwrite(&v16, 2, 1, f);
	fwrite("data", 1, 4, f);
	fwrite(&bytes, 4, 1, f);
	for (float s : x) {
		int16_t q = (int16_t)std::lround(std::fmax(-1.f, std::fmin(1.f, s)) * 32767.f);
		fwrite(&q, 2, 1, f);
	}
	fclose(f);
}

// usage: beat-test [out.wav]  (writes the synthetic track when a path is given)
int main(int argc, char **argv)
{
	const uint32_t sr = 48000;
	const double bpm = 128.0, beat = 60.0 / bpm, secs = 12.0;
	BeatDetector d;
	d.set_sample_rate(sr);
	d.sensitivity = 0.5f;
	std::mt19937 rng(1);
	std::normal_distribution<float> nd(0.f, 1.f);
	const uint32_t block = 1024;
	std::vector<float> buf(block);
	uint32_t last[BAND_COUNT] = {};
	uint64_t n = 0;
	int expected = 0;
	std::vector<float> all;
	for (uint64_t start = 0; start < (uint64_t)(secs * sr); start += block) {
		for (uint32_t i = 0; i < block; i++, n++) {
			double t = (double)n / sr;
			double pb = std::fmod(t, beat);                  // time since kick
			double ph = std::fmod(t + beat / 2, beat);       // time since hat (offbeat)
			float kick = (float)(std::sin(2 * M_PI * (50 + 80 * std::exp(-pb * 30)) * pb) * std::exp(-pb * 9));
			float hat = nd(rng) * 0.25f * (float)std::exp(-ph * 60);
			float pad = (float)(0.08 * std::sin(2 * M_PI * 440 * t));
			buf[i] = 0.6f * kick + hat + pad + 0.01f * nd(rng);
		}
		all.insert(all.end(), buf.begin(), buf.end());
		const float *pl[1] = {buf.data()};
		d.process(pl, 1, block);
		for (int b = 0; b < BAND_COUNT; b++) {
			uint32_t c = d.beats[b].load();
			if (c != last[b] && b == BAND_BASS)
				printf("bass beat %3u at %.3f s\n", c, (double)n / sr);
			last[b] = c;
		}
	}
	expected = (int)(secs / beat);
	printf("expected kicks ~%d | detected full=%u bass=%u mid=%u high=%u | tempo %.1f BPM\n", expected,
	       d.beats[BAND_FULL].load(), d.beats[BAND_BASS].load(), d.beats[BAND_MID].load(),
	       d.beats[BAND_HIGH].load(), d.bpm.load());
	if (argc > 1)
		write_wav(argv[1], all, sr);
	return 0;
}
