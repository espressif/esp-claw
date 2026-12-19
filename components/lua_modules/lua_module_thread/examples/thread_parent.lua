-- Start two child jobs that coordinate a handoff across queue, semaphore, and
-- mutex lock, then collect their outputs and clean up shared sync primitives.
local thread = require("thread")
local time = require("time")
local runtime = require("runtime")

local sync = thread.sync
local opts = type(args) == "table" and args or {}

local script_dir = assert(runtime.context().script_path, "run as a file job"):match("^(.*)/[^/]+$")
local child_a_path = opts.child_a_path or script_dir .. "/thread_child_a.lua"
local child_b_path = opts.child_b_path or script_dir .. "/thread_child_b.lua"

local queue_to_a = "thread_demo_to_a"
local queue_to_b = "thread_demo_to_b"
local queue_to_parent = "thread_demo_to_parent"
local sem_name = "thread_demo_sem"
local lock_name = "thread_demo_lock"

local function cleanup()
    pcall(sync.queue_delete, queue_to_a)
    pcall(sync.queue_delete, queue_to_b)
    pcall(sync.queue_delete, queue_to_parent)
    pcall(sync.sem_delete, sem_name)
    pcall(sync.lock_delete, lock_name)
end

local function wait_job_done(name)
    local deadline_ms = 5000
    local waited_ms = 0

    while waited_ms < deadline_ms do
        local snapshot, err = thread.get(name)
        assert(snapshot, err and err.message)
        if snapshot.status == "done" then
            return assert(thread.tail(name)).log
        end
        time.sleep_ms(100)
        waited_ms = waited_ms + 100
    end
    error(name .. " did not finish")
end

cleanup()

local ok, err = xpcall(function()
    assert(sync.queue_create(queue_to_a, { depth = 4, item_size = 512 }))
    assert(sync.queue_create(queue_to_b, { depth = 4, item_size = 512 }))
    assert(sync.queue_create(queue_to_parent, { depth = 4, item_size = 512 }))
    assert(sync.sem_create(sem_name, { max = 1, initial = 0 }))
    assert(sync.lock_create(lock_name))

    assert(thread.start(child_a_path, {
        queue_to_a = queue_to_a,
        queue_to_b = queue_to_b,
        sem_name = sem_name,
        lock_name = lock_name,
    }, {
        name = "thread_child_a",
        timeout_ms = 5000,
        replace = true,
    }))

    assert(thread.start(child_b_path, {
        queue_to_b = queue_to_b,
        queue_to_parent = queue_to_parent,
        sem_name = sem_name,
        lock_name = lock_name,
    }, {
        name = "thread_child_b",
        timeout_ms = 5000,
        replace = true,
    }))

    assert(sync.queue_send(queue_to_a, "parent\0child_a\0ping", 5000))

    local ack = assert(sync.queue_recv(queue_to_parent, 5000))
    assert(ack == "child_b\0parent\0ack")

    local output_a = wait_job_done("thread_child_a")
    local output_b = wait_job_done("thread_child_b")
    assert(output_a:find("thread_child_a ok", 1, true))
    assert(output_b:find("thread_child_b ok", 1, true))
end, tostring)

cleanup()
if not ok then
    error(err)
end

print("thread_parent ok")
