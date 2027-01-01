-- World Moods.
-- One click sets the time, weather, traffic, crowds and clock speed together.
-- Open it from the VISE menu (Insert): Extensions & Custom Menus > World Moods.
--
-- The last mood is remembered. After a restart its weather, traffic, crowds and
-- clock speed come back, but the time of day is left alone.
-- Everything goes back to normal during missions, and returns afterwards.
--
-- Change the numbers below to taste, or copy a block to add a mood.
--   hour, minute   time of day it jumps to
--   weather        names to try, best first
--   traffic        1.0 = your normal traffic (0 to 3)
--   people         1.0 = your normal crowds (0 to 3)
--   clock          1.0 = normal speed, 0.25 = time passes four times slower

local MenuBridge = require("menu_bridge")

-- Extra effects, all optional:
--   puddles    0 to 1, how wet the ground is
--   wind       minimum wind speed
--   waves      sea roughness, 0 (flat) to 12 (hurricane)
--   lightning  { shortest, longest } seconds between extra flashes
local MOODS = {
    { id = "golden_hour", name = "Golden hour cruise, evening",
      about = "6:30 PM sunshine, relaxed traffic. The sunset lasts three times longer.",
      hour = 18, minute = 30, weather = { "sunny", "clear", "extrasunny" },
      traffic = 0.9, people = 1.0, clock = 0.33 },
    { id = "sunny_beach", name = "Sunny beach, afternoon",
      about = "1:00 PM, bright sky, calm sea, lively sidewalks.",
      hour = 13, minute = 0, weather = { "extrasunny", "sunny", "clear" },
      traffic = 1.0, people = 1.4, clock = 0.5, waves = 1 },
    { id = "neon_night", name = "Neon city, night",
      about = "10:00 PM, clear and lively. The night lasts three times longer.",
      hour = 22, minute = 0, weather = { "clear", "clouds", "sunny" },
      traffic = 1.2, people = 1.3, clock = 0.33 },
    { id = "rainy_night", name = "Rainy drive, late night",
      about = "11:30 PM, rain, wet roads, light traffic. The night lasts four times longer.",
      hour = 23, minute = 30, weather = { "rain", "drizzle", "thunder" },
      traffic = 0.6, people = 0.4, clock = 0.25, puddles = 0.6 },
    { id = "storm_night", name = "Extreme thunderstorm, late night",
      about = "1:00 AM, heavy storm, lightning, flooded roads and rough sea.",
      hour = 1, minute = 0, weather = { "thunderstorm", "thunder", "rain" },
      traffic = 0.4, people = 0.2, clock = 0.25,
      puddles = 1.0, wind = 20, waves = 9, lightning = { 5, 12 } },
    { id = "storm_morning", name = "Extreme thunderstorm, morning",
      about = "7:00 AM, dark sky, lightning and pouring rain over the morning traffic.",
      hour = 7, minute = 0, weather = { "thunderstorm", "thunder", "rain" },
      traffic = 0.8, people = 0.4, clock = 0.33,
      puddles = 1.0, wind = 18, waves = 8, lightning = { 6, 14 } },
    { id = "hurricane", name = "Hurricane, afternoon",
      about = "4:00 PM, the worst weather there is. Empty streets and huge waves.",
      hour = 16, minute = 0, weather = { "hurricane", "thunderstorm", "thunder" },
      traffic = 0.2, people = 0.1, clock = 0.5,
      puddles = 1.0, wind = 28, waves = 12, lightning = { 4, 9 } },
    { id = "after_storm", name = "After the storm, morning",
      about = "7:30 AM, clearing clouds and streets still shining wet.",
      hour = 7, minute = 30, weather = { "clouds", "cloudy", "overcast" },
      traffic = 0.6, people = 0.6, clock = 0.5, puddles = 0.9 },
    { id = "quiet_sunrise", name = "Foggy quiet streets, sunrise",
      about = "6:00 AM, mist, almost empty streets. The sunrise lasts twice as long.",
      hour = 6, minute = 0, weather = { "misty", "fog", "foggy" },
      traffic = 0.35, people = 0.4, clock = 0.5, waves = 1 },
    { id = "busy_friday", name = "Busy Friday, evening",
      about = "7:00 PM, busy roads and full sidewalks. The heaviest mood for your PC.",
      hour = 19, minute = 0, weather = { "sunny", "clear", "clouds" },
      traffic = 1.5, people = 1.5, clock = 0.5 },
}

local CHECK_S = 5 -- how often to make sure the weather is still the mood's

local by_id = {}
for _, mood in ipairs(MOODS) do
    by_id[mood.id] = mood
end

local mood = nil -- the mood that is on
local running = false -- false while a mission has the world to itself
local settled = 0 -- seconds in control since the game loaded
local normal_ms = nil -- the game's own clock speed
local flash_in = 0 -- seconds until the next extra lightning flash
local held = nil -- weather this mood is holding
local since_check, since_mission_check, since_poll = 0, 1, 0
local in_mission = false
local banner, banner_until, clock = "", 0, 0
local page = nil

local function say(text)
    banner, banner_until = text, clock + 6
    vise.log("world_moods: " .. text)
end

-- Call a game function; returns nil when it fails.
local function try(name, sig, ...)
    local r = { pcall(vise.native.call, name, sig, ...) }
    if not r[1] then
        return nil
    end
    return table.unpack(r, 2)
end

local function in_control()
    local ped = try("PLAYER::PLAYER_PED_ID", "->h")
    return ped ~= nil
        and vise.native.handle_valid(ped)
        and try("STREAMING::IS_PLAYER_SWITCH_IN_PROGRESS", "->b") ~= true
end

-- Weather ---------------------------------------------------------------------

-- The hashes of the weathers this game has loaded, or nil if it cannot say.
local function loaded_weathers()
    local count = try("VISE::_WEATHER_TYPE_COUNT", "->i32")
    if not count or count < 1 then
        return nil
    end
    local set = {}
    for i = 0, math.min(count, 512) - 1 do
        local hash = try("VISE::_WEATHER_TYPE_AT", "i32->u32", i)
        if hash then
            set[hash % 4294967296] = true
        end
    end
    return set
end

local function set_sky(hash)
    try("MISC::SET_CURR_WEATHER_STATE", "u32,u32,f32,b->", hash, hash, 0, true)
end

-- Set it again now and then, in case something else changed it.
local function keep_sky()
    set_sky(held)
end

local function change_sky(m)
    local known = loaded_weathers()
    held, since_check = nil, 0
    for _, name in ipairs(m.weather) do
        local hash = vise.joaat(name)
        if not known or known[hash % 4294967296] then
            held = hash
            set_sky(hash)
            vise.log("world_moods: weather is now " .. name)
            return true
        end
        vise.log("world_moods: this game has no weather called " .. name)
    end
    return false
end

-- Puddles, wind, waves -----------------------------------------------------------

local function set_effects(m)
    if m.puddles then
        try("MISC::_SET_PUDDLE_LEVEL_OVERRIDE", "f32->", m.puddles)
    else
        try("MISC::_CLEAR_PUDDLE_LEVEL_OVERRIDE", "->")
    end
    try("MISC::SET_WIND_SPEED", "f32->", m.wind or -1)
    try("WATER::_OVERRIDE_OCEAN_BEAUFORT_SCALE", "i32,b->", m.waves or -1, m.waves ~= nil)
    flash_in = if m.lightning then 2 else 0
end

local function update_lightning(m, step)
    if not m.lightning then
        return
    end
    flash_in -= step
    if flash_in <= 0 then
        try("MISC::FORCE_LIGHTNING_FLASH", "->")
        flash_in = m.lightning[1] + math.random() * (m.lightning[2] - m.lightning[1])
    end
end

-- Traffic and crowds (the game forgets these every frame) ------------------------

local function traffic_cap(value)
    try("VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_CAP", "f32->", value)
end

local function keep_streets(m)
    local cars, people = m.traffic, m.people
    if cars ~= 1 then
        try("VEHICLE::SET_RANDOM_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME", "f32->", cars)
        try("VEHICLE::_SET_VEHICLE_DENSITY_MULTIPLIER_ON_ROADS_THIS_FRAME", "f32->", cars)
        -- parked cars stay as they are
        try("VEHICLE::SET_PARKED_VEHICLE_DENSITY_MULTIPLIER_THIS_FRAME", "f32->", 1)
    end
    if people ~= 1 then
        try("PED::SET_PED_DENSITY_MULTIPLIER_THIS_FRAME", "f32->", people)
        if people < 1 then
            -- these two can only thin a crowd out
            try("PED::SET_SCENARIO_PED_DENSITY_MULTIPLIER_THIS_FRAME", "f32->", people)
            try("PED::_SET_WANDERING_PED_DENSITY_MULTIPLIER_THIS_FRAME", "f32->", people)
        end
    end
end

-- Clock -------------------------------------------------------------------------

local function set_clock_speed(speed)
    if not normal_ms then
        local ms = try("CLOCK::GET_MILLISECONDS_PER_GAME_MINUTE", "->i32")
        if not ms or ms < 1 or ms > 600000 then
            return
        end
        normal_ms = ms
    end
    local ms = math.clamp(math.round(normal_ms / speed), 1, 600000)
    try("CLOCK::_SET_MILLISECONDS_PER_GAME_MINUTE", "i32->", ms)
end

-- Turning moods on and off --------------------------------------------------------

local function world_to_normal()
    if not running then
        return
    end
    running = false
    held = nil
    set_effects({})
    try("MISC::_SET_WEATHER_TYPE_FROZEN", "b->", false)
    traffic_cap(1)
    if normal_ms then
        try("CLOCK::_SET_MILLISECONDS_PER_GAME_MINUTE", "i32->", normal_ms)
    end
end

local function world_to_mood(m, set_time)
    running = true
    if set_time then
        try("CLOCK::SET_CLOCK_TIME", "i32,i32,i32,b->", m.hour, m.minute, 0, false)
    end
    traffic_cap(math.max(1, m.traffic))
    set_clock_speed(m.clock)
    set_effects(m)
    if not change_sky(m) then
        say("The weather could not be changed")
    end
end

local function show_choice()
    for _, m in ipairs(MOODS) do
        page:set_label(m.id, if mood == m then m.name .. "  (on)" else m.name)
    end
end

local remembered = by_id[vise.storage.get("mood")] -- waits until the game has settled
local pending = nil -- menu choice, carried out on the next tick

local function carry_out(choice)
    if choice.off then
        world_to_normal()
        mood, remembered = nil, nil
        vise.storage.set("mood", "none")
        say("World back to normal")
    elseif not in_control() then
        say("Wait until you can move, then try again")
    elseif try("VISE::_IS_MISSION_ACTIVE", "->b") == true then
        in_mission = true
        say("Finish or leave the mission first")
    else
        in_mission = false
        mood, remembered = choice.mood, nil
        vise.storage.set("mood", mood.id)
        say(mood.name)
        world_to_mood(mood, true)
    end
    show_choice()
end

local bridge = MenuBridge.new()
page = bridge:add_menu("world_moods", "World Moods",
    "Click a mood to change the time, weather and streets. Your last mood is remembered.")
for _, m in ipairs(MOODS) do
    page:add_action(m.id, m.name, m.about, function()
        pending = { mood = m }
    end)
end
page:add_action("normal", "Back to normal", "Gives the time, weather, traffic and crowds back to the game.", function()
    pending = { off = true }
end)

local synced = false

vise.on_tick(function(dt)
    if not vise.native.available() then
        return
    end
    local step = math.clamp(dt, 0, 0.25)
    clock += step

    since_mission_check += step
    if since_mission_check >= 0.5 then
        since_mission_check = 0
        in_mission = try("VISE::_IS_MISSION_ACTIVE", "->b") == true
        if not in_control() then
            settled = 0
        end
    end
    settled += step

    since_poll += step
    if since_poll >= 0.1 then
        since_poll = 0
        bridge:poll()
    end
    if pending then
        local choice = pending
        pending = nil
        carry_out(choice)
    end
    if not synced or bridge:is_dirty() then
        synced = true
        bridge:sync(true)
    end

    -- Bring the last mood back once the game has settled.
    if remembered and settled >= 5 and not in_mission then
        mood, remembered = remembered, nil
        show_choice()
        say(mood.name .. " (remembered)")
        world_to_mood(mood, false)
    end

    if not mood then
        return
    end
    if in_mission then
        if running then
            world_to_normal()
            vise.log("world_moods: paused for a mission")
        end
        return
    end
    if not running then
        if settled < 5 then
            return
        end
        world_to_mood(mood, false)
        vise.log("world_moods: mission over, mood is back")
    end

    keep_streets(mood)
    update_lightning(mood, step)
    if held then
        since_check += step
        if since_check >= CHECK_S then
            since_check = 0
            keep_sky()
        end
    end
end)

vise.on_unload(function()
    world_to_normal()
end)

if vise.ui.available() then
    vise.ui.on_hud(function()
        if clock < banner_until then
            vise.ui.draw_text(40, 70, banner, 1, 1, 1, 1)
        end
    end)
end

vise.log("world_moods: loaded. VISE menu > Extensions & Custom Menus > World Moods")
