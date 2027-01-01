// SPDX-License-Identifier: MIT. Original WebGL2 renderer and orbit camera.
import { Reader, decodeImage } from "./binary.js";
import { el, button, scope, viewRoot, download } from "./ui.js";
export function decodeMesh(payload) {
  const r = new Reader(payload);
  if (r.text(6) !== "VMESH1" || r.u16() !== 1)
    throw new Error("Invalid VMESH1 header");
  const flags = r.u32();
  if (flags & ~15) throw new Error("Unknown VMESH1 flags");
  const lod = r.u32(),
    name = r.str(),
    material = r.str(),
    count = r.u32();
  const positions = r.floats(count * 3),
    normals = flags & 1 ? r.floats(count * 3) : null,
    uvs = flags & 2 ? r.floats(count * 2) : null;
  let joints = null,
    weights = null;
  if (flags & 4) {
    const raw = r.take(count * 8);
    const d = new DataView(raw.buffer, raw.byteOffset, raw.byteLength);
    joints = new Uint16Array(count * 4);
    for (let i = 0; i < joints.length; i++)
      joints[i] = d.getUint16(i * 2, true);
    weights = r.floats(count * 4);
  }
  const n = r.u32();
  if (n * 4 > r.bytes.length - r.offset)
    throw new Error("Invalid mesh index count");
  const indices = new Uint32Array(n);
  for (let i = 0; i < n; i++) {
    indices[i] = r.u32();
    if (indices[i] >= count)
      throw new Error("Mesh index outside vertex buffer");
  }
  const min = Array.from(r.floats(3)),
    max = Array.from(r.floats(3));
  const submeshes = [];
  if (flags & 8) {
    const total = r.u32();
    if (total > (r.bytes.length - r.offset) / 12)
      throw Error("Truncated submesh table");
    let end = 0;
    for (let index = 0; index < total; index++) {
      const start = r.u32(),
        count = r.u32(),
        name = r.str(),
        material = r.str();
      if (start !== end || !count || count % 3 || start + count > n)
        throw Error("Invalid submesh range");
      end = start + count;
      submeshes.push({ index, start, count, name, material });
    }
    if (end !== n) throw Error("Submeshes must cover mesh indices");
  }
  r.done();
  if (!count || !n || n % 3) throw new Error("Mesh has no valid triangles");
  if (min.some((v, i) => v > max[i])) throw new Error("Invalid mesh bounds");
  return {
    name,
    material,
    lod,
    positions,
    normals,
    uvs,
    joints,
    weights,
    indices,
    min,
    max,
    count,
    submeshes,
  };
}
const sub = (a, b) => a.map((v, i) => v - b[i]),
  dot = (a, b) => a.reduce((s, v, i) => s + v * b[i], 0),
  cross = (a, b) => [
    a[1] * b[2] - a[2] * b[1],
    a[2] * b[0] - a[0] * b[2],
    a[0] * b[1] - a[1] * b[0],
  ],
  normalize = (a) => {
    const n = Math.hypot(...a) || 1;
    return a.map((v) => v / n);
  };
function multiply(a, b) {
  const o = new Float32Array(16);
  for (let c = 0; c < 4; c++)
    for (let r = 0; r < 4; r++)
      for (let k = 0; k < 4; k++) o[c * 4 + r] += a[k * 4 + r] * b[c * 4 + k];
  return o;
}
function camera(eye, target, aspect, near, far) {
  const z = normalize(sub(eye, target)),
    x = normalize(cross([0, 0, 1], z)),
    y = cross(z, x);
  const view = new Float32Array([
    x[0],
    y[0],
    z[0],
    0,
    x[1],
    y[1],
    z[1],
    0,
    x[2],
    y[2],
    z[2],
    0,
    -dot(x, eye),
    -dot(y, eye),
    -dot(z, eye),
    1,
  ]);
  const f = 1 / Math.tan(Math.PI / 8);
  const p = new Float32Array([
    f / aspect,
    0,
    0,
    0,
    0,
    f,
    0,
    0,
    0,
    0,
    (far + near) / (near - far),
    -1,
    0,
    0,
    (2 * far * near) / (near - far),
    0,
  ]);
  return multiply(p, view);
}
function buildNormals(mesh) {
  if (mesh.normals) return mesh.normals;
  const n = new Float32Array(mesh.positions.length),
    p = mesh.positions;
  for (let i = 0; i < mesh.indices.length; i += 3) {
    const ids = Array.from(mesh.indices.subarray(i, i + 3)),
      a = ids.map((j) => Array.from(p.subarray(j * 3, j * 3 + 3))),
      v = cross(sub(a[1], a[0]), sub(a[2], a[0]));
    ids.forEach((j) => v.forEach((x, k) => (n[j * 3 + k] += x)));
  }
  for (let i = 0; i < n.length; i += 3)
    n.set(normalize(Array.from(n.subarray(i, i + 3))), i);
  return n;
}
export function mount(ctx) {
  const root = viewRoot("model_view"),
    life = scope(root),
    canvas = el("canvas");
  canvas.id = "gl";
  canvas.tabIndex = 0;
  canvas.setAttribute(
    "aria-label",
    "3D model. Drag to orbit, right-drag to pan, wheel to zoom.",
  );
  const hud = el("div");
  hud.id = "hud";
  const meshStats = el("span", "", "Loading mesh…");
  hud.append(
    el("strong", "", ctx.asset.external ? `External model · ${ctx.asset.name}` : ctx.asset.name),
    meshStats,
  );
  const message = el("div", "notice model-message");
  message.hidden = true;
  const hint = el(
    "div",
    "model-hint",
    "LMB orbit · RMB / Shift pan · Wheel zoom · F frame",
  );
  const toolbar = el("div", "vp-toolbar"),
    mode = el("select");
  mode.setAttribute("aria-label", "Render mode");
  ["Textured", "Lit Clay", "Wireframe", "Normals"].forEach((v) => {
    const o = el("option", "", v);
    o.value = v;
    mode.append(o);
  });
  let overlay = null,
    overlayCleanup = [],
    highlighted = -1,
    paintRgb = [1, 1, 1],
    usePaint = 0,
    paintFinish = "metallic",
    mesh,
    gl,
    program,
    vao,
    indexBuffer,
    wireBuffer,
    gridVao,
    boundsVao,
    bonesVao,
    jointsVao,
    boneLines = 0,
    boneJoints = 0,
    bones = false,
    parts = [],
    detail = {},
    frameId = 0,
    renderId = 0,
    wheelIdleTimer = 0,
    wheelActive = false,
    viewW = 0,
    viewH = 0,
    uniforms = null,
    radius = 1,
    target = [0, 0, 0],
    distance = 4,
    yaw = 0.8,
    pitch = 0.4,
    turntable = false,
    grid = true,
    bounds = false,
    drag = null,
    lastTime = 0;
  const fittedDistance = () => {
    const aspect = Math.max(
      0.1,
      canvas.clientWidth / Math.max(1, canvas.clientHeight),
    );
    return (
      (radius * 1.22) /
      Math.sin(Math.atan(Math.tan(Math.PI / 8) * Math.min(1, aspect)))
    );
  };
  const resources = [];
  const control = [];
  const frame = button("Frame (F)", () => {
    if (mesh) {
      const framed = overlay?.isolate ? overlay.mesh : mesh;
      target = framed.min.map(
        (v, i) =>
          (v + framed.max[i]) / 2 + (overlay?.isolate ? overlay.offset[i] : 0),
      );
      distance = fittedDistance();
      yaw = 0.8;
      pitch = 0.4;
      requestRender();
    }
  });
  const boundsBtn = button("Bounds", () => {
    bounds = !bounds;
    boundsBtn.setAttribute("aria-pressed", String(bounds));
    requestRender();
  });
  boundsBtn.setAttribute("aria-pressed", "false");
  const gridBtn = button("Grid", () => {
    grid = !grid;
    gridBtn.setAttribute("aria-pressed", String(grid));
    requestRender();
  });
  gridBtn.setAttribute("aria-pressed", "true");
  const turnBtn = button("Turntable", () => {
    turntable = !turntable;
    turnBtn.setAttribute("aria-pressed", String(turntable));
    if (!turntable) {
      window.cancelAnimationFrame(frameId);
      frameId = 0;
      lastTime = 0;
    }
    requestRender();
  });
  turnBtn.setAttribute("aria-pressed", "false");
  const presets = [
    ["Front", -Math.PI / 2, 0],
    ["Side", 0, 0],
    ["Top", -Math.PI / 2, Math.PI / 2 - 0.0001],
    ["Iso", 0.8, 0.4],
  ].map(([label, y, p]) =>
    button(label, () => {
      yaw = y;
      pitch = p;
      root.dataset.camera = label;
      requestRender();
    }),
  );
  const bonesBtn = button("Bones", () => {
    bones = !bones;
    bonesBtn.setAttribute("aria-pressed", String(bones));
    requestRender();
  });
  bonesBtn.setAttribute("aria-pressed", "false");
  const shot = button("Screenshot", () => {
    if (life.alive && gl && program) render(true);
    canvas.toBlob((blob) => {
      if (blob)
        download(
          blob,
          ctx.asset.name.replace(/\.[^.]+$/, "") + ".png",
          "image/png",
        );
    }, "image/png");
  });
  toolbar.append(
    ...presets,
    frame,
    bonesBtn,
    shot,
    mode,
    boundsBtn,
    gridBtn,
    turnBtn,
  );
  control.push(
    ...presets,
    frame,
    mode,
    boundsBtn,
    gridBtn,
    turnBtn,
    bonesBtn,
    shot,
  );
  const paintBar = el("div", "paint-bar");
  paintBar.setAttribute("aria-label", "Paint color preview");
  const paintSwatches = [
    ["Stock", "#ffffff", false],
    ["Vice Pink", "#f26ca7", true],
    ["Midnight", "#202433", true],
    ["Crimson", "#c82333", true],
    ["Miami Teal", "#1cc6c9", true],
    ["Sunset", "#f2742c", true],
    ["Cobalt", "#2563eb", true],
    ["Gold", "#d4af37", true],
  ];
  const hexToRgb = (hex) => {
    const n = parseInt(hex.replace("#", ""), 16);
    return [((n >> 16) & 255) / 255, ((n >> 8) & 255) / 255, (n & 255) / 255];
  };
  const customPaint = el("input", "paint-custom");
  customPaint.type = "color";
  customPaint.value = "#f26ca7";
  customPaint.title = "Custom paint preview color";
  customPaint.setAttribute("aria-label", "Custom paint color");
  const swatchBtns = [];
  const applyPaint = (hex, active, activeBtn) => {
    paintRgb = hexToRgb(hex);
    usePaint = active ? 1 : 0;
    swatchBtns.forEach((b) => b.classList.toggle("active", b === activeBtn));
    requestRender();
  };
  paintBar.append(el("span", "paint-label", "Paint"));
  for (const [label, hex, active] of paintSwatches) {
    const sw = button("", () => applyPaint(hex, active, sw), "paint-swatch");
    sw.title = `${label} paint preview`;
    sw.setAttribute("aria-label", `${label} paint`);
    sw.style.background = hex;
    if (!active) sw.classList.add("active");
    swatchBtns.push(sw);
    paintBar.append(sw);
  }
  const finishSelect = el("select", "paint-finish");
  finishSelect.setAttribute("aria-label", "Paint finish");
  finishSelect.title = "GTA VI eVehicleColorType finish";
  [
    ["metallic", "Metallic"],
    ["classic", "Classic"],
    ["pearlescent", "Pearlescent"],
    ["matte", "Matte"],
    ["chrome", "Chrome"],
  ].forEach(([val, text]) => {
    const o = el("option", "", text);
    o.value = val;
    finishSelect.append(o);
  });
  finishSelect.onchange = () => {
    paintFinish = finishSelect.value;
    requestRender();
  };
  customPaint.oninput = () => applyPaint(customPaint.value, true, null);
  paintBar.append(customPaint, finishSelect);
  control.forEach((b) => (b.disabled = true));
  root.append(canvas, hud, paintBar, message, hint, toolbar);
  ctx.stage.append(root);
  function fail(error) {
    if (!life.alive) return;
    message.textContent = String(error.message || error);
    message.hidden = false;
    message.classList.add("error");
    ctx.log(message.textContent);
    meshStats.textContent = "Mesh unavailable";
  }
  function compile(type, source) {
    const s = gl.createShader(type);
    gl.shaderSource(s, source);
    gl.compileShader(s);
    if (!gl.getShaderParameter(s, gl.COMPILE_STATUS))
      throw new Error(gl.getShaderInfoLog(s));
    resources.push(() => gl.deleteShader(s));
    return s;
  }
  function buffer(data, target = gl.ARRAY_BUFFER) {
    const b = gl.createBuffer();
    gl.bindBuffer(target, b);
    gl.bufferData(target, data, gl.STATIC_DRAW);
    resources.push(() => gl.deleteBuffer(b));
    return b;
  }
  function makeVao(positions, normals, uvs) {
    const v = gl.createVertexArray();
    gl.bindVertexArray(v);
    buffer(positions);
    gl.enableVertexAttribArray(0);
    gl.vertexAttribPointer(0, 3, gl.FLOAT, false, 0, 0);
    if (normals) {
      buffer(normals);
      gl.enableVertexAttribArray(1);
      gl.vertexAttribPointer(1, 3, gl.FLOAT, false, 0, 0);
    } else {
      gl.disableVertexAttribArray(1);
      gl.vertexAttrib3f(1, 0, 0, 1);
    }
    if (uvs) {
      buffer(uvs);
      gl.enableVertexAttribArray(2);
      gl.vertexAttribPointer(2, 2, gl.FLOAT, false, 0, 0);
    } else {
      gl.disableVertexAttribArray(2);
      gl.vertexAttrib2f(2, 0, 0);
    }
    resources.push(() => gl.deleteVertexArray(v));
    return v;
  }
  function init() {
    gl = canvas.getContext("webgl2", {
      antialias: false,
      alpha: false,
      preserveDrawingBuffer: true,
    });
    if (!gl)
      throw new Error(
        "WebGL2 is unavailable on this device. Geometry was decoded successfully.",
      );
    program = gl.createProgram();
    resources.push(() => gl.deleteProgram(program));
    gl.attachShader(
      program,
      compile(
        gl.VERTEX_SHADER,
        `#version 300 es
layout(location=0) in vec3 position;layout(location=1) in vec3 normal;layout(location=2) in vec2 uv;uniform mat4 mvp;out vec3 n;out vec2 texcoord;void main(){n=normal;texcoord=uv;gl_PointSize=7.0;gl_Position=mvp*vec4(position,1.0);}`,
      ),
    );
    gl.attachShader(
      program,
      compile(
        gl.FRAGMENT_SHADER,
        `#version 300 es
precision highp float;in vec3 n;in vec2 texcoord;uniform vec3 color;uniform vec3 paintTint;uniform float usePaint;uniform float specPower;uniform float specStrength;uniform float fresnelBoost;uniform float opacity;uniform int lit;uniform bool textured;uniform sampler2D diffuse;out vec4 result;void main(){vec4 base=textured?texture(diffuse,texcoord):vec4(color,1.0);if(base.a<.08)discard;vec3 nn=normalize(gl_FrontFacing?n:-n);vec3 viewDir=normalize(vec3(0.0,-0.85,0.52));vec3 keyL=normalize(vec3(.55,-.65,.95));vec3 fillL=normalize(vec3(-.7,.45,.35));vec3 rimL=normalize(vec3(-.2,.85,.45));float diff=max(dot(nn,keyL),0.0)*.72+max(dot(nn,fillL),0.0)*.30+max(dot(nn,rimL),0.0)*.20;float spec=pow(max(dot(nn,normalize(keyL+viewDir)),0.0),specPower)*specStrength;float fres=pow(1.0-max(dot(nn,viewDir),0.0),3.0)*fresnelBoost;vec3 albedo=textured?max(base.rgb,vec3(.085,.088,.105)):base.rgb;float mx=max(base.r,max(base.g,base.b));float mn=min(base.r,min(base.g,base.b));float sat=mx>0.001?(mx-mn)/mx:0.0;float pMask=usePaint*(textured?(1.0-smoothstep(0.14,0.38,sat))*smoothstep(0.16,0.42,mx):1.0);albedo=mix(albedo,albedo*paintTint,pMask);vec3 coat=mix(vec3(1.0),paintTint*.55+vec3(.45),usePaint*.5)*fres;vec3 shaded=albedo*(.38+diff)+vec3(spec)+coat;result=vec4(lit==2?nn*.5+.5:lit==1?shaded:base.rgb,base.a*opacity);}`,
      ),
    );
    gl.linkProgram(program);
    if (!gl.getProgramParameter(program, gl.LINK_STATUS))
      throw new Error(gl.getProgramInfoLog(program));
    gl.useProgram(program);
    uniforms = {
      mvp: gl.getUniformLocation(program, "mvp"),
      color: gl.getUniformLocation(program, "color"),
      lit: gl.getUniformLocation(program, "lit"),
      paintTint: gl.getUniformLocation(program, "paintTint"),
      usePaint: gl.getUniformLocation(program, "usePaint"),
      specPower: gl.getUniformLocation(program, "specPower"),
      specStrength: gl.getUniformLocation(program, "specStrength"),
      fresnelBoost: gl.getUniformLocation(program, "fresnelBoost"),
      opacity: gl.getUniformLocation(program, "opacity"),
      textured: gl.getUniformLocation(program, "textured"),
    };
    const fallback = gl.createTexture();
    resources.push(() => gl.deleteTexture(fallback));
    gl.bindTexture(gl.TEXTURE_2D, fallback);
    gl.texImage2D(
      gl.TEXTURE_2D,
      0,
      gl.RGBA8,
      1,
      1,
      0,
      gl.RGBA,
      gl.UNSIGNED_BYTE,
      new Uint8Array([255, 255, 255, 255]),
    );
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MIN_FILTER, gl.LINEAR);
    vao = makeVao(mesh.positions, buildNormals(mesh), mesh.uvs);
    indexBuffer = buffer(mesh.indices, gl.ELEMENT_ARRAY_BUFFER);
    const wires = new Uint32Array(mesh.indices.length * 2);
    for (let i = 0; i < mesh.indices.length; i += 3) {
      const [a, b, c] = mesh.indices.subarray(i, i + 3);
      wires.set([a, b, b, c, c, a], i * 2);
    }
    wireBuffer = buffer(wires, gl.ELEMENT_ARRAY_BUFFER);
    const floor = mesh.min[2],
      cx = (mesh.min[0] + mesh.max[0]) / 2,
      cy = (mesh.min[1] + mesh.max[1]) / 2,
      step = radius / 5,
      lines = [];
    for (let i = -10; i <= 10; i++) {
      lines.push(
        cx + i * step,
        cy - 10 * step,
        floor,
        cx + i * step,
        cy + 10 * step,
        floor,
        cx - 10 * step,
        cy + i * step,
        floor,
        cx + 10 * step,
        cy + i * step,
        floor,
      );
    }
    gridVao = makeVao(new Float32Array(lines));
    const p = [];
    for (let i = 0; i < 8; i++)
      p.push([
        i & 1 ? mesh.max[0] : mesh.min[0],
        i & 2 ? mesh.max[1] : mesh.min[1],
        i & 4 ? mesh.max[2] : mesh.min[2],
      ]);
    const b = [];
    for (let i = 0; i < 8; i++)
      for (const bit of [1, 2, 4])
        if (!(i & bit)) b.push(...p[i], ...p[i | bit]);
    boundsVao = makeVao(new Float32Array(b));
    const joints = [],
      segments = [],
      byIndex = new Map((detail.bones || []).map((b) => [b.index, b]));
    for (const b of detail.bones || []) {
      if (!b.pos?.every(Number.isFinite)) continue;
      joints.push(...b.pos);
      const parent = byIndex.get(b.parent);
      if (parent?.pos?.every(Number.isFinite))
        segments.push(...parent.pos, ...b.pos);
    }
    bonesVao = makeVao(new Float32Array(segments));
    jointsVao = makeVao(new Float32Array(joints));
    boneLines = segments.length / 3;
    boneJoints = joints.length / 3;
    gl.enable(gl.BLEND);
    gl.blendFunc(gl.SRC_ALPHA, gl.ONE_MINUS_SRC_ALPHA);
    gl.enable(gl.DEPTH_TEST);
    gl.disable(gl.CULL_FACE);
  }
  function requestRender() {
    if (!life.alive || !gl || !program || renderId) return;
    renderId = window.requestAnimationFrame(() => {
      renderId = 0;
      if (!life.alive || !gl || !program) return;
      render();
      if (turntable && !frameId) frameId = window.requestAnimationFrame(spin);
    });
  }
  function spin(time) {
    frameId = 0;
    if (!turntable || !life.alive) return;
    if (lastTime) yaw += Math.min((time - lastTime) / 1000, 0.1) * 0.4;
    lastTime = time;
    requestRender();
  }
  function render(forceCrisp = false) {
    // Use 1.0 DPR while actively orbiting/zooming, then render one supersampled frame when idle.
    const interactive =
      !forceCrisp && (Boolean(drag) || wheelActive || turntable);
    const dpr = interactive
      ? 1
      : Math.min(Math.max(window.devicePixelRatio || 1, 1.5), 2);
    const cssW = viewW || canvas.clientWidth || 1,
      cssH = viewH || canvas.clientHeight || 1;
    const w = Math.max(1, Math.round(cssW * dpr)),
      h = Math.max(1, Math.round(cssH * dpr));
    if (canvas.width !== w || canvas.height !== h) {
      canvas.width = w;
      canvas.height = h;
    }
    gl.viewport(0, 0, w, h);
    gl.clearColor(0.055, 0.052, 0.085, 1);
    gl.clear(gl.COLOR_BUFFER_BIT | gl.DEPTH_BUFFER_BIT);
    gl.useProgram(program);
    const eye = [
      target[0] + distance * Math.cos(pitch) * Math.cos(yaw),
      target[1] + distance * Math.cos(pitch) * Math.sin(yaw),
      target[2] + distance * Math.sin(pitch),
    ];
    gl.uniformMatrix4fv(
      uniforms.mvp,
      false,
      camera(
        eye,
        target,
        w / h,
        Math.max(radius * 0.001, distance / 10000),
        Math.max(radius * 1000, distance * 10),
      ),
    );
    const {
      color,
      lit,
      paintTint: paintTintLoc,
      usePaint: usePaintLoc,
      specPower: specPowerLoc,
      specStrength: specStrengthLoc,
      fresnelBoost: fresnelLoc,
      opacity: opacityLoc,
      textured: texturedLoc,
    } = uniforms;
    gl.uniform3f(paintTintLoc, paintRgb[0], paintRgb[1], paintRgb[2]);
    gl.uniform1f(usePaintLoc, 0);
    gl.uniform1f(specPowerLoc, 24);
    gl.uniform1f(specStrengthLoc, 0.22);
    gl.uniform1f(fresnelLoc, 0);
    gl.uniform1f(opacityLoc, 1);
    gl.uniform1i(texturedLoc, 0);
    gl.uniform1i(lit, 0);
    if (grid) {
      gl.bindVertexArray(gridVao);
      gl.uniform3f(color, 0.18, 0.17, 0.23);
      gl.drawArrays(gl.LINES, 0, 84);
    }
    gl.bindVertexArray(vao);
    gl.uniform3f(color, 0.78, 0.76, 0.83);
    gl.uniform1i(
      lit,
      mode.value === "Normals" ? 2 : mode.value === "Wireframe" ? 0 : 1,
    );
    let draws = 0;
    const roleOf = (part) => {
      if (part.materialRole) return part.materialRole;
      const s = `${part.shader || ""} ${part.name || ""}`.toLowerCase();
      if (s.includes("wipermask")) return "wipermask";
      if (s.includes("glass")) return "glass";
      if (s.includes("tire") || s.includes("tyre") || s.includes("wheel")) return "tire";
      if (s.includes("chrome")) return "chrome";
      if (s.includes("reflector") || s.includes("light")) return "reflector";
      if (s.includes("paint") || s.includes("2lyr")) return "paint";
      return "standard";
    };
    const finishParams = {
      metallic: [48, 0.52, 0.26],
      classic: [34, 0.36, 0.16],
      pearlescent: [54, 0.58, 0.42],
      matte: [10, 0.08, 0.05],
      chrome: [96, 0.92, 0.55],
    }[paintFinish] || [42, 0.42, 0.22];
    const hasExplicitPaint = parts.some((p) => roleOf(p) === "paint");
    // Render opaque parts first, then semi-transparent glass so interiors remain visible through windows.
    const ordered = [
      ...parts.filter((p) => roleOf(p) !== "glass"),
      ...parts.filter((p) => roleOf(p) === "glass"),
    ];
    for (const part of ordered) {
      if (!part.visible || !part.count || overlay?.isolate) continue;
      const role = roleOf(part);
      const ghost = overlay?.mode === "ghost";
      const isGlass = !ghost && role === "glass" && mode.value === "Textured";
      const textured =
        !ghost && mode.value === "Textured" && !!part.texture && !!mesh.uvs;
      const paintable =
        !ghost &&
        usePaint > 0 &&
        !textured &&
        (mode.value === "Textured" || mode.value === "Lit Clay") &&
        (role === "paint" || (!hasExplicitPaint && role === "standard"));
      if (isGlass) gl.depthMask(false);
      gl.uniform1f(opacityLoc, ghost ? 0.28 : isGlass ? 0.44 : 1);
      if (ghost) {
        gl.uniform3f(color, 0.45, 0.66, 1);
      } else if (isGlass) {
        gl.uniform3f(color, 0.11, 0.15, 0.21);
      } else if (role === "tire") {
        gl.uniform3f(color, 0.16, 0.16, 0.18);
      } else if (role === "chrome") {
        gl.uniform3f(color, 0.86, 0.88, 0.92);
      } else if (paintable && paintFinish === "chrome") {
        gl.uniform3f(color, 0.92, 0.94, 0.97);
      } else {
        gl.uniform3f(color, 0.78, 0.76, 0.83);
      }
      gl.uniform1i(texturedLoc, textured && !isGlass ? 1 : 0);
      gl.uniform1f(usePaintLoc, paintable ? 1 : 0);
      if (paintable) {
        gl.uniform1f(specPowerLoc, finishParams[0]);
        gl.uniform1f(specStrengthLoc, finishParams[1]);
        gl.uniform1f(fresnelLoc, finishParams[2]);
      } else if (isGlass) {
        gl.uniform1f(specPowerLoc, 72);
        gl.uniform1f(specStrengthLoc, 0.68);
        gl.uniform1f(fresnelLoc, 0.35);
      } else if (role === "chrome") {
        gl.uniform1f(specPowerLoc, 88);
        gl.uniform1f(specStrengthLoc, 0.82);
        gl.uniform1f(fresnelLoc, 0.42);
      } else {
        gl.uniform1f(specPowerLoc, 24);
        gl.uniform1f(specStrengthLoc, 0.22);
        gl.uniform1f(fresnelLoc, 0);
      }
      if (textured && !isGlass) {
        gl.activeTexture(gl.TEXTURE0);
        gl.bindTexture(gl.TEXTURE_2D, part.texture);
      }
      const wire = ghost || mode.value === "Wireframe";
      gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, wire ? wireBuffer : indexBuffer);
      gl.drawElements(
        wire ? gl.LINES : gl.TRIANGLES,
        part.count * (wire ? 2 : 1),
        gl.UNSIGNED_INT,
        part.start * 4 * (wire ? 2 : 1),
      );
      if (isGlass) gl.depthMask(true);
      draws++;
    }
    if (overlay) {
      gl.uniform1f(usePaintLoc, 0);
      gl.uniform1f(opacityLoc, 1);
      gl.uniform1i(texturedLoc, 0);
      gl.uniform1i(lit, 1);
      gl.uniform3f(color, 0.9, 0.48, 0.68);
      gl.bindVertexArray(overlay.vao);
      gl.bindBuffer(gl.ELEMENT_ARRAY_BUFFER, overlay.index);
      gl.drawElements(
        gl.TRIANGLES,
        overlay.mesh.indices.length,
        gl.UNSIGNED_INT,
        0,
      );
      draws++;
    }
    gl.uniform1f(opacityLoc, 1);
    root.dataset.drawCalls = String(draws);
    gl.uniform1i(texturedLoc, 0);
    if (bounds) {
      gl.bindVertexArray(boundsVao);
      gl.uniform1i(lit, 0);
      gl.uniform3f(color, 1, 0.46, 0.67);
      gl.drawArrays(gl.LINES, 0, 24);
    }
    if (bones && boneJoints) {
      gl.disable(gl.DEPTH_TEST);
      gl.uniform1i(lit, 0);
      gl.uniform3f(color, 1, 0.34, 0.62);
      gl.bindVertexArray(bonesVao);
      gl.drawArrays(gl.LINES, 0, boneLines);
      gl.bindVertexArray(jointsVao);
      gl.drawArrays(gl.POINTS, 0, boneJoints);
      gl.enable(gl.DEPTH_TEST);
    }
    if (highlighted >= 0) {
      const index = (detail.bones || [])
        .filter((b) => b.pos?.every(Number.isFinite))
        .findIndex((b) => b.index === highlighted);
      if (index >= 0) {
        gl.disable(gl.DEPTH_TEST);
        gl.uniform1i(lit, 0);
        gl.uniform3f(color, 0.3, 1, 0.8);
        gl.bindVertexArray(jointsVao);
        gl.drawArrays(gl.POINTS, index, 1);
        gl.enable(gl.DEPTH_TEST);
      }
    }
    root.dataset.bonesVisible = String(bones && boneJoints > 0);
  }
  const resize = new ResizeObserver((entries) => {
    const rect = entries[entries.length - 1]?.contentRect;
    if (rect) {
      viewW = rect.width;
      viewH = rect.height;
    }
    requestRender();
  });
  resize.observe(canvas);
  life.on(mode, "change", requestRender);
  life.on(canvas, "contextmenu", (e) => e.preventDefault());
  life.on(canvas, "pointerdown", (e) => {
    canvas.focus();
    drag = { x: e.clientX, y: e.clientY, pan: e.button === 2 || e.shiftKey };
    canvas.setPointerCapture?.(e.pointerId);
  });
  life.on(canvas, "pointermove", (e) => {
    if (!drag || !mesh) return;
    const dx = e.clientX - drag.x,
      dy = e.clientY - drag.y;
    drag.x = e.clientX;
    drag.y = e.clientY;
    if (drag.pan) {
      const k = distance / (viewH || canvas.clientHeight || 600);
      target[0] +=
        (-Math.sin(yaw) * dx + Math.cos(yaw) * Math.sin(pitch) * dy) * k;
      target[1] +=
        (Math.cos(yaw) * dx + Math.sin(yaw) * Math.sin(pitch) * dy) * k;
      target[2] += Math.cos(pitch) * dy * k;
    } else {
      yaw -= dx * 0.007;
      pitch = Math.max(-1.5, Math.min(1.5, pitch + dy * 0.007));
    }
    requestRender();
  });
  const endDrag = () => {
    if (!drag) return;
    drag = null;
    requestRender();
  };
  life.on(canvas, "pointerup", endDrag);
  life.on(canvas, "pointercancel", endDrag);
  life.on(canvas, "lostpointercapture", endDrag);
  life.on(
    canvas,
    "wheel",
    (e) => {
      e.preventDefault();
      distance = Math.min(
        radius * 10000,
        Math.max(radius * 0.03, distance * Math.exp(e.deltaY * 0.001)),
      );
      wheelActive = true;
      clearTimeout(wheelIdleTimer);
      wheelIdleTimer = setTimeout(() => {
        wheelActive = false;
        requestRender();
      }, 120);
      requestRender();
    },
    { passive: false },
  );
  life.on(canvas, "keydown", (e) => {
    if (e.key.toLowerCase() === "f") {
      e.preventDefault();
      frame.click();
    }
  });
  life.add(() => {
    resize.disconnect();
    window.cancelAnimationFrame(frameId);
    window.cancelAnimationFrame(renderId);
    clearTimeout(wheelIdleTimer);
    if (gl) {
      resources.reverse().forEach((dispose) => dispose());
      gl.getExtension("WEBGL_lose_context")?.loseContext();
    }
    mesh = null;
  });
  life.ready = (async () => {
    try {
      const [payload, loadedDetail] = await Promise.all([
        ctx.loadMesh(),
        ctx.loadDetail ? ctx.loadDetail() : {},
      ]);
      detail = loadedDetail || {};
      if (!life.alive) return;
      mesh = decodeMesh(payload);
      radius = Math.max(
        0.001,
        Math.hypot(...mesh.min.map((v, i) => mesh.max[i] - v)) / 2,
      );
      target = mesh.min.map((v, i) => (v + mesh.max[i]) / 2);
      distance = fittedDistance();
      if (!ctx.asset.external) hud.append(el("div", "", `${mesh.material} · LOD ${mesh.lod}`));
      let start = 0;
      const metadata = new Map(
        (detail.submeshes || []).map((p) => [p.index, p]),
      );
      const ranges = mesh.submeshes.length
        ? mesh.submeshes
        : detail.submeshes?.length
          ? [...detail.submeshes].sort((a, b) => a.index - b.index)
          : [{ index: 0, triangleCount: mesh.indices.length / 3 }];
      parts = ranges.map((range) => {
        const p = { ...range, ...metadata.get(range.index) };
        const count = range.count ?? p.triangleCount * 3,
          first = range.start ?? start;
        if (
          !Number.isSafeInteger(count) ||
          count < 0 ||
          first !== start ||
          first + count > mesh.indices.length
        )
          throw Error("Submesh ranges do not match VMESH1");
        const part = {
          ...p,
          start: first,
          count,
          visible: p.materialRole !== "wipermask",
          texture: null,
        };
        start += count;
        return part;
      });
      if (start !== mesh.indices.length)
        throw Error("Submesh ranges do not cover VMESH1");
      init();
      meshStats.textContent =
        `${mesh.count.toLocaleString()} verts | ${(mesh.indices.length / 3).toLocaleString()} tris | ${parts.length} parts`;
      control.forEach((b) => (b.disabled = false));
      bonesBtn.disabled = !boneJoints;
      requestRender();
      await Promise.all(
        parts.map(async (part) => {
          const key = part.textureName || part.textureHash;
          if (!key || !ctx.loadTexture) return;
          try {
            const image = decodeImage(await ctx.loadTexture(key));
            if (life.alive && !part.replaced) upload(part, image);
          } catch (error) {
            if (life.alive)
              ctx.log(
                `Texture ${key}: ${error.message || error}; using Lit Clay`,
              );
          }
        }),
      );
      root.dataset.textures = String(parts.filter((p) => p.texture).length);
      ctx.log(
        `Loaded ${ctx.asset.name} · ${mesh.count.toLocaleString()} vertices`,
      );
    } catch (e) {
      fail(e);
    }
  })();
  function upload(part, image) {
    if (!life.alive || !gl) return;
    if (!part.texture) {
      part.texture = gl.createTexture();
      const texture = part.texture;
      resources.push(() => gl.deleteTexture(texture));
    }
    gl.bindTexture(gl.TEXTURE_2D, part.texture);
    gl.pixelStorei(gl.UNPACK_FLIP_Y_WEBGL, false);
    gl.texImage2D(
      gl.TEXTURE_2D,
      0,
      gl.RGBA8,
      image.width,
      image.height,
      0,
      gl.RGBA,
      gl.UNSIGNED_BYTE,
      image.rgba,
    );
    gl.texParameteri(
      gl.TEXTURE_2D,
      gl.TEXTURE_MIN_FILTER,
      gl.LINEAR_MIPMAP_LINEAR,
    );
    gl.texParameteri(gl.TEXTURE_2D, gl.TEXTURE_MAG_FILTER, gl.LINEAR);
    gl.generateMipmap(gl.TEXTURE_2D);
    root.dataset.textures = String(parts.filter((p) => p.texture).length);
    requestRender();
  }
  life.setPartVisible = (index, visible) => {
    const p = parts.find((p) => p.index === index);
    if (p) {
      p.visible = visible;
      requestRender();
    }
  };
  life.replaceTexture = (index, image) => {
    const p = parts.find((p) => p.index === index);
    if (p) {
      p.replaced = true;
      mode.value = "Textured";
      upload(p, image);
      root.dataset.replacedTexture = String(index);
    }
  };
  life.clearOverlayMesh = () => {
    overlayCleanup
      .splice(0)
      .reverse()
      .forEach((fn) => fn());
    overlay = null;
    delete root.dataset.overlay;
    delete root.dataset.isolate;
    if (mesh) {
      radius = Math.max(
        0.001,
        Math.hypot(...mesh.min.map((v, i) => mesh.max[i] - v)) / 2,
      );
      frame.click();
    }
  };
  life.setOverlayMesh = (payload, options = {}) => {
    if (!life.alive || !gl) return;
    const decoded = decodeMesh(payload),
      offset = options.offset || [0, 0, 0];
    life.clearOverlayMesh();
    const positions = new Float32Array(decoded.positions);
    for (let i = 0; i < positions.length; i++) positions[i] += offset[i % 3];
    const start = resources.length;
    const v = makeVao(positions, buildNormals(decoded), decoded.uvs),
      index = buffer(decoded.indices, gl.ELEMENT_ARRAY_BUFFER);
    overlayCleanup = resources.splice(start);
    overlay = {
      mesh: decoded,
      vao: v,
      index,
      offset,
      mode: options.mode || "attach",
      isolate: !!options.isolate,
    };
    root.dataset.overlay = overlay.mode;
    root.dataset.isolate = String(overlay.isolate);
    if (overlay.isolate) {
      target = decoded.min.map((v, i) => (v + decoded.max[i]) / 2 + offset[i]);
      radius = Math.max(
        0.001,
        Math.hypot(...decoded.min.map((v, i) => decoded.max[i] - v)) / 2,
      );
      distance = fittedDistance();
    }
    requestRender();
  };
  life.highlightBone = (index) => {
    highlighted = index;
    root.dataset.highlightedBone = String(index);
    requestRender();
  };
  life.add(() =>
    overlayCleanup
      .splice(0)
      .reverse()
      .forEach((fn) => fn()),
  );
  return life;
}
