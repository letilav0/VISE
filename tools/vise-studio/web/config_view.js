// SPDX-License-Identifier: MIT
import { el, button, scope } from "./ui.js";
export function guide(doc) {
  const banner = el("section", "config-guide");
  banner.append(
    el("div", "eyebrow", doc.category || "CONFIG GUIDE"),
    el("h3", "", doc.title || "Game configuration"),
    el(
      "p",
      "muted",
      doc.summary || "Inspect game parameters and their original XML.",
    ),
  );
  const links = el("div", "interaction-pills");
  if (doc.interactsWith?.length) {
    links.append(el("small", "", "Interacts with:"));
    for (const text of doc.interactsWith)
      links.append(el("span", "pill", text));
  }
  banner.append(links);
  if (doc.tips?.length) {
    const tips = el("details");
    tips.append(el("summary", "", "Editing tips"));
    for (const tip of doc.tips) tips.append(el("p", "muted", tip));
    banner.append(tips);
  }
  return banner;
}
export function fieldsEditor(fields, onChange = () => {}) {
  const root = el("div", "config-fields"),
    inputs = new Map();
  let group = "";
  for (const f of fields || []) {
    if (group !== f.group) {
      group = f.group;
      root.append(el("h3", "field-group", group || "Parameters"));
    }
    const row = el("label", "explained-field"),
      input = el("input");
    input.setAttribute("aria-label", f.label || f.key);
    input.dataset.field = f.key;
    input.type =
      f.kind === "bool" ? "checkbox" : f.kind === "string" ? "text" : "number";
    if (["float", "int"].includes(f.kind)) {
      input.required = true;
    }
    if (f.kind === "bool") input.checked = !!f.value;
    else input.value = f.value ?? "";
    if (input.type === "number") {
      if (f.min != null) input.min = Math.min(f.min, f.value);
      if (f.max != null) input.max = Math.max(f.max, f.value);
      input.step = f.kind === "int" ? "1" : "any";
    }
    const initial = f.kind === "bool" ? !!f.value : (f.value ?? "");
    const markDirty = () => {
      const current = f.kind === "bool" ? input.checked : input.value;
      row.classList.toggle("is-dirty", String(current) !== String(initial));
    };
    let slider;
    if (["float", "int"].includes(f.kind) && f.min != null && f.max != null) {
      slider = el("input");
      slider.type = "range";
      slider.min = Math.min(f.min, f.value);
      slider.max = Math.max(f.max, f.value);
      slider.step = f.step ?? (f.kind === "int" ? 1 : 0.01);
      slider.value = f.value;
      slider.setAttribute("aria-label", (f.label || f.key) + " slider");
      slider.oninput = () => {
        input.value = slider.value;
        markDirty();
        onChange();
      };
    }
    input.oninput = () => {
      if (slider) slider.value = input.value;
      markDirty();
      onChange();
    };
    row.append(el("span", "", f.label || f.key), input);
    if (slider) row.append(slider);
    row.append(el("small", "muted", f.description || f.key));
    root.append(row);
    inputs.set(f.key, { f, input, slider, row, initial });
  }
  const isDirty = ({ f, input, initial }) => {
    const current = f.kind === "bool" ? input.checked : input.value;
    return String(current) !== String(initial);
  };
  const serialize = ([key, { f, input }]) => ({
    key,
    value:
      f.kind === "bool"
        ? input.checked
        : f.kind === "string"
          ? input.value
          : Number(input.value),
  });
  return {
    root,
    updates: () => [...inputs].map(serialize),
    dirtyUpdates: () =>
      [...inputs].filter(([, entry]) => isDirty(entry)).map(serialize),
    hasDirty: () => [...inputs.values()].some(isDirty),
    reset: () => {
      for (const { f, input, slider, row, initial } of inputs.values()) {
        if (f.kind === "bool") input.checked = !!initial;
        else input.value = initial;
        if (slider) slider.value = initial;
        row.classList.remove("is-dirty");
      }
      onChange();
    },
    valid: (dirtyOnly = false) =>
      [...inputs.values()]
        .filter((entry) => !dirtyOnly || isDirty(entry))
        .every(({ input }) => input.checkValidity()),
  };
}
export function mountConfig(ctx, host, doc, args, onXml = () => {}) {
  const life = scope(host),
    search = el("input"),
    items = el("div", "config-items"),
    panel = el("div", "config-parameters"),
    layout = el("div", "config-layout");
  let request = 0,
    timer;
  search.placeholder = "Find a vehicle, weapon, or Item";
  search.setAttribute("aria-label", "Search config items");
  items.append(search);
  layout.append(items, panel);
  host.append(layout);
  function select(item, selected) {
    for (const row of items.querySelectorAll("button")) {
      row.classList.toggle("active", row === selected);
      row.setAttribute("aria-pressed", String(row === selected));
    }
    panel.replaceChildren(el("h3", "", item.label || item.title || item.key));
    const fields = fieldsEditor(item.fields);
    panel.append(fields.root);
    const status = el("p", "inline-feedback"),
      stage = button(
        "Stage Config Edit",
        () =>
          ctx.run(async () => {
            const updates = fields.dirtyUpdates();
            if (!updates.length) {
              status.textContent = "Modify at least one field before staging.";
              return;
            }
            if (!fields.valid(true)) {
              status.textContent =
                "Check modified parameter ranges before staging.";
              return;
            }
            stage.disabled = true;
            try {
              const result = await ctx.invoke("studio_apply_config_fields", {
                ...args,
                itemKey: item.key,
                updates,
                stage: true,
              });
              if (!life.alive) return;
              onXml(result.xmlText);
              await ctx.refreshStaged();
              status.textContent = "Config edit staged.";
            } finally {
              stage.disabled = false;
            }
          }),
        "accent",
      );
    stage.disabled = doc.editable === false;
    const reset = button("Reset to Stock", () => {
      fields.reset();
      status.textContent = "Reverted fields to stock values.";
    });
    panel.append(stage, reset, status);
  }
  function render(data) {
    items.querySelectorAll("button,p").forEach((n) => n.remove());
    items.append(
      el(
        "p",
        "muted",
        `${data.items?.length || 0} of ${data.totalItems || 0} Items`,
      ),
    );
    for (const item of data.items || []) {
      const row = button(
        item.label || item.title || item.key,
        () => select(item, row),
        "model-row",
      );
      items.append(row);
    }
    if (data.items?.length) select(data.items[0], items.querySelector("button"));
    else
      panel.replaceChildren(
        el(
          "p",
          "muted",
          "No matching editable Items. Raw XML remains available.",
        ),
      );
  }
  search.oninput = () => {
    clearTimeout(timer);
    const id = ++request;
    timer = setTimeout(
      () =>
        ctx.run(async () => {
          const data = await ctx.invoke("studio_inspect_config_doc", {
            ...args,
            itemQuery: search.value || null,
          });
          if (life.alive && id === request) render(data);
        }),
      180,
    );
  };
  life.add(() => {
    ++request;
    clearTimeout(timer);
  });
  render(doc);
  return life;
}
