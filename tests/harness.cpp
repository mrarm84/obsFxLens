// Headless test: libobs (D3D11) + image source + beat-lens filter -> PNG snapshots over time.
// Run with cwd = <OBS>\bin\64bit so libobs finds its data files.
// usage: lens-harness <image> <out prefix> <plugin.dll> <data dir> [settings json] [seconds] [snapshots]
#include <obs.h>
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>

#include <chrono>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <string>
#include <thread>

static std::mutex g_mtx;
static cv::Mat g_frame;

static void on_frame(void *, struct video_data *frame)
{
	std::lock_guard<std::mutex> lk(g_mtx);
	if (!g_frame.empty())
		for (int y = 0; y < g_frame.rows; y++)
			memcpy(g_frame.ptr(y), frame->data[0] + (size_t)y * frame->linesize[0], (size_t)g_frame.cols * 4);
}

static bool load_module(const char *dll, const char *data)
{
	obs_module_t *m = nullptr;
	int r = obs_open_module(&m, dll, data);
	if (r != MODULE_SUCCESS) {
		fprintf(stderr, "open module %s failed: %d\n", dll, r);
		return false;
	}
	if (!obs_init_module(m)) {
		fprintf(stderr, "init module %s failed\n", dll);
		return false;
	}
	return true;
}

int main(int argc, char **argv)
{
	if (argc < 5) {
		fprintf(stderr, "usage: lens-harness <image> <out prefix> <plugin.dll> <data dir> [json] [seconds] [snaps]\n");
		return 2;
	}
	cv::Mat img = cv::imread(argv[1]);
	if (img.empty()) {
		fprintf(stderr, "cannot read %s\n", argv[1]);
		return 2;
	}
	int W = img.cols & ~1, H = img.rows & ~1;
	const char *json = argc > 5 ? argv[5] : "{}";
	double secs = argc > 6 ? atof(argv[6]) : 1.0;
	int snaps = argc > 7 ? atoi(argv[7]) : 1;

	if (!obs_startup("en-US", nullptr, nullptr))
		return 3;
	obs_video_info ovi = {};
	ovi.graphics_module = "libobs-d3d11";
	ovi.fps_num = 30;
	ovi.fps_den = 1;
	ovi.base_width = ovi.output_width = W;
	ovi.base_height = ovi.output_height = H;
	ovi.output_format = VIDEO_FORMAT_NV12;
	ovi.colorspace = VIDEO_CS_709;
	ovi.range = VIDEO_RANGE_FULL;
	ovi.gpu_conversion = true;
	ovi.scale_type = OBS_SCALE_BICUBIC;
	if (obs_reset_video(&ovi) != OBS_VIDEO_SUCCESS)
		return 3;
	obs_audio_info oai = {48000, SPEAKERS_STEREO};
	obs_reset_audio(&oai);

	if (!load_module("../../obs-plugins/64bit/image-source.dll", "../../data/obs-plugins/image-source"))
		return 4;
	if (!load_module(argv[3], argv[4]))
		return 4;
	const char *audio_file = getenv("BL_AUDIO"); // optional: play this file into the mix (track 1)
	if (audio_file && !load_module("../../obs-plugins/64bit/obs-ffmpeg.dll", "../../data/obs-plugins/obs-ffmpeg"))
		return 4;
	obs_post_load_modules();
	obs_source_t *media = nullptr;
	if (audio_file) {
		obs_data_t *ms = obs_data_create();
		obs_data_set_string(ms, "local_file", audio_file);
		obs_data_set_bool(ms, "looping", true);
		media = obs_source_create("ffmpeg_source", "music", ms, nullptr);
		obs_data_release(ms);
		obs_set_output_source(1, media);
	}

	obs_data_t *is = obs_data_create();
	obs_data_set_string(is, "file", argv[1]);
	obs_source_t *src = obs_source_create("image_source", "img", is, nullptr);
	obs_data_release(is);
	obs_data_t *fs = obs_data_create_from_json(json);
	obs_source_t *fx = obs_source_create("beat_lens_filter", "fx", fs, nullptr);
	obs_data_release(fs);
	if (!src || !fx) {
		fprintf(stderr, "source/filter create failed\n");
		return 5;
	}
	obs_source_filter_add(src, fx);
	obs_set_output_source(0, src);

	{
		std::lock_guard<std::mutex> lk(g_mtx);
		g_frame = cv::Mat(H, W, CV_8UC4, cv::Scalar::all(0));
	}
	video_scale_info vsi = {};
	vsi.format = VIDEO_FORMAT_RGBA;
	vsi.width = W;
	vsi.height = H;
	vsi.range = VIDEO_RANGE_FULL;
	vsi.colorspace = VIDEO_CS_709;
	obs_add_raw_video_callback(&vsi, on_frame, nullptr);

	std::string base = argv[2];
	auto t0 = std::chrono::steady_clock::now();
	for (int i = 1; i <= snaps; i++) {
		std::this_thread::sleep_until(t0 + std::chrono::milliseconds((int)(secs * 1000.0 * i / snaps)));
		cv::Mat o;
		{
			std::lock_guard<std::mutex> lk(g_mtx);
			cv::cvtColor(g_frame, o, cv::COLOR_RGBA2BGR);
		}
		std::string path = snaps == 1 ? base + ".png" : base + "_" + std::to_string(i) + ".png";
		cv::imwrite(path, o);
		printf("wrote %s\n", path.c_str());
	}

	obs_remove_raw_video_callback(on_frame, nullptr);
	obs_set_output_source(0, nullptr);
	if (media) {
		obs_set_output_source(1, nullptr);
		obs_source_release(media);
	}
	obs_source_filter_remove(src, fx);
	obs_source_release(fx);
	obs_source_release(src);
	obs_shutdown();
	return 0;
}
