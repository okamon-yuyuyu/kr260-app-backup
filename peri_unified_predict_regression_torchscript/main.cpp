#include "./aruco_detector.hpp"
#include "./camera.hpp"
#include "./command.hpp"
#include "./encoder.hpp"
#include "./protocol.hpp"
#include "./safety_logger.hpp"
#include "./wire_adjuster.hpp"
#include "./emergency_monitor.hpp"
#include "prediction_logger.hpp"
#include "torchscript_regressor.hpp"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <csignal>
#include <cmath>
#include <cstdlib>
#include <ctime>
#include <filesystem>
#include <iomanip>
#include <iostream>
#include <memory>
#include <optional>
#include <sstream>
#include <stdexcept>
#include <string>
#include <thread>

volatile std::sig_atomic_t g_stop = 0;

namespace {
namespace fs = std::filesystem;

struct Options {
    std::string model, config, experiment = "cnn_base", camera_yaml = "/home/ubuntu/yaml/camera_many.yaml";
    int camera_id = 0, max_steps = 500, torch_threads = 4, warmup = 5, stroke = 2000;
    double battery_voltage_v = 0.0;
    bool preview = false;
    std::optional<std::array<float, 4>> preview_diff;
};

void on_signal(int) { g_stop = 1; }

std::string timestamp() {
    const auto now = std::chrono::system_clock::now();
    const auto time = std::chrono::system_clock::to_time_t(now);
    std::tm tm{};
    localtime_r(&time, &tm);
    std::ostringstream s;
    s << std::put_time(&tm, "%Y%m%d_%H%M%S");
    return s.str();
}

std::string timestamp_ms() {
    const auto now = std::chrono::system_clock::now();
    const auto time = std::chrono::system_clock::to_time_t(now);
    const auto millis = std::chrono::duration_cast<std::chrono::milliseconds>(
        now.time_since_epoch()).count() % 1000;
    std::tm tm{};
    localtime_r(&time, &tm);
    std::ostringstream s;
    s << std::put_time(&tm, "%Y%m%d_%H%M%S_") << std::setw(3) << std::setfill('0') << millis;
    return s.str();
}

int parse_int(const std::string& text, const std::string& name, int lo, int hi) {
    std::size_t used = 0;
    const int v = std::stoi(text, &used);
    if (used != text.size() || v < lo || v > hi)
        throw std::invalid_argument(name + " must be in [" + std::to_string(lo) + "," + std::to_string(hi) + "]");
    return v;
}

std::array<float, 4> parse_diff_values(const std::string& text) {
    std::array<float, 4> values{};
    std::stringstream stream(text);
    std::string item;
    for (std::size_t i = 0; i < values.size(); ++i) {
        if (!std::getline(stream, item, ','))
            throw std::invalid_argument("--preview-diff requires four comma-separated values");
        std::size_t used = 0;
        values[i] = std::stof(item, &used);
        if (used != item.size() || !std::isfinite(values[i]))
            throw std::invalid_argument("--preview-diff values must be finite numbers");
    }
    if (std::getline(stream, item, ','))
        throw std::invalid_argument("--preview-diff requires exactly four values");
    return values;
}

Options parse_options(int argc, char** argv) {
    Options o;
    for (int i = 1; i < argc; ++i) {
        const std::string arg = argv[i];
        if (arg == "--help" || arg == "-h") {
            std::cout << "Usage: " << argv[0] << " --model model.pt --config model.yaml [options]\n"
                      << "  --experiment NAME   output name prefix (default cnn_base)\n"
                      << "  --camera-id N       V4L2 camera index (default 0)\n"
                      << "  --camera-yaml PATH  ArUco camera calibration YAML\n"
                      << "  --max-steps N       stop after N inference steps (default 500)\n"
                      << "  --stroke N          AXI forward stroke (default 2000)\n"
                      << "  --torch-threads N   LibTorch CPU threads (default 4)\n"
                      << "  --warmup N          model warm-up count (default 5)\n"
                      << "  --battery-voltage V measured battery voltage in volts; prompts when omitted\n"
                      << "  --preview           infer/log only; no /dev/mem or AXI access\n"
                      << "  --preview-diff A,B,C,D raw diff0..diff3 for image_diff preview\n";
            std::exit(0);
        }
        auto value = [&]() -> std::string {
            if (i + 1 >= argc) throw std::invalid_argument("missing value after " + arg);
            return argv[++i];
        };
        if (arg == "--model") o.model = value();
        else if (arg == "--config") o.config = value();
        else if (arg == "--experiment") o.experiment = value();
        else if (arg == "--camera-yaml") o.camera_yaml = value();
        else if (arg == "--camera-id") o.camera_id = parse_int(value(), arg, 0, 32);
        else if (arg == "--max-steps") o.max_steps = parse_int(value(), arg, 1, 100000);
        else if (arg == "--torch-threads") o.torch_threads = parse_int(value(), arg, 1, 64);
        else if (arg == "--warmup") o.warmup = parse_int(value(), arg, 0, 1000);
        else if (arg == "--stroke") o.stroke = parse_int(value(), arg, 1, 10000);
        else if (arg == "--battery-voltage") {
            const std::string text = value();
            std::size_t used = 0;
            const double v = std::stod(text, &used);
            if (used != text.size() || !std::isfinite(v) || v <= 0.0 || v > 100.0)
                throw std::invalid_argument("--battery-voltage must be a number in (0,100] V");
            o.battery_voltage_v = v;
        }
        else if (arg == "--preview") o.preview = true;
        else if (arg == "--preview-diff") o.preview_diff = parse_diff_values(value());
        else throw std::invalid_argument("unknown option: " + arg);
    }
    if (o.model.empty() || o.config.empty()) throw std::invalid_argument("--model and --config are required");
    if (o.experiment.empty() || o.experiment.find('/') != std::string::npos ||
        o.experiment.find("..") != std::string::npos)
        throw std::invalid_argument("unsafe --experiment name");
    return o;
}

std::string image_name(const std::string& dir, int step, int q) {
    std::ostringstream s;
    s << dir << "/frame_" << std::setw(5) << std::setfill('0') << step
      << "_q" << q << ".jpg";
    return s.str();
}

bool ask_yes(const std::string& prompt) {
    std::cout << prompt << " (y/n): " << std::flush;
    std::string answer;
    if (!(std::cin >> answer)) return false;
    return answer == "y" || answer == "Y";
}

double elapsed_ms(std::chrono::steady_clock::time_point start) {
    return std::chrono::duration<double, std::milli>(
        std::chrono::steady_clock::now() - start).count();
}

}  // namespace

int main(int argc, char** argv) {
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    std::unique_ptr<Hardware> hardware;
    EmergencyKeyMonitor emergency;
    bool command_in_flight = false;

    try {
        Options options = parse_options(argc, argv);
        if (options.battery_voltage_v <= 0.0) {
            std::cout << "Battery voltage at start [V]: " << std::flush;
            double voltage = 0.0;
            if (!(std::cin >> voltage) || !std::isfinite(voltage) || voltage <= 0.0 || voltage > 100.0)
                throw std::runtime_error("Invalid battery voltage; enter a value in (0,100] V.");
            options.battery_voltage_v = voltage;
        }
        std::cout << "Battery voltage: " << options.battery_voltage_v << " V\n";
        TorchScriptRegressor regressor(options.model, options.config,
                                       options.torch_threads, options.warmup);
        const auto& model_config = regressor.config();
        if (model_config.model_input == "image_diff" && options.preview && !options.preview_diff)
            throw std::invalid_argument("image_diff preview requires --preview-diff diff0,diff1,diff2,diff3");
        std::cout << "Loaded TorchScript regression model\n"
                  << "  method: " << model_config.method << "\n"
                  << "  model input: " << model_config.model_input << "\n"
                  << "  input: [1,3," << model_config.image_height << ',' << model_config.image_width << "]\n"
                  << "  output: [1,1] normalized stick3/100\n"
                  << "  target: stick3 in [0,100]\n"
                  << "  preview: " << (options.preview ? "yes" : "no") << "\n";

        const std::string run_dir = "data/" + timestamp() + "_" + options.experiment;
        fs::create_directories(run_dir + "/images");
        PredictionLogger logger(run_dir + "/prediction_log.csv", options.battery_voltage_v,
                                options.preview, options.stroke);

        CameraConfig camera_config;
        camera_config.device = options.camera_id;
        camera_config.rotate_cw = true; // same orientation used by the current collection application
        CameraCapture camera(camera_config);
        ArucoDetector aruco(options.camera_yaml, 0.025, 0, 300.0, 15.0);
        std::unique_ptr<EncoderReader> encoder;
        SafetyLogger* safety_logger = nullptr;
        std::unique_ptr<SafetyLogger> safety_log;

        if (!options.preview) {
            std::cout << "Live AXI inference selected. Keep a physical motor cutoff available.\n";
            hardware = std::make_unique<Hardware>();
            hardware->show_status();
            const std::array<std::uint16_t, 4> wire_targets{{725, 3453, 1650, 543}};
            hardware->prepare(100, wire_targets, 5, 20);
            WireAdjuster wire;
            if (!wire.wait_user_confirm()) throw std::runtime_error("wire adjustment interrupted");
            encoder = std::make_unique<EncoderReader>();
            encoder->set_base();
            if (!ask_yes("Confirm posture q=50, clear path, and physical motor cutoff ready; start live inference"))
                throw std::runtime_error("live inference cancelled");
            hardware->arm_axi();
            safety_log = std::make_unique<SafetyLogger>(run_dir + "/emergency_stop.csv",
                                                        options.battery_voltage_v);
            safety_logger = safety_log.get();
        }

        const bool key_enabled = emergency.start();
        if (!key_enabled) std::cerr << "warning: emergency key e unavailable; Ctrl+C is active between steps\n";
        std::cout << "Output: " << run_dir << "\n";
        if (!options.preview) std::cout << "Press e (no Enter) or Ctrl+C to request stop.\n";

        bool goal = false;
        bool run_ok = true;
        int completed_steps = 0;
        int last_q = 50;
        std::string failure_reason;

        for (int step = 0; step < options.max_steps && !g_stop && !emergency.requested(); ++step) {
            cv::Mat frame;
            if (!camera.capture(frame)) {
                if (g_stop || emergency.requested()) break;
                throw std::runtime_error("camera capture failed; no AXI command sent");
            }

            const EncoderSample encoder_sample = encoder ? encoder->sample() : EncoderSample{};
            const ArucoResult aruco_result = aruco.detect(frame);
            RegressionPrediction prediction;
            int q_sent = -1;
            std::string image_path;
            if (aruco.is_goal(aruco_result)) {
                goal = true;
                image_path = image_name(run_dir + "/images", step, -1);
                if (!camera.save_image(image_path, frame))
                    throw std::runtime_error("failed to save goal frame");
                logger.log(step, timestamp_ms(),
                           fs::path(image_path).lexically_relative(run_dir).string(), prediction, q_sent,
                           "aruco_goal_no_command", 0.0, encoder_sample, aruco_result);
                std::cout << "ArUco goal reached; no further movement command sent.\n";
                break;
            }

            std::optional<std::array<float, 4>> raw_diff;
            if (model_config.model_input == "image_diff") {
                if (encoder_sample.valid) {
                    raw_diff = std::array<float, 4>{{
                        static_cast<float>(encoder_sample.diff.enc0),
                        static_cast<float>(encoder_sample.diff.enc1),
                        static_cast<float>(encoder_sample.diff.enc2),
                        static_cast<float>(encoder_sample.diff.enc3)}};
                } else {
                    raw_diff = options.preview_diff;
                }
            }
            prediction = regressor.predict(frame, raw_diff);
            q_sent = std::clamp(static_cast<int>(std::lround(prediction.stick3_value)), 0, 100);
            image_path = image_name(run_dir + "/images", step, q_sent);
            if (!camera.save_image(image_path, frame))
                throw std::runtime_error("failed to save inference frame; command not sent");

            if (g_stop || emergency.requested()) break;
            const auto command_start = std::chrono::steady_clock::now();
            std::string status = options.preview ? "preview_only" : "sent";
            if (!options.preview) {
                command_in_flight = true;
                hardware->axi_send(q_sent, static_cast<std::uint16_t>(options.stroke));
                const bool done = hardware->axi_wait_done(10000);
                command_in_flight = !done;
                if (!done) {
                    status = "done_timeout_or_interrupted";
                    run_ok = false;
                    failure_reason = g_stop ? "ctrl_c_during_axi" : "axi_done_timeout";
                } else {
                    status = "done_signal_observed";
                    last_q = q_sent;
                    ++completed_steps;
                }
            } else {
                ++completed_steps;
            }
            logger.log(step, timestamp_ms(),
                       fs::path(image_path).lexically_relative(run_dir).string(), prediction, q_sent, status,
                       options.preview ? 0.0 : elapsed_ms(command_start),
                       encoder_sample, aruco_result);

            std::cout << "step " << (step + 1) << ": stick3=" << prediction.stick3_value
                      << " -> q=" << q_sent << " status=" << status << '\n';
            if (!run_ok) break;
            if (options.preview) std::this_thread::sleep_for(std::chrono::milliseconds(200));
        }

        emergency.stop();
        if (g_stop || emergency.requested()) {
            run_ok = false;
            failure_reason = g_stop ? "ctrl_c" : "emergency_key_e";
        }

        bool posture_reset_sent = false;
        if (goal && run_ok && !options.preview && !g_stop && !emergency.requested()) {
            std::cout << "Goal is confirmed. Keep motor control neutral and verify the robot has stopped.\n";
            if (ask_yes("After checking the robot, reset posture to q=50 with zero stroke")) {
                hardware->axi_send(50, 0);
                command_in_flight = true;
                const bool reset_done = hardware->axi_wait_done(10000);
                command_in_flight = !reset_done;
                if (!reset_done) {
                    run_ok = false;
                    failure_reason = "posture_reset_timeout";
                } else {
                    posture_reset_sent = true;
                }
            }
        }

        const bool stop_requested = g_stop || emergency.requested();
        if (!goal && !options.preview && hardware && (stop_requested || run_ok)) {
            if (command_in_flight) {
                std::cerr << "PL command completion is unconfirmed; posture reset was skipped. "
                             "Use the physical cutoff and inspect the robot.\n";
            } else {
                std::cout << "No goal was detected. Check that contact is cleared and the robot is stopped.\n";
                if (ask_yes("After confirming it is safe, reset posture to q=50 with zero stroke")) {
                    hardware->axi_send(50, 0);
                    command_in_flight = true;
                    const bool reset_done = hardware->axi_wait_done(10000);
                    command_in_flight = !reset_done;
                    if (!reset_done) {
                        run_ok = false;
                        failure_reason = "posture_reset_timeout";
                    } else {
                        posture_reset_sent = true;
                    }
                }
            }
        }

        if (safety_logger && (!run_ok || g_stop || emergency.requested())) {
            const auto state = hardware->step();
            safety_logger->log_abort(timestamp(), failure_reason.empty() ? "stopped" : failure_reason,
                                     completed_steps, state.valid ? static_cast<int>(state.id) : -1,
                                     state.valid ? static_cast<int>(state.q) : last_q,
                                     encoder ? encoder->sample() : EncoderSample{});
        }

        if (command_in_flight)
            std::cerr << "A PL command may still be active. Use the physical motor cutoff and inspect the robot.\n";
        if (!goal && !options.preview && !posture_reset_sent)
            std::cout << "No posture reset was sent. Check that the robot is stopped before recovery.\n";
        std::cout << "Finished. Completed steps: " << completed_steps
                  << ". Log: " << run_dir << "/prediction_log.csv\n";
        return run_ok ? 0 : 2;
    } catch (const std::exception& e) {
        emergency.stop();
        std::cerr << "error: " << e.what() << '\n';
        if (command_in_flight)
            std::cerr << "A PL command may still be active. Use the physical motor cutoff and inspect the robot.\n";
        return 1;
    }
}
