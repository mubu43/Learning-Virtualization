/*
 * bmc.cpp - BMC firmware + IPMI/Redfish-style command parser (project #3).
 */
#include "bmc.h"
#include "devices.h"
#include <sstream>
#include <vector>

Bmc::Bmc(sc_module_name name) : sc_module(name)
{
    SC_THREAD(firmware);
}

/* ---------------- SPI master helpers ---------------- */

uint8_t Bmc::spi_read(int cs, uint8_t reg)
{
    spi[cs]->spi_select(true);
    spi[cs]->spi_transfer(SPI_READ_BIT | (reg & 0x7F)); /* command byte */
    uint8_t val = spi[cs]->spi_transfer(0x00);          /* clock out MISO */
    spi[cs]->spi_select(false);
    return val;
}

void Bmc::spi_write(int cs, uint8_t reg, uint8_t val)
{
    spi[cs]->spi_select(true);
    spi[cs]->spi_transfer(reg & 0x7F);                  /* write command */
    spi[cs]->spi_transfer(val);                         /* data byte     */
    spi[cs]->spi_select(false);
}

/* ---------------- Management command parser ----------------
 * Accepts a tiny subset of two "protocols":
 *   ipmi sensor list
 *   ipmi sensor get temp
 *   ipmi power status | on | off | cycle
 *   redfish GET  /redfish/v1/Chassis/1/Thermal
 *   redfish POST /redfish/v1/Systems/1/Actions/ComputerSystem.Reset
 *   redfish GET  /redfish/v1/Systems/1     (power state)
 * ---------------------------------------------------------- */
void Bmc::handle_command(const std::string& line)
{
    std::istringstream iss(line);
    std::vector<std::string> tok;
    for (std::string w; iss >> w; ) tok.push_back(w);
    if (tok.empty())
        return;

    std::cout << "\n[" << sc_time_stamp() << "] OOB command: \"" << line << "\"\n";

    /* ---- IPMI-style ---- */
    if (tok[0] == "ipmi") {
        if (tok.size() >= 2 && tok[1] == "sensor") {
            uint8_t id   = spi_read(CS_TEMP, TemperatureSensor::REG_ID);
            uint8_t temp = spi_read(CS_TEMP, TemperatureSensor::REG_TEMP);
            uint8_t st   = spi_read(CS_TEMP, TemperatureSensor::REG_STATUS);
            std::cout << "  Sensor[0x" << std::hex << (int)id << std::dec
                      << "] Temp = " << (int)temp << " C  ("
                      << (st ? "OVERTEMP" : "OK") << ")\n";
        } else if (tok.size() >= 2 && tok[1] == "power") {
            std::string act = tok.size() >= 3 ? tok[2] : "status";
            if (act == "status") {
                uint8_t s = spi_read(CS_POWER, PowerController::REG_STATE);
                std::cout << "  Power state: " << (s ? "ON" : "OFF") << "\n";
            } else if (act == "on") {
                spi_write(CS_POWER, PowerController::REG_CMD, PowerController::CMD_ON);
            } else if (act == "off") {
                spi_write(CS_POWER, PowerController::REG_CMD, PowerController::CMD_OFF);
            } else if (act == "cycle") {
                spi_write(CS_POWER, PowerController::REG_CMD, PowerController::CMD_RESET);
            }
        }
        return;
    }

    /* ---- Redfish-style (path-based) ---- */
    if (tok[0] == "redfish" && tok.size() >= 3) {
        const std::string& verb = tok[1];
        const std::string& path = tok[2];
        if (verb == "GET" && path.find("Thermal") != std::string::npos) {
            uint8_t temp = spi_read(CS_TEMP, TemperatureSensor::REG_TEMP);
            std::cout << "  200 OK { \"Temperatures\": [ { \"ReadingCelsius\": "
                      << (int)temp << " } ] }\n";
        } else if (verb == "GET" && path.find("Systems") != std::string::npos) {
            uint8_t s = spi_read(CS_POWER, PowerController::REG_STATE);
            std::cout << "  200 OK { \"PowerState\": \""
                      << (s ? "On" : "Off") << "\" }\n";
        } else if (verb == "POST" && path.find("Reset") != std::string::npos) {
            spi_write(CS_POWER, PowerController::REG_CMD, PowerController::CMD_RESET);
            std::cout << "  204 No Content (reset issued)\n";
        } else {
            std::cout << "  404 Not Found\n";
        }
        return;
    }

    std::cout << "  (unrecognized command)\n";
}

/* ---------------- Firmware main loop ---------------- */

void Bmc::firmware()
{
    std::cout << "=== BMC firmware online (Out-of-Band management) ===\n";

    /* A scripted stream of management requests, as if arriving over the LAN.
       Between commands we wait so the sensor clock advances the temperature. */
    const char* script[] = {
        "ipmi sensor list",
        "redfish GET /redfish/v1/Chassis/1/Thermal",
        "ipmi power status",
        "ipmi sensor list",
        "ipmi power off",
        "redfish GET /redfish/v1/Systems/1",
        "ipmi power on",
        "redfish POST /redfish/v1/Systems/1/Actions/ComputerSystem.Reset",
        "ipmi sensor list",
    };

    for (const char* cmd : script) {
        wait(50, SC_NS);        /* let the modeled hardware run between requests */
        handle_command(cmd);
    }

    wait(10, SC_NS);
    std::cout << "\n=== BMC firmware: management session complete ===\n";
    sc_stop();
}
