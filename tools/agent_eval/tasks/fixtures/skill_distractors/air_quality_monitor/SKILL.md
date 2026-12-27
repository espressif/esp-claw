---
{
  "name": "air_quality_monitor",
  "description": "Measure PM2.5, PM10 and CO2 and warn when air quality is poor. Requires the PMS5003 and SCD41 sensors."
}
---

# Air Quality Monitor

Reads a PMS5003 particulate sensor on UART and an SCD41 CO2 sensor on I2C.

## Prerequisites

- PMS5003 on a free UART and SCD41 on I2C address `0x62`.

If either sensor is missing, tell the user which one is required.
