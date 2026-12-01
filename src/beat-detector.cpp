#include "beat-detector.hpp"

#include <algorithm>
#include <cmath>

static const float PI_F = 3.14159265f;

void BeatDetector::Biquad::lowpass(float sr, float f, float q)
{
	float w = 2.f * PI_F * f / sr, c = std::cos(w), al = std::sin(w) / (2.f * q), a0 = 1.f + al;
	b0 = (1.f - c) * 0.5f / a0;
	b1 = (1.f - c) / a0;
	b2 = b0;
	a1 = -2.f * c / a0;
	a2 = (1.f - al) / a0;
}

void BeatDetector::Biquad::highpass(float sr, float f, float q)
{
	float w = 2.f * PI_F * f / sr, c = std::cos(w), al = std::sin(w) / (2.f * q), a0 = 1.f + al;
	b0 = (1.f + c) * 0.5f / a0;
	b1 = -(1.f + c) / a0;
	b2 = b0;
	a1 = -2.f * c / a0;
	a2 = (1.f - al) / a0;
}

void BeatDetector::set_sample_rate(uint32_t rate)
{
	std::lock_guard<std::mutex> lk(mtx);
	sr = rate ? rate : 48000;
	hop_len = std::max<uint32_t>(64, sr / 94); // ~10.7 ms
	float fs = (float)sr;
	for (Band &b : bands)
		b = Band();
	bands[BAND_FULL].filtered = false;
	bands[BAND_BASS].f1.lowpass(fs, 140.f, 0.707f);
	bands[BAND_BASS].f2.lowpass(fs, 140.f, 0.707f);
	bands[BAND_MID].f1.highpass(fs, 300.f, 0.707f);
	bands[BAND_MID].f2.lowpass(fs, 2500.f, 0.707f);
	bands[BAND_HIGH].f1.highpass(fs, 5000.f, 0.707f);
	bands[BAND_HIGH].f2.highpass(fs, 5000.f, 0.707f);
	hop_fill = 0;
}

void BeatDetector::reset()
{
	set_sample_rate(sr);
	for (int i = 0; i < BAND_COUNT; i++)
		level[i].store(0.f);
	bpm.store(0.f);
	ibi_n = 0;
}

void BeatDetector::process(const float *const *planes, int channels, uint32_t frames)
{
	if (!planes || channels <= 0)
		return;
	std::lock_guard<std::mutex> lk(mtx);
	float inv = 1.f / (float)channels;
	for (uint32_t i = 0; i < frames; i++) {
		float x = 0.f;
		for (int c = 0; c < channels; c++)
			if (planes[c])
				x += planes[c][i];
		x *= inv;
		for (Band &b : bands) {
			float y = b.filtered ? b.f2.run(b.f1.run(x)) : x;
			b.acc += (double)y * y;
		}
		if (++hop_fill >= hop_len)
			hop();
	}
}

void BeatDetector::hop()
{
	float dt = (float)hop_len / (float)sr;
	t += dt;
	float sens = std::clamp(sensitivity.load(), 0.f, 1.f);
	float ratio = 3.2f - 1.9f * sens; // energy over local average needed for an onset
	float min_iv = min_interval.load();
	float gate = std::pow(10.f, gate_db.load() / 10.f);
	float a_avg = 1.f - std::exp(-dt / 0.9f);
	float peak_decay = std::exp(-dt / 4.f);
	float a_env = 1.f - std::exp(-dt / 0.03f);

	for (int i = 0; i < BAND_COUNT; i++) {
		Band &b = bands[i];
		float e = (float)(b.acc / hop_len);
		b.acc = 0;

		bool onset = e > gate && e > b.avg * ratio && e > b.prev * 1.1f && (t - b.last_beat) >= min_iv;
		if (onset) {
			if (i == BAND_BASS && b.last_beat > 0) {
				double iv = t - b.last_beat;
				if (iv > 0.25 && iv < 2.0) {
					ibi_hist[ibi_n % 16] = iv;
					ibi_n++;
					int n = std::min(ibi_n, 16);
					double tmp[16];
					std::copy(ibi_hist, ibi_hist + n, tmp);
					std::nth_element(tmp, tmp + n / 2, tmp + n);
					double b_pm = 60.0 / tmp[n / 2];
					while (b_pm < 70)
						b_pm *= 2;
					while (b_pm > 180)
						b_pm /= 2;
					if (n >= 4)
						bpm.store((float)b_pm);
				}
			}
			b.last_beat = t;
			beats[i].fetch_add(1);
		}
		b.avg += (e - b.avg) * a_avg;
		b.prev = e;
		b.peak = std::max(e, b.peak * peak_decay);
		float target = e > gate ? std::sqrt(e / std::max(b.peak, 1e-9f)) : 0.f;
		b.env += (target - b.env) * a_env;
		level[i].store(std::clamp(b.env, 0.f, 1.f));
	}
	hop_fill = 0;
}
