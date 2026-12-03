#include "ina226.h"

#include <cmath>

#include "esp_log.h"
#include "freertos/FreeRTOS.h"
#include "freertos/task.h"

namespace Battery {
namespace {

constexpr const char* kTag = "ina226";

constexpr uint8_t kRegConfig = 0x00;
constexpr uint8_t kRegShunt = 0x01;
constexpr uint8_t kRegBus = 0x02;
constexpr uint8_t kRegCurrent = 0x04;
constexpr uint8_t kRegCalibration = 0x05;
constexpr uint8_t kRegManufacturer = 0xFE;
constexpr uint8_t kRegDie = 0xFF;

constexpr uint16_t kManufacturerTi = 0x5449;  // "TI"
constexpr uint16_t kDieIna226 = 0x2260;

// 0x4527 = AVG=010 (16 samples), VBUSCT=100 (1.1 ms), VSHCT=100 (1.1 ms),
// MODE=111 (continuous shunt and bus). One averaged round therefore takes
// 16 * (1.1 + 1.1) ms = 35.2 ms. Averaging matters here: a 10 mOhm shunt at a
// few hundred mA produces only a handful of shunt LSBs, so a single conversion
// would be mostly noise.
constexpr uint16_t kConfigDefault = 0x4527;
constexpr uint32_t kConversionMs = 40;  // one averaged round plus margin

constexpr float kBusLsbV = 0.00125f;      // 1.25 mV
constexpr float kShuntLsbV = 0.0000025f;  // 2.5 uV
constexpr float kCalibrationFactor = 0.00512f;
constexpr int kI2cTimeoutMs = 50;

}  // namespace

Ina226::~Ina226() { close(); }

void Ina226::close() {
    if (device_) i2c_master_bus_rm_device(device_);
    device_ = nullptr;
}

esp_err_t Ina226::write16(uint8_t reg, uint16_t value) {
    if (!device_) return ESP_ERR_INVALID_STATE;
    const uint8_t frame[3] = {reg, static_cast<uint8_t>(value >> 8),
                              static_cast<uint8_t>(value)};
    return i2c_master_transmit(device_, frame, sizeof(frame), kI2cTimeoutMs);
}

esp_err_t Ina226::read16(uint8_t reg, uint16_t& value) {
    if (!device_) return ESP_ERR_INVALID_STATE;
    uint8_t bytes[2] = {};
    const esp_err_t result =
        i2c_master_transmit_receive(device_, &reg, 1, bytes, sizeof(bytes), kI2cTimeoutMs);
    if (result != ESP_OK) return result;
    value = static_cast<uint16_t>((bytes[0] << 8) | bytes[1]);
    return ESP_OK;
}

esp_err_t Ina226::readSigned16(uint8_t reg, int16_t& value) {
    uint16_t raw = 0;
    const esp_err_t result = read16(reg, raw);
    value = static_cast<int16_t>(raw);
    return result;
}

esp_err_t Ina226::begin(i2c_master_bus_handle_t bus, uint8_t address, float shunt_ohms,
                        float max_current_a) {
    if (!bus || device_) return ESP_ERR_INVALID_STATE;
    if (shunt_ohms <= 0 || max_current_a <= 0) return ESP_ERR_INVALID_ARG;

    esp_err_t result = i2c_master_probe(bus, address, kI2cTimeoutMs);
    if (result != ESP_OK) return result;

    i2c_device_config_t config{};
    config.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    config.device_address = address;
    config.scl_speed_hz = 100000;
    result = i2c_master_bus_add_device(bus, &config, &device_);
    if (result != ESP_OK) return result;

    uint16_t manufacturer = 0;
    uint16_t die = 0;
    result = read16(kRegManufacturer, manufacturer);
    if (result == ESP_OK) result = read16(kRegDie, die);
    if (result != ESP_OK || manufacturer != kManufacturerTi || die != kDieIna226) {
        ESP_LOGW(kTag, "ID mismatch: mfr=0x%04X die=0x%04X (%s)", static_cast<unsigned>(manufacturer), static_cast<unsigned>(die),
                 esp_err_to_name(result));
        close();
        return result == ESP_OK ? ESP_ERR_NOT_FOUND : result;
    }

    // Current_LSB = expected full scale / 2^15, then CAL = 0.00512 / (LSB * R).
    // With 5 A over 10 mOhm the LSB is ~153 uA and CAL = 3355, which keeps the
    // 16-bit current register meaningful at trickle-charge currents too.
    current_lsb_a_ = max_current_a / 32768.0f;
    const long calibration =
        std::lround(static_cast<double>(kCalibrationFactor / (current_lsb_a_ * shunt_ohms)));
    if (calibration <= 0 || calibration > 0x7FFF) {
        ESP_LOGE(kTag, "calibration out of range: %ld", calibration);
        close();
        return ESP_ERR_INVALID_ARG;
    }

    result = write16(kRegConfig, kConfigDefault);
    if (result == ESP_OK) result = write16(kRegCalibration, static_cast<uint16_t>(calibration));
    if (result != ESP_OK) {
        ESP_LOGE(kTag, "configuration write failed: %s", esp_err_to_name(result));
        close();
        return result;
    }
    uint16_t readback = 0;
    result = read16(kRegCalibration, readback);
    if (result != ESP_OK || readback != static_cast<uint16_t>(calibration)) {
        ESP_LOGE(kTag, "calibration readback 0x%04X != 0x%04lX (%s)", readback, static_cast<unsigned long>(calibration),
                 esp_err_to_name(result));
        close();
        return result == ESP_OK ? ESP_ERR_INVALID_RESPONSE : result;
    }

    ESP_LOGI(kTag, "0x%02X ready: %.0f mOhm shunt, %.3f mA/LSB, CAL=%ld", static_cast<unsigned>(address),
             static_cast<double>(shunt_ohms * 1000.0f),
             static_cast<double>(current_lsb_a_ * 1000.0f), calibration);

    // The output registers still hold their reset value until the first averaged
    // round finishes, so an immediate read reports 0 V / 0 A as if the pack were
    // empty. Wait one conversion here; it costs 40 ms of boot and makes every
    // later poll a real measurement.
    vTaskDelay(pdMS_TO_TICKS(kConversionMs));
    return ESP_OK;
}

esp_err_t Ina226::read(Reading& out) {
    uint16_t bus_raw = 0;
    int16_t shunt_raw = 0;
    int16_t current_raw = 0;
    // The on-chip power register is unsigned and only valid while current and
    // bus come from the same conversion. Deriving power here keeps the sign for
    // discharge and saves one register round-trip on the shared bus.
    esp_err_t result = read16(kRegBus, bus_raw);
    if (result == ESP_OK) result = readSigned16(kRegShunt, shunt_raw);
    if (result == ESP_OK) result = readSigned16(kRegCurrent, current_raw);
    if (result != ESP_OK) return result;

    out.bus_voltage_v = static_cast<float>(bus_raw) * kBusLsbV;
    out.shunt_voltage_mv = static_cast<float>(shunt_raw) * kShuntLsbV * 1000.0f;
    out.current_a = static_cast<float>(current_raw) * current_lsb_a_;
    out.power_w = out.bus_voltage_v * out.current_a;
    return ESP_OK;
}

}  // namespace Battery
