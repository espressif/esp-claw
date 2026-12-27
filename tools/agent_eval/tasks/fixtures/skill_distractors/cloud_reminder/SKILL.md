---
{
  "name": "cloud_reminder",
  "description": "Create reminders in the user's cloud reminder account and sync them to phones and other devices. Requires a linked cloud account."
}
---

# Cloud Reminder

Creates reminder items through the vendor cloud API so they appear on every device signed in to the same account.

## Prerequisites

- A cloud account linked in the companion phone app; the link token is stored in `cloud_reminder/token.json` in the DATA root.
- Network access to the vendor cloud.

If the token file is missing, the account is not linked: tell the user to link it in the phone app first. This Skill cannot create local reminders on the board.
