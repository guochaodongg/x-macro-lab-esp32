#include "vl53l0x.h"

#include <esp_rom_sys.h>
#include <esp_timer.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

namespace {

constexpr uint8_t kRegSysrangeStart = 0x00;
constexpr uint8_t kRegSystemSequenceConfig = 0x01;
constexpr uint8_t kRegSystemInterruptConfigGpio = 0x0A;
constexpr uint8_t kRegSystemInterruptClear = 0x0B;
constexpr uint8_t kRegResultInterruptStatus = 0x13;
constexpr uint8_t kRegResultRangeStatus = 0x14;
constexpr uint8_t kRegMsrcConfigControl = 0x60;
constexpr uint8_t kRegFinalRangeConfigMinCountRateRtnLimit = 0x44;
constexpr uint8_t kRegPreRangeConfigValidPhaseLow = 0x56;
constexpr uint8_t kRegFinalRangeConfigValidPhaseLow = 0x47;
constexpr uint8_t kRegPreRangeConfigVcselPeriod = 0x50;
constexpr uint8_t kRegFinalRangeConfigVcselPeriod = 0x70;
constexpr uint8_t kRegPreRangeConfigTimeoutMacropHi = 0x51;
constexpr uint8_t kRegFinalRangeConfigTimeoutMacropHi = 0x71;
constexpr uint8_t kRegMsrcConfigTimeoutMacrop = 0x46;
constexpr uint8_t kRegGpioHvMuxActiveHigh = 0x84;
constexpr uint8_t kRegSystemInterruptConfig = 0x0A;
constexpr uint8_t kRegIdentificationModelId = 0xC0;
constexpr uint8_t kRegGlobalConfigSpadEnablesRef0 = 0xB0;
constexpr uint8_t kRegGlobalConfigRefEnStartSelect = 0xB6;
constexpr uint8_t kRegDynamicSpadNumRequestedRefSpad = 0x4E;
constexpr uint8_t kRegDynamicSpadRefEnStartOffset = 0x4F;
constexpr uint8_t kRegPowerManagementGo1PowerForce = 0x80;
constexpr uint8_t kRegVhvConfigPadSclSdaExtsupHv = 0x89;

constexpr int kI2cTimeoutMs = 100;
constexpr int kInitPollTimeoutMs = 1000;

const uint8_t kDefaultTuningSettings[][2] = {
    {0xFF, 0x01}, {0x00, 0x00}, {0xFF, 0x00}, {0x09, 0x00}, {0x10, 0x00},
    {0x11, 0x00}, {0x24, 0x01}, {0x25, 0xFF}, {0x75, 0x00}, {0xFF, 0x01},
    {0x4E, 0x2C}, {0x48, 0x00}, {0x30, 0x20}, {0xFF, 0x00}, {0x30, 0x09},
    {0x54, 0x00}, {0x31, 0x04}, {0x32, 0x03}, {0x40, 0x83}, {0x46, 0x25},
    {0x60, 0x00}, {0x27, 0x00}, {0x50, 0x06}, {0x51, 0x00}, {0x52, 0x96},
    {0x56, 0x08}, {0x57, 0x30}, {0x61, 0x00}, {0x62, 0x00}, {0x64, 0x00},
    {0x65, 0x00}, {0x66, 0xA0}, {0xFF, 0x01}, {0x22, 0x32}, {0x47, 0x14},
    {0x49, 0xFF}, {0x4A, 0x00}, {0xFF, 0x00}, {0x7A, 0x0A}, {0x7B, 0x00},
    {0x78, 0x21}, {0xFF, 0x01}, {0x23, 0x34}, {0x42, 0x00}, {0x44, 0xFF},
    {0x45, 0x26}, {0x46, 0x05}, {0x40, 0x40}, {0x0E, 0x06}, {0x20, 0x1A},
    {0x43, 0x40}, {0xFF, 0x00}, {0x34, 0x03}, {0x35, 0x44}, {0xFF, 0x01},
    {0x31, 0x04}, {0x4B, 0x09}, {0x4C, 0x05}, {0x4D, 0x04}, {0xFF, 0x00},
    {0x44, 0x00}, {0x45, 0x20}, {0x47, 0x08}, {0x48, 0x28}, {0x67, 0x00},
    {0x70, 0x04}, {0x71, 0x01}, {0x72, 0xFE}, {0x76, 0x00}, {0x77, 0x00},
    {0xFF, 0x01}, {0x0D, 0x01}, {0xFF, 0x00}, {0x80, 0x01}, {0x01, 0xF8},
    {0xFF, 0x01}, {0x8E, 0x01}, {0x00, 0x01}, {0xFF, 0x00}, {0x80, 0x00},
};

}  // namespace

Vl53l0x::Vl53l0x(i2c_master_bus_handle_t i2c_bus, uint8_t address)
    : i2c_bus_(i2c_bus),
      device_(nullptr),
      address_(address),
      stop_variable_(0),
      io_timeout_ms_(kInitPollTimeoutMs),
      measurement_timing_budget_us_(0) {
    i2c_device_config_t device_cfg = {};
    device_cfg.dev_addr_length = I2C_ADDR_BIT_LEN_7;
    device_cfg.device_address = address;
    device_cfg.scl_speed_hz = 100000;
    i2c_master_bus_add_device(i2c_bus_, &device_cfg, &device_);
}

Vl53l0x::~Vl53l0x() {
    if (device_ != nullptr) {
        i2c_master_bus_rm_device(device_);
    }
}

bool Vl53l0x::WriteReg(uint8_t reg, uint8_t value) {
    const uint8_t buffer[2] = {reg, value};
    return device_ != nullptr &&
           i2c_master_transmit(device_, buffer, sizeof(buffer), kI2cTimeoutMs) == ESP_OK;
}

bool Vl53l0x::WriteReg16Bit(uint8_t reg, uint16_t value) {
    const uint8_t buffer[3] = {reg, static_cast<uint8_t>(value >> 8),
                               static_cast<uint8_t>(value)};
    return device_ != nullptr &&
           i2c_master_transmit(device_, buffer, sizeof(buffer), kI2cTimeoutMs) == ESP_OK;
}

bool Vl53l0x::WriteRegs(uint8_t reg, const uint8_t* data, size_t length) {
    if (device_ == nullptr || length + 1 > 16) {
        return false;
    }
    uint8_t buffer[16] = {};
    buffer[0] = reg;
    for (size_t i = 0; i < length; i++) {
        buffer[i + 1] = data[i];
    }
    return i2c_master_transmit(device_, buffer, length + 1, kI2cTimeoutMs) == ESP_OK;
}

bool Vl53l0x::ReadReg(uint8_t reg, uint8_t* value) {
    return device_ != nullptr &&
           i2c_master_transmit_receive(device_, &reg, 1, value, 1, kI2cTimeoutMs) == ESP_OK;
}

bool Vl53l0x::ReadReg16Bit(uint8_t reg, uint16_t* value) {
    if (device_ == nullptr) {
        return false;
    }
    uint8_t buffer[2] = {};
    if (i2c_master_transmit_receive(device_, &reg, 1, buffer, sizeof(buffer),
                                    kI2cTimeoutMs) != ESP_OK) {
        return false;
    }
    *value = static_cast<uint16_t>((buffer[0] << 8) | buffer[1]);
    return true;
}

bool Vl53l0x::ReadRegs(uint8_t reg, uint8_t* data, size_t length) {
    return device_ != nullptr &&
           i2c_master_transmit_receive(device_, &reg, 1, data, length, kI2cTimeoutMs) == ESP_OK;
}

bool Vl53l0x::SetSignalRateLimit(float limit_mcps) {
    if (limit_mcps < 0.0f || limit_mcps > 511.99f) {
        return false;
    }
    return WriteReg16Bit(kRegFinalRangeConfigMinCountRateRtnLimit,
                         static_cast<uint16_t>(limit_mcps * (1 << 7)));
}

uint8_t Vl53l0x::GetVcselPulsePeriod(bool pre_range) {
    uint8_t reg_val = 0;
    ReadReg(pre_range ? kRegPreRangeConfigVcselPeriod : kRegFinalRangeConfigVcselPeriod,
            &reg_val);
    return static_cast<uint8_t>((reg_val + 1) << 1);
}

uint32_t Vl53l0x::CalcMacroPeriod(uint8_t vcsel_period_pclks) {
    return ((2304UL * vcsel_period_pclks * 1655) + 500) / 1000;
}

uint16_t Vl53l0x::DecodeTimeout(uint16_t reg_val) {
    return static_cast<uint16_t>(
        (static_cast<uint32_t>(reg_val & 0x00FF) << ((reg_val & 0xFF00) >> 8)) + 1);
}

uint16_t Vl53l0x::EncodeTimeout(uint32_t timeout_mclks) {
    if (timeout_mclks == 0) {
        return 0;
    }
    uint32_t ls_byte = timeout_mclks - 1;
    uint16_t ms_byte = 0;
    while ((ls_byte & 0xFFFFFF00UL) > 0) {
        ls_byte >>= 1;
        ms_byte++;
    }
    return static_cast<uint16_t>((ms_byte << 8) | (ls_byte & 0xFF));
}

uint32_t Vl53l0x::TimeoutMclksToMicroseconds(uint16_t timeout_period_mclks,
                                             uint8_t vcsel_period_pclks) {
    const uint32_t macro_period_ns = CalcMacroPeriod(vcsel_period_pclks);
    return (static_cast<uint32_t>(timeout_period_mclks) * macro_period_ns + 500) / 1000;
}

uint32_t Vl53l0x::TimeoutMicrosecondsToMclks(uint32_t timeout_period_us,
                                             uint8_t vcsel_period_pclks) {
    const uint32_t macro_period_ns = CalcMacroPeriod(vcsel_period_pclks);
    return (timeout_period_us * 1000 + macro_period_ns / 2) / macro_period_ns;
}

void Vl53l0x::GetSequenceStepEnables(SequenceStepEnables* enables) {
    uint8_t sequence_config = 0;
    ReadReg(kRegSystemSequenceConfig, &sequence_config);
    enables->tcc = (sequence_config >> 4) & 0x1;
    enables->dss = (sequence_config >> 3) & 0x1;
    enables->msrc = (sequence_config >> 2) & 0x1;
    enables->pre_range = (sequence_config >> 6) & 0x1;
    enables->final_range = (sequence_config >> 7) & 0x1;
}

void Vl53l0x::GetSequenceStepTimeouts(const SequenceStepEnables* enables,
                                      SequenceStepTimeouts* timeouts) {
    timeouts->pre_range_vcsel_period_pclks = GetVcselPulsePeriod(true);
    uint8_t msrc_macrop = 0;
    ReadReg(kRegMsrcConfigTimeoutMacrop, &msrc_macrop);
    timeouts->msrc_dss_tcc_mclks = static_cast<uint16_t>(msrc_macrop + 1);
    timeouts->msrc_dss_tcc_us = TimeoutMclksToMicroseconds(
        timeouts->msrc_dss_tcc_mclks, timeouts->pre_range_vcsel_period_pclks);

    uint16_t pre_range_timeout = 0;
    ReadReg16Bit(kRegPreRangeConfigTimeoutMacropHi, &pre_range_timeout);
    timeouts->pre_range_mclks = DecodeTimeout(pre_range_timeout);
    timeouts->pre_range_us = TimeoutMclksToMicroseconds(
        timeouts->pre_range_mclks, timeouts->pre_range_vcsel_period_pclks);

    timeouts->final_range_vcsel_period_pclks = GetVcselPulsePeriod(false);
    uint16_t final_range_timeout = 0;
    ReadReg16Bit(kRegFinalRangeConfigTimeoutMacropHi, &final_range_timeout);
    timeouts->final_range_mclks = DecodeTimeout(final_range_timeout);
    if (enables->pre_range) {
        timeouts->final_range_mclks -= timeouts->pre_range_mclks;
    }
    timeouts->final_range_us = TimeoutMclksToMicroseconds(
        timeouts->final_range_mclks, timeouts->final_range_vcsel_period_pclks);
}

uint32_t Vl53l0x::GetMeasurementTimingBudget() {
    constexpr uint16_t kStartOverhead = 1910;
    constexpr uint16_t kEndOverhead = 960;
    constexpr uint16_t kMsrcOverhead = 660;
    constexpr uint16_t kTccOverhead = 590;
    constexpr uint16_t kDssOverhead = 690;
    constexpr uint16_t kPreRangeOverhead = 660;
    constexpr uint16_t kFinalRangeOverhead = 550;

    SequenceStepEnables enables = {};
    SequenceStepTimeouts timeouts = {};
    uint32_t budget_us = kStartOverhead + kEndOverhead;
    GetSequenceStepEnables(&enables);
    GetSequenceStepTimeouts(&enables, &timeouts);

    if (enables.tcc) {
        budget_us += timeouts.msrc_dss_tcc_us + kTccOverhead;
    }
    if (enables.dss) {
        budget_us += 2 * (timeouts.msrc_dss_tcc_us + kDssOverhead);
    } else if (enables.msrc) {
        budget_us += timeouts.msrc_dss_tcc_us + kMsrcOverhead;
    }
    if (enables.pre_range) {
        budget_us += timeouts.pre_range_us + kPreRangeOverhead;
    }
    if (enables.final_range) {
        budget_us += timeouts.final_range_us + kFinalRangeOverhead;
    }
    measurement_timing_budget_us_ = budget_us;
    return budget_us;
}

bool Vl53l0x::SetMeasurementTimingBudget(uint32_t budget_us) {
    constexpr uint16_t kStartOverhead = 1910;
    constexpr uint16_t kEndOverhead = 960;
    constexpr uint16_t kMsrcOverhead = 660;
    constexpr uint16_t kTccOverhead = 590;
    constexpr uint16_t kDssOverhead = 690;
    constexpr uint16_t kPreRangeOverhead = 660;
    constexpr uint16_t kFinalRangeOverhead = 550;

    SequenceStepEnables enables = {};
    SequenceStepTimeouts timeouts = {};
    uint32_t used_budget_us = kStartOverhead + kEndOverhead;
    GetSequenceStepEnables(&enables);
    GetSequenceStepTimeouts(&enables, &timeouts);

    if (enables.tcc) {
        used_budget_us += timeouts.msrc_dss_tcc_us + kTccOverhead;
    }
    if (enables.dss) {
        used_budget_us += 2 * (timeouts.msrc_dss_tcc_us + kDssOverhead);
    } else if (enables.msrc) {
        used_budget_us += timeouts.msrc_dss_tcc_us + kMsrcOverhead;
    }
    if (enables.pre_range) {
        used_budget_us += timeouts.pre_range_us + kPreRangeOverhead;
    }
    if (enables.final_range) {
        used_budget_us += kFinalRangeOverhead;
        if (used_budget_us > budget_us) {
            return false;
        }
        uint32_t final_range_timeout_us = budget_us - used_budget_us;
        uint32_t final_range_timeout_mclks = TimeoutMicrosecondsToMclks(
            final_range_timeout_us, timeouts.final_range_vcsel_period_pclks);
        if (enables.pre_range) {
            final_range_timeout_mclks += timeouts.pre_range_mclks;
        }
        if (!WriteReg16Bit(kRegFinalRangeConfigTimeoutMacropHi,
                           EncodeTimeout(final_range_timeout_mclks))) {
            return false;
        }
        measurement_timing_budget_us_ = budget_us;
    }
    return true;
}

bool Vl53l0x::GetSpadInfo(uint8_t* count, bool* type_is_aperture) {
    uint8_t tmp = 0;
    uint8_t reg = 0;
    if (!WriteReg(0x80, 0x01) || !WriteReg(0xFF, 0x01) || !WriteReg(0x00, 0x00) ||
        !WriteReg(0xFF, 0x06) || !ReadReg(0x83, &reg) || !WriteReg(0x83, reg | 0x04) ||
        !WriteReg(0xFF, 0x07) || !WriteReg(0x81, 0x01) || !WriteReg(0x80, 0x01) ||
        !WriteReg(0x94, 0x6b) || !WriteReg(0x83, 0x00)) {
        return false;
    }

    const int64_t deadline = esp_timer_get_time() + io_timeout_ms_ * 1000LL;
    while (true) {
        if (!ReadReg(0x83, &reg)) {
            return false;
        }
        if (reg != 0x00) {
            break;
        }
        if (esp_timer_get_time() > deadline) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    if (!WriteReg(0x83, 0x01) || !ReadReg(0x92, &tmp)) {
        return false;
    }
    *count = tmp & 0x7f;
    *type_is_aperture = (tmp >> 7) & 0x01;

    if (!WriteReg(0x81, 0x00) || !WriteReg(0xFF, 0x06) || !ReadReg(0x83, &reg) ||
        !WriteReg(0x83, reg & ~0x04) || !WriteReg(0xFF, 0x01) || !WriteReg(0x00, 0x01) ||
        !WriteReg(0xFF, 0x00) || !WriteReg(0x80, 0x00)) {
        return false;
    }
    return true;
}

bool Vl53l0x::PerformSingleRefCalibration(uint8_t vhv_init_byte) {
    if (!WriteReg(kRegSysrangeStart, 0x01 | vhv_init_byte)) {
        return false;
    }
    const int64_t deadline = esp_timer_get_time() + io_timeout_ms_ * 1000LL;
    while (true) {
        uint8_t status = 0;
        if (!ReadReg(kRegResultInterruptStatus, &status)) {
            return false;
        }
        if ((status & 0x07) != 0) {
            break;
        }
        if (esp_timer_get_time() > deadline) {
            return false;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }
    if (!WriteReg(kRegSystemInterruptClear, 0x01)) {
        return false;
    }
    return WriteReg(kRegSysrangeStart, 0x00);
}

bool Vl53l0x::Init() {
    if (device_ == nullptr) {
        return false;
    }
    uint8_t model_id = 0;
    if (!ReadReg(kRegIdentificationModelId, &model_id) || model_id != 0xEE) {
        return false;
    }

    uint8_t reg = 0;
    if (!ReadReg(kRegVhvConfigPadSclSdaExtsupHv, &reg) ||
        !WriteReg(kRegVhvConfigPadSclSdaExtsupHv, reg | 0x01)) {
        return false;
    }

    // VL53L0X_DataInit
    if (!WriteReg(0x88, 0x00) || !WriteReg(0x80, 0x01) || !WriteReg(0xFF, 0x01) ||
        !WriteReg(0x00, 0x00) || !ReadReg(0x91, &stop_variable_) ||
        !WriteReg(0x00, 0x01) || !WriteReg(0xFF, 0x00) || !WriteReg(0x80, 0x00)) {
        return false;
    }
    if (!ReadReg(kRegMsrcConfigControl, &reg) ||
        !WriteReg(kRegMsrcConfigControl, reg | 0x12) || !SetSignalRateLimit(0.25f) ||
        !WriteReg(kRegSystemSequenceConfig, 0xFF)) {
        return false;
    }

    // VL53L0X_StaticInit
    uint8_t spad_count = 0;
    bool spad_type_is_aperture = false;
    if (!GetSpadInfo(&spad_count, &spad_type_is_aperture)) {
        return false;
    }

    uint8_t ref_spad_map[6] = {};
    if (!ReadRegs(kRegGlobalConfigSpadEnablesRef0, ref_spad_map, sizeof(ref_spad_map)) ||
        !WriteReg(0xFF, 0x01) || !WriteReg(kRegDynamicSpadRefEnStartOffset, 0x00) ||
        !WriteReg(kRegDynamicSpadNumRequestedRefSpad, 0x2C) || !WriteReg(0xFF, 0x00) ||
        !WriteReg(kRegGlobalConfigRefEnStartSelect, 0xB4)) {
        return false;
    }
    const uint8_t first_spad_to_enable = spad_type_is_aperture ? 12 : 0;
    uint8_t spads_enabled = 0;
    for (uint8_t i = 0; i < 48; i++) {
        if (i < first_spad_to_enable || spads_enabled == spad_count) {
            ref_spad_map[i / 8] &= ~(1 << (i % 8));
        } else if ((ref_spad_map[i / 8] >> (i % 8)) & 0x1) {
            spads_enabled++;
        }
    }
    if (!WriteRegs(kRegGlobalConfigSpadEnablesRef0, ref_spad_map, sizeof(ref_spad_map))) {
        return false;
    }

    for (const auto& setting : kDefaultTuningSettings) {
        if (!WriteReg(setting[0], setting[1])) {
            return false;
        }
    }

    if (!WriteReg(kRegSystemInterruptConfigGpio, 0x04) ||
        !ReadReg(kRegGpioHvMuxActiveHigh, &reg) ||
        !WriteReg(kRegGpioHvMuxActiveHigh, reg & ~0x10) ||
        !WriteReg(kRegSystemInterruptClear, 0x01)) {
        return false;
    }

    measurement_timing_budget_us_ = GetMeasurementTimingBudget();
    if (!WriteReg(kRegSystemSequenceConfig, 0xE8) ||
        !SetMeasurementTimingBudget(measurement_timing_budget_us_)) {
        return false;
    }

    // VL53L0X_PerformRefCalibration
    if (!WriteReg(kRegSystemSequenceConfig, 0x01) || !PerformSingleRefCalibration(0x40) ||
        !WriteReg(kRegSystemSequenceConfig, 0x02) || !PerformSingleRefCalibration(0x00) ||
        !WriteReg(kRegSystemSequenceConfig, 0xE8)) {
        return false;
    }
    return true;
}

uint16_t Vl53l0x::ReadRangeSingleMillimeters(bool* ok) {
    if (ok != nullptr) {
        *ok = false;
    }
    if (device_ == nullptr) {
        return 0;
    }

    if (!WriteReg(0x80, 0x01) || !WriteReg(0xFF, 0x01) || !WriteReg(0x00, 0x00) ||
        !WriteReg(0x91, stop_variable_) || !WriteReg(0x00, 0x01) ||
        !WriteReg(0xFF, 0x00) || !WriteReg(0x80, 0x00) ||
        !WriteReg(kRegSysrangeStart, 0x01)) {
        return 0;
    }

    const int64_t start_deadline = esp_timer_get_time() + io_timeout_ms_ * 1000LL;
    while (true) {
        uint8_t start_reg = 0;
        if (!ReadReg(kRegSysrangeStart, &start_reg)) {
            return 0;
        }
        if ((start_reg & 0x01) == 0) {
            break;
        }
        if (esp_timer_get_time() > start_deadline) {
            return 0;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    const int64_t ready_deadline = esp_timer_get_time() + io_timeout_ms_ * 1000LL;
    while (true) {
        uint8_t status = 0;
        if (!ReadReg(kRegResultInterruptStatus, &status)) {
            return 0;
        }
        if ((status & 0x07) != 0) {
            break;
        }
        if (esp_timer_get_time() > ready_deadline) {
            return 0;
        }
        vTaskDelay(pdMS_TO_TICKS(1));
    }

    uint16_t range = 0;
    if (!ReadReg16Bit(kRegResultRangeStatus + 10, &range) ||
        !WriteReg(kRegSystemInterruptClear, 0x01)) {
        return 0;
    }
    if (ok != nullptr) {
        *ok = true;
    }
    return range;
}
