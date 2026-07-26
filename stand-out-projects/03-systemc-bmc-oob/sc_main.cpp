/*
 * sc_main.cpp - top-level elaboration for the BMC / OOB simulation (project #3).
 *
 * Wires the hardware together and starts the SystemC scheduler:
 *
 *      +-------------------+        SPI (chip-select 0/1)
 *      |       BMC         |  spi[0] ---------> TemperatureSensor <-- clk
 *      | (firmware master) |  spi[1] ---------> PowerController
 *      +-------------------+
 *
 * SystemC's sc_main() replaces the usual main(); the kernel drives time.
 */
#include <systemc.h>
#include "devices.h"
#include "bmc.h"

int sc_main(int argc, char* argv[])
{
    (void)argc; (void)argv;

    /* A 10 ns period clock drives the sensor's internal updates. */
    sc_clock clk("clk", 10, SC_NS);

    TemperatureSensor sensor("temp_sensor");
    PowerController   power("power_ctrl");
    Bmc               bmc("bmc");

    sensor.clk(clk);

    /* Bind slaves to the BMC multiport in chip-select order: 0=temp, 1=power. */
    bmc.spi(sensor);   /* CS_TEMP  = 0 */
    bmc.spi(power);    /* CS_POWER = 1 */

    std::cout << "SystemC BMC/OOB simulation starting...\n";
    sc_start();        /* runs until sc_stop() in the BMC firmware */
    std::cout << "Simulation ended at " << sc_time_stamp() << "\n";
    return 0;
}
