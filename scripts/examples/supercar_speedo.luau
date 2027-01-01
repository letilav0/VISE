-- Supercar arc speedometer. Shows only while you are in a vehicle.
-- VISE menu (Insert): Extensions & Custom Menus > Supercar Speedometer.
-- Switch off the built-in one: Vehicle Menu > Speedometer HUD > Off.
-- The plate shows D, R or N. The game does not report the gear number.

local MenuBridge = require("menu_bridge")

local SIZE = 1.0 -- make bigger or smaller
local MARGIN = 24 -- distance from the bottom right corner, at 1080p

local UNITS = {
    kmh = { factor = 3.6, max = 320, step = 40, label = "km/h" },
    mph = { factor = 2.236936, max = 200, step = 25, label = "mph" },
}
local TICKS, RED_FROM = 60, 50
local START, SWEEP = 160, 220 -- degrees of the arc

local show = vise.storage.get("show") ~= false
local unit = if vise.storage.get("unit") == "mph" then "mph" else "kmh"

local driving, speed_ms, shown_ms, plate = false, 0, 0, "N"
local screen_w, screen_h, since_screen = 1920, 1080, 5
local since_poll = 0

local function try(name, sig, ...)
    local r = { pcall(vise.native.call, name, sig, ...) }
    if not r[1] then
        return nil
    end
    return table.unpack(r, 2)
end

local function read_screen()
    local w, h = buffer.create(8), buffer.create(8)
    local ok = pcall(vise.native.call, "GRAPHICS::GET_ACTUAL_SCREEN_RESOLUTION", "buf,buf->", w, h)
    local sw, sh = buffer.readi32(w, 0), buffer.readi32(h, 0)
    if ok and sw >= 640 and sh >= 480 then
        screen_w, screen_h = sw, sh
    end
end

local function read_car()
    local ped = try("PLAYER::PLAYER_PED_ID", "->h")
    if not ped or try("PED::IS_PED_IN_ANY_VEHICLE", "h,b->b", ped, false) ~= true then
        return false
    end
    local car = try("PED::GET_VEHICLE_PED_IS_USING", "h,b->h", ped, false)
    local speed = car and try("ENTITY::GET_ENTITY_SPEED", "h->f32", car)
    if type(speed) ~= "number" then
        return false
    end
    speed_ms = math.max(speed, 0)
    local v = try("ENTITY::GET_ENTITY_SPEED_VECTOR", "h,b->v3", car, true)
    local forward = if v then v.y else 0
    plate = if speed_ms < 0.5 then "N" elseif forward < -0.5 then "R" else "D"
    return true
end

-- Drawing -------------------------------------------------------------------------

local function draw()
    if not show or not driving then
        return
    end
    local u = UNITS[unit]
    local value = shown_ms * u.factor
    local k = SIZE * screen_h / 1080
    local left = screen_w - (320 + MARGIN) * k
    local top = screen_h - (220 + MARGIN) * k
    local function X(x) return left + x * k end
    local function Y(y) return top + y * k end
    local ui = vise.ui

    ui.draw_rect(X(0), Y(0), 320 * k, 220 * k, 0.03, 0.035, 0.043, 0.82, 14 * k)

    local lit = math.clamp(value / u.max, 0, 1)
    for i = 0, TICKS do
        local a = math.rad(START + i * SWEEP / TICKS)
        local c, s = math.cos(a), math.sin(a)
        local red = i > RED_FROM
        local inner = if red then 108 else 112
        local r, g, b
        if i / TICKS <= lit and value >= 0.5 then
            r, g, b = 0.96, 0.96, 0.96
            if red then r, g, b = 1, 0.16, 0.12 end
        else
            r, g, b = 0.13, 0.15, 0.16
            if red then r, g, b = 0.29, 0.08, 0.07 end
        end
        ui.draw_line(X(160 + inner * c), Y(142 + inner * s), X(160 + 124 * c), Y(142 + 124 * s), r, g, b, 1, 2.5 * k)
    end

    for i = 0, 8 do
        local a = math.rad(START + i * SWEEP / 8)
        local r, g, b = 0.47, 0.49, 0.53
        if i > 6 then r, g, b = 1, 0.35, 0.31 end
        ui.draw_text_px(X(160 + 94 * math.cos(a)), Y(136 + 94 * math.sin(a)), tostring(i * u.step),
            11 * k, r, g, b, 1, 1, 1)
    end

    -- Slanted digits, centred. A plain number is drawn if the pictures are missing.
    local text = tostring(math.floor(value + 0.5))
    local w, h, gap = 44, 60, 38
    local x = 160 - ((#text - 1) * gap + w) / 2
    for i = 1, #text do
        local ok = ui.draw_image("supercar_speedo/" .. string.sub(text, i, i) .. ".png",
            X(x + (i - 1) * gap), Y(94), w * k, h * k, 1, 1, 1, 1)
        if not ok then
            ui.draw_text_px(X(160), Y(96), text, 54 * k, 1, 1, 1, 1, 2, 1)
            break
        end
    end
    ui.draw_text_px(X(160), Y(155), u.label, 13 * k, 0.55, 0.58, 0.62, 1, 1, 1)

    ui.draw_rect(X(138), Y(176), 44 * k, 30 * k, 1, 0.16, 0.12, 1, 5 * k)
    ui.draw_text_px(X(160), Y(180), plate, 20 * k, 1, 1, 1, 1, 2, 1)
end

-- Menu ----------------------------------------------------------------------------

local bridge = MenuBridge.new()
local page = bridge:add_menu("supercar_speedo", "Supercar Speedometer", "A speedometer for any vehicle.")

local function mark()
    page:set_label("kmh", if unit == "kmh" then "Use km/h  (on)" else "Use km/h")
    page:set_label("mph", if unit == "mph" then "Use mph  (on)" else "Use mph")
end

page:add_toggle("show", "Show speedometer", "Shows while you are in a vehicle.", show, function(on)
    show = on
    vise.storage.set("show", on)
end)
for _, id in ipairs({ "kmh", "mph" }) do
    page:add_action(id, "Use " .. UNITS[id].label, "Changes the speed units.", function()
        unit = id
        vise.storage.set("unit", id)
        mark()
    end)
end
mark()

local synced = false

vise.on_tick(function(dt)
    local step = math.clamp(dt, 0, 0.25)
    since_poll += step
    if since_poll >= 0.1 then
        since_poll = 0
        bridge:poll()
    end
    if not synced or bridge:is_dirty() then
        synced = true
        bridge:sync(true)
    end
    if not vise.native.available() then
        driving = false
        return
    end
    since_screen += step
    if since_screen >= 2 then
        since_screen = 0
        read_screen()
    end
    driving = show and read_car()
    -- ease the number so it does not flicker
    shown_ms += (speed_ms - shown_ms) * math.min(step * 12, 1)
    if not driving then
        shown_ms, speed_ms = 0, 0
    end
end)

if vise.ui.available() then
    vise.ui.on_hud(draw)
end

vise.log("supercar_speedo: loaded")
