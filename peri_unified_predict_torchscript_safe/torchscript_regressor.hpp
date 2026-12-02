#ifndef TORCHSCRIPT_REGRESSOR_HPP
#define TORCHSCRIPT_REGRESSOR_HPP

#include <opencv2/opencv.hpp>
#include <torch/script.h>

#include <string>

struct RegressionConfig {
    std::string architecture;
    std::string method;
    int image_height = 160;
    int image_width = 90;
    int input_channels = 3;
    float target_scale = 100.0F;
    std::string target_name = "stick3";
    float target_min = 0.0F;
    float target_max = 100.0F;
};

struct RegressionPrediction {
    float normalized_value = 0.0F;
    float stick3_value = 0.0F;
    double preprocess_ms = 0.0;
    double inference_ms = 0.0;
    double total_ms = 0.0;
};

class TorchScriptRegressor {
public:
    TorchScriptRegressor(const std::string& model_path,
                         const std::string& config_path,
                         int torch_threads = 4,
                         int warmup_runs = 5);

    RegressionPrediction predict(const cv::Mat& bgr_frame);
    const RegressionConfig& config() const { return config_; }

private:
    static RegressionConfig load_config(const std::string& path);
    torch::Tensor preprocess(const cv::Mat& bgr_frame) const;
    void warmup(int count);

    RegressionConfig config_;
    torch::jit::script::Module module_;
};

#endif
