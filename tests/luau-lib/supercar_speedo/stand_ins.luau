-- Test stand-ins for the screen, the car and the HUD drawing calls. CMake puts
-- the real script after them.
local real = vise
local hud
local S = { speed = 51.7, vy = 40, car = true }
local ops = {}
local function out(...)
    local t = {}
    for i, v in { ... } do t[i] = if type(v) == "number" then (if math.abs(v) <= 1 then string.format("%.2f", v) else string.format("%.0f", v)) else tostring(v) end
    table.insert(ops, table.concat(t, "|"))
end
local vise = setmetatable({
    ui = {
        available = function() return true end,
        on_hud = function(f) hud = f end,
        draw_rect = function(...) out("rect", ...) end,
        draw_line = function(...) out("line", ...) end,
        draw_text_px = function(...) out("text", ...) return true end,
        draw_image = function(...) out("img", ...) return true end,
    },
    native = {
        available = function() return true end,
        call = function(name, sig, a, b)
            if name == "PLAYER::PLAYER_PED_ID" then return 1 end
            if name == "PED::IS_PED_IN_ANY_VEHICLE" then return S.car end
            if name == "PED::GET_VEHICLE_PED_IS_USING" then return 2 end
            if name == "ENTITY::GET_ENTITY_SPEED" then return S.speed end
            if name == "ENTITY::GET_ENTITY_SPEED_VECTOR" then return { x = 0, y = S.vy, z = 0 } end
            buffer.writei32(a, 0, 1920) buffer.writei32(b, 0, 1080)
        end,
    },
}, { __index = real })
real.events.on("test:car", function(c) for k, v in pairs(c) do S[k] = v end end)
real.events.on("test:draw", function(page)
    if page == 1 then
        table.clear(ops)
        hud()
        real.log("FRAME " .. #ops)
    end
    local first = (page - 1) * 56 + 1
    for i = first, math.min(#ops, first + 55), 4 do
        real.log("DRAW~" .. table.concat(ops, "~", i, math.min(i + 3, #ops)))
    end
end)
