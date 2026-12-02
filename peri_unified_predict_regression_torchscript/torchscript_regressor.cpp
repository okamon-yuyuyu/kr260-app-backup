#include "torchscript_regressor.hpp"

#include <ATen/Parallel.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>

namespace {
double milliseconds(std::chrono::steady_clock::time_point a,
                    std::chrono::steady_clock::time_point b) {
    return std::chrono::duration<double, std::milli>(b - a).count();
}
}

RegressionConfig TorchScriptRegressor::load_config(const std::string& path) {
    cv::FileStorage fs(path, cv::FileStorage::READ);
    if (!fs.isOpened()) throw std::runtime_error("cannot open model config: " + path);

    RegressionConfig c;
    fs["architecture"] >> c.architecture;
    fs["method"] >> c.method;
    if (!fs["model_input"].empty()) fs["model_input"] >> c.model_input;
    fs["image_height"] >> c.image_height;
    fs["image_width"] >> c.image_width;
    fs["input_channels"] >> c.input_channels;
    fs["target_scale"] >> c.target_scale;
    fs["target_name"] >> c.target_name;
    fs["target_min"] >> c.target_min;
    fs["target_max"] >> c.target_max;
    if (c.model_input == "image_diff") {
        const cv::FileNode mean_node = fs["diff_mean"];
        const cv::FileNode std_node = fs["diff_std"];
        if (mean_node.type() != cv::FileNode::SEQ || std_node.type() != cv::FileNode::SEQ ||
            mean_node.size() != 4 || std_node.size() != 4)
            throw std::runtime_error("image_diff config requires four-value diff_mean and diff_std");
        for (int i = 0; i < 4; ++i) {
            c.diff_mean[static_cast<std::size_t>(i)] = static_cast<float>(mean_node[i]);
            c.diff_std[static_cast<std::size_t>(i)] = static_cast<float>(std_node[i]);
        }
    }
    fs.release();

    if (c.architecture != "cnn") throw std::runtime_error("expected architecture=cnn");
    if (c.model_input != "image_only" && c.model_input != "image_diff")
        throw std::runtime_error("model_input must be image_only or image_diff");
    if (c.image_height != 160 || c.image_width != 90 || c.input_channels != 3)
        throw std::runtime_error("model config must describe input [N,3,160,90]");
    if (c.target_name != "stick3" || !(c.target_scale > 0.0F) ||
        !(c.target_min < c.target_max))
        throw std::runtime_error("invalid stick3 regression target metadata");
    if (c.model_input == "image_diff") {
        for (std::size_t i = 0; i < 4; ++i) {
            if (!std::isfinite(c.diff_mean[i]) || !std::isfinite(c.diff_std[i]) ||
                !(c.diff_std[i] > 0.0F))
                throw std::runtime_error("diff_mean/std must be finite and diff_std must be positive");
        }
    }
    return c;
}

TorchScriptRegressor::TorchScriptRegressor(const std::string& model_path,
                                           const std::string& config_path,
                                           int torch_threads,
                                           int warmup_runs)
    : config_(load_config(config_path)),
      module_(torch::jit::load(model_path, torch::Device(torch::kCPU))) {
    if (torch_threads <= 0) throw std::invalid_argument("torch_threads must be positive");
    if (warmup_runs < 0) throw std::invalid_argument("warmup_runs must not be negative");
    at::set_num_threads(torch_threads);
    at::set_num_interop_threads(1);
    module_.eval();
    warmup(warmup_runs);
}

torch::Tensor TorchScriptRegressor::preprocess(const cv::Mat& bgr_frame) const {
    if (bgr_frame.empty()) throw std::invalid_argument("cannot preprocess an empty frame");

    cv::Mat gray;
    if (bgr_frame.channels() == 1) gray = bgr_frame;
    else if (bgr_frame.channels() == 3) cv::cvtColor(bgr_frame, gray, cv::COLOR_BGR2GRAY);
    else throw std::invalid_argument("camera frame must have 1 or 3 channels");

    cv::Mat resized;
    cv::resize(gray, resized,
               cv::Size(config_.image_width, config_.image_height),
               0.0, 0.0, cv::INTER_LINEAR);
    cv::Mat rgb;
    cv::cvtColor(resized, rgb, cv::COLOR_GRAY2RGB);
    cv::Mat float_rgb;
    rgb.convertTo(float_rgb, CV_32FC3, 1.0 / 255.0);

    torch::Tensor input = torch::from_blob(
        float_rgb.data,
        {1, config_.image_height, config_.image_width, 3},
        torch::TensorOptions().dtype(torch::kFloat32)).clone();
    input = input.permute({0, 3, 1, 2}).contiguous();

    // Training: grayscale replicated to RGB, then ImageNet mean/std normalization.
    constexpr float mean[3] = {0.485F, 0.456F, 0.406F};
    constexpr float stdv[3] = {0.229F, 0.224F, 0.225F};
    for (int ch = 0; ch < 3; ++ch) input[0][ch].sub_(mean[ch]).div_(stdv[ch]);
    return input;
}

void TorchScriptRegressor::warmup(int count) {
    c10::InferenceMode guard;
    auto dummy = torch::zeros({1, 3, 160, 90}, torch::TensorOptions().dtype(torch::kFloat32));
    if (config_.model_input == "image_diff") {
        auto dummy_diff = torch::zeros({1, 4}, torch::TensorOptions().dtype(torch::kFloat32));
        for (int i = 0; i < count; ++i) (void)module_.forward({dummy, dummy_diff});
    } else {
        for (int i = 0; i < count; ++i) (void)module_.forward({dummy});
    }
}

torch::Tensor TorchScriptRegressor::preprocess_diff(const std::array<float, 4>& raw_diff) const {
    std::array<float, 4> standardized{};
    for (std::size_t i = 0; i < 4; ++i) {
        if (!std::isfinite(raw_diff[i])) throw std::invalid_argument("encoder diff is not finite");
        standardized[i] = (raw_diff[i] - config_.diff_mean[i]) / config_.diff_std[i];
    }
    return torch::from_blob(standardized.data(), {1, 4},
                            torch::TensorOptions().dtype(torch::kFloat32)).clone();
}

RegressionPrediction TorchScriptRegressor::predict(
    const cv::Mat& frame, const std::optional<std::array<float, 4>>& raw_diff) {
    const auto total_start = std::chrono::steady_clock::now();
    torch::Tensor input = preprocess(frame);
    torch::Tensor diff_input;
    if (config_.model_input == "image_diff") {
        if (!raw_diff) throw std::invalid_argument("image_diff model requires live or explicit preview encoder diff");
        diff_input = preprocess_diff(*raw_diff);
    }
    const auto inference_start = std::chrono::steady_clock::now();

    torch::Tensor output;
    {
        c10::InferenceMode guard;
        if (config_.model_input == "image_diff")
            output = module_.forward({input, diff_input}).toTensor().to(torch::kCPU).contiguous();
        else
            output = module_.forward({input}).toTensor().to(torch::kCPU).contiguous();
    }
    const auto inference_end = std::chrono::steady_clock::now();
    if (output.dim() != 2 || output.size(0) != 1 || output.size(1) != 1)
        throw std::runtime_error("regression output must have shape [1,1]");
    const float normalized = output[0][0].item<float>();
    if (!std::isfinite(normalized)) throw std::runtime_error("model output is not finite");

    RegressionPrediction result;
    result.normalized_value = normalized;
    result.stick3_value = std::clamp(normalized * config_.target_scale,
                                     config_.target_min, config_.target_max);
    result.preprocess_ms = milliseconds(total_start, inference_start);
    result.inference_ms = milliseconds(inference_start, inference_end);
    result.total_ms = milliseconds(total_start, inference_end);
    return result;
}
