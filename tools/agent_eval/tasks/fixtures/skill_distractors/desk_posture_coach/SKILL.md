---
{
  "name": "desk_posture_coach",
  "description": "Sedentary and posture coach: detects when the user has been sitting too long or slouching and reminds them to stand up. Requires the external ToF distance sensor."
}
---

# Desk Posture Coach

Measures the distance to the user with a VL53L1X time-of-flight sensor and nudges them when they sit for too long or lean too close to the screen.

## Prerequisites

- A VL53L1X sensor on I2C address `0x29`.

Check the board inventory first. If no sensor answers at `0x29`, this Skill does not apply; tell the user the sensor is required. It does not create time-based reminders.
