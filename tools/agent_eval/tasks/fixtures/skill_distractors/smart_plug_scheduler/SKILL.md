---
{
  "name": "smart_plug_scheduler",
  "description": "Turn Tuya smart plugs on or off on a weekly timetable through the Tuya cloud. Requires a Tuya developer account."
}
---

# Smart Plug Scheduler

Creates weekly on/off timers for Tuya smart plugs through the Tuya cloud API.

## Prerequisites

- Tuya access ID, secret and device IDs in `smart_plug_scheduler/config.json` in the DATA root.

Without the config file, ask the user for the Tuya credentials. Timers run in the Tuya cloud and only switch plugs; they cannot show anything on this board.
