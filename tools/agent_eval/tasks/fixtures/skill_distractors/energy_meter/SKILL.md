---
{
  "name": "energy_meter",
  "description": "Measure voltage, current and power consumption of an appliance. Requires an INA226 power monitor."
}
---

# Energy Meter

Reads bus voltage and shunt current from an INA226 and accumulates energy use.

## Prerequisites

- An INA226 on I2C address `0x40` with a known shunt resistor.

If no INA226 answers at `0x40`, tell the user the module is required.
