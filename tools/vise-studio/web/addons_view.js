// SPDX-License-Identifier: MIT
import { basename, button, el, notice, scope, viewRoot } from "./ui.js";

const tabs = [
  ["weapon", "Custom Weapon", "studio_stage_custom_weapon", "Stage Custom Weapon"],
  ["props", "Body Prop & Add-on Prop", "studio_stage_body_prop_script", "Stage Body Prop"],
  ["timecycle", "TimeCycle & Atmosphere", "studio_stage_timecycle_preset", "Stage TimeCycle Preset"],
  ["modshop", "Vehicle Modshop Kit", "studio_stage_modshop_kit", "Stage Modshop Kit"],
];

function attachField(container, label, input) {
  const field = el("label", "field");
  field.append(el("span", "", label), input);
  container.append(field);
  return input;
}

function input(container, label, placeholder = "", type = "text") {
  const control = el("input");
  control.type = type;
  control.placeholder = placeholder;
  control.required = true;
  return attachField(container, label, control);
}

function select(container, label, options) {
  const control = el("select");
  for (const [value, title] of options) {
    const option = el("option", "", title);
    option.value = value;
    control.append(option);
  }
  return attachField(container, label, control);
}

function number(container, label, value, min, max, step, slider = false) {
  const control = input(container, label, "", slider ? "range" : "number");
  Object.assign(control, { min, max, step, value });
  if (slider) {
    const readout = el("output", "mono");
    control.parentElement.append(readout);
    control.oninput = () => { readout.textContent = control.value; };
    control.oninput();
  }
  return control;
}

function fields(container) {
  const group = el("div", "encode-fields");
  container.append(group);
  return group;
}

function picker(container, { life, ctx, update }, label, extension) {
  let path = null;
  const pick = button("Choose file…", () => ctx.run(async () => {
    const selected = await ctx.invoke("pick_file", {
      title: label,
      extensions: [extension],
    });
    if (selected && life.alive && pick.isConnected) {
      path = selected;
      pick.textContent = basename(path);
      pick.title = path;
      clear.hidden = false;
      update();
    }
  }));
  const clear = button("Clear", () => {
    path = null;
    pick.textContent = "Choose file…";
    pick.title = "";
    clear.hidden = true;
    update();
  });
  clear.hidden = true;
  const group = el("div", "field");
  pick.setAttribute("aria-label", label);
  clear.setAttribute("aria-label", "Clear " + label);
  group.append(el("span", "", label), pick, clear);
  container.append(group);
  return () => path;
}

function weapon(form, ctx) {
  const identity = fields(form);
  const name = input(identity, "Weapon name", "Neon Pistol");
  const id = input(identity, "Weapon ID / slug", "my_neon_pistol");
  const template = select(identity, "Base template", [
    ["WEAPON_PISTOL", "Pistol · Klose K17"],
    ["WEAPON_CARBINERIFLE", "Carbine rifle · Duke 556"],
    ["WEAPON_SMG", "SMG · Vom Feuer VF5"],
    ["WEAPON_PUMPSHOTGUN", "Pump shotgun · Moreland 850"],
    ["WEAPON_SNIPERRIFLE", "Sniper rifle · Fairview FF-SR"],
    ["custom", "Other stock weaponspec…"],
  ]);
  const custom = input(identity, "Stock weaponspec name", "weaponspec_…");
  template.onchange = () => {
    custom.parentElement.hidden = template.value !== "custom";
    custom.disabled = template.value !== "custom";
  };
  template.onchange();
  const stats = fields(form);
  const damage = number(stats, "Damage target", 25, 0, 200, 1, true);
  const clip = number(stats, "Clip size target", 12, 1, 100, 1, true);
  const range = number(stats, "Range target (m)", 60, 1, 500, 1, true);
  const fireRate = number(stats, "Fire rate target (RPM)", 360, 2, 1500, 1, true);
  form.append(el("p", "muted", "The script records these design targets. In-game stats come from the shared stock template."));
  const icons = fields(form);
  const iconPng = picker(icons, ctx, "Optional icon PNG", "png");
  const action = select(icons, "Icon PNG action", [
    ["add", "Add unique icon key"],
    ["replace", "Replace template icon globally"],
  ]);
  const key = input(icons, "Optional icon name or 64-bit hex key", "Auto from weapon ID when adding");
  key.required = false;
  action.onchange = () => {
    key.disabled = action.value === "replace";
    key.parentElement.hidden = key.disabled;
  };
  form.append(el("p", "muted", "Staging resolves the final icon key against the game’s UI texture pool."));
  return () => ({
    name: name.value, id: id.value, template: template.value === "custom" ? custom.value : template.value,
    damage: damage.valueAsNumber, clip: clip.valueAsNumber, range: range.valueAsNumber,
    fireRate: fireRate.valueAsNumber, iconPng: iconPng(), iconKey: key.disabled ? null : key.value,
    replaceIcon: action.value === "replace",
  });
}

function props(form, ctx) {
  const identity = fields(form);
  const model = input(identity, "Prop model name or 64-bit hex hash", "prop_am_camera_action_01a");
  const bone = select(identity, "Ped bone", [
    "SKEL_Head", "SKEL_Spine3", "SKEL_R_Hand", "SKEL_L_Hand", "SKEL_Pelvis",
    "SKEL_Neck_1", "SKEL_R_Foot", "SKEL_L_Foot",
  ].map((name) => [name, name]));
  const likeDonor = input(
    identity,
    "Donor .like model (optional)",
    "e.g. prop_am_camera_action_01a",
  );
  likeDonor.required = false;
  const transforms = fields(form);
  const offset = ["X · right", "Y · forward", "Z · up"].map((label, index) =>
    number(transforms, label + " (m)", index === 2 ? 0.4 : 0, -10, 10, 0.01),
  );
  const rotation = ["Pitch", "Roll", "Yaw"].map((label) =>
    number(transforms, label + " (°)", 0, -360, 360, 0.1),
  );
  const assets = el("details", "card");
  assets.append(el("summary", "", "Include add-on prop files"));
  const inputs = fields(assets);
  const drawable = picker(inputs, ctx, "Drawable (.zdr)", "zdr");
  const archetype = picker(inputs, ctx, "Archetype (.ztyp)", "ztyp");
  const needs = picker(inputs, ctx, "Texture dependencies (.zdr.needs)", "needs");
  assets.append(el("p", "muted", "Select the matching drawable and archetype to package them under stream/addon."));
  form.append(assets);
  return () => ({
    model: model.value, bone: bone.value,
    likeDonor: likeDonor.value.trim() || null,
    offset: offset.map((n) => n.valueAsNumber), rotation: rotation.map((n) => n.valueAsNumber),
    drawablePath: drawable(), archetypePath: archetype(), needsPath: needs(),
  });
}

function timecycle(form) {
  const identity = fields(form);
  const name = input(identity, "Preset name", "Coastal morning");
  const clock = input(identity, "Set game time on load (optional)", "", "time");
  clock.required = false;
  const atmosphere = fields(form);
  const controls = Object.fromEntries([
    ["atmosphere", "Atmosphere haze", 1, 0, 4],
    ["sky", "Sky intensity", 1, 0, 4],
    ["fog", "Fog density", 0, 0, 1],
    ["exposure", "Exposure tweak", 0, -8, 8],
    ["contrast", "Contrast", 1, 0, 2.5],
    ["bloom", "Bloom", 2.88, 0, 10],
    ["saturation", "Saturation", 1, 0, 1],
    ["sunIntensity", "Sun intensity", 1, 0, 10],
  ].map(([key, label, value, min, max]) =>
    [key, number(atmosphere, label, value, min, max, 0.01, true)],
  ));
  return () => {
    const [hour, minute] = clock.value.split(":").map(Number);
    return {
      name: name.value,
      minuteOfDay: clock.value ? hour * 60 + minute : null,
      ...Object.fromEntries(Object.entries(controls).map(([k, n]) => [k, n.valueAsNumber])),
    };
  };
}

function modshop(form, { update }) {
  const identity = fields(form);
  const vehicle = input(identity, "Vehicle spawn name", "emerus");
  const name = input(identity, "Kit name", "Coastal Street Kit");
  const parts = el("div", "field-group");
  const rows = new Map();
  function addPart() {
    const row = el("div", "encode-fields");
    const slot = input(row, "Part slot name or hash", "0x…");
    const label = input(row, "Part label", "Rear spoiler");
    const price = number(row, "Price", 100, 0, 100000000, 1);
    const bone = el("input");
    bone.readOnly = true;
    bone.value = "From the vehicle asset";
    attachField(row, "Bone binding", bone);
    const remove = button("Remove part", () => {
      rows.delete(row);
      row.remove();
      updateButtons();
      update();
    });
    row.append(remove);
    rows.set(row, { slot, label, price, remove });
    parts.append(row);
    updateButtons();
  }
  function updateButtons() {
    add.disabled = rows.size >= 64;
    for (const row of rows.values()) row.remove.disabled = rows.size === 1;
  }
  const add = button("Add part", () => {
    addPart();
    update();
  });
  form.append(parts, add);
  addPart();
  return () => ({
    vehicle: vehicle.value, name: name.value,
    parts: Array.from(rows.values(), ({ slot, label, price }) => ({
      slot: slot.value, label: label.value, price: price.valueAsNumber,
    })),
  });
}

export function mount(stage, ctx, options = {}) {
  const root = viewRoot("addons");
  const life = scope(root);
  const top = el("div", "toolbar");
  if (options.back) top.append(button("Back to textures", options.back));
  top.append(button("Open staging", () => ctx.show("staged")));
  const tabBar = el("div", "tabs filter-pills");
  const panel = el("section", "panel workbench-panel pane-scroll");
  root.append(el("h2", "", "VISE Add-on Wizards"), top, tabBar, panel);
  stage.append(root);
  let generation = 0;
  let timer;
  const tabButtons = new Map();
  const builders = { weapon, props, timecycle, modshop };
  let ready;

  function show(tab) {
    const [kind, , command, caption] = tab;
    clearTimeout(timer);
    const tabId = ++generation;
    for (const [key, button] of tabButtons) {
      button.classList.toggle("active", key === kind);
      button.setAttribute("aria-pressed", String(key === kind));
    }
    const form = el("form", "card");
    const preview = el("pre", "mono pane-scroll");
    const previewBox = el("details");
    previewBox.open = kind !== "timecycle";
    previewBox.append(el("summary", "", kind === "modshop" ? "JSON preview" : "Luau preview"), preview);
    const status = notice("");
    status.setAttribute("role", "status");
    let revision = 0;
    let busy = false;
    function update() {
      const current = ++revision;
      clearTimeout(timer);
      if (!form.checkValidity()) {
        preview.textContent = "Complete the required fields to preview the output.";
        return;
      }
      timer = setTimeout(async () => {
        try {
          const text = await ctx.invoke("studio_preview_addon", { kind, req: read() });
          if (life.alive && generation === tabId && revision === current) preview.textContent = text;
        } catch (e) {
          if (life.alive && generation === tabId && revision === current) preview.textContent = String(e.message || e);
        }
      }, 150);
    }
    const read = builders[kind](form, { life, ctx, update });
    form.addEventListener("input", update);
    form.addEventListener("change", update);
    const submit = el("button", "btn accent", caption);
    submit.type = "submit";
    form.onsubmit = (event) => {
      event.preventDefault();
      if (busy) return;
      busy = true;
      submit.disabled = true;
      status.textContent = "";
      ready = (async () => {
        try {
          const result = await ctx.invoke(command, { req: read() });
          await ctx.refreshStaged();
          if (!life.alive || generation !== tabId) return;
          const entries = Array.isArray(result) ? result : [result];
          status.textContent = entries.map((item) => item.title).join(" · ") + " staged";
        } catch (e) {
          if (life.alive && generation === tabId) status.textContent = String(e.message || e);
        } finally {
          busy = false;
          submit.disabled = false;
        }
      })();
    };
    form.append(submit, status);
    panel.replaceChildren(form, previewBox);
    update();
  }
  for (const tab of tabs) {
    const control = button(tab[1], () => show(tab), "btn");
    tabButtons.set(tab[0], control);
    tabBar.append(control);
  }
  show(tabs.find(([name]) => name === options.tab) || tabs[0]);
  life.add(() => {
    generation++;
    clearTimeout(timer);
  });
  return {
    get alive() { return life.alive; },
    get ready() { return ready || Promise.resolve(); },
    dispose: () => life.dispose(),
    unmount: () => life.dispose(),
  };
}
