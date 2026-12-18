---
{
  "name": "mqtt_bridge",
  "description": "Publish device readings to an MQTT broker and act on commands from subscribed topics. Requires broker settings."
}
---

# MQTT Bridge

Connects to an MQTT broker and maps topics to device actions.

## Prerequisites

- Broker URL, credentials and topic prefix in `mqtt_bridge/config.json` in the DATA root.

Without the config file, ask the user for the broker settings.
