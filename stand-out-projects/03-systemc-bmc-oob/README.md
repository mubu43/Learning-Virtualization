# Project #3 — SystemC Out-of-Band (OOB) Management Simulator (BMC)

> A "stand-out" project covering the parts of the job description no other
> project touches: **SystemC**, **Out-of-Band management**, and low-level bus
> protocols (**SPI**, extensible to I3C). You model a **Baseboard Management
> Controller (BMC)** — the tiny always-on computer that manages a server
> independently of its main CPU — talking to hardware sensors and a power
> controller over an emulated SPI bus, and answering **IPMI/Redfish**-style
> management commands.

---

## 1. Objective

Simulate, in SystemC, the out-of-band management subsystem of a server:

- **Hardware models** (clocked SystemC modules):
  - `TemperatureSensor` — a sensor whose reading drifts each clock tick and
    raises an OVERTEMP status past a threshold.
  - `PowerController` — a power rail the BMC can turn on/off/reset.
- **The SPI bus** — a byte-transaction transport with chip-select, over which
  a simple register-access protocol runs.
- **The BMC firmware** (`Bmc`) — the SPI **master** that polls sensors and
  drives power, plus an **IPMI/Redfish-like command parser** that maps
  management requests to bus transactions.

Running it prints a management session: temperature reads, power status, a
power off/on, and a Redfish reset — all driven over the modeled SPI bus.

---

## 2. Why this matters (and where OOB fits in virtualization)

In-band management goes *through* the host OS (SSH, an agent). **Out-of-band**
management goes *around* it: a separate BMC controls power, reads sensors, and
serves IPMI/Redfish even when the host is off or hung. Data-center and
virtualization platforms depend on it for remote power cycling, telemetry, and
recovery.

| Concept modeled here          | Real-world counterpart                         |
|-------------------------------|------------------------------------------------|
| SystemC clocked modules       | RTL/behavioral hardware description (pre-silicon)|
| SPI byte transactions         | Real BMC↔sensor buses (SPI / I2C / **I3C**)     |
| BMC firmware master           | AST2600 / OpenBMC-class controller firmware    |
| IPMI command parser           | `ipmitool` server side                          |
| Redfish path handlers         | Modern REST-based platform management           |

SystemC is how hardware teams model devices *before* silicon exists — the same
role QEMU device models play for software teams. Modeling a bus + registers +
clocked behavior here is directly transferable to writing QEMU devices
(project #1) and to hardware/firmware co-design.

---

## 3. Architecture

```
                     sc_clock (10 ns)
                          │ clk.pos()
                          ▼
   +-------------------+     SPI multiport (chip-select)   +----------------------+
   |       Bmc         | spi[0] ─────────────────────────► | TemperatureSensor    |
   | (SC_THREAD        |                                   |  REG_ID/TEMP/STATUS  |
   |  firmware master) | spi[1] ─────────────────────────► | PowerController      |
   |                   |                                   |  REG_ID/STATE/CMD    |
   | IPMI/Redfish      |                                   +----------------------+
   | command parser    |         both derive from SpiPeripheral (byte FSM)
   +-------------------+
```

### The SPI register protocol

```
Byte 0 (command): bit7 = R/W (1=read), bits6..0 = register address
Byte 1 (data)   : write payload  OR  register value returned on MISO (read)
```

`SpiPeripheral` implements this two-byte FSM once; concrete devices only
override `read_reg`/`write_reg`. `spi_select(true)` resets the FSM so each
transaction is independent — exactly how a real chip-select frames an SPI word.

### Module responsibilities

- **`spi_bus.h`** — the `spi_slave_if` SystemC interface (`spi_select`,
  `spi_transfer`) and the command encoding.
- **`devices.h/.cpp`** — `SpiPeripheral` base (the byte FSM) + the two clocked
  peripherals and their register semantics.
- **`bmc.h/.cpp`** — the BMC: SPI master helpers (`spi_read`/`spi_write`), the
  IPMI/Redfish parser (`handle_command`), and the firmware `SC_THREAD`.
- **`sc_main.cpp`** — elaboration: instantiate, bind ports, `sc_start()`.

---

## 4. Important design decisions

1. **Model SPI at the byte-transaction level, not bit/SCLK timing.** A
   cycle-accurate MOSI/MISO/SCLK model would triple the code and obscure the
   lesson. Byte transactions still teach chip-select framing, command/data
   phases, and register access — the concepts that matter — while staying
   readable. (The README's "ground up" section shows how to go bit-accurate.)

2. **A reusable `SpiPeripheral` base class.** The SPI FSM lives in one place;
   every device is just a register map. Adding an I3C fan controller later means
   subclassing and defining registers — mirroring how real device families
   share a transport layer.

3. **Clocked sensor via `SC_METHOD` on `clk.pos()`.** The temperature changes
   as simulated hardware time advances, so successive BMC polls see different
   readings — demonstrating that SystemC models *time*, not just function calls.

4. **The BMC is the bus master; peripherals are passive.** This matches real
   hardware: slaves only respond when selected and clocked. The master owns
   chip-select and drives every transfer.

5. **Two management "protocols" over one hardware layer.** The same SPI
   transactions serve both an IPMI-style verb parser and a Redfish-style path
   parser, showing that management protocols are thin veneers over the same
   underlying device access — the key OOB architecture insight.

6. **Scripted command stream instead of interactive I/O.** SystemC simulations
   are batch/deterministic; the firmware thread replays a fixed sequence of
   OOB requests with `wait()` gaps so results are reproducible and the hardware
   clock advances between polls.

---

## 5. End-to-end walkthrough

For the command `redfish GET /redfish/v1/Chassis/1/Thermal`:

1. The firmware `SC_THREAD` `wait`s 50 ns (letting the sensor clock drift the
   temperature), then calls `handle_command`.
2. The parser sees `redfish`, verb `GET`, path containing `Thermal`.
3. It calls `spi_read(CS_TEMP, REG_TEMP)`:
   - `spi[0]->spi_select(true)` — frames a transaction, resets the sensor FSM.
   - `spi_transfer(READ_BIT | REG_TEMP)` — byte 0: sensor latches "read reg 1".
   - `spi_transfer(0)` — byte 1: sensor returns the current temperature on MISO.
   - `spi_select(false)` — end of transaction.
4. The BMC formats a Redfish-ish JSON response and prints it.
5. For `ipmi power off`, the same path issues `spi_write(CS_POWER, REG_CMD,
   CMD_OFF)`, and the `PowerController` prints `rail OFF` and flips its state —
   a later `GET .../Systems/1` then reports `"PowerState": "Off"`.

The SystemC scheduler advances simulated time across all this; note the
timestamps in the output.

---

## 6. Build & run

> Requires the Accellera SystemC library (not present on a bare WSL box).
> Install it, then point `SYSTEMC_HOME` at the prefix.

Obtain SystemC (once):
```bash
# Download the Accellera SystemC release, then:
tar xf systemc-2.3.4.tar.gz && cd systemc-2.3.4
mkdir build && cd build
cmake -DCMAKE_INSTALL_PREFIX=/usr/local/systemc -DCMAKE_CXX_STANDARD=17 ..
make -j"$(nproc)" && sudo make install
```

Build and run the simulation:
```bash
cd stand-out-projects/03-systemc-bmc-oob
export SYSTEMC_HOME=/usr/local/systemc
make
./bmc_sim
```

Expected (abridged):
```
=== BMC firmware online (Out-of-Band management) ===
[50 ns] OOB command: "ipmi sensor list"
  Sensor[0xa1] Temp = 40 C  (OK)
[100 ns] OOB command: "redfish GET /redfish/v1/Chassis/1/Thermal"
  200 OK { "Temperatures": [ { "ReadingCelsius": 45 } ] }
...
  [PowerController] rail OFF
  200 OK { "PowerState": "Off" }
...
=== BMC firmware: management session complete ===
```

---

## 7. How to build this from the ground up

**Step 1 — SystemC "hello, hardware."** Get one `sc_module` with an
`SC_THREAD` that prints and calls `sc_stop()`. Confirm your SystemC install and
`sc_main` linkage work before modeling anything.

**Step 2 — A clock and a clocked register.** Add an `sc_clock` and an
`SC_METHOD` sensitive to `clk.pos()` that increments a counter. Watch simulated
time advance. This is the essence of hardware modeling: behavior tied to a
clock.

**Step 3 — Define the bus interface.** Write `spi_slave_if` (`spi_select`,
`spi_transfer`). Keep the protocol on paper: command byte, then data byte.

**Step 4 — One peripheral.** Implement `SpiPeripheral`'s byte FSM and a
`TemperatureSensor` with a register map. Unit-test it by calling
`spi_transfer` directly from a throwaway `main` before involving a master.

**Step 5 — The BMC master.** Add `spi_read`/`spi_write` that drive
select/transfer/deselect. Bind the sensor to the BMC's port in `sc_main` and
have the firmware poll it once. Seeing a real reading over the bus is the
milestone.

**Step 6 — A second device + chip-select.** Add `PowerController` on a second
chip-select. Now the master addresses multiple slaves — the multiport pattern.

**Step 7 — The management parser.** Add `handle_command` mapping IPMI verbs and
Redfish paths to bus transactions. Feed it a scripted command list.

**Step 8 — Make it a real model.** Add a status/OVERTEMP register, timestamps,
and (optionally) VCD tracing (`sc_create_vcd_trace_file`) to view signals in a
waveform viewer.

**Extensions**
- Replace SPI with an **I3C** transport model (in-band interrupts, dynamic
  addressing) — the exact protocol the job description calls out.
- Add sensor **threshold interrupts** the BMC handles asynchronously.
- Model **power sequencing** with multiple rails and timing constraints.
- Emit **VCD traces** and open them in GTKWave.

**Checklist**
- Sensor reading changes between successive polls (clock works).
- A read after a write reflects the new register value (FSM + master correct).
- Redfish `PowerState` tracks `ipmi power on/off` (shared hardware layer).

---

## 8. Files

| File           | Purpose                                                     |
|----------------|-------------------------------------------------------------|
| `spi_bus.h`    | SPI slave interface + command encoding.                     |
| `devices.h`    | `SpiPeripheral` base + sensor/power controller declarations.|
| `devices.cpp`  | Peripheral register behavior + clocked sensor drift.        |
| `bmc.h`        | BMC master + parser declarations.                           |
| `bmc.cpp`      | SPI master helpers, IPMI/Redfish parser, firmware thread.   |
| `sc_main.cpp`  | Top-level elaboration and simulation start.                 |
| `Makefile`     | Build against a SystemC install (`SYSTEMC_HOME`).           |
| `README.md`    | This document.                                              |

---

## 9. Further reading

- Accellera *SystemC Language Reference Manual* (IEEE 1666).
- OpenBMC project documentation (real-world BMC firmware).
- The IPMI v2.0 specification and the DMTF **Redfish** specification.
- MIPI **I3C** specification (for the sensor-bus extension).
