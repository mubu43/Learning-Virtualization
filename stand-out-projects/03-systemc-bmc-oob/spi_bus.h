/*
 * spi_bus.h - a minimal SPI transport modeled in SystemC (project #3).
 * ---------------------------------------------------------------------------
 * We model SPI at the "byte transaction" level: the master asserts chip-select
 * on one slave, then clocks bytes in/out one at a time. Every peripheral
 * implements this interface and runs a tiny SPI state machine to decode a
 * simple register-access protocol:
 *
 *   Byte 0 (command): bit7 = R/W (1=read, 0=write), bits6..0 = register addr
 *   Byte 1 (data)   : write payload (master->slave) OR register value
 *                     returned on MISO (slave->master) for reads
 *
 * This is enough to demonstrate buses, registers, and clocked hardware without
 * drowning in bit-level MOSI/MISO/SCLK timing. See README.md.
 */
#ifndef SPI_BUS_H
#define SPI_BUS_H

#include <systemc.h>
#include <cstdint>

/* SPI command encoding shared by the BMC master and every peripheral. */
static const uint8_t SPI_READ_BIT = 0x80;   /* set in the command byte = read */

/*
 * The SPI slave interface. A peripheral exposes exactly two operations:
 *   - spi_select(sel): chip-select asserted/deasserted; resets the byte FSM
 *   - spi_transfer(mosi): clock one byte in, return one byte on MISO
 */
struct spi_slave_if : virtual sc_interface {
    virtual void    spi_select(bool sel) = 0;
    virtual uint8_t spi_transfer(uint8_t mosi) = 0;
};

#endif /* SPI_BUS_H */
