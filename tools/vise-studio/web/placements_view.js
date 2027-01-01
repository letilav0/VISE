// SPDX-License-Identifier: MIT
import { el, button, scope, copy } from "./ui.js";
export function mountPlacements(ctx, host, data) {
  const root = el("section", "placements-view"), life = scope(root);
  const toolbar = el("div", "placements-tools"), search = el("input"), readout = el("span", "mono");
  search.placeholder = "Search archetypes"; search.setAttribute("aria-label", "Search placements");
  const canvas = el("canvas", "placements-map"); canvas.setAttribute("aria-label", "Top-down entity placements"); canvas.tabIndex = 0;
  const scroll = el("div", "placements-table-scroll pane-scroll"), table = el("table", "placements-table"), head = el("thead"), headings = el("tr"), tbody = el("tbody"), moreBar = el("div", "table-load-more");
  moreBar.hidden = true;
  for (const h of ["Archetype", "X, Y, Z", "Scale", "LOD", "Action"]) headings.append(el("th", "", h));
  head.append(headings); table.append(head, tbody); scroll.append(table, moreBar);
  const PAGE_SIZE = 250;
  const entities = data.entities || [], min = [...(data.boundsMin || [0,0,0])], max = [...(data.boundsMax || [1,1,1])];
  let selected = null, zoom = 1, pan = [0,0], drag = null, points = [], rows = new Map(), matched = entities, visibleCount = PAGE_SIZE, drawFrame = 0, searchTimer = 0, canvasW = 0, canvasH = 0;
  const editor = el("form", "panel encode-drawer");
  let saving = false;
  editor.hidden = true;
  const reset = () => { zoom = 1; pan = [0,0]; draw(); };
  toolbar.append(search, button("Frame map", reset), readout);
  root.append(toolbar, canvas, editor, scroll); host.append(root);
  function filtered() { return entities.filter(e => e.archetype.toLowerCase().includes(search.value.toLowerCase())); }
  function select(entity, reveal = false) {
    selected = entity.index;
    for (const [index,row] of rows) { row.classList.toggle("selected", index === selected); row.setAttribute("aria-selected", String(index === selected)); }
    if (reveal) rows.get(selected)?.scrollIntoView({block:"nearest"});
    root.dataset.selected = String(selected);
    edit(entity);
    draw();
  }
  function edit(entity) {
    editor.hidden = false;
    const actions = el("div", "toolbar");
    const copyCoords = button("Copy Coords", () => ctx.run(async () => {
      await copy(entity.position.join(", "));
      ctx.toast("Coordinates copied");
    }));
    const inspectModel = button("Inspect Model", () => ctx.run(async () => {
      const query = entity.archetype.replace(/^_0x/i, "0x");
      const loading = ctx.show("models");
      const search = ctx.stage.querySelector('input[aria-label="Search models"]');
      if (search) {
        search.value = query;
        search.dispatchEvent(new Event("input", { bubbles: true }));
        search.focus();
      }
      await loading;
    }));
    actions.append(el("strong", "", entity.archetype), copyCoords, inspectModel);
    const controls = el("div", "encode-fields");
    const feedback = el("div", "notice");
    feedback.setAttribute("role", "status");
    const field = (label, value) => {
      const input = el("input");
      Object.assign(input, { type: "number", step: "any", required: true, value });
      input.disabled = !data.editTarget;
      const wrapper = el("label", "field", label);
      wrapper.append(input);
      controls.append(wrapper);
      return input;
    };
    const pos = ["X", "Y", "Z"].map((axis, index) => field("Position " + axis, entity.position[index]));
    const rot = ["X", "Y", "Z", "W"].map((axis, index) => field("Rotation " + axis, entity.rotation[index]));
    const scale = [field("Scale XY", entity.scale[0]), field("Scale Z", entity.scale[2])];
    const lodDist = field("LOD Distance", entity.lodDist);
    const submit = button("Stage Placement Edit", () => editor.requestSubmit(), "accent");
    submit.disabled = saving || !data.editTarget;
    editor.replaceChildren(actions, controls, submit, feedback);
    editor.onsubmit = (event) => {
      event.preventDefault();
      if (!data.editTarget || saving) return;
      saving = true;
      submit.disabled = true;
      feedback.textContent = "";
      const values = {
        pos: pos.map((input) => input.valueAsNumber),
        rot: rot.map((input) => input.valueAsNumber),
        scale: scale.map((input) => input.valueAsNumber),
        lodDist: lodDist.valueAsNumber,
      };
      life.ready = (async () => {
        try {
          await ctx.invoke("studio_stage_placement_edit", {
            ...data.editTarget, entityIndex: entity.index, archetype: entity.archetype, ...values,
          });
          if (life.alive) {
            entity.position = values.pos;
            entity.rotation = values.rot;
            entity.scale = [values.scale[0], ...values.scale];
            entity.lodDist = values.lodDist;
            for (const axis of [0, 1, 2]) {
              min[axis] = Math.min(min[axis], values.pos[axis]);
              max[axis] = Math.max(max[axis], values.pos[axis]);
            }
            fill();
            ctx.toast("Placement staged");
          }
          await ctx.refreshStaged();
        } catch (e) {
          if (life.alive) feedback.textContent = String(e.message || e);
        } finally {
          saving = false;
          if (life.alive) editor.querySelector(".accent").disabled = !data.editTarget;
        }
      })();
    };
  }
  function makeRow(e) {
    const row = el("tr"); row.tabIndex = 0;
    row.append(el("td", "", e.archetype), el("td", "mono", e.position.map(n => n.toFixed(2)).join(", ")), el("td", "mono", e.scale.join(" / ")), el("td", "mono", e.lodDist));
    const action = el("td"); action.append(button("Copy Coords", event => { event.stopPropagation(); ctx.run(async () => { await copy(e.position.join(", ")); ctx.toast("Coordinates copied"); }); })); row.append(action);
    row.onclick = () => select(e); row.onkeydown = ev => { if (ev.key === "Enter") select(e); };
    row.classList.toggle("selected", e.index === selected);
    row.setAttribute("aria-selected", String(e.index === selected));
    rows.set(e.index, row);
    return row;
  }
  function updateMoreBar() {
    moreBar.replaceChildren();
    if (matched.length > visibleCount) {
      moreBar.hidden = false;
      moreBar.append(
        el("span", "muted", `Showing ${visibleCount.toLocaleString()} of ${matched.length.toLocaleString()} matching placements`),
        button("Show more", () => {
          const prev = visibleCount;
          visibleCount = Math.min(matched.length, visibleCount + PAGE_SIZE);
          const frag = document.createDocumentFragment();
          for (let i = prev; i < visibleCount; i++) frag.append(makeRow(matched[i]));
          tbody.append(frag);
          updateMoreBar();
        }),
      );
    } else {
      moreBar.hidden = true;
    }
  }
  function fill(resetLimit = true) {
    matched = filtered();
    if (resetLimit) visibleCount = PAGE_SIZE;
    tbody.replaceChildren(); rows = new Map();
    const limit = Math.min(matched.length, visibleCount);
    const frag = document.createDocumentFragment();
    for (let i = 0; i < limit; i++) frag.append(makeRow(matched[i]));
    tbody.append(frag);
    updateMoreBar();
    draw();
  }
  function draw() {
    if (!life.alive || drawFrame) return;
    drawFrame = window.requestAnimationFrame(paint);
  }
  function paint() {
    drawFrame = 0;
    const w = canvasW || canvas.clientWidth, h = canvasH || canvas.clientHeight;
    if (!life.alive || !w || !h) return;
    const dpr = Math.min(2, window.devicePixelRatio || 1);
    const cw = Math.round(w * dpr), ch = Math.round(h * dpr);
    if (canvas.width !== cw || canvas.height !== ch) {
      canvas.width = cw; canvas.height = ch;
    }
    const g = canvas.getContext("2d");
    g.setTransform(dpr, 0, 0, dpr, 0, 0);
    g.fillStyle = "#100f18"; g.fillRect(0, 0, w, h);
    const scale = Math.min((w - 50) / Math.max(1, max[0] - min[0]), (h - 40) / Math.max(1, max[1] - min[1])) * zoom;
    const project = p => [w / 2 + pan[0] + (p[0] - (min[0] + max[0]) / 2) * scale, h / 2 + pan[1] - (p[1] - (min[1] + max[1]) / 2) * scale];
    const a = project(min), b = project(max), origin = project([0, 0]);
    g.strokeStyle = "#383042"; g.strokeRect(a[0], b[1], b[0] - a[0], a[1] - b[1]);
    g.strokeStyle = "#36505a"; g.beginPath(); g.moveTo(0, origin[1]); g.lineTo(w, origin[1]); g.moveTo(origin[0], 0); g.lineTo(origin[0], h); g.stroke();
    g.fillStyle = "#9990a8"; g.font = "11px monospace"; g.fillText("X +", w - 40, Math.max(15, Math.min(h - 8, origin[1] - 6))); g.fillText("Y +", Math.max(8, Math.min(w - 40, origin[0] + 6)), 16);
    points = matched.map(e => ({ e, p: project(e.position) }));
    for (const { e, p } of points) { g.beginPath(); g.arc(...p, e.index === selected ? 6 : 3.5, 0, Math.PI * 2); g.fillStyle = e.index === selected ? "#ff69a7" : "#86c8d1"; g.fill(); if (e.index === selected) { g.strokeStyle = "#ffb7d5"; g.stroke(); } }
    readout.textContent = `${points.length} / ${data.total ?? entities.length} entities | X ${min[0].toFixed(1)} to ${max[0].toFixed(1)} | Y ${min[1].toFixed(1)} to ${max[1].toFixed(1)} | ${zoom.toFixed(1)}x`;
    root.dataset.zoom = String(zoom);
  }
  life.on(search, "input", () => {
    clearTimeout(searchTimer);
    searchTimer = setTimeout(() => fill(true), 150);
  });
  life.on(canvas,"pointerdown",e=>{drag={x:e.clientX,y:e.clientY,moved:0};canvas.setPointerCapture(e.pointerId);});
  life.on(canvas,"pointermove",e=>{if(!drag)return;const dx=e.clientX-drag.x,dy=e.clientY-drag.y;drag.moved+=Math.abs(dx)+Math.abs(dy);drag.x=e.clientX;drag.y=e.clientY;pan[0]+=dx;pan[1]+=dy;draw();});
  life.on(canvas,"pointerup",e=>{if(drag&&drag.moved<5){const r=canvas.getBoundingClientRect(),x=e.clientX-r.left,y=e.clientY-r.top;const nearest=points.map(p=>({...p,d:Math.hypot(p.p[0]-x,p.p[1]-y)})).sort((a,b)=>a.d-b.d)[0];if(nearest?.d<12)select(nearest.e,true);}drag=null;});
  life.on(canvas,"pointercancel",()=>drag=null);
  life.on(canvas,"wheel",e=>{e.preventDefault(); const old=zoom;zoom=Math.max(.2,Math.min(50,zoom*Math.exp(-e.deltaY*.001)));const r=canvas.getBoundingClientRect(); const x=e.clientX-r.left-r.width/2,y=e.clientY-r.top-r.height/2;pan=[x-(x-pan[0])*zoom/old,y-(y-pan[1])*zoom/old];root.dataset.zoom=String(zoom);draw();},{passive:false});
  const observer=new ResizeObserver((entries)=>{const rect=entries[entries.length-1]?.contentRect;if(rect){canvasW=rect.width;canvasH=rect.height;}draw();});
  observer.observe(canvas);
  life.add(()=>{observer.disconnect();window.cancelAnimationFrame(drawFrame);clearTimeout(searchTimer);});
  fill(); return life;
}
