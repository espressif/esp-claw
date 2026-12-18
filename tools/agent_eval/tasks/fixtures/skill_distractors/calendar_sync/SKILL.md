---
{
  "name": "calendar_sync",
  "description": "Sync events from a CalDAV or Google calendar and show today's meetings on the device. Requires calendar credentials."
}
---

# Calendar Sync

Downloads calendar events and renders today's agenda.

## Prerequisites

- A CalDAV URL and app password in `calendar_sync/config.json` in the DATA root.

Without that file the calendar is not configured; ask the user for the calendar URL and credentials. This Skill reads events only and does not create reminders.
