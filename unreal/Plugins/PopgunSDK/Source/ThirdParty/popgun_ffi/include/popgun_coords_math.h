#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

struct PopgunVec3d {
    double x;
    double y;
    double z;
};

struct PopgunVec3f {
    float x;
    float y;
    float z;
};

struct PopgunEulerDeg {
    float pitch_deg;
    float yaw_deg;
    float roll_deg;
};

struct PopgunFpsAngles {
    int16_t yaw_mrad;
    int16_t pitch_mrad;
};

inline constexpr double POPGUN_PI = 3.14159265358979323846;

inline PopgunVec3d popgun_server_to_ue_pos_cm(float sx, float sy, float sz) {
    return PopgunVec3d{
        -static_cast<double>(sz) * 100.0,
        static_cast<double>(sx) * 100.0,
        static_cast<double>(sy) * 100.0
    };
}

inline PopgunVec3f popgun_ue_to_server_pos_m(double ux, double uy, double uz) {
    return PopgunVec3f{
        static_cast<float>(uy * 0.01),
        static_cast<float>(uz * 0.01),
        static_cast<float>(-ux * 0.01)
    };
}

inline PopgunVec3d popgun_server_to_ue_dir(float sx, float sy, float sz) {
    return PopgunVec3d{
        -static_cast<double>(sz),
        static_cast<double>(sx),
        static_cast<double>(sy)
    };
}

inline PopgunVec3f popgun_ue_to_server_dir(double ux, double uy, double uz) {
    return PopgunVec3f{
        static_cast<float>(uy),
        static_cast<float>(uz),
        static_cast<float>(-ux)
    };
}

inline PopgunVec3f popgun_ue_to_space_thrust(double ux, double uy, double uz) {
    return PopgunVec3f{
        static_cast<float>(uy),
        static_cast<float>(uz),
        static_cast<float>(ux)
    };
}

inline double popgun_server_radius_to_ue_cm(float radius_m) {
    return static_cast<double>(radius_m) * 100.0;
}

inline PopgunEulerDeg popgun_server_angles_to_ue_deg(float yaw_rad, float pitch_rad) {
    constexpr float RadToDeg = static_cast<float>(180.0 / POPGUN_PI);
    return PopgunEulerDeg{
        pitch_rad * RadToDeg,
        yaw_rad * RadToDeg,
        0.0f
    };
}

inline PopgunFpsAngles popgun_ue_angles_to_fps_mrad(double ue_yaw_deg, double ue_pitch_deg) {
    double wrapped_yaw = std::fmod(ue_yaw_deg + 180.0, 360.0);
    if (wrapped_yaw <= 0.0) {
        wrapped_yaw += 360.0;
    }
    wrapped_yaw -= 180.0;

    const double clamped_pitch = std::clamp(ue_pitch_deg, -89.9, 89.9);
    constexpr double DegToMrad = (POPGUN_PI / 180.0) * 1000.0;

    const long yaw_rounded = std::lround(wrapped_yaw * DegToMrad);
    const long pitch_rounded = std::lround(clamped_pitch * DegToMrad);

    return PopgunFpsAngles{
        static_cast<int16_t>(std::clamp(yaw_rounded, -32767L, 32767L)),
        static_cast<int16_t>(std::clamp(pitch_rounded, -32767L, 32767L))
    };
}
