local server = require("http_server")

assert(not pcall(server.app, "bad id"), "app ids reject spaces")
local app = server.app(args.app)
assert(not pcall(app.mount_static, app, "relative/www"), "static root must be absolute")
assert(not pcall(app.get, app, "no-slash", function() end), "route paths must be absolute")
app:mount_static(args.static_dir)
assert(app:url() == "/lua/" .. args.app .. "/")

app:get("/state", function(req)
    return { json = { ok = true, method = req.method, path = req.path, x = req.query.x } }
end)
app:post("/echo", function(req)
    return { body = req.body, content_type = req.content_type, status = 201 }
end)
app:get("/empty", function()
    return nil
end)
app:serve_forever()
