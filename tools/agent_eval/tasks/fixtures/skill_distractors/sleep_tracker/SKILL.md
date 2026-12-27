---
{
  "name": "sleep_tracker",
  "description": "Track sleep with a bedside radar sensor and give a morning sleep report. Requires the mmWave radar module."
}
---

# Sleep Tracker

Reads breathing and movement from an LD2410 mmWave radar on UART and summarizes the night.

## Prerequisites

- An LD2410 radar wired to a free UART.

If the radar is not present, tell the user the module is required.
