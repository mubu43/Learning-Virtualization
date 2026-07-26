/*
 * bmc.h - the Baseboard Management Controller firmware model (project #3).
 *
 * The BMC is the SPI *master*. It sits on the Out-of-Band management path:
 * independent of the host CPU, it polls sensors and controls power over the
 * SPI bus, and it accepts IPMI-/Redfish-style management commands (the kind a
 * remote operator would send over the network to a real BMC).
 *
 * In this simulation the "network" commands are a scripted sequence delivered
 * by the firmware SC_THREAD, so the whole thing runs deterministically under
 * the SystemC scheduler.
 */
#ifndef BMC_H
#define BMC_H

#include <systemc.h>
#include <string>
#include "spi_bus.h"

/* Chip-select indices on the BMC's SPI multiport. */
enum { CS_TEMP = 0, CS_POWER = 1 };

class Bmc : public sc_module {
public:
    /* Unbounded multiport: bind every SPI slave here in declaration order. */
    sc_port<spi_slave_if, 0> spi;

    SC_HAS_PROCESS(Bmc);
    Bmc(sc_module_name name);

private:
    /* Firmware main loop: consumes the scripted OOB command stream. */
    void firmware();

    /* Low-level SPI register access helpers (master side). */
    uint8_t spi_read(int cs, uint8_t reg);
    void    spi_write(int cs, uint8_t reg, uint8_t val);

    /* IPMI/Redfish-like command parser -> SPI transactions -> responses. */
    void handle_command(const std::string& line);
};

#endif /* BMC_H */
