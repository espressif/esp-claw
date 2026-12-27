---
{
  "name": "ota_update_helper",
  "description": "Check a private update server for new firmware and install it over the air. Requires the update server URL."
}
---

# OTA Update Helper

Downloads a firmware image from a private update server and schedules it for the next boot.

## Prerequisites

- The server URL and signing key fingerprint in `ota_update_helper/config.json` in the DATA root.

Without the config file, ask the user for the update server details. Installing restarts the board, so confirm with the user first.
