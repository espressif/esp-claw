local im = require("im")
local message, err = im.session.command {message = args.text}
if not message then error(err.message) end
local receipt, send_err = im.send_message {message = message}
if not receipt then error(send_err.message) end
return receipt
