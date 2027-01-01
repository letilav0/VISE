local T = require("vise_test")
local function frame() for p = 1, 3 do vise.events.emit("test:draw", p); T.wait(100) end end
T.test("forward shows D and the speed", function() T.wait(3000); frame(); T.logged("|D|"); T.logged("supercar_speedo/1.png") end)
T.test("reverse shows R", function() vise.events.emit("test:car", { speed = 3, vy = -3 }); T.wait(2000); T.reset(); frame(); T.logged("|R|") end)
T.test("stopped shows N", function() vise.events.emit("test:car", { speed = 0, vy = 0 }); T.wait(2000); T.reset(); frame(); T.logged("|N|") end)
T.test("nothing is drawn on foot", function() vise.events.emit("test:car", { car = false }); T.wait(500); T.reset(); frame(); T.logged("FRAME 0") end)