#ifndef VL53L0X_H
#define VL53L0X_H

#include <cstdint>
#include <driver/i2c_master.h>

// Minimal VL53L0X polling driver (VL53L0X default 7-bit address: 0x29).
class Vl53l0x {
public:
    Vl53l0x(i2c_master_bus_handle_t i2c_bus, uint8_t address = 0x29);
    ~Vl53l0x();

    bool Init();
    // Performs one single-shot ranging and returns distance in millimeters.
    // Returns 0 and sets *ok = false on timeout/I2C error.
    uint16_t ReadRangeSingleMillimeters(bool* ok = nullptr);

private:
    struct SequenceStepEnables {
        bool tcc;
        bool msrc;
        bool dss;
        bool pre_range;
        bool final_range;
    };

    struct SequenceStepTimeouts {
        uint16_t pre_range_vcsel_period_pclks;
        uint16_t final_range_vcsel_period_pclks;
        uint16_t msrc_dss_tcc_mclks;
        uint16_t pre_range_mclks;
        uint16_t final_range_mclks;
        uint32_t msrc_dss_tcc_us;
        uint32_t pre_range_us;
        uint32_t final_range_us;
    };

    bool WriteReg(uint8_t reg, uint8_t value);
    bool WriteReg16Bit(uint8_t reg, uint16_t value);
    bool WriteRegs(uint8_t reg, const uint8_t* data, size_t length);
    bool ReadReg(uint8_t reg, uint8_t* value);
    bool ReadReg16Bit(uint8_t reg, uint16_t* value);
    bool ReadRegs(uint8_t reg, uint8_t* data, size_t length);

    bool SetSignalRateLimit(float limit_mcps);
    bool GetSpadInfo(uint8_t* count, bool* type_is_aperture);
    bool PerformSingleRefCalibration(uint8_t vhv_init_byte);

    uint32_t GetMeasurementTimingBudget();
    bool SetMeasurementTimingBudget(uint32_t budget_us);
    void GetSequenceStepEnables(SequenceStepEnables* enables);
    void GetSequenceStepTimeouts(const SequenceStepEnables* enables,
                                 SequenceStepTimeouts* timeouts);
    uint8_t GetVcselPulsePeriod(bool pre_range);

    static uint16_t DecodeTimeout(uint16_t reg_val);
    static uint16_t EncodeTimeout(uint32_t timeout_mclks);
    static uint32_t TimeoutMclksToMicroseconds(uint16_t timeout_period_mclks,
                                               uint8_t vcsel_period_pclks);
    static uint32_t TimeoutMicrosecondsToMclks(uint32_t timeout_period_us,
                                               uint8_t vcsel_period_pclks);
    static uint32_t CalcMacroPeriod(uint8_t vcsel_period_pclks);

    i2c_master_bus_handle_t i2c_bus_;
    i2c_master_dev_handle_t device_;
    uint8_t address_;
    uint8_t stop_variable_;
    uint16_t io_timeout_ms_;
    uint32_t measurement_timing_budget_us_;
};

#endif  // VL53L0X_H
