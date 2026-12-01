// montage <out.png> <cols> <scale> <in1.png> [in2.png ...]
#include <opencv2/imgcodecs.hpp>
#include <opencv2/imgproc.hpp>
#include <string>
#include <vector>
int main(int argc, char **argv)
{
	if (argc < 5) return 2;
	int cols = atoi(argv[2]);
	double sc = atof(argv[3]);
	std::vector<cv::Mat> ims;
	for (int i = 4; i < argc; i++) {
		cv::Mat m = cv::imread(argv[i]);
		if (m.empty()) continue;
		cv::resize(m, m, cv::Size(), sc, sc, cv::INTER_AREA);
		cv::putText(m, std::to_string(i - 3), cv::Point(8, 24), cv::FONT_HERSHEY_SIMPLEX, 0.7, cv::Scalar(0, 255, 255), 2);
		ims.push_back(m);
	}
	int rows = ((int)ims.size() + cols - 1) / cols;
	cv::Mat out(rows * ims[0].rows, cols * ims[0].cols, CV_8UC3, cv::Scalar::all(0));
	for (size_t i = 0; i < ims.size(); i++)
		ims[i].copyTo(out(cv::Rect((int)(i % cols) * ims[0].cols, (int)(i / cols) * ims[0].rows, ims[0].cols, ims[0].rows)));
	cv::imwrite(argv[1], out);
	return 0;
}
