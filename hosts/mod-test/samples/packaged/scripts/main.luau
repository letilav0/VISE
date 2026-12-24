--!strict
local words = require("@/words")

vise.events.on("packaged:hello", function(payload: any)
    vise.log(vise.mod.id .. ": " .. words.greeting(payload.name))
end)
