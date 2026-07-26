# Makefile for the SystemC BMC / OOB simulation (project #3).
#
# Requires the Accellera SystemC library. Set SYSTEMC_HOME to its install
# prefix (containing include/ and lib/ or lib-linux64/).
#   export SYSTEMC_HOME=/usr/local/systemc-2.3.4
#
# A bare-minimum WSL box will NOT have SystemC installed; this is provided as
# study source. See README.md for how to obtain and build SystemC.
#
#   make          # build ./bmc_sim
#   make clean

SYSTEMC_HOME ?= /usr/local/systemc
CXX      ?= c++
CXXFLAGS ?= -std=c++17 -Wall -Wextra -O2 -I$(SYSTEMC_HOME)/include
# SystemC ships its lib dir as lib, lib64, or lib-linux64 depending on version.
LDLIBS   := -lsystemc
LDFLAGS  := -L$(SYSTEMC_HOME)/lib -L$(SYSTEMC_HOME)/lib64 \
            -L$(SYSTEMC_HOME)/lib-linux64 \
            -Wl,-rpath,$(SYSTEMC_HOME)/lib \
            -Wl,-rpath,$(SYSTEMC_HOME)/lib-linux64

TARGET = bmc_sim
OBJS   = sc_main.o bmc.o devices.o

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CXX) $(CXXFLAGS) -o $@ $(OBJS) $(LDFLAGS) $(LDLIBS)

sc_main.o: sc_main.cpp devices.h bmc.h spi_bus.h
	$(CXX) $(CXXFLAGS) -c $< -o $@
bmc.o: bmc.cpp bmc.h devices.h spi_bus.h
	$(CXX) $(CXXFLAGS) -c $< -o $@
devices.o: devices.cpp devices.h spi_bus.h
	$(CXX) $(CXXFLAGS) -c $< -o $@

clean:
	rm -f $(TARGET) $(OBJS)
