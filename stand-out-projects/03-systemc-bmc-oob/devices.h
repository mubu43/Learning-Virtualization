/*
 * devices.h - SystemC hardware models for the managed system (project #3).
 *
 * Two clocked peripherals sit on the SPI bus and are polled by the BMC:
 *   - TemperatureSensor : reports a temperature that drifts every clock tick
 *   - PowerController   : models a power rail the BMC can turn on/off/reset
 *
 * Both derive from SpiPeripheral, which implements the shared SPI byte FSM and
 * a small register file. Concrete devices only supply register behavior.
 */
#ifndef DEVICES_H
#define DEVICES_H

#include <systemc.h>
#include "spi_bus.h"

/* ------------------------------------------------------------------ */
/* Base peripheral: SPI byte FSM + register read/write hooks           */
/* ------------------------------------------------------------------ */
class SpiPeripheral : public sc_module, public spi_slave_if {
public:
    SpiPeripheral(sc_module_name name) : sc_module(name) {}

    /* spi_slave_if implementation (the byte-level protocol FSM). */
    void spi_select(bool sel) override
    {
        selected_ = sel;
        byte_index_ = 0;          /* every transaction starts fresh */
    }

    uint8_t spi_transfer(uint8_t mosi) override
    {
        if (!selected_)
            return 0xFF;

        uint8_t miso = 0xFF;
        if (byte_index_ == 0) {
            /* Command byte: latch direction + address. */
            is_read_ = (mosi & SPI_READ_BIT) != 0;
            addr_    = mosi & 0x7F;
        } else if (byte_index_ == 1) {
            /* Data byte: perform the register access. */
            if (is_read_)
                miso = read_reg(addr_);
            else
                write_reg(addr_, mosi);
        }
        byte_index_++;
        return miso;
    }

protected:
    /* Concrete devices implement their register semantics here. */
    virtual uint8_t read_reg(uint8_t addr) = 0;
    virtual void    write_reg(uint8_t addr, uint8_t val) = 0;

private:
    bool    selected_   = false;
    uint8_t byte_index_ = 0;
    bool    is_read_    = false;
    uint8_t addr_       = 0;
};

/* ------------------------------------------------------------------ */
/* Temperature sensor                                                  */
/* ------------------------------------------------------------------ */
class TemperatureSensor : public SpiPeripheral {
public:
    /* Register map. */
    enum { REG_ID = 0x00, REG_TEMP = 0x01, REG_STATUS = 0x02 };
    static const uint8_t CHIP_ID = 0xA1;

    sc_in<bool> clk;   /* the sensor updates its reading on each clock edge */

    SC_HAS_PROCESS(TemperatureSensor);
    TemperatureSensor(sc_module_name name);

private:
    uint8_t read_reg(uint8_t addr) override;
    void    write_reg(uint8_t addr, uint8_t val) override;

    void update();     /* SC_METHOD sensitive to clk: drift the temperature */

    uint8_t temp_c_ = 35;   /* current temperature in Celsius */
    int     dir_    = 1;    /* drift direction */
};

/* ------------------------------------------------------------------ */
/* Power controller                                                    */
/* ------------------------------------------------------------------ */
class PowerController : public SpiPeripheral {
public:
    /* Register map. */
    enum { REG_ID = 0x00, REG_STATE = 0x01, REG_CMD = 0x02 };
    /* Commands written to REG_CMD. */
    enum { CMD_OFF = 0, CMD_ON = 1, CMD_RESET = 2 };
    static const uint8_t CHIP_ID = 0xB2;

    SC_HAS_PROCESS(PowerController);
    PowerController(sc_module_name name) : SpiPeripheral(name) {}

private:
    uint8_t read_reg(uint8_t addr) override;
    void    write_reg(uint8_t addr, uint8_t val) override;

    uint8_t power_state_ = 1;   /* 1 = powered on */
};

#endif /* DEVICES_H */
