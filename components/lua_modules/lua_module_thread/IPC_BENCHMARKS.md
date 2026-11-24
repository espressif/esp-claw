# Lua IPC device measurements

## Mosaico on 2026-11-23

ESP32-S31, ESP-IDF `0dbf385b4a1c`, two cores at 320 MHz, 1 kHz FreeRTOS tick. The normal edge_agent services were running. The benchmark build enables `CONFIG_CLAW_THREAD_IPC_BENCHMARK`, with four ordinary job slots and a 512 KiB shared Lua budget per root job. Each row uses 10,000 round trips, one outstanding message and the full payload in both directions. Both peers run at priority 5 without fixed core affinity. The maximum occupied queue depth was one in every row.

| Bytes | Transport | P50 µs | P99 µs | P99 / pure C | Round trips/s | Cold µs | Steady native allocations |
|---:|---|---:|---:|---:|---:|---:|---:|
| 32 | C → C | 22 | 41 | 1.0× | 44052 | 165 | 0 |
| 32 | C → Lua | 108 | 2015 | 49.1× | 1696 | 53879 | 0 |
| 32 | Lua → Lua | 280 | 597 | 14.6× | 3073 | 53024 | 0 |
| 32 | `thread.sync` | 217 | 327 | 8.0× | 4326 | 43233 | 20000 |
| 512 | C → C | 25 | 45 | 1.0× | 37781 | 291 | 0 |
| 512 | C → Lua | 110 | 2075 | 46.1× | 1600 | 51491 | 0 |
| 512 | Lua → Lua | 282 | 594 | 13.2× | 3040 | 55021 | 0 |
| 512 | `thread.sync` | 267 | 756 | 16.8× | 3300 | 59266 | 20000 |

Cold time covers creation of the echo task and its first acknowledgement in C, or admission of the echo job through the first ready progress notification in Lua. The C echo has a 4 KiB stack and a Lua job has a 16 KiB stack. The allocation column counts native message storage for both directions. The named queue allocates a temporary send buffer for each message. Lua string creation, wait tables and VM garbage collection have independent costs.

### Free heap during each workload

Values are bytes of available heap across the device, sampled at the beginning and end of the timed loop. Concurrent services also use these heaps.

| Bytes | Transport | Internal before | Internal after | PSRAM before | PSRAM after |
|---:|---|---:|---:|---:|---:|
| 32 | C → C | 219847 | 217795 | 9990064 | 9989512 |
| 32 | C → Lua | 219815 | 219815 | 9926332 | 9966204 |
| 32 | Lua → Lua | 219431 | 217195 | 9916456 | 9921296 |
| 32 | `thread.sync` | 218775 | 216723 | 9902512 | 9948972 |
| 512 | C → C | 217535 | 215483 | 9946956 | 9950536 |
| 512 | C → Lua | 218471 | 218471 | 9874536 | 9919644 |
| 512 | Lua → Lua | 218087 | 209431 | 9866216 | 9861068 |
| 512 | `thread.sync` | 207823 | 216479 | 9842160 | 9793416 |

### UI, cancellation and audio

- The UI received 6,000 of 6,000 synthetic LVGL clicks during 60,000 progress updates over ten minutes. The P99 from event enqueue to the start of the owning Lua callback was 317 µs. The foreground App handled the background App's direct command and the trusted Router command. The peer received its business reply and the Router recorded one command receipt with zero failed actions.
- Across 100 soft cancellations of a child blocked in `ipc.wait`, request to return from the wait took 1,563 µs at P50 and 6,584 µs at P99. The caller reads the child's timestamp from its terminal result.
- The 16 kHz, mono, 16-bit PCM subscriber read 90,000 blocks of 640 bytes in 30 minutes, totaling 57,600,000 bytes with zero dropped. A subsequent two-second consumer pause produced 58,240 dropped bytes. The complete job, including the pause and device close, took 1,801,967 ms.

### App Store

The production Store worker fetched a test package from a device-local HTTP server. One installation spent 1,061,654 µs in HTTP operations and 705,205 µs in the native install call. The installed revision matched the worker's receipt and the test removed the package afterward.

A second trial requested cancellation during a manifest download with a deliberately delayed response. The worker spent 671,129 µs in HTTP, skipped the commit, cleared its staging directory and returned a cancelled result 1,159,391 µs after the request. These are individual observations. HTTP and the native install call have separate timing fields so callers can distinguish these delays from IPC wakeup.

### Mosaico repeat run beginning 23:55 China Standard Time

Iris identified the same physical ESP32-S31. The board booted the validation build at application SHA prefix `ea319639dde54dda`. The Lua module inventory included native thread, image, audio, LVGL and App support. The [Mosaico board configuration](../../../application/edge_agent/boards/espressif/esp_mosaico/README.md) reserves the left-slot camera wiring and disables camera capture.

The short endpoint, frame and Store tests ran before the messaging benchmark. PCM and sustained UI and image work started afterward. Each row comprises 10,000 round trips and reached a queue depth of one.

| Bytes | Transport | P50 µs | P99 µs | Round trips/s | Steady native allocations |
|---:|---|---:|---:|---:|---:|
| 32 | C → C | 22 | 41 | 43,772 | 0 |
| 32 | C → Lua | 160 | 380 | 5,485 | 0 |
| 32 | Lua → Lua | 1,947 | 2,145 | 702 | 0 |
| 32 | `thread.sync` | 225 | 337 | 4,172 | 20,000 |
| 512 | C → C | 25 | 46 | 37,468 | 0 |
| 512 | C → Lua | 104 | 1,345 | 4,057 | 0 |
| 512 | Lua → Lua | 286 | 1,948 | 2,796 | 0 |
| 512 | `thread.sync` | 274 | 793 | 3,227 | 20,000 |

The 32-byte Lua → Lua median rose from 280 to 1,947 µs across the two runs. Its P99 also exceeded the C → Lua P99 in the repeat run. A scheduler trace would help attribute the variation to specific waits and wakeups.

Two successive job instances preserved binary payloads, observed cancellation with a full inbox and returned `closed` on stale sends, including oversized sends. The frame ownership test observed four return callbacks across its two cases. Across 100 blocked IPC cancellations, P50 was 1,552 µs and P99 was 6,381 µs. The App Store worker spent 1,056,558 µs in HTTP and 380,987 µs committing the installed package. Cancelling a separate download returned after 1,135,653 µs with zero commit time. The test removed its package.

While the microphone was capturing PCM, two Lua VMs exchanged two resident 640 × 480 JPEG buffers of 58,020 bytes each. At an offered rate of 20 round trips/s the [frame relay](../lua_module_image/test/image_ipc_relay.lua) completed 12,000 round trips in 600,001 ms. All 24,000 checks found the original native address and byte length in the receiving VM. Both queues reached a depth of two. The two source frames came from a SYSTEM file.

During the next ten-minute UI workload, with microphone capture still active, the progress worker reported `not enough memory` after 497,912 ms. The background App and Router had already received their command receipts. The [UI measurement fixture](../lua_module_app/test_apps/ipc/foreground/main.lua) originally retained all 6,000 click delays. The revised fixture retains the largest 61, which give the exact nearest-rank P99 for 6,000 clicks. The two Lua VMs also reuse the wait-source and event argument tables. The Lua job family keeps the same 512 KiB budget.

The microphone job continued through the UI failure. It read all 90,000 blocks of 640 bytes in 30 minutes, totaling 57,600,000 bytes with zero dropped. Pausing the reader for two seconds then produced 58,240 dropped bytes. The job took 1,801,943 ms including that pause and device close.

On the same board, a 20 Hz GPTimer generated 100 alarms. The callback confirmed interrupt context on every alarm and called `claw_lua_ipc_signal_from_isr`. A Lua job blocked in `ipc.wait({"driver"})` received all 100 wakeups. The [timer test](test_apps/thread_smoke_test/main/thread_test_isr.c) uses the same code on the physical Mosaico and in the S3 smoke app.

The App command test filled an eight-slot inbox and observed `full` on the next send. A queued command was `pending` while its target was alive and became `not_delivered` when the instance stopped. A command consumed before the replacement instance exited without replying became `unknown`. Sends to a stopped App, unauthorized rule and source, duplicate starts, and foreign-session replacement each returned the documented outcome. Both the background App and its child were denied access to the display and LVGL.

Two additional repetitions ran before the UI retry. The following ranges cover the three repeat-run measurements, totaling 240,000 round trips. Each endpoint is the lowest or highest **per-run P99**, with 10,000 samples per payload and transport in each run.

| Transport | 32 bytes P99 (µs) | 512 bytes P99 (µs) |
|---|---:|---:|
| C → C | 40–41 | 46 |
| C → Lua | 364–438 | 372–1,345 |
| Lua → Lua | 581–2,145 | 643–2,087 |
| `thread.sync` | 330–2,103 | 793–1,446 |

For 32 bytes the new Lua-to-Lua path sustained 702–3,177 round trips/s and the FreeRTOS C path sustained 43,772–44,806. The new inboxes allocated no native message storage during any timed loop. Both VM scheduling and Lua-side operations are included in the Lua-to-Lua times.

The revised UI fixture completed in 600,198 ms while the microphone was active. The progress worker published 60,000 updates. The UI handled all 6,000 synthetic LVGL clicks, with an enqueue-to-callback P99 of **986 µs**. The foreground VM's sampled peak was 150.6 KiB and the worker's was 316.6 KiB. The two peaks were sampled separately. The direct App command received its reply and the Router recorded one receipt with zero failures. The overlapping 610-second microphone workload received 30,500 blocks (19,520,000 bytes) with zero loss. Its final two-second reader pause produced 58,880 dropped bytes.

After both runs, Iris restored the original application (`079d236d3ead8345…`) and SYSTEM image (`14497f2c018a8d6d…`). The partition table and both image digests matched the pre-test release. Iris confirmed that both partitions were healthy and the device was running in normal firmware mode. The system updates excluded the writable DATA partition. The [device measurements](test_results/mosaico-20261123-2355.json) include the first UI failure, retry, all three benchmark runs, and full firmware hashes.

### ESP32-S3 camera validation

The S3 DevKit firmware and the standalone thread smoke app built with the ESP-IDF 6.1 development checkout at `42d5f0c60ae`. The S3 smoke firmware ran all 16 Unity tests in Espressif QEMU, including a GPTimer interrupt that signals a Lua waiter. The run had zero failures and zero skipped tests.

The default XIAO ESP32S3 Sense firmware exceeded its `0x3b6000` App partition by 296,640 bytes. A camera-enabled validation build with two capture buffers fit after reducing unrelated board features. Host tests exercised the production frame lease, including queue rejection and endpoint teardown. The ten-minute 640 × 480 JPEG comparison with pure C requires a physical XIAO Sense. Its frame rate and capture-buffer return times remain unmeasured.

### Reproduce

Run [the round-trip workload](test/thread_ipc_benchmark.lua) and [cancellation workload](test/thread_ipc_cancel_latency.lua) with a long or unlimited root job timeout. Use [the PCM workload](../lua_module_audio/test/audio_ipc_pcm.lua) with the capture device available. The [foreground and background App fixtures](../lua_module_app/test_apps/ipc) cover public commands and UI event delivery.

For the 8 MB XIAO validation build, select `xiao_esp32s3_sense` with Board Manager. In `idf.py menuconfig`, enable `CLAW_THREAD_IPC_BENCHMARK`, set `LUA_MODULE_CAMERA_BUFFER_COUNT=2`, select warning-level logs and silent assertions. Disable `APP_LUA_MODULE_AUDIO`, `APP_LUA_MODULE_VISION`, `CLAW_IM_QQ`, `CLAW_IM_FEISHU` and `CLAW_IM_TG`. Leave `CLAW_IM_WECHAT` enabled. Build with `idf.py build` and run [the camera workload](../lua_module_camera/test/camera_ipc_frames.lua) with an unlimited root timeout. It runs ten minutes per path and checks the Lua frame rate, the two-frame limit and the number returned.
