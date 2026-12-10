
#include "torchscript_classifier.hpp"

#include <torch/torch.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <stdexcept>

namespace {
double elapsed_ms(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
}

std::vector<int> read_class_values(const cv::FileNode& node) {
    if (node.empty() || !node.isSeq())
        throw std::runtime_error("config class_values must be a non-empty sequence");
    std::vector<int> values;
    for (auto it = node.begin(); it != node.end(); ++it) {
        const int value = static_cast<int>(*it);
        if (value < 0 || value > 100)
            throw std::runtime_error("class_values must contain stick3 integers in [0,100]");
        values.push_back(value);
    }
    if (values.empty())
        throw std::runtime_error("config class_values is empty");
    return values;
}
}

ClassificationConfig TorchScriptClassifier::load_config(const std::string& path) {
    cv::FileStorage fs(path, cv::FileStorage::READ);
    if (!fs.isOpened()) throw std::runtime_error("cannot open model config: " + path);

    ClassificationConfig cfg;
    fs["architecture"] >> cfg.architecture;
    fs["method"] >> cfg.method;
    fs["image_height"] >> cfg.image_height;
    fs["image_width"] >> cfg.image_width;
    fs["input_channels"] >> cfg.input_channels;
    std::string model_input;
    fs["model_input"] >> model_input;
    cfg.class_values = read_class_values(fs["class_values"]);

    if (cfg.architecture.empty() || cfg.method.empty())
        throw std::runtime_error("config architecture and method are required");
    if (model_input != "image_only")
        throw std::runtime_error("classification PS supports model_input: image_only only");
    if (cfg.image_height != 160 || cfg.image_width != 90 || cfg.input_channels != 3)
        throw std::runtime_error("expected image tensor [1,3,160,90]");
    if (cfg.class_values.size() < 2)
        throw std::runtime_error("classification requires at least two class_values");
    return cfg;
}

TorchScriptClassifier::TorchScriptClassifier(const std::string& model_path,
                                             const std::string& config_path,
                                             int torch_threads,
                                             int warmup_runs)
    : config_(load_config(config_path)) {
    if (torch_threads < 1) throw std::invalid_argument("torch_threads must be >= 1");
    torch::set_num_threads(torch_threads);
    module_ = torch::jit::load(model_path, torch::kCPU);
    module_.eval();
    module_.to(torch::kCPU);
    warmup(warmup_runs);
}

torch::Tensor TorchScriptClassifier::preprocess(const cv::Mat& bgr_frame) const {
    if (bgr_frame.empty()) throw std::runtime_error("cannot preprocess an empty image");
    cv::Mat gray, resized, rgb;
    if (bgr_frame.channels() == 1) gray = bgr_frame;
    else if (bgr_frame.channels() == 3) cv::cvtColor(bgr_frame, gray, cv::COLOR_BGR2GRAY);
    else if (bgr_frame.channels() == 4) cv::cvtColor(bgr_frame, gray, cv::COLOR_BGRA2GRAY);
    else throw std::runtime_error("unsupported camera frame channel count");

    cv::resize(gray, resized, cv::Size(config_.image_width, config_.image_height),
               0.0, 0.0, cv::INTER_LINEAR);
    cv::cvtColor(resized, rgb, cv::COLOR_GRAY2RGB);
    rgb.convertTo(rgb, CV_32FC3, 1.0 / 255.0);

    auto tensor = torch::from_blob(
        rgb.data, {config_.image_height, config_.image_width, 3},
        torch::TensorOptions().dtype(torch::kFloat32)).clone();
    tensor = tensor.permute({2, 0, 1}).unsqueeze(0);
    const auto mean = torch::tensor({0.485F, 0.456F, 0.406F}).view({1, 3, 1, 1});
    const auto std = torch::tensor({0.229F, 0.224F, 0.225F}).view({1, 3, 1, 1});
    return (tensor - mean) / std;
}

void TorchScriptClassifier::warmup(int count) {
    if (count < 0) throw std::invalid_argument("warmup_runs must be >= 0");
    auto input = torch::zeros({1, 3, config_.image_height, config_.image_width});
    torch::InferenceMode guard;
    for (int i = 0; i < count; ++i) {
        auto output = module_.forward({input});
        if (!output.isTensor()) throw std::runtime_error("TorchScript model must return logits tensor");
    }
}

ClassificationPrediction TorchScriptClassifier::predict(const cv::Mat& bgr_frame) {
    const auto total_start = std::chrono::steady_clock::now();
    const auto preprocess_start = total_start;
    auto input = preprocess(bgr_frame);
    ClassificationPrediction result;
    result.preprocess_ms = elapsed_ms(preprocess_start);

    const auto inference_start = std::chrono::steady_clock::now();
    torch::InferenceMode guard;
    auto output = module_.forward({input});
    if (!output.isTensor())
        throw std::runtime_error("TorchScript model output must be a logits tensor");
    auto logits = output.toTensor().to(torch::kCPU).to(torch::kFloat32);
    const auto expected = static_cast<std::int64_t>(config_.class_values.size());
    if (logits.dim() != 2 || logits.size(0) != 1 || logits.size(1) != expected)
        throw std::runtime_error("model output must have shape [1,K] matching config class_values");
    if (!torch::isfinite(logits).all().item<bool>())
        throw std::runtime_error("model output contains non-finite logits");

    auto probabilities = torch::softmax(logits, 1);
    auto max_result = probabilities.max(1);
    result.class_id = static_cast<int>(std::get<1>(max_result).item<std::int64_t>());
    result.confidence = std::get<0>(max_result).item<float>();
    result.stick3_value = config_.class_values.at(static_cast<std::size_t>(result.class_id));
    result.inference_ms = elapsed_ms(inference_start);
    result.total_ms = elapsed_ms(total_start);
    return result;
}
