
#ifndef PREDICTION_LOGGER_HPP
#define PREDICTION_LOGGER_HPP

#include "torchscript_classifier.hpp"
#include "aruco_detector.hpp"
#include "encoder.hpp"

#include <fstream>
#include <string>

class PredictionLogger {
public:
    PredictionLogger(const std::string& path, double battery_voltage_v,
                     bool preview, int stroke);
    void log(int step, const std::string& timestamp,
             const std::string& image_path,
             const ClassificationPrediction& prediction, int q_sent,
             const std::string& status, double command_ms,
             const EncoderSample& encoder, const ArucoResult& aruco);
private:
    std::ofstream out_;
    double battery_voltage_v_;
    bool preview_;
    int stroke_;
};

#endif

