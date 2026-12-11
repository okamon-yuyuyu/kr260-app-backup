
#ifndef TORCHSCRIPT_CLASSIFIER_HPP
#define TORCHSCRIPT_CLASSIFIER_HPP

#include <opencv2/opencv.hpp>
#include <torch/script.h>

#include <string>
#include <vector>

struct ClassificationConfig {
    std::string architecture;
    std::string method;
    int image_height = 160;
    int image_width = 90;
    int input_channels = 3;
    std::vector<int> class_values;  // class_id -> stick3 command
};

struct ClassificationPrediction {
    int class_id = -1;
    int stick3_value = -1;
    float confidence = 0.0F;
    double preprocess_ms = 0.0;
    double inference_ms = 0.0;
    double total_ms = 0.0;
};

class TorchScriptClassifier {
public:
    TorchScriptClassifier(const std::string& model_path,
                          const std::string& config_path,
                          int torch_threads = 4,
                          int warmup_runs = 5);

    ClassificationPrediction predict(const cv::Mat& bgr_frame);
    const ClassificationConfig& config() const { return config_; }

private:
    static ClassificationConfig load_config(const std::string& path);
    torch::Tensor preprocess(const cv::Mat& bgr_frame) const;
    void warmup(int count);

    ClassificationConfig config_;
    torch::jit::script::Module module_;
};

#endif

