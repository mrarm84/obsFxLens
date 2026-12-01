// Writes a 1280x720 test scene: night gradient, point lights (bokeh), checkerboard + text (sharpness).
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <random>

int main(int argc, char **argv)
{
	const int W = 1280, H = 720;
	cv::Mat m(H, W, CV_8UC3);
	for (int y = 0; y < H; y++)
		for (int x = 0; x < W; x++)
			m.at<cv::Vec3b>(y, x) = cv::Vec3b((uchar)(60 - 40 * y / H), (uchar)(25 + 20 * x / W), (uchar)(20 + 50 * y / H));
	std::mt19937 rng(7);
	std::uniform_real_distribution<float> u(0.f, 1.f);
	for (int i = 0; i < 160; i++) {
		cv::Point p((int)(u(rng) * W), (int)(u(rng) * H * 0.75f));
		cv::Scalar c(120 + 135 * u(rng), 120 + 135 * u(rng), 160 + 95 * u(rng));
		cv::circle(m, p, 1 + (int)(u(rng) * 3), c, cv::FILLED, cv::LINE_AA);
	}
	for (int y = 0; y < 8; y++)
		for (int x = 0; x < 12; x++)
			if ((x + y) & 1)
				cv::rectangle(m, cv::Rect(W / 2 - 240 + x * 40, H / 2 - 40 + y * 40 - 80, 40, 40),
					      cv::Scalar(230, 230, 230), cv::FILLED);
	cv::putText(m, "BEAT LENS", cv::Point(W / 2 - 230, H - 70), cv::FONT_HERSHEY_DUPLEX, 2.6,
		    cv::Scalar(40, 200, 255), 4, cv::LINE_AA);
	for (int i = 0; i < 6; i++)
		cv::putText(m, "fine text 0123456789", cv::Point(40 + (i % 2) * 900, 120 + i * 90), cv::FONT_HERSHEY_SIMPLEX,
			    0.6, cv::Scalar(255, 255, 255), 1, cv::LINE_AA);
	cv::imwrite(argc > 1 ? argv[1] : "scene.png", m);
	return 0;
}
