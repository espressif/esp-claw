---
{
  "name": "zigbee_gateway",
  "description": "Pair and control Zigbee bulbs, plugs and sensors through an external Zigbee coordinator. Requires an ESP32-H2 coordinator on UART."
}
---

# Zigbee Gateway

Talks to an ESP32-H2 Zigbee coordinator over UART to pair and control Zigbee devices.

## Prerequisites

- An ESP32-H2 running the coordinator firmware, connected to a free UART.

Without the coordinator, tell the user it is required.
