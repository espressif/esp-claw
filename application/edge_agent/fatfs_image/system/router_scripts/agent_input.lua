local receipt, err = require("agent").session.input {text = args.text}
if not receipt then error(err.message) end
return receipt
