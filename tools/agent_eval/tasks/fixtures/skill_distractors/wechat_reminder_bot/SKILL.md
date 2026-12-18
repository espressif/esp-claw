---
{
  "name": "wechat_reminder_bot",
  "description": "Push reminder notifications to the user through a WeChat Official Account. Requires an Official Account AppID with template message permission."
}
---

# WeChat Reminder Bot

Sends template messages through the WeChat Official Account API.

## Prerequisites

- `wechat_reminder_bot/account.json` in the DATA root with `app_id`, `app_secret` and `template_id`.

If the file is missing, the Official Account is not set up; explain that to the user. Reminders shown on the board itself are out of scope.
