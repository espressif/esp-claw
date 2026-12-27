---
{
  "name": "plant_watering",
  "description": "Water plants with a relay-driven pump based on soil moisture. Requires a pump relay and a capacitive soil sensor."
}
---

# Plant Watering

Reads a capacitive soil moisture sensor on ADC and runs a pump through a relay when the soil is dry.

## Prerequisites

- A pump relay on a free GPIO and a soil sensor on a free ADC channel.

Confirm the wiring with the user before driving the relay.
