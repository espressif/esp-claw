local receipt, err = require("im").send_message(args)
if not receipt then error(err.message) end
return receipt
