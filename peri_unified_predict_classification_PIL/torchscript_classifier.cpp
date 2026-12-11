
#include "torchscript_classifier.hpp"

#include <torch/torch.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <stdexcept>
#include <utility>

namespace {
constexpr int kPillowPrecisionBits = 22;

struct PillowAxisCoefficients {
    int first_source_index = 0;
    std::vector<std::int32_t> fixed_weights;
};

std::uint8_t pillow_clip8(std::int64_t accumulator) {
    const std::int64_t value = accumulator >> kPillowPrecisionBits;
    return static_cast<std::uint8_t>(std::clamp<std::int64_t>(value, 0, 255));
}

std::vector<PillowAxisCoefficients> make_pillow_bilinear_coefficients(
    int input_size, int output_size) {
    if (input_size <= 0 || output_size <= 0) {
        throw std::invalid_argument("Pillow-compatible resize dimensions must be positive");
    }

    const double scale = static_cast<double>(input_size) / output_size;
    const double filter_scale = std::max(scale, 1.0);
    const double support = filter_scale;  // Bilinear filter support is 1.0.
    const double inverse_filter_scale = 1.0 / filter_scale;
    std::vector<PillowAxisCoefficients> result;
    result.reserve(static_cast<std::size_t>(output_size));

    for (int out = 0; out < output_size; ++out) {
        const double center = (out + 0.5) * scale;
        int first = static_cast<int>(center - support + 0.5);
        int last = static_cast<int>(center + support + 0.5);
        first = std::max(first, 0);
        last = std::min(last, input_size);

        std::vector<double> weights;
        weights.reserve(static_cast<std::size_t>(last - first));
        double weight_sum = 0.0;
        for (int source = first; source < last; ++source) {
            const double distance =
                std::abs((source - center + 0.5) * inverse_filter_scale);
            const double weight = distance < 1.0 ? 1.0 - distance : 0.0;
            weights.push_back(weight);
            weight_sum += weight;
        }

        PillowAxisCoefficients coefficients;
        coefficients.first_source_index = first;
        coefficients.fixed_weights.reserve(weights.size());
        for (double weight : weights) {
            const double normalized = weight_sum != 0.0 ? weight / weight_sum : 0.0;
            const auto fixed = static_cast<std::int32_t>(
                0.5 + normalized * (1 << kPillowPrecisionBits));
            coefficients.fixed_weights.push_back(fixed);
        }
        result.push_back(std::move(coefficients));
    }
    return result;
}

cv::Mat pillow_bilinear_horizontal(const cv::Mat& input, int output_width) {
    const auto coefficients =
        make_pillow_bilinear_coefficients(input.cols, output_width);
    cv::Mat output(input.rows, output_width, CV_8UC1);
    for (int y = 0; y < input.rows; ++y) {
        const auto* source_row = input.ptr<std::uint8_t>(y);
        auto* output_row = output.ptr<std::uint8_t>(y);
        for (int x = 0; x < output_width; ++x) {
            const auto& c = coefficients[static_cast<std::size_t>(x)];
            std::int64_t accumulator = 1LL << (kPillowPrecisionBits - 1);
            for (std::size_t k = 0; k < c.fixed_weights.size(); ++k) {
                accumulator += static_cast<std::int64_t>(
                    source_row[c.first_source_index + static_cast<int>(k)]) *
                    c.fixed_weights[k];
            }
            output_row[x] = pillow_clip8(accumulator);
        }
    }
    return output;
}

cv::Mat pillow_bilinear_vertical(const cv::Mat& input, int output_height) {
    const auto coefficients =
        make_pillow_bilinear_coefficients(input.rows, output_height);
    cv::Mat output(output_height, input.cols, CV_8UC1);
    for (int y = 0; y < output_height; ++y) {
        const auto& c = coefficients[static_cast<std::size_t>(y)];
        auto* output_row = output.ptr<std::uint8_t>(y);
        for (int x = 0; x < input.cols; ++x) {
            std::int64_t accumulator = 1LL << (kPillowPrecisionBits - 1);
            for (std::size_t k = 0; k < c.fixed_weights.size(); ++k) {
                accumulator += static_cast<std::int64_t>(
                    input.ptr<std::uint8_t>(
                        c.first_source_index + static_cast<int>(k))[x]) *
                    c.fixed_weights[k];
            }
            output_row[x] = pillow_clip8(accumulator);
        }
    }
    return output;
}

// Reproduces Pillow's 8-bit separable BILINEAR resampling semantics for mode L:
// widened filter support during downsampling and fixed-point rounding after each pass.
cv::Mat pillow_bilinear_resize_8u(
    const cv::Mat& input, int output_width, int output_height) {
    if (input.empty() || input.type() != CV_8UC1) {
        throw std::invalid_argument("Pillow-compatible resize expects a non-empty 8-bit grayscale image");
    }
    if (output_width <= 0 || output_height <= 0) {
        throw std::invalid_argument("Pillow-compatible resize dimensions must be positive");
    }

    const int width_delta = input.cols - output_width;
    const int height_delta = input.rows - output_height;
    const bool horizontal_first =
        !(height_delta > 0 && height_delta > width_delta * 2);

    if (horizontal_first) {
        const cv::Mat horizontal =
            pillow_bilinear_horizontal(input, output_width);
        return pillow_bilinear_vertical(horizontal, output_height);
    }

    const cv::Mat vertical =
        pillow_bilinear_vertical(input, output_height);
    return pillow_bilinear_horizontal(vertical, output_width);
}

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

    resized = pillow_bilinear_resize_8u(
        gray, config_.image_width, config_.image_height);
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

