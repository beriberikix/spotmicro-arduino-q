#pragma once
// UNO Q replacement for Leika's peripherals/i2c_bus.h, with the same interface the drivers use
// (I2CBus::instance().writeReg / readReg / writeBytes / probe / scan), backed by Arduino's Wire.
//
// Leika has one bus. The UNO Q build has two: the servo shield's PCA9685 on the UNO header's I2C (Wire) and the IMU
// on the Qwiic connector. Each address is routed to the bus it was found on (route()), defaulting to `primary`.
#include <Arduino.h>
#include <Wire.h>
#include <esp_err.h>
#include <esp_log.h>
#include <esp_timer.h>
#include <zephyr/kernel.h>
#include <cstdint>
#include <vector>

class I2CBus {
  public:
    static I2CBus &instance() {
        static I2CBus inst;
        return inst;
    }
    static constexpr uint32_t MAX_FREQUENCY = 400000;

    struct Timing {
        int64_t waitUs = 0;
        int64_t transferUs = 0;
    };
    struct DeviceErrors {
        uint8_t address;
        uint32_t nacks;
        uint32_t timeouts;
    };

    /** Starts both buses. */
    esp_err_t begin(TwoWire &primary, TwoWire &secondary, uint32_t freq = MAX_FREQUENCY) {
        Lock lock(_mutex);
        _primary = &primary;
        _secondary = &secondary;
        _freq = freq < MAX_FREQUENCY ? freq : MAX_FREQUENCY;
        primary.begin();
        primary.setClock(_freq);
        secondary.begin();
        secondary.setClock(_freq);
        _initialized = true;
        return ESP_OK;
    }
    bool isInitialized() const { return _initialized; }

    /** Sends an address to the bus it answers on: the primary unless only the secondary has it. */
    void route(uint8_t addr) {
        Lock lock(_mutex);
        if (!_initialized || addr >= 128) return;
        _onSecondary[addr] = !answers(*_primary, addr) && answers(*_secondary, addr);
    }

    esp_err_t writeBytes(uint8_t addr, const uint8_t *data, size_t len) {
        return writeReg(addr, data[0], len > 1 ? data + 1 : nullptr, len - 1);
    }
    esp_err_t writeReg(uint8_t addr, uint8_t reg, const uint8_t *data, size_t len, Timing *timing = nullptr) {
        const int64_t start = esp_timer_get_time();
        Lock lock(_mutex);
        const int64_t locked = esp_timer_get_time();
        if (!_initialized) return ESP_ERR_INVALID_STATE;
        TwoWire &wire = busFor(addr);
        wire.beginTransmission(addr);
        wire.write(reg);
        if (data && len) wire.write(data, len);
        const uint8_t status = wire.endTransmission();
        if (timing) {
            timing->waitUs = locked - start;
            timing->transferUs = esp_timer_get_time() - locked;
        }
        return result(addr, status);
    }
    esp_err_t readReg(uint8_t addr, uint8_t reg, uint8_t *data, size_t len) {
        Lock lock(_mutex);
        if (!_initialized) return ESP_ERR_INVALID_STATE;
        TwoWire &wire = busFor(addr);
        wire.beginTransmission(addr);
        wire.write(reg);
        const uint8_t status = wire.endTransmission(false);
        if (status != 0) return result(addr, status);
        if (wire.requestFrom(addr, len) != len) return result(addr, 2);
        for (size_t i = 0; i < len; i++) data[i] = wire.read();
        return ESP_OK;
    }
    bool probe(uint8_t addr) {
        Lock lock(_mutex);
        if (!_initialized) return false;
        return answers(busFor(addr), addr);
    }
    std::vector<uint8_t> scan(uint8_t lower = 1, uint8_t upper = 127) {
        std::vector<uint8_t> devices;
        for (uint8_t addr = lower; addr < upper; addr++)
            if (probe(addr)) devices.push_back(addr);
        return devices;
    }
    std::vector<DeviceErrors> errors() {
        Lock lock(_mutex);
        std::vector<DeviceErrors> devices;
        for (uint8_t a = 0; a < 128; a++)
            if (_nacks[a] || _timeouts[a]) devices.push_back({a, _nacks[a], _timeouts[a]});
        return devices;
    }
    uint32_t recoveries() { return 0; }
    uint32_t freq() const { return _freq; }

  private:
    struct Lock {
        explicit Lock(k_mutex &m) : _m(m) { k_mutex_lock(&_m, K_FOREVER); }
        ~Lock() { k_mutex_unlock(&_m); }
        k_mutex &_m;
    };
    I2CBus() { k_mutex_init(&_mutex); }
    I2CBus(const I2CBus &) = delete;
    I2CBus &operator=(const I2CBus &) = delete;

    static bool answers(TwoWire &wire, uint8_t addr) {
        wire.beginTransmission(addr);
        return wire.endTransmission() == 0;
    }
    TwoWire &busFor(uint8_t addr) { return addr < 128 && _onSecondary[addr] ? *_secondary : *_primary; }
    esp_err_t result(uint8_t addr, uint8_t status) {
        if (status == 0) return ESP_OK;
        if (addr < 128) (status == 5 ? _timeouts[addr] : _nacks[addr])++;
        return status == 5 ? ESP_ERR_TIMEOUT : ESP_FAIL;
    }

    k_mutex _mutex;
    TwoWire *_primary = nullptr;
    TwoWire *_secondary = nullptr;
    uint32_t _freq = MAX_FREQUENCY;
    bool _initialized = false;
    bool _onSecondary[128] = {};
    uint32_t _nacks[128] = {};
    uint32_t _timeouts[128] = {};
};
