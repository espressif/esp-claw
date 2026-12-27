local pkg = require("pkg")
local wait = require("wait")

local query = { kind = "app", lang = "zh-cn" }

assert(not pcall(pkg.install, "theme", "demo"), "unknown kinds raise")
assert(not pcall(pkg.install, "app", "../demo"), "invalid ids raise")
local missing, err = pkg.catalog(query)
assert(missing == nil and err.code == "not_cached", "catalog needs a refresh first")

local watch = pkg.watch()
local refreshed = pkg.wait(assert(pkg.refresh(query)), 5000)
assert(refreshed.state == "done" and refreshed.result == "refreshed", refreshed.state)
assert(watch:take(), "job changes reach the watcher")

local page = assert(pkg.catalog(query))
assert(#page.items == 1 and page.has_more == false)
local item = page.items[1]
assert(item.id == "demo" and item.state == "available" and item.description == "演示", item.state)
assert(item.description_i18n == nil)

-- Icons download in the background and announce themselves through the watcher.
local icon, icon_err = pkg.icon(item.icon_url)
assert(icon == nil and icon_err.code == "pending")
while not icon do
    wait.any({ watch }, 5000)
    watch:take()
    icon = pkg.icon(item.icon_url)
end
assert(icon:match("%.png$"), icon)
local _, bad_icon = pkg.icon("https://elsewhere.test/icon")
assert(bad_icon.code == "invalid_argument")

local job = assert(pkg.install("app", "demo"))
local _, duplicate = pkg.install("app", "demo")
assert(duplicate.code == "busy", "one active job per package")
local info
repeat
    wait.any({ watch }, 5000)
    watch:take()
    info = assert(pkg.job(job))
until info.state ~= "queued" and info.state ~= "running"
assert(info.state == "done" and info.result == "installed" and info.package == "demo", info.state)

local installed = pkg.installed("app")
assert(#installed == 1 and installed[1].id == "demo" and installed[1].version == "1.0.0")
assert(installed[1].update == false)
assert(pkg.catalog(query).items[1].state == "installed")
assert(pkg.wait(assert(pkg.install("app", "demo"))).result == "up_to_date")

local jobs = pkg.jobs()
assert(#jobs >= 3 and jobs[1].id < jobs[#jobs].id, "jobs are listed oldest first")

assert(pkg.wait(assert(pkg.remove("app", "demo"))).result == "removed")
local failed = pkg.wait(assert(pkg.remove("app", "demo")))
assert(failed.state == "failed" and failed.error.code == "not_installed")
local _, unknown = pkg.job(999999)
assert(unknown.code == "not_found")
watch:close()
assert(not pcall(watch.take, watch), "closed watchers raise")

local account = pkg.account()
assert(account.signed_in == false and account.user_code == nil)
assert(#pkg.packages("app") == 0)
local publish = pkg.wait(assert(pkg.publish("app", "demo", { notes = "hello" })))
assert(publish.action == "publish" and publish.error.code == "unauthorized", publish.state)
local _, bad_version = pkg.publish("app", "demo", { version = "v1" })
assert(bad_version.code == "invalid_argument")
assert(not pcall(pkg.publish, "app", "demo", { notes = string.rep("x", 2001) }), "long notes raise")
