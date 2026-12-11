
#include "prediction_logger.hpp"

#include <iomanip>
#include <stdexcept>

namespace {
void write_enc(std::ofstream& o, const EncoderSample& sample,
               const EncoderValues& values) {
    if (!sample.valid) { o << ",,,,"; return; }
    o << values.enc0 << ',' << values.enc1 << ',' << values.enc2 << ',' << values.enc3;
}
}

PredictionLogger::PredictionLogger(const std::string& path, double battery_voltage_v,
                                   bool preview, int stroke)
    : out_(path), battery_voltage_v_(battery_voltage_v), preview_(preview), stroke_(stroke) {
    if (!out_) throw std::runtime_error("cannot create prediction log: " + path);
    out_ << "index,timestamp,mode,start_battery_voltage_v,event,id,command_name,image_path,"
            "aruco_detected,aruco_id,aruco_x_mm,aruco_y_mm,aruco_z_mm,aruco_angle_deg,"
            "rom0,rom1,rom2,rom3,stroke_right,stroke_left,stroke_up,stroke_down,"
            "stick1,stick3,raw0,raw1,raw2,raw3,raw12_0,raw12_1,raw12_2,raw12_3,"
            "diff0,diff1,diff2,diff3,pred_class_id,pred_confidence,pred_stick3,q_sent,"
            "preprocess_ms,inference_ms,total_ms,command_ms,status\n";
    out_ << std::fixed << std::setprecision(4);
}

void PredictionLogger::log(int step, const std::string& timestamp,
                           const std::string& image_path,
                           const ClassificationPrediction& p, int q_sent,
                           const std::string& status, double command_ms,
                           const EncoderSample& e, const ArucoResult& a) {
    const bool goal = status == "aruco_goal_no_command";
    const char* event = goal ? "goal" : (preview_ ? "preview" : "action");
    const char* command_name = goal ? "aruco_goal" : "stick3_classification";
    out_ << (step + 1) << ',' << timestamp << ",AXI," << battery_voltage_v_ << ','
         << event << ",," << command_name << ',' << image_path << ','
         << (a.detected ? 1 : 0) << ',' << a.id << ','
         << a.x_mm << ',' << a.y_mm << ',' << a.z_mm << ',' << a.angle_deg << ','
         << "0,0,100,100,";
    if (goal) out_ << "0,0,0,0,";
    else out_ << stroke_ << ',' << stroke_ << ",0,0,";
    out_ << "50,";
    if (q_sent >= 0) out_ << q_sent;
    out_ << ',';
    write_enc(out_, e, e.raw); out_ << ',';
    write_enc(out_, e, e.raw12); out_ << ',';
    write_enc(out_, e, e.diff); out_ << ',';
    if (q_sent >= 0) {
        out_ << p.class_id << ',' << p.confidence << ',' << p.stick3_value << ','
             << q_sent << ',' << p.preprocess_ms << ',' << p.inference_ms << ','
             << p.total_ms << ',' << command_ms << ',' << status << '\n';
    } else {
        out_ << ",,,,,,,," << status << '\n';
    }
    out_.flush();
}

