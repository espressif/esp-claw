---
{
  "name": "thermostat_control",
  "description": "Keep a room at a target temperature by switching a heater relay. Requires a DS18B20 probe and a heater relay."
}
---

# Thermostat Control

Reads a DS18B20 on a one-wire GPIO and switches a heater relay with hysteresis.

## Prerequisites

- A DS18B20 probe and a heater relay on free GPIOs.

Confirm the wiring and the safe temperature range with the user before switching the relay.
