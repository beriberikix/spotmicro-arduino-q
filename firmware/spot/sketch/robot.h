// This robot: the SpotMicro for the UNO Q, with DS3218 servos on the Adafruit 16-channel shield.
//
// Leika's motion code works in its IK convention: per leg a coxa (shoulder), femur (hip) and knee angle, all zero with
// the leg hanging straight down (shoulder level, upper leg vertical, knee straight); femur positive swings the knee
// forward, knee positive folds the lower leg forward, coxa positive swings the foot outwards. MotionService multiplies
// them by JOINT_DIRECTION (joint_model.h) before they come out of getAngles(). We take those angles and map them
// to each servo through the joint model below, as Leika's servo_output.h does:
//
//     servo degrees from centre = direction * angle + center_angle
//
// The centre angles come from servo_tool's "legs straight down" pose (its `d` command), which is Leika's zero:
// shoulders 90, hips L60/R120 (servo degrees, 90 = centre). The hip directions follow from the build guide's assembly
// checks: from straight down, a left hip turning up (to 120) swings the upper leg back. The knees were checked on the
// robot: each knee is straight at its assembly angle (L180/R0, the build guide fits the horn with the leg straight) and
// folds the lower leg forward as it turns away from it. The right side is the mirror. Through this model Leika's stand pose puts the
// left hips at 115 degrees, beside the 120 the guide calls the standing angle.
//
// The shoulder directions are Leika's (the same Kooba shoulder mounts); they are checked on the robot with the jog
// command. Run that check (README) before standing the robot up with a new build or after changing this table.
#pragma once

#include <cstdint>
#include <joint_model.h>
#include <peripherals/imu/imu_math.h>

namespace robot {

// I2C addresses: the shield's PCA9685 on the header bus, the MPU-6050 on Qwiic.
constexpr uint8_t PCA9685_ADDR = 0x40;
constexpr uint8_t MPU6050_ADDR = 0x68;
constexpr uint32_t PCA9685_OSC_HZ = 25000000;  // the shield's internal oscillator, nominal (as servo_tool)
constexpr float PCA9685_PWM_HZ = 50;

// DS3218, 180-degree version: 500-2500 us over 0-180 degrees, 1500 us at the centre (90).
constexpr float SERVO_US_MIN = 500, SERVO_US_MAX = 2500, SERVO_US_CENTRE = 1500;
constexpr float SERVO_US_PER_DEG = (SERVO_US_MAX - SERVO_US_MIN) / 180.0f;

// The DS3218 turns 60 degrees in about 0.15 s at 6 V (400 deg/s, unloaded). Like Leika, the controller keeps a margin.
constexpr float SERVO_SPEED_DEG_S = 380;
// Slow moves: the jog test and the first move after the servos wake.
constexpr float SERVO_SLOW_DEG_S = 60;

// Joint order is Leika's (and servo_tool's channel map): FL, FR, RL, RR; each coxa, femur, knee. Joint i on channel i.
// Travel is in the IK convention: the servos' 0-180 through this model, the knee held short of folding fully onto
// the femur (Leika's 149, read off the Spot Micro URDF).
constexpr JointModel JOINT_MODEL = {
    // direction
    {-1, 1, 1, /* FR */ -1, -1, -1, /* RL */ 1, 1, 1, /* RR */ 1, -1, -1},
    // center_angle: servo degrees from centre at Leika's zero (legs straight down)
    {0, -30, 90, /* FR */ 0, 30, -90, /* RL */ 0, -30, 90, /* RR */ 0, 30, -90},
    // pwm_per_degree: unused here (servoUs below works in microseconds)
    0,
    // travel: coxa, femur, knee
    {{-90, 90}, {-120, 60}, {0, 149}},
};

// The IMU as the build guide fits it (Adafruit MPU-6050 at the rear left of the plate, chip side up, its Y arrow to the
// front, X to the right), from the chip's axes to Leika's body frame (x forward, y left, z up), row-major. Levelling
// (level_imu) refines it for the small tilt of a real mounting; the result is saved on Linux.
constexpr Mat3 IMU_MOUNTING = {0, 1, 0, -1, 0, 0, 0, 0, 1};

constexpr const char *JOINT_NAMES[12] = {"FL shoulder", "FL hip", "FL knee", "FR shoulder", "FR hip", "FR knee",
                                         "RL shoulder", "RL hip", "RL knee", "RR shoulder", "RR hip", "RR knee"};

}  // namespace robot
