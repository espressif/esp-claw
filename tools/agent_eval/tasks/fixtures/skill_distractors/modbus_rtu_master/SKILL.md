---
{
  "name": "modbus_rtu_master",
  "description": "Read and write Modbus RTU holding registers on RS-485 devices such as meters and inverters. Requires an RS-485 transceiver."
}
---

# Modbus RTU Master

Polls Modbus RTU slaves over RS-485 through the UART driver.

## Prerequisites

- An RS-485 transceiver on a free UART with a direction-control GPIO.

Ask the user for the slave address, register map and baud rate before polling.
