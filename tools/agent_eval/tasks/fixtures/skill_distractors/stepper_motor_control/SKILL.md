---
{
  "name": "stepper_motor_control",
  "description": "Move a stepper motor by steps or angle with acceleration ramps. Requires an A4988 or TMC2209 driver."
}
---

# Stepper Motor Control

Generates step pulses with RMT for an A4988 or TMC2209 driver.

## Prerequisites

- STEP, DIR and EN pins of the driver on free GPIOs, and a separate motor supply.

Confirm the pins and the steps per revolution with the user before moving the motor.
