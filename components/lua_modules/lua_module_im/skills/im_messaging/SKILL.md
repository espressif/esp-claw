---
{
  "name": "im_messaging",
  "description": "Send additional text, images or local files to the current IM chat through the Lua im module.",
  "metadata": {"manage_mode": "readonly"}
}
---

# IM messaging

Normal Agent replies are sent automatically. Use `require("im")` when an additional
message or local attachment is explicitly needed. Return the module result from Lua
so an operational error remains visible; never report an error as a completed send.

```lua
local im = require("im")
return im.send_message {message = "The requested operation has finished."}
```

The host supplies the current channel and chat. Model and MCP invocations may send
only to that exact pair; specifying a different pair cannot grant access to it.
Trusted router/console/service scripts can choose a target explicitly. Preserve IDs
as strings. Telegram IDs may be negative; QQ targets use `c2c:<openid>` or
`group:<group_openid>`; Feishu uses chat IDs or `ou_...` user IDs; WeChat preserves
its concrete contact/room ID.

| Channel | Text | Image | Other local files |
| --- | --- | --- | --- |
| `feishu` | `im.send_message` | `im.send_image` | `im.send_file` |
| `qq` | `im.send_message` | `im.send_image` | `im.send_file` |
| `telegram` | `im.send_message` | `im.send_image` | `im.send_file` |
| `wechat` | `im.send_message` | `im.send_image` | Unsupported |
| `local` | `im.send_message` | Unsupported | Unsupported |

For media, use a real absolute local path. Locate it with `storage`, or download it
with `http` first; do not put a remote URL in `path`. Writable paths come from
`storage.get_root_dir()` and `storage.join_path(...)`. Inbound files are stored below
the DATA root's `inbox/`. Another session's result files are not accessible.

```lua
local storage = require("storage")
local im = require("im")
return im.send_image {
  path = storage.join_path(storage.get_root_dir(), "inbox/capture.jpg"),
  caption = "Here is the image."
}
```

`send_file` takes the same `path`/optional `caption` fields. Images and other files
must use the corresponding operation; do not change operations after an error
unless the file type actually matches. Feishu media captions are separate follow-up
messages. Feishu chooses card or plain text before sending and does not resend a
failed card as text. QQ file acceptance depends on the platform API.

A successful receipt reports acceptance by the backend, not proof that a recipient
read the message. Report errors directly. Sends can have partial external effects;
do not retry an entire failed operation or switch channels automatically.
