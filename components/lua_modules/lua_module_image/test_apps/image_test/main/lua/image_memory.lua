local image = require("image")
local probe = require("frame_probe")
local storage = require("storage")

local ROOT = storage.get_root_dir()
local CODEC = type(args) == "table" and args.codec == true
local PHASE = type(args) == "table" and args.phase or "all"
local RUN_EXPORT = PHASE == "all" or PHASE == "export"
local RUN_TRANSFORM = PHASE == "all" or PHASE == "transform"

local function remove_if_exists(path)
    if storage.exists(path) then
        assert(os.remove(path))
    end
end

local function full_gc()
    collectgarbage("collect")
    collectgarbage("collect")
end

local function assert_near(actual, baseline, tolerance, label)
    local delta = baseline - actual
    assert(delta <= tolerance, string.format("%s dropped by %d bytes (actual=%d baseline=%d)", label, delta, actual, baseline))
end

local function check_save_and_remove(path, frame, decode_codec)
    remove_if_exists(path)
    local res, err = image.save_file(path, frame)
    assert(res ~= nil and res.bytes > 0, string.format("save_file(%s) failed: %s", path, err and err.message or "unknown"))
    local st = storage.stat(path)
    assert(st ~= nil and st.size == res.bytes)
    if decode_codec then
        local decoded <close> = image.load_file(path)
        local di = decoded:info()
        local si = frame:info()
        assert(di.width == si.width and di.height == si.height)
    end
    remove_if_exists(path)
    return res.bytes
end

full_gc()
local stats0 = probe.heap_stats()
local base_free = stats0.free
local base_largest = stats0.largest
local report = {
    phase = PHASE,
    psram = stats0.psram,
    base_free = base_free,
    base_largest = base_largest,
    reserve = stats0.reserve,
}

if RUN_EXPORT then
    -- 1. Streaming save_file (.png for YUYV/UYVY, .jpg for 640x480 GRAY8 and 1280x720 YUYV).
    do
        local png_yuyv <close> = probe.pattern(320, 240, "YUYV")
        check_save_and_remove(storage.join_path(ROOT, "mem_yuyv.png"), png_yuyv, true)

        local png_uyvy <close> = probe.pattern(160, 120, "UYVY")
        check_save_and_remove(storage.join_path(ROOT, "mem_uyvy.png"), png_uyvy, true)
    end

    for _, spec in ipairs({{640, 480, "GREY"}, {1280, 720, "YUYV"}}) do
        local w, h, fourcc = spec[1], spec[2], spec[3]
        local frame <close> = probe.pattern(w, h, fourcc)
        full_gc()
        local before = probe.heap_stats()
        local bytes = check_save_and_remove(storage.join_path(ROOT, "mem_stream.jpg"), frame, CODEC and w == 640)
        full_gc()
        local after = probe.heap_stats()
        if stats0.psram then
            assert_near(after.free, before.free, 64 * 1024, string.format("save_file %dx%d %s", w, h, fourcc))
        end
        report[string.format("jpg_%dx%d_%s", w, h, fourcc)] = bytes
    end

    -- 2. Hardware JPEG codec checks: encode buffer shrink + JPEG->GRAY8 single cache.
    if CODEC then
        do
            local rgb720 <close> = probe.pattern(1280, 720, "RGBP")
            full_gc()
            local before = probe.heap_stats()
            local jpg720 <close> = image.convert(rgb720, image.JPEG)
            local ji = jpg720:info()
            assert(ji.pixel_format == "JPEG" and ji.bytes > 0)
            local during = probe.heap_stats()
            if stats0.psram then
                local used = before.free - during.free
                -- Verify the oversized 900 KB (input_size/2) output buffer shrank near ji.bytes.
                assert(used < 400 * 1024, string.format("720p JPEG convert pinned too much PSRAM: used=%d bytes=%d", used, ji.bytes))
                report.jpg_convert_720p_used = used
                report.jpg_convert_720p_bytes = ji.bytes
            end
        end

        do
            local jpg_path = storage.join_path(ROOT, "mem_gray_src.jpg")
            remove_if_exists(jpg_path)
            do
                local src640 <close> = probe.pattern(640, 480, "RGBP")
                local encoded <close> = image.convert(src640, image.JPEG)
                assert(image.save_file(jpg_path, encoded))
            end
            full_gc()
            local before = probe.heap_stats()

            local jpg <close> = image.load_file(jpg_path)
            local gray <close> = image.convert(jpg, image.GRAY8)
            jpg:release()
            local gi = gray:info()
            assert(gi.width == 640 and gi.height == 480 and gi.pixel_format == "GREY")
            full_gc()
            local after = probe.heap_stats()
            remove_if_exists(jpg_path)
            if stats0.psram then
                local retained = before.free - after.free
                -- Only JPEG + GRAY8 (~350 KB total) may stay cached, not JPEG + RGB565LE + GRAY8 (~960 KB).
                assert(retained < 512 * 1024, string.format("JPEG->GRAY8 retained too much PSRAM: %d bytes", retained))
                report.jpeg_to_gray_retained = retained
            end
        end
    end

    full_gc()
    local post_export = probe.heap_stats()
    if stats0.psram then
        assert_near(post_export.free, base_free, 64 * 1024, "export heap recovery")
        assert_near(post_export.largest, base_largest, 128 * 1024, "export largest block recovery")
    end
    report.post_free = post_export.free
    report.post_largest = post_export.largest
    print(string.format("[image_memory:export] psram=%s base_free=%d post_free=%d base_largest=%d post_largest=%d jpg720_used=%s jpg720_bytes=%s jpg2gray_retained=%s",
        tostring(report.psram), report.base_free, report.post_free, report.base_largest, report.post_largest,
        tostring(report.jpg_convert_720p_used or "na"), tostring(report.jpg_convert_720p_bytes or "na"),
        tostring(report.jpeg_to_gray_retained or "na")))
end

if RUN_TRANSFORM then
    -- 1. Fused crop+resize/transform at 640x480 and 1280x720 without pinning intermediate full-frame conversions on source.
    for _, res in ipairs({{640, 480}, {1280, 720}}) do
        local w, h = res[1], res[2]
        local yuyv <close> = probe.pattern(w, h, "YUYV")
        full_gc()
        local before = probe.heap_stats()

        -- Nearest filter exercises the CPU fallback path; the transient RGB565LE conversion must not stay cached on yuyv.
        do
            local near <close> = image.transform(yuyv, {
                crop = {x = 32, y = 24, width = w - 64, height = h - 48},
                width = 160,
                height = 120,
                format = image.RGB565,
                filter = "nearest",
            })
            local ni = near:info()
            assert(ni.width == 160 and ni.height == 120 and ni.pixel_format == "RGBP")
        end
        full_gc()
        local after_near = probe.heap_stats()
        if stats0.psram then
            assert_near(after_near.free, before.free, 64 * 1024, string.format("resize nearest %dx%d no store bloat", w, h))
        end

        -- Bilinear fused transform exercises PPA on P4 and single-pass CPU sampling on S3/Linux.
        do
            local xform <close> = image.transform(yuyv, {
                crop = {x = 64, y = 48, width = w - 128, height = h - 96},
                width = 240,
                height = 320,
                format = image.RGB565,
                rotate = 90,
                flip_x = true,
                filter = "bilinear",
            })
            local xi = xform:info()
            assert(xi.width == 240 and xi.height == 320 and xi.pixel_format == "RGBP")
        end
        full_gc()
        local after_xform = probe.heap_stats()
        if stats0.psram then
            assert_near(after_xform.free, before.free, 64 * 1024, string.format("transform %dx%d recovery", w, h))
        end
    end

    -- 2. Full recovery check and deterministic low-memory OOM test on PSRAM targets.
    full_gc()
    local stats_recovered = probe.heap_stats()
    if stats0.psram then
        assert_near(stats_recovered.free, base_free, 64 * 1024, "full heap recovery")
        assert_near(stats_recovered.largest, base_largest, 128 * 1024, "largest block recovery")

        local pressure = {}
        local target_free = stats0.reserve + 1024 * 1024
        for _, chunk in ipairs({512 * 1024, 128 * 1024, 32 * 1024}) do
            while probe.heap_stats().free > target_free do
                local blk = probe.reserve_heap(chunk)
                if not blk then
                    break
                end
                pressure[#pressure + 1] = blk
            end
        end

        local low = probe.heap_stats()
        assert(low.free <= target_free, string.format("failed to lower PSRAM free below %d (free=%d)", target_free, low.free))
        local small <close> = probe.pattern(64, 64, "RGBP")
        local oom_ok, oom_err = pcall(image.transform, small, {width = 1280, height = 720})
        assert(not oom_ok, "expected OOM when PSRAM free is below 1280x720 output + reserve")
        assert(tostring(oom_err):find("NO_MEM") or tostring(oom_err):find("no memory"),
            "unexpected OOM error: " .. tostring(oom_err))

        for i = #pressure, 1, -1 do
            pressure[i]:release()
            pressure[i] = nil
        end
        full_gc()

        local post_oom = probe.heap_stats()
        assert_near(post_oom.free, base_free, 64 * 1024, "post-OOM heap recovery")
        assert_near(post_oom.largest, base_largest, 128 * 1024, "post-OOM largest block recovery")

        -- Verify normal transforms succeed again after releasing heap pressure.
        local ok_frame <close> = image.transform(small, {width = 128, height = 128})
        assert(ok_frame:info().width == 128)
        report.low_free_oom = low.free
        report.post_oom_free = post_oom.free
        report.post_oom_largest = post_oom.largest
        report.min_free = post_oom.min_free
    end

    print(string.format("[image_memory:transform] psram=%s base_free=%d base_largest=%d low_free_oom=%s post_free=%d post_largest=%d min_free=%d",
        tostring(report.psram), report.base_free, report.base_largest, tostring(report.low_free_oom or "na"),
        report.post_oom_free or stats_recovered.free, report.post_oom_largest or stats_recovered.largest,
        report.min_free or stats_recovered.min_free))
end

return report
