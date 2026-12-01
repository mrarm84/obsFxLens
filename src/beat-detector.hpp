// Beat / onset detector: mono float audio in (any thread), per-band beat counters + levels out (lock-free reads).
#pragma once
#include <atomic>
#include <cstdint>
#include <mutex>

enum BeatBand { BAND_FULL = 0, BAND_BASS, BAND_MID, BAND_HIGH, BAND_COUNT };

class BeatDetector {
public:
	void set_sample_rate(uint32_t sr);
	void reset();
	// planes: channel pointers of planar float audio; the channels are averaged to mono
	void process(const float *const *planes, int channels, uint32_t frames);

	// tuning, safe to set from any thread
	std::atomic<float> sensitivity{0.5f}; // 0..1, higher = more beats
	std::atomic<float> min_interval{0.18f}; // seconds between beats of one band
	std::atomic<float> gate_db{-50.f};      // below this a band never triggers

	// outputs
	std::atomic<uint32_t> beats[BAND_COUNT] = {};
	std::atomic<float> level[BAND_COUNT] = {}; // 0..1, auto-gained envelope
	std::atomic<float> bpm{0.f};               // rough tempo of the bass band (0 = unknown)

private:
	struct Biquad {
		float b0 = 1, b1 = 0, b2 = 0, a1 = 0, a2 = 0, z1 = 0, z2 = 0;
		float run(float x)
		{
			float y = b0 * x + z1;
			z1 = b1 * x - a1 * y + z2;
			z2 = b2 * x - a2 * y;
			return y;
		}
		void lowpass(float sr, float f, float q);
		void highpass(float sr, float f, float q);
	};
	struct Band {
		Biquad f1, f2;
		bool filtered = true;
		double acc = 0;
		float avg = 0;      // slow energy average
		float prev = 0;     // previous hop energy
		float peak = 1e-6f; // decaying peak for auto-gain
		float env = 0;
		double last_beat = -1e9;
	};
	void hop();

	std::mutex mtx;
	uint32_t sr = 48000;
	uint32_t hop_len = 512;
	uint32_t hop_fill = 0;
	double t = 0; // seconds of audio processed
	Band bands[BAND_COUNT];
	// tempo estimate from bass inter-beat intervals
	double ibi_hist[16] = {};
	int ibi_n = 0;
};
