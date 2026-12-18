---
{
  "name": "take_picture",
  "description": "Take one photo with the first available video camera and save it as a JPEG file."
}
---

# Take Picture

Confirm that `board_hardware_info` lists a `camera` device; if not, tell the user the board declares no camera and stop. Then run exactly one script with `lua_exec`. Report an error directly and do not retry with changed arguments unless the user asks.

```json
{"path":"{CUR_SKILL_DIR}/scripts/take_picture.lua","args":{"dir":"photos","filename":"latest.jpg"}}
```

All args are optional:

- `filename`: `.jpg` or `.jpeg` name, default `capture.jpg`.
- `dir`: one directory under the storage root, default the root itself.
- `timeout_ms`: frame wait, default 3000.
- `skip_frames`: warm-up frames to discard, default 3; raise it when the image is too dark.

Neither `filename` nor `dir` may contain `/`, `\`, or `..`. Report the saved path, size, and resolution from the script output.
