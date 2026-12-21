# Image generation

Generate or edit images with the configured image generation model (`openai_images`, `gemini`, or `dashscope`) through `local image_gen = require("image_gen")`.

## API

| Function | Purpose |
| --- | --- |
| `image_gen.info()` | Return `{configured, busy, backend?, model?}` without exposing credentials or URLs. |
| `image_gen.generate(opts)` | Synchronously generate or edit an image and save it to `opts.output_path`; return `{path, mime_type, bytes, width?, height?, revised_prompt?}` or `nil, {code, message}`. |
| `image_gen.start(opts)` | Start the same request asynchronously and return an `image_gen.task` handle (`<close>`, usable in `require("wait").any(...)`) or `nil, {code, message}`. |
| `task:status()` | Return `{state, elapsed_ms, bytes}` without blocking (`state` is `"running"`, `"done"`, `"failed"`, or `"cancelled"`). |
| `task:wait()` | Wait until the task reaches a terminal state and return `{path, mime_type, bytes, width?, height?, revised_prompt?}` or `nil, {code, message}`. |
| `task:cancel()` | Request cancellation without blocking; immediately transitions a running task to `"cancelled"`, wakes waiters, and returns `true`. |
| `task:close()` | Release the handle (idempotent, also invoked by `<close>`). If still running, cancels and detaches cleanly without blocking UI or VM teardown. |

## Options

| Option | Meaning |
| --- | --- |
| `prompt` | Required text prompt, 1..16384 bytes without NUL. |
| `output_path` | Required absolute destination path under writable DATA storage. Missing parent directories are created automatically. |
| `image` | Optional readable absolute path under SYSTEM or DATA (`.jpg`, `.jpeg`, `.png`, `.webp`, up to 2 MiB by default). When present, performs image-to-image editing/restyling. |
| `mask` | Optional readable `.png` mask path under SYSTEM or DATA (requires `image`; supported by `openai_images`, rejected with `unsupported` on `gemini` and `dashscope`). |
| `size` | Optional output dimensions string, e.g. `"1024x1024"`, `"1024*1024"`, or `"16:9"` / `"1K"` (mapped per backend). Keep decoded dimensions within `1920x1080` pixels when loading with `image`. |
| `quality` | Optional provider quality hint, e.g. `"low"`, `"medium"`, `"high"`, `"standard"`, `"hd"`. |
| `format` | Optional output format passed as `output_format`: `"jpeg"`, `"png"`, or `"webp"`. Prefer `"jpeg"` or `"png"` when using `image.load_file()`. |
| `response_format` | Optional `"b64_json"` or `"url"` hint for endpoints that accept it. |
| `background` | Optional provider background hint, e.g. `"opaque"`, `"transparent"`, `"auto"`. |
| `timeout_ms` | Optional timeout in `1..300000` ms, capped by the job's remaining deadline. |
| `max_bytes` | Optional output file cap in `1..8388608` bytes (default 8 MiB). |

Invalid argument types, out-of-range values, `mask` without `image`, or unknown option keys raise Lua argument errors. Operational failures return `nil, {code, message}` with codes including `not_configured`, `busy`, `cancelled`, `path_denied`, `not_found`, `unsupported`, `too_large`, `timeout`, `no_memory`, `provider_error`, `invalid_response`, `write_failed`, and `transport_error`. Job cancellation or deadline expiry raises the [job termination error](../../runtime/claw_lua_runtime/README.md#job-termination).

## Behavior and limits

The module supports three host-configured backends: `openai_images` (`POST /images/generations` and `POST /images/edits`), `gemini` (`POST /models/{model}:generateContent` with `inlineData`), and `dashscope` (Tongyi Wanxiang synchronous `multimodal-generation/generation` for `wan2.6+` / `qwen-image` and asynchronous `image-synthesis` + `/tasks/{task_id}` polling for `wanx` / `wan2.1`–`wan2.5`). Credentials are owned by the host and never exposed to Lua. Updating host settings preserves the immutable configuration of any in-flight request. An unconfigured endpoint returns `nil, {code="not_configured", ...}`.

Only one request runs per module instance at a time; concurrent calls return `busy`. After `task:cancel()` or `task:close()`, the handle returns immediately while the background HTTP worker finishes cleanup and removes its temporary file; new requests return `busy` until that cleanup finishes. Both `b64_json` responses and remote `url` downloads stream directly to a temporary sibling file and atomically replace `output_path` on success, removing the temporary file on error or cancellation. Image downloads from `url` responses never send API credentials and refuse HTTPS-to-HTTP downgrades.

Image generation commonly takes 15–90 seconds. For synchronous `lua_exec` calls pass a sufficiently large `timeout_ms` (such as `120000`), or use `image_gen.start()` with `wait.any()` inside interactive Apps to keep the UI responsive.

## Using generated images as App assets or on screen

`image.load_file()` supports `.jpg`, `.jpeg`, and `.png` (not `.webp`) up to `1920x1080` decoded pixels, and App packages are limited to 512 KiB per file and 2 MiB per project. After generating an image, resize it to the target screen or icon size before placing it in an App package:

```lua
local image_gen = require("image_gen")
local image = require("image")
local storage = require("storage")

local root = storage.get_root_dir()
local raw_path = storage.join_path(root, "tmp_icon.jpg")
local res, err = image_gen.generate({
    prompt = "minimalist glowing clock icon on dark navy background",
    output_path = raw_path,
    size = "1024x1024",
    quality = "low",
    format = "jpeg",
    timeout_ms = 120000,
})
if not res then return nil, err end

local src <close> = image.load_file(res.path)
local icon <close> = image.resize(src, { width = 128, height = 128, filter = "bilinear" })
local saved, save_err = image.save_file(storage.join_path(root, "icon.jpg"), icon)
os.remove(raw_path)
if not saved then return nil, save_err end
return saved
```

## Non-blocking generation in a UI loop

```lua
local image_gen = require("image_gen")
local storage = require("storage")
local wait = require("wait")

local out_path = storage.join_path(storage.get_root_dir(), "styled.jpg")
local task <close> = assert(image_gen.start({
    image = storage.join_path(storage.get_root_dir(), "photo.jpg"),
    prompt = "restyle this photo as a warm Studio Ghibli watercolor painting",
    output_path = out_path,
    size = "1024x1024",
    format = "jpeg",
    timeout_ms = 120000,
}))

while true do
    local ready = wait.any({ task }, 16)
    -- Drive LVGL / button / touch events here without stalling the UI.
    if ready[task] then
        local res, err = task:wait()
        if not res then return nil, err end
        return res
    end
end
```
