--!strict
local T = require("vise_test")
local words = require("packaged/words")

T.test("runs the entry with its @/ modules", function()
    vise.events.emit("packaged:hello", { name = "Lucia" })
    T.logged("packaged: hello Lucia")
end)

T.test("tests a package module directly", function()
    T.equal(words.greeting("Jason"), "hello Jason")
end)
