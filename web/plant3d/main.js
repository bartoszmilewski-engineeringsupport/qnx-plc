// 3D plant view of conveyor C1: the model from model/build_conveyor.py, moved
// by the same /api/state the operator page polls. A viewer only: the line is
// operated from the Operation page.
//
// Built into tools/target/hmi/plant3d.js: npm install && npm run build
import * as THREE from "three";
import { GLTFLoader } from "three/addons/loaders/GLTFLoader.js";
import { OrbitControls } from "three/addons/controls/OrbitControls.js";
import { RoomEnvironment } from "three/addons/environments/RoomEnvironment.js";
import { EffectComposer } from "three/addons/postprocessing/EffectComposer.js";
import { RenderPass } from "three/addons/postprocessing/RenderPass.js";
import { GTAOPass } from "three/addons/postprocessing/GTAOPass.js";
import { OutputPass } from "three/addons/postprocessing/OutputPass.js";

const BELT_TOP = 0.75;
const C1_END = 3.0, C2_START = 3.16, C2_END = 4.46;
const TOTE_GAP = 0.45;   // tote length 0.4 m plus a 5 cm gap
const PULLEY_R = 0.0495;
const GATE_LIFT = 0.06;
const bit = (v, n) => ((v >>> n) & 1) === 1;
const $ = (id) => document.getElementById(id);

// --- renderer, scene, camera ---
const view = $("view");
const renderer = new THREE.WebGLRenderer({ antialias: true });
renderer.setPixelRatio(Math.min(window.devicePixelRatio, 2));
renderer.shadowMap.enabled = true;
renderer.shadowMap.type = THREE.PCFSoftShadowMap;
renderer.shadowMap.autoUpdate = false;   // once per frame, in frame(), not again for the AO pass
renderer.toneMapping = THREE.NeutralToneMapping;
view.appendChild(renderer.domElement);

const scene = new THREE.Scene();
const BG = new THREE.Color("#c8c9ca");
scene.background = BG;
scene.fog = new THREE.Fog(BG, 9, 22);
const pmrem = new THREE.PMREMGenerator(renderer);
scene.environment = pmrem.fromScene(new RoomEnvironment(), 0.04).texture;
scene.environmentIntensity = 0.55;

const camera = new THREE.PerspectiveCamera(38, 1, 0.05, 60);
camera.position.set(-1.0, 2.3, -4.2);
const controls = new OrbitControls(camera, renderer.domElement);
controls.target.set(1.85, 0.55, 0);
controls.enableDamping = true;
controls.maxPolarAngle = Math.PI * 0.49;
controls.minDistance = 1;
controls.maxDistance = 12;

scene.add(new THREE.HemisphereLight("#f4f5f6", "#8a8c8e", 0.9));
const sun = new THREE.DirectionalLight("#ffffff", 1.6);
sun.position.set(-2, 6, -3);
sun.castShadow = true;
sun.shadow.mapSize.set(2048, 2048);
Object.assign(sun.shadow.camera, { left: -4, right: 6, top: 3, bottom: -3, near: 1, far: 15 });
sun.shadow.bias = -0.0004;
sun.shadow.normalBias = 0.02;
scene.add(sun);

// floor: sealed concrete, drawn here so the model file stays small. One tile
// is 4 x 4 m with a saw-cut joint on its edge; the rest is soft blotches and
// grain, and a roughness map so the sun's reflection breaks up.
function concrete() {
  const N = 1024, c = document.createElement("canvas"), r = document.createElement("canvas");
  c.width = c.height = r.width = r.height = N;
  const g = c.getContext("2d"), q = r.getContext("2d");
  g.fillStyle = "#b4b6b8";
  g.fillRect(0, 0, N, N);
  q.fillStyle = "#d8d8d8";
  q.fillRect(0, 0, N, N);
  for (let i = 0; i < 260; i++) {           // blotches, wrapped so the tile repeats cleanly
    const x = Math.random() * N, y = Math.random() * N, rad = 30 + Math.random() * 160;
    const light = Math.random() < 0.5, a = 0.025 + Math.random() * 0.045;
    for (const [dx, dy] of [[0, 0], [-N, 0], [N, 0], [0, -N], [0, N]]) {
      for (const [ctx, col] of [[g, light ? `rgba(255,255,255,${a / 2})` : `rgba(70,70,72,${a / 2})`],
                                [q, light ? `rgba(255,255,255,${a * 2})` : `rgba(0,0,0,${a * 2})`]]) {
        const grad = ctx.createRadialGradient(x + dx, y + dy, 0, x + dx, y + dy, rad);
        grad.addColorStop(0, col);
        grad.addColorStop(1, "rgba(0,0,0,0)");
        ctx.fillStyle = grad;
        ctx.fillRect(x + dx - rad, y + dy - rad, 2 * rad, 2 * rad);
      }
    }
  }
  const img = g.getImageData(0, 0, N, N);    // grain
  for (let i = 0; i < img.data.length; i += 4) {
    const n = (Math.random() - 0.5) * 14;
    img.data[i] += n; img.data[i + 1] += n; img.data[i + 2] += n;
  }
  g.putImageData(img, 0, 0);
  for (const ctx of [g, q]) {                // the joint
    ctx.fillStyle = ctx === g ? "rgba(60,62,64,0.55)" : "rgba(255,255,255,0.9)";
    ctx.fillRect(0, 0, N, 3);
    ctx.fillRect(0, 0, 3, N);
  }
  const tex = (cv, srgb) => {
    const t = new THREE.CanvasTexture(cv);
    t.wrapS = t.wrapT = THREE.RepeatWrapping;
    t.repeat.set(10, 10);
    t.anisotropy = renderer.capabilities.getMaxAnisotropy();
    if (srgb) t.colorSpace = THREE.SRGBColorSpace;
    return t;
  };
  return new THREE.MeshStandardMaterial({ map: tex(c, true), roughnessMap: tex(r, false), roughness: 1 });
}
const floor = new THREE.Mesh(new THREE.PlaneGeometry(40, 40), concrete());
floor.rotation.x = -Math.PI / 2;
floor.receiveShadow = true;
scene.add(floor);
const lineMat = new THREE.MeshStandardMaterial({ color: "#d9b41e", roughness: 0.7 });
for (const z of [-1.25, 0.75]) {
  const l = new THREE.Mesh(new THREE.PlaneGeometry(7.4, 0.08), lineMat);
  l.rotation.x = -Math.PI / 2;
  l.position.set(1.7, 0.002, z);
  l.receiveShadow = true;
  scene.add(l);
}

// Ambient occlusion: the soft shadow in corners and under things, which is
// what makes the parts sit on each other and on the floor.
// The composer draws into its own target, so it needs its own multisampling.
const composer = new EffectComposer(renderer, new THREE.WebGLRenderTarget(1, 1, { type: THREE.HalfFloatType, samples: 4 }));
composer.setPixelRatio(renderer.getPixelRatio());
composer.addPass(new RenderPass(scene, camera));
const gtao = new GTAOPass(scene, camera, 1, 1);
gtao.updateGtaoMaterial({ radius: 0.18, distanceExponent: 1.5, thickness: 1, scale: 1.2, samples: 16, distanceFallOff: 1 });
gtao.updatePdMaterial({ lumaPhi: 10, depthPhi: 2, normalPhi: 3, radius: 6, samples: 16 });
gtao.blendIntensity = 0.9;
composer.addPass(gtao);
// alarm markers are drawn after the AO, so it neither darkens them nor sees them
const overlay = new THREE.Scene();
const overlayPass = new RenderPass(overlay, camera);
overlayPass.clear = false;
composer.addPass(overlayPass);
composer.addPass(new OutputPass());

function resize() {
  const w = view.clientWidth, h = view.clientHeight;
  if (!w || !h) return;                    // hidden: keep the last size
  renderer.setSize(w, h, false);
  composer.setSize(w, h);
  camera.aspect = w / h;
  camera.updateProjectionMatrix();
}
window.addEventListener("resize", resize);
resize();

// --- belt texture: rubber with faint splice marks, scrolled by the belt speed ---
function beltTexture() {
  const c = document.createElement("canvas");
  c.width = 256; c.height = 64;
  const g = c.getContext("2d");
  g.fillStyle = "#2a2d30";
  g.fillRect(0, 0, 256, 64);
  for (let i = 0; i < 900; i++) {
    g.fillStyle = Math.random() < 0.5 ? "rgba(255,255,255,0.035)" : "rgba(0,0,0,0.08)";
    g.fillRect(Math.random() * 256, Math.random() * 64, 2, 1);
  }
  g.fillStyle = "rgba(255,255,255,0.10)";
  g.fillRect(0, 0, 6, 64);
  const t = new THREE.CanvasTexture(c);
  t.wrapS = t.wrapT = THREE.RepeatWrapping;
  t.colorSpace = THREE.SRGBColorSpace;
  t.repeat.set(1 / 0.5, 1);          // one splice mark every 0.5 m (u is in metres)
  t.anisotropy = renderer.capabilities.getMaxAnisotropy();
  return t;
}

// --- alarm markers: the same shapes as the operator page ---
function markerTexture(pri) {
  const c = document.createElement("canvas");
  c.width = c.height = 128;
  const g = c.getContext("2d");
  g.lineWidth = 6; g.strokeStyle = "#1b1c1d";
  g.fillStyle = pri === 1 ? "#e1251b" : pri === 2 ? "#f3c300" : "#f07d00";
  g.beginPath();
  if (pri === 1) g.rect(14, 22, 100, 84);
  else if (pri === 2) { g.moveTo(64, 10); g.lineTo(120, 112); g.lineTo(8, 112); g.closePath(); }
  else { g.moveTo(64, 6); g.lineTo(122, 64); g.lineTo(64, 122); g.lineTo(6, 64); g.closePath(); }
  g.fill(); g.stroke();
  g.fillStyle = pri === 1 ? "#fff" : "#1b1c1d";
  g.font = "bold 58px Arial";
  g.textAlign = "center"; g.textBaseline = "middle";
  g.fillText(String(pri), 64, pri === 2 ? 80 : 66);
  const t = new THREE.CanvasTexture(c);
  t.colorSpace = THREE.SRGBColorSpace;
  return t;
}
const markerTex = { 1: markerTexture(1), 2: markerTexture(2), 3: markerTexture(3) };
function marker(pos) {
  const s = new THREE.Sprite(new THREE.SpriteMaterial({ map: markerTex[1], depthTest: false }));
  s.scale.set(0.14, 0.14, 1);
  s.position.copy(pos);
  s.visible = false;
  s.renderOrder = 10;
  overlay.add(s);
  return s;
}

// --- the model ---
const parts = {};
let toteProto = null;
const beltTex = { C1: null, C2: null };
const beam = {};
const sensorLed = {};
const markers = {};
const labels = [];

new GLTFLoader().load("hmi/conveyor.glb", (gltf) => {
  const root = gltf.scene;
  root.traverse((o) => {
    if (o.isMesh) { o.castShadow = true; o.receiveShadow = true; }
    parts[o.name] = o;
  });
  scene.add(root);

  for (const k of ["C1", "C2"]) {
    const belt = parts[k + "_Belt"];
    belt.material = belt.material.clone();
    belt.material.map = beltTex[k] = beltTexture();
    belt.material.color.set("#ffffff");
    belt.material.side = THREE.DoubleSide;
  }
  // The lamp lenses: a dull colour when off, lit by their own emissive colour
  // (set here, not taken from the model, whose export may leave it black).
  for (const [k, lit] of [["Lamp_Green", "#35e060"], ["Lamp_Red", "#ff3020"]]) {
    parts[k].material = parts[k].material.clone();
    parts[k].material.emissive = new THREE.Color(lit);
    parts[k].material.emissiveIntensity = 0;
  }
  parts.Y3_Gate.userData.y0 = parts.Y3_Gate.position.y;

  toteProto = parts.Tote;
  toteProto.removeFromParent();

  // photo-eye beams, from the sensor to the reflector across the belt
  for (const k of ["PE1", "PE2"]) {
    const s = parts[k + "_Sensor"], r = parts[k + "_Reflector"];
    const a = s.getWorldPosition(new THREE.Vector3()), b = r.getWorldPosition(new THREE.Vector3());
    const geo = new THREE.CylinderGeometry(0.0025, 0.0025, 1, 6);
    geo.rotateX(Math.PI / 2);
    geo.translate(0, 0, -0.5);         // from the sensor towards -z
    const m = new THREE.Mesh(geo, new THREE.MeshBasicMaterial({ color: "#ff3b30", transparent: true, opacity: 0.55 }));
    m.position.set(a.x, a.y, a.z - 0.012);
    beam[k] = { mesh: m, full: (a.z - 0.012) - (b.z + 0.003) };
    m.scale.z = beam[k].full;
    scene.add(m);
    const led = new THREE.Mesh(new THREE.SphereGeometry(0.005, 10, 8), new THREE.MeshBasicMaterial({ color: "#3a3f44" }));
    led.position.set(a.x + 0.01, a.y + 0.026, a.z);
    scene.add(led);
    sensorLed[k] = led;
  }

  const at = (name, dy) => parts[name].getWorldPosition(new THREE.Vector3()).add(new THREE.Vector3(0, dy, 0));
  markers.PE1 = marker(at("PE1_Sensor", 0.27));   // above the label, not behind it
  markers.PE2 = marker(at("PE2_Sensor", 0.27));
  markers.M1 = marker(at("M1_Motor", 0.3));
  markers.ESTOP = marker(at("OP_Box", 0.42));
  markers.C1 = marker(new THREE.Vector3(1.5, 1.25, 0));

  for (const [text, name, dy] of [["C1 belt conveyor", null, 0], ["PE1", "PE1_Sensor", 0.08], ["PE2", "PE2_Sensor", 0.08],
                                  ["M1", "M1_Motor", 0.12], ["Y3 release", "Y3_Gate", -0.25], ["C2", null, 0],
                                  ["operator station", "OP_Box", 0.25]]) {
    const pos = name ? at(name, dy) : text === "C2" ? new THREE.Vector3(3.8, 0.95, 0) : new THREE.Vector3(1.5, 1.02, 0);
    const el = document.createElement("div");
    el.className = "label";
    el.textContent = text;
    $("labels").appendChild(el);
    labels.push({ el, pos });
  }
  $("loading").remove();
}, undefined, (e) => { $("loading").textContent = "Could not load the model: " + e.message; });

// --- totes: keyed like the operator page, so each glides from poll to poll ---
const totes = new Map();       // key -> { obj, x }
const leaving = [];            // delivered totes running out on C2
const queued = [];
let simPid = 0, lastT = -1, state = null;

function newTote() {
  const t = toteProto.clone();
  scene.add(t);
  return t;
}

function syncTotes(sim) {
  if (!toteProto) return;
  if (!sim.ok || sim.pid !== simPid || sim.t < lastT) {
    totes.forEach((t) => t.obj.removeFromParent());
    totes.clear();
    simPid = sim.ok ? sim.pid : 0;
  }
  lastT = sim.ok ? sim.t : -1;
  const seen = new Set();
  if (sim.ok) {
    sim.totes.forEach((front, i) => {
      const key = sim.delivered + i;
      seen.add(key);
      let t = totes.get(key);
      if (!t) {
        t = { obj: newTote(), x: front };
        totes.set(key, t);
      }
      t.target = front;
    });
  }
  totes.forEach((t, key) => {
    if (seen.has(key)) return;
    totes.delete(key);
    if (sim.ok && t.x > C1_END - 0.6) leaving.push(t); else t.obj.removeFromParent();
  });
  // totes waiting on the infeed rollers, up to what fits
  const n = sim.ok ? Math.min(sim.queue, 2) : 0;
  while (queued.length < n) queued.push(newTote());
  while (queued.length > n) queued.pop().removeFromParent();
  queued.forEach((t, i) => t.position.set(-0.075 - i * 0.43, BELT_TOP, 0));
}

// --- state ---
async function poll() {
  try {
    const r = await fetch("/api/state", { cache: "no-store", signal: AbortSignal.timeout(2000) });
    state = await r.json();
    syncTotes(state.sim);
    drawPanel(state);
    $("link").textContent = "HMI link OK";
    $("link").className = "";
  } catch (e) {
    $("link").textContent = "HMI link lost";
    $("link").className = "link-bad";
  }
  setTimeout(poll, 150);
}

function drawPanel(s) {
  const io = s.io, sim = s.sim;
  let st = "NO CONTROL", why = "";
  if (!io.ok) why = "I/O manager not answering";
  else if (!s.plc.ok) why = "outputs safe: " + io.safe_reason;
  else { st = s.plc.state; if (st === "FAULT") why = s.plc.fault; }
  $("p-state").textContent = st;
  $("p-why").textContent = why;
  $("p-speed").textContent = sim.ok ? sim.speed.toFixed(2) + " m/s" : "–";
  $("p-onbelt").textContent = sim.ok ? sim.totes.length : "–";
  $("p-queue").textContent = sim.ok ? sim.queue : "–";
  $("p-delivered").textContent = sim.ok ? sim.delivered.toLocaleString() : "–";
  $("p-scan").textContent = s.scan.ok ? (s.scan.period_us / 1000) + " ms, " + s.scan.window.late + " late" : "not running";
}

// alarm markers: which equipment the active fault belongs to
function updateMarkers(s) {
  const show = (k, pri) => {
    const m = markers[k];
    if (!m) return;
    m.visible = pri > 0;
    if (pri > 0) m.material.map = markerTex[pri];
  };
  const fault = s.plc.ok && s.plc.state === "FAULT" ? s.plc.fault : "";
  show("PE1", fault === "jam at infeed" ? 2 : 0);
  show("PE2", fault === "jam at outfeed" ? 2 : 0);
  show("M1", fault === "no motor feedback" ? 2 : 0);
  show("ESTOP", s.io.ok && !bit(s.io.di, 2) ? 1 : 0);
  show("C1", !s.io.ok || s.io.state !== "RUN" || fault === "field I/O lost" ? 1 : 0);
}

// --- animation ---
const clock = new THREE.Clock();
const v3 = new THREE.Vector3();
let blink = 0;

function frame() {
  requestAnimationFrame(frame);   // first: one bad frame must not stop the view
  const dt = Math.min(clock.getDelta(), 0.1);
  blink += dt;
  if (state && toteProto) {
    const io = state.io, sim = state.sim, ok = io.ok;
    const speed = sim.ok ? sim.speed : 0;
    // C2 is not simulated: it runs while it is ready or still carrying a
    // tote away, so a delivered tote always clears C1's end.
    const c2speed = (ok && bit(io.di, 6)) || leaving.length ? 0.5 : 0;
    beltTex.C1.offset.x -= speed * dt / 0.5;
    beltTex.C2.offset.x -= c2speed * dt / 0.5;
    for (const k of ["C1_PulleyTail", "C1_PulleyHead"]) parts[k].rotation.z -= speed * dt / PULLEY_R;
    for (const k of ["C2_PulleyTail", "C2_PulleyHead"]) parts[k].rotation.z -= c2speed * dt / PULLEY_R;
    if (ok && bit(io.di, 3)) parts.M1_Fan.rotation.x += dt * 40;

    totes.forEach((t) => {
      t.x += (t.target - t.x) * Math.min(1, dt * 7);
      t.obj.position.set(t.x, BELT_TOP, 0);
    });
    // leaving[0] is the furthest along; a tote never closes up on the one ahead
    let ahead = Infinity;
    for (const t of leaving) {
      t.x = Math.min(t.x + (t.x < C2_START ? Math.max(speed, 0.3) : c2speed) * dt, ahead - TOTE_GAP);
      t.obj.position.set(t.x, BELT_TOP, 0);
      ahead = t.x;
    }
    // gone once half off the end; at most 3 (a slow or hidden page falls behind)
    while (leaving.length && (leaving[0].x > C2_END + 0.2 || leaving.length > 3)) leaving.shift().obj.removeFromParent();

    const release = ok && bit(io.dq, 3);
    const gy = parts.Y3_Gate.userData.y0 + (release ? 0 : GATE_LIFT);
    parts.Y3_Gate.position.y += (gy - parts.Y3_Gate.position.y) * Math.min(1, dt * 10);

    parts.Lamp_Green.material.emissiveIntensity = ok && bit(io.dq, 1) ? 3 : 0;
    parts.Lamp_Red.material.emissiveIntensity = ok && bit(io.dq, 2) ? 3 : 0;

    for (const [k, b] of [["PE1", 4], ["PE2", 5]]) {
      const blocked = ok && bit(io.di, b);
      // a blocked beam ends at the tote's side, 0.15 m from the belt centre
      beam[k].mesh.scale.z = blocked ? beam[k].mesh.position.z - 0.15 : beam[k].full;
      sensorLed[k].material.color.set(blocked ? "#ffb000" : "#3a3f44");
    }
    updateMarkers(state);
    const on = Math.floor(blink * 2) % 2 === 0;
    for (const m of Object.values(markers)) if (m.visible) m.material.opacity = on ? 1 : 0.35;
  }

  controls.update();
  renderer.shadowMap.needsUpdate = true;
  composer.render(dt);

  // equipment labels
  if ($("show-labels").checked) {
    const w = view.clientWidth, h = view.clientHeight;
    for (const l of labels) {
      v3.copy(l.pos).project(camera);
      const vis = v3.z < 1;
      l.el.style.display = vis ? "" : "none";
      if (vis) l.el.style.transform = `translate(${((v3.x + 1) / 2 * w).toFixed(0)}px, ${((1 - v3.y) / 2 * h).toFixed(0)}px) translate(-50%, -100%)`;
    }
  } else {
    for (const l of labels) l.el.style.display = "none";
  }
}

$("reset-view").addEventListener("click", () => {
  camera.position.set(-1.0, 2.3, -4.2);
  controls.target.set(1.85, 0.55, 0);
});

poll();
frame();
