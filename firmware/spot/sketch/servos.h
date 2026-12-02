// The twelve servos: travel limits, speed limit, trims, and the PCA9685 write. Our counterpart of Leika's
// ServoController (which carries its ESP32 settings storage), built from the same pieces: JOINT_DIRECTION and the
// travel clamp from joint_model.h, slewToward from servo_output.h.
//
// Angles in and out are servo space, as MotionService::getAngles() gives them (IK angles times JOINT_DIRECTION).
#pragma once

#include <algorithm>
#include <cmath>
#include <joint_model.h>
#include <motion.h>
#include <peripherals/drivers/pca9685.h>
#include <peripherals/servo_output.h>
#include <utils/finite.h>

#include "robot.h"

class Servos {
  public:
    static constexpr int COUNT = 12;
    // When the servos wake, the channels start one at a time, this far apart, so the supply doesn't see twelve
    // inrush currents at once (as servo_tool does).
    static constexpr int64_t STAGGER_US = 60000;
    // The longest tick the speed limit spans: after a stall the joints still move no more than this much time's worth.
    static constexpr float MAX_TICK_S = 0.02f;

    bool begin() {
        _found = _pca.begin(robot::PCA9685_OSC_HZ, robot::PCA9685_PWM_HZ);
        // Same prescale as PCA9685Driver::begin: round(osc / (4096 * rate)) - 1.
        const float prescale = std::round(robot::PCA9685_OSC_HZ / (4096.0f * robot::PCA9685_PWM_HZ)) - 1;
        _usPerCount = 1e6f * (prescale + 1) / robot::PCA9685_OSC_HZ;
        return _found;
    }
    bool found() const { return _found; }
    bool awake() const { return _awake; }

    /** Wakes the board. Channels start one by one, each jumping to its target; then they follow at the speed limit. */
    void wake(int64_t nowUs) {
        if (_awake || !_found) return;
        _pca.wakeup();
        _awake = true;
        _wokeUs = nowUs;
        for (int i = 0; i < COUNT; i++) _started[i] = false;
    }

    /** Puts the board to sleep: no pulses. DS3218s keep holding their last position until their power goes. */
    void sleep() {
        if (!_awake) return;
        _pca.sleep();
        _awake = false;
    }

    /** Targets in servo space. A target past the joint's travel is held at its end; a non-finite one is ignored. */
    void setTargets(const float angles[COUNT]) {
        for (int i = 0; i < COUNT; i++) {
            if (!isFinite(angles[i])) continue;
            const float ik = angles[i] * JOINT_DIRECTION[i];
            const float held = clampToTravel(robot::JOINT_MODEL, i, ik);
            if (held != ik) _clamped++;
            _target[i] = held * JOINT_DIRECTION[i];
        }
    }

    /** Servo degrees added to a joint, for horns that sit a little off. */
    void setTrim(int joint, float degrees) {
        if (joint >= 0 && joint < COUNT && isFinite(degrees)) _trim[joint] = std::clamp(degrees, -30.0f, 30.0f);
    }
    float trim(int joint) const { return _trim[joint]; }

    /** One tick: move each started joint toward its target, then write every channel. */
    bool update(int64_t nowUs, float dt, float speedDegS) {
        if (!_awake) return true;
        const float maxStep = speedDegS * std::clamp(dt, 0.0f, MAX_TICK_S);
        uint16_t counts[COUNT];
        for (int i = 0; i < COUNT; i++) {
            if (!_started[i]) {
                if (nowUs - _wokeUs < i * STAGGER_US) {
                    counts[i] = 0;  // off until its turn
                    continue;
                }
                _started[i] = true;
                _angle[i] = _target[i];
            } else {
                _angle[i] = slewToward(_angle[i], _target[i], maxStep);
            }
            _us[i] = servoUs(i, _angle[i]);
            counts[i] = static_cast<uint16_t>(std::lround(_us[i] / _usPerCount));
        }
        I2CBus::Timing timing;
        const bool ok = _pca.setMultiplePWM(counts, COUNT, &timing) == 0;
        _busUs = timing.transferUs;
        if (!ok) _failedWrites++;
        return ok;
    }

    /** The pulse for a joint's servo-space angle, through the joint model and the trim, inside the DS3218's range. */
    float servoUs(int joint, float angle) const {
        const float fromCentre = robot::JOINT_MODEL.direction[joint] * finiteOrZero(angle) +
                                 robot::JOINT_MODEL.center_angle[joint] + _trim[joint];
        return std::clamp(robot::SERVO_US_CENTRE + fromCentre * robot::SERVO_US_PER_DEG, robot::SERVO_US_MIN,
                          robot::SERVO_US_MAX);
    }

    const float *angles() const { return _angle; }
    const float *pulsesUs() const { return _us; }
    uint32_t clamped() const { return _clamped; }
    uint32_t failedWrites() const { return _failedWrites; }
    int64_t busUs() const { return _busUs; }
    bool allStarted() const {
        for (int i = 0; i < COUNT; i++)
            if (!_started[i]) return false;
        return true;
    }

  private:
    PCA9685Driver _pca{robot::PCA9685_ADDR};
    bool _found = false, _awake = false;
    float _usPerCount = 4.88f;
    int64_t _wokeUs = 0;
    bool _started[COUNT] = {};
    float _target[COUNT] = {};
    float _angle[COUNT] = {};
    float _trim[COUNT] = {};
    float _us[COUNT] = {};
    uint32_t _clamped = 0, _failedWrites = 0;
    int64_t _busUs = 0;
};
