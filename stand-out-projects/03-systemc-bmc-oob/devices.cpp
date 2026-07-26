/*
 * devices.cpp - behavior for the SystemC peripherals (project #3).
 */
#include "devices.h"

/* ---------------- TemperatureSensor ---------------- */

TemperatureSensor::TemperatureSensor(sc_module_name name)
    : SpiPeripheral(name)
{
    /* Update the reading on every rising clock edge. */
    SC_METHOD(update);
    sensitive << clk.pos();
    dont_initialize();
}

void TemperatureSensor::update()
{
    /* Model a temperature that oscillates between ~30C and ~50C. */
    temp_c_ += dir_;
    if (temp_c_ >= 50) dir_ = -1;
    if (temp_c_ <= 30) dir_ = +1;
}

uint8_t TemperatureSensor::read_reg(uint8_t addr)
{
    switch (addr) {
    case REG_ID:     return CHIP_ID;
    case REG_TEMP:   return temp_c_;
    case REG_STATUS: return (temp_c_ >= 45) ? 0x01 /* OVERTEMP */ : 0x00;
    default:         return 0xFF;
    }
}

void TemperatureSensor::write_reg(uint8_t /*addr*/, uint8_t /*val*/)
{
    /* Sensor registers are read-only; ignore writes. */
}

/* ---------------- PowerController ---------------- */

uint8_t PowerController::read_reg(uint8_t addr)
{
    switch (addr) {
    case REG_ID:    return CHIP_ID;
    case REG_STATE: return power_state_;
    default:        return 0xFF;
    }
}

void PowerController::write_reg(uint8_t addr, uint8_t val)
{
    if (addr != REG_CMD)
        return;
    switch (val) {
    case CMD_OFF:
        power_state_ = 0;
        std::cout << "  [PowerController] rail OFF\n";
        break;
    case CMD_ON:
        power_state_ = 1;
        std::cout << "  [PowerController] rail ON\n";
        break;
    case CMD_RESET:
        std::cout << "  [PowerController] reset pulse (OFF->ON)\n";
        power_state_ = 1;
        break;
    default:
        break;
    }
}
