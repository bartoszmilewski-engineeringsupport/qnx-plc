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
const TOTE_LEN = 0.4;
const TOTE_GAP = 0.45;   // tote length 0.4 m plus a 5 cm gap
const ROLL_SPEED = 0.4, ROLL_ACC = 1.0;           // waiting totes on the infeed rollers: m/s, m/s2
// A tote coming off the infeed closes the gap to the sim's x in about
// 3 x BLEND_T, at most BLEND_MAX (m/s) faster or slower than the belt.
const BLEND_T = 0.1, BLEND_MAX = 0.3;
// A tote on the belt moves with the belt; small errors against the sim are
// trimmed over about TRIM_T, by at most TRIM_FRAC of the belt speed plus
// TRIM_MIN (m/s), so it never visibly slides over the belt.
const TRIM_T = 0.5, TRIM_FRAC = 0.08, TRIM_MIN = 0.004;
// The page's estimate of the sim clock lets this much drift a second, so it
// follows a sim clock running up to 1 % slow (a loaded target) but keeps the
// least-delayed sample; each poll (every ~0.15 s) lifts it again.
const CLOCK_DRIFT = 0.01;
const RESYNC_GAP = 0.5;   // s without a frame: totes jump to the sim's x
const ENTER_MAX = 1.6;    // m: a tote rolling in further off than this jumps
const GATE_TIME = 0.15;                           // the stopper rises or drops in this time
const FADE_FROM = C2_END - 0.1, FADE_TO = C2_END + 0.35;   // delivered totes fade out off the end of C2
const PULLEY_R = 0.0495;
const GATE_LIFT = 0.06;
// Set from the model when it loads: the stopper blade's x, a tote's extent
// from its front edge (the rim overhangs the walls), the infeed's upstream
// end, and where a waiting tote's front edge stops: its nose just short of
// the blade's upstream face, so no part of it is over the blade.
const gate = { x0: -0.066, x1: -0.054 };
const toteSpan = { back: -0.404, nose: 0.004 };
let queueFront = -0.071, inStart = -1.0;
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
controls.minDistance = 0.6;
controls.maxDistance = 12;
controls.zoomToCursor = true;          // zoom in on what is under the pointer, not the centre
controls.screenSpacePanning = true;    // right-drag / two fingers move the view across the screen
controls.listenToKeyEvents(window);    // arrow keys move the view too
controls.keyPanSpeed = 20;

// Move the view across the screen by a step that scales with the zoom, so
// a close-up moves by centimetres and the overview by metres.
const panRight = new THREE.Vector3(), panUp = new THREE.Vector3();
function pan(dx, dy) {
  const step = 0.08 * camera.position.distanceTo(controls.target);
  panRight.setFromMatrixColumn(camera.matrix, 0).multiplyScalar(dx * step);
  panUp.setFromMatrixColumn(camera.matrix, 1).multiplyScalar(dy * step);
  panRight.add(panUp);
  camera.position.add(panRight);
  controls.target.add(panRight);
}
// Keep the point the camera turns about near the plant, so the view cannot be lost.
const viewMin = new THREE.Vector3(-2.5, 0, -2), viewMax = new THREE.Vector3(5.5, 2, 2);
const clamped = new THREE.Vector3();
function keepTargetNearPlant() {
  clamped.copy(controls.target).clamp(viewMin, viewMax).sub(controls.target);
  if (clamped.lengthSq() > 0) {
    controls.target.add(clamped);
    camera.position.add(clamped);
  }
}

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
const SVG_NS = "http://www.w3.org/2000/svg";
const SHOULDER = 22;            // px: the leader's level end, under the label
const leaders = document.createElementNS(SVG_NS, "svg");
leaders.id = "leaders";
$("labels").prepend(leaders);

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
  const gb = new THREE.Box3().setFromObject(parts.Y3_Gate);
  gate.x0 = gb.min.x; gate.x1 = gb.max.x;
  const tb = new THREE.Box3().setFromObject(toteProto), tx = toteProto.getWorldPosition(new THREE.Vector3()).x;
  toteSpan.back = tb.min.x - tx; toteSpan.nose = tb.max.x - tx;
  queueFront = gate.x0 - toteSpan.nose - 0.001;
  inStart = new THREE.Box3().setFromObject(parts.IN_Frame).min.x;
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
  markers.M2 = marker(at("M2_Motor", 0.3));
  markers.ESTOP = marker(at("OP_Box", 0.42));
  markers.C1 = marker(new THREE.Vector3(1.5, 1.25, 0));

  // Callouts: each label sits away from the line on a thin leader with a dot
  // on its part, so no label covers the equipment. The leader runs from the
  // part to `head` (in the plant) and then a short shoulder on screen, the
  // label at its end; dir: the shoulder goes right (1) or left (-1).
  // Belts, eyes and the operator station are labelled above the line; the
  // motors and the stopper below it, on the aisle side.
  const side = Math.sign(at("M1_Motor", 0).z) || 1;     // the aisle side, where the motors are
  const off = (p, dx, y, dz = 0) => new THREE.Vector3(p.x + dx, y, p.z + dz);
  const callouts = [
    ["C2", new THREE.Vector3(3.85, BELT_TOP, 0), (a) => off(a, -0.15, 1.5), 1],
    ["PE2", at("PE2_Sensor", 0), (a) => off(a, -0.25, 1.55), 1],
    ["C1 belt conveyor", new THREE.Vector3(1.5, BELT_TOP, 0), (a) => off(a, -0.3, 1.55), 1],
    ["PE1", at("PE1_Sensor", 0), (a) => off(a, -0.25, 1.55), 1],
    // up and back over the infeed, so it stays on screen with the default view
    ["operator station", at("OP_Box", 0.1), (a) => off(a, 0.3, 1.8), -1],
    ["M2", at("M2_Motor", 0), (a) => off(a, 0.1, 0.12, side * 0.3), -1],
    ["M1", at("M1_Motor", 0), (a) => off(a, -0.15, 0.12, side * 0.3), 1],
    ["Y3 release", at("Y3_Gate", 0), (a) => off(a, 0.5, 0.12, side * 0.55), -1],
  ];
  for (const [text, anchor, headOf, dir] of callouts) {
    const el = document.createElement("div");
    el.className = "label";
    el.textContent = text;
    $("labels").appendChild(el);
    const line = document.createElementNS(SVG_NS, "polyline");
    line.setAttribute("class", "leader");
    const dot = document.createElementNS(SVG_NS, "circle");
    dot.setAttribute("class", "leader-dot");
    dot.setAttribute("r", "2.5");
    leaders.append(line, dot);
    labels.push({ el, line, dot, anchor, head: headOf(anchor), dir });
  }
  $("loading").remove();
}, undefined, (e) => { $("loading").textContent = "Could not load the model: " + e.message; });

// --- totes: keyed like the operator page, so each glides from poll to poll ---
const totes = new Map();       // key -> { obj, x }
const leaving = [];            // delivered totes running out on C2
const queued = [];
let simPid = 0, lastT = -1, lastQueue = -1, state = null;
// sim time minus page time (s), from the poll that arrived fastest: the
// sim's x is then extrapolated by the sim time since it was read, not by a
// network delay that differs from poll to poll
let simOff = null;
// frames drawn, resyncs after a gap, and when the last frame was drawn
const frameStats = { frames: 0, resyncs: 0, at: 0 };
let gateLift = GATE_LIFT;

function newTote() {
  const t = toteProto.clone();
  scene.add(t);
  return t;
}

// Show a tote at opacity a. Below 1 it gets its own copies of the materials,
// so the other totes stay opaque; back at 1 (or in dropTote()) the copies are
// freed and the shared materials put back. A page left open for days would
// otherwise pile up GPU programs.
function freeFade(t) {
  if (!t.faded) return;
  for (const f of t.faded) { f.mesh.material = f.shared; f.mesh.castShadow = true; f.mat.dispose(); }
  t.faded = null;
}
function setOpacity(t, a) {
  if (a >= 1) { freeFade(t); return; }
  if (!t.faded) {
    t.faded = [];
    t.obj.traverse((o) => {
      if (!o.isMesh) return;
      const mat = o.material.clone();
      mat.transparent = true;
      mat.depthWrite = false;
      t.faded.push({ mesh: o, shared: o.material, mat });
      o.material = mat;
      o.castShadow = false;
    });
  }
  for (const f of t.faded) f.mat.opacity = Math.max(0, a);
}
// Fade a tote from opaque (f <= 0) to gone (f >= 1).
function fadeOut(t, f) {
  if (f > 0) setOpacity(t, 1 - f);
}

function dropTote(t) {
  t.obj.removeFromParent();
  freeFade(t);
}

// Waiting totes go nose to tail from the stopper back, TOTE_GAP apart, and
// never past the back of a released tote still near the gate.
function queueLimit() {
  let x = Infinity;
  totes.forEach((t) => { x = Math.min(x, t.x - TOTE_GAP); });
  return x;
}
// Put the waiting totes in place at once (page load, sim restart, or the
// queue changing by several at a time): no animation.
function placeQueue() {
  let limit = queueLimit();
  for (const q of queued) {
    q.x = Math.min(queueFront, limit);
    q.v = 0;
    q.obj.position.set(q.x, BELT_TOP, 0);
    setOpacity(q, 1);
    limit = q.x - TOTE_GAP;
  }
}

function syncTotes(sim) {
  if (!toteProto) return;
  let snap = false;
  if (!sim.ok || sim.pid !== simPid || sim.t < lastT) {
    totes.forEach(dropTote);
    totes.clear();
    simPid = sim.ok ? sim.pid : 0;
    snap = true;
    simOff = null;
  }
  lastT = sim.ok ? sim.t : -1;
  const now = performance.now();
  if (sim.ok && Number.isFinite(sim.t)) {
    const off = sim.t - now / 1000;
    if (simOff === null || off > simOff) simOff = off;
  }
  const seen = new Set();
  if (sim.ok) {
    sim.totes.forEach((front, i) => {
      if (!Number.isFinite(front)) return;
      const key = sim.delivered + i;
      seen.add(key);
      let t = totes.get(key);
      if (!t) {
        // a released tote is the one that waited at the gate: it rolls on
        // from where it was drawn instead of a second copy appearing
        // (frame() blends it over to the sim's x)
        // A tote released before the page drew it waiting (arrival and
        // release between two polls) comes in over the infeed the same way.
        // While the page draws no frames (a hidden tab) nothing rolls in: a
        // new tote starts where the sim has it.
        const drawing = now - frameStats.at < RESYNC_GAP * 1000;
        const q = front < 0.3 && drawing ? queued.shift() : undefined;
        if (q) t = { obj: q.obj, x: q.x, faded: q.faded, entering: true };
        else if (front < 0.3 && !snap && drawing) t = { obj: newTote(), x: inStart, entering: true };
        else t = { obj: newTote(), x: front };
        setOpacity(t, t.entering ? (t.x - inStart) / TOTE_LEN : 1);
        totes.set(key, t);
      }
      t.target = front;
      t.at = now;
      t.simT = Number.isFinite(sim.t) ? sim.t : null;
    });
  }
  totes.forEach((t, key) => {
    if (seen.has(key)) return;
    totes.delete(key);
    if (sim.ok && t.x > C1_END - 0.6) leaving.push(t); else dropTote(t);
  });
  // totes waiting on the infeed rollers, up to what fits. A new one comes in
  // over the upstream end of the infeed, fading in, and rolls up behind the
  // others (frame() moves them).
  const n = sim.ok ? Math.min(sim.queue, 2) : 0;
  snap = snap || lastQueue < 0 || Math.abs(sim.queue - lastQueue) >= 2;
  lastQueue = sim.ok ? sim.queue : -1;
  while (queued.length < n) {
    const behind = queued.length ? queued[queued.length - 1].x - TOTE_GAP : queueLimit();
    const q = { obj: newTote(), x: Math.min(inStart, behind), v: 0 };
    q.obj.position.set(q.x, BELT_TOP, 0);
    setOpacity(q, 0);
    queued.push(q);
  }
  while (queued.length > n) dropTote(queued.pop());
  if (snap) placeQueue();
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
  // plc-hmi sends null for a value that is not a finite number
  $("p-speed").textContent = sim.ok && Number.isFinite(sim.speed) ? sim.speed.toFixed(2) + " m/s" : "–";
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
  show("M2", fault === "no C2 motor feedback" ? 2 : 0);
  show("ESTOP", s.io.ok && !bit(s.io.di, 2) ? 1 : 0);
  show("C1", !s.io.ok || s.io.state !== "RUN" || fault === "field I/O lost" ? 1 : 0);
}

// --- animation ---
const clock = new THREE.Clock();
const v3 = new THREE.Vector3();
let blink = 0;

function frame() {
  requestAnimationFrame(frame);   // first: one bad frame must not stop the view
  frameStats.at = performance.now();
  const raw = clock.getDelta();
  const dt = Math.min(raw, 0.1);
  // No frames for a while (a hidden tab, a busy machine) while the polls
  // went on: draw every tote where the sim has it now, with no roll-in.
  const resync = raw > RESYNC_GAP;
  if (resync) frameStats.resyncs++;
  frameStats.frames++;
  blink += dt;
  if (state && toteProto) {
    const io = state.io, sim = state.sim, ok = io.ok;
    const speed = sim.ok && Number.isFinite(sim.speed) ? sim.speed : 0;
    // C2's belt speed from the simulator. An older target does not simulate
    // C2: then it runs while it is ready or still carrying a tote away, so a
    // delivered tote always clears C1's end.
    const c2live = sim.ok && Number.isFinite(sim.speed2);
    const c2speed = c2live ? sim.speed2 : (ok && bit(io.di, 6)) || leaving.length ? 0.5 : 0;
    beltTex.C1.offset.x -= speed * dt / 0.5;
    beltTex.C2.offset.x -= c2speed * dt / 0.5;
    for (const k of ["C1_PulleyTail", "C1_PulleyHead"]) parts[k].rotation.z -= speed * dt / PULLEY_R;
    for (const k of ["C2_PulleyTail", "C2_PulleyHead"]) parts[k].rotation.z -= c2speed * dt / PULLEY_R;
    if (ok && bit(io.di, 3)) parts.M1_Fan.rotation.x += dt * 40;
    if (sim.ok && sim.motor2 === true && sim.motor2_broken !== true) parts.M2_Fan.rotation.x -= dt * 40;   // M2 is M1 turned round

    // belt totes ride the belt between polls and close any gap to the sim's
    // x (last poll plus the belt's travel since) smoothly. A released tote
    // stays behind the stopper until the stopper is fully down.
    // Totes keep TOTE_GAP to the one ahead (the map runs front to back).
    const now = performance.now();
    if (simOff !== null) simOff -= CLOCK_DRIFT * dt;
    const simNow = simOff !== null ? now / 1000 + simOff : null;
    // the end stop holds a tote that has not started across while C2 is not
    // running or the area after it is busy (as in the simulator)
    const held = !(c2speed > 0.05 && ok && bit(io.di, 6));
    let beltAhead = Infinity;
    totes.forEach((t) => {
      const behind = t.x <= queueFront + 1e-4;
      // a tote that has started across to C2 is carried by the faster belt
      // (as in the simulator)
      const v = t.target > C1_END ? Math.max(speed, c2speed) : speed;
      const since = simNow !== null && t.simT !== null ? simNow - t.simT : (now - t.at) / 1000;
      const goal = t.target + v * Math.max(0, Math.min(since, 0.3));
      const err = goal - t.x;
      // far off (the page fell behind): no long chase; but a tote coming in
      // off the infeed rolls, unless it is further off than the infeed is long
      if (resync || (Math.abs(err) > 0.5 && !t.entering) || Math.abs(err) > ENTER_MAX) {
        t.x = goal;
        if (t.entering) { t.entering = false; setOpacity(t, 1); }
      }
      else if (t.entering) t.x += (v + Math.max(-BLEND_MAX, Math.min(BLEND_MAX, err / BLEND_T))) * dt;
      else {
        // no trim on a stopped belt: a tote never creeps over it
        const trim = Math.abs(v) < 0.01 ? 0 : TRIM_FRAC * Math.abs(v) + TRIM_MIN;
        t.x += (v + Math.max(-trim, Math.min(trim, err / TRIM_T))) * dt;
      }
      if (held && t.target <= C1_END) t.x = Math.min(t.x, C1_END);
      if (behind && gateLift > 0) t.x = Math.min(t.x, queueFront);
      t.x = Math.min(t.x, beltAhead - TOTE_GAP);
      beltAhead = t.x;
      t.obj.position.set(t.x, BELT_TOP, 0);
      if (t.entering) {
        setOpacity(t, (t.x - inStart) / TOTE_LEN);
        if (t.x > gate.x1 && Math.abs(goal - t.x) < 0.01) t.entering = false;   // caught up
      }
    });
    // leaving[0] is the furthest along; a tote never closes up on the one ahead.
    // Across the gap it is pushed by C1 or pulled by C2; on C2 it moves with
    // C2's belt, so it stops when C2 stops.
    const gapSpeed = c2live ? Math.max(speed, c2speed) : Math.max(speed, 0.3);
    let ahead = Infinity;
    for (const t of leaving) {
      t.x = Math.min(t.x + (t.x < C2_START ? gapSpeed : c2speed) * dt, ahead - TOTE_GAP);
      t.obj.position.set(t.x, BELT_TOP, 0);
      fadeOut(t, (t.x - FADE_FROM) / (FADE_TO - FADE_FROM));
      ahead = t.x;
    }
    // gone once faded out past the end; at most 3 (a slow or hidden page falls behind)
    while (leaving.length && (leaving[0].x > FADE_TO || leaving.length > 3)) dropTote(leaving.shift());
    if (resync) {
      while (leaving.length) dropTote(leaving.shift());   // stale: long gone
      placeQueue();
    }

    // waiting totes roll up to the stopper, or to the back of the tote ahead:
    // at most ROLL_SPEED, speeding up and slowing down at ROLL_ACC, so they
    // ease in and never jump; a new one fades in as it comes onto the rollers
    let limit = queueLimit();
    for (const q of queued) {
      const goal = Math.min(queueFront, limit), d = goal - q.x;
      if (d > 0) {
        q.v = Math.min(q.v + ROLL_ACC * dt, ROLL_SPEED, Math.sqrt(2 * ROLL_ACC * d));
        q.x = Math.min(goal, q.x + q.v * dt);
      } else {
        q.v = 0;                       // wait; never roll back
      }
      q.obj.position.set(q.x, BELT_TOP, 0);
      setOpacity(q, (q.x - inStart) / TOTE_LEN);
      limit = q.x - TOTE_GAP;
    }

    // Y3 stopper: down while the release is on and while any tote is over
    // the blade; it rises only once the tote has fully passed
    const release = ok && bit(io.dq, 3);
    // (a belt tote is a released one: the stopper waits for its back to clear)
    let busy = queued.some((q) => q.x + toteSpan.nose > gate.x0 + 1e-4);
    totes.forEach((t) => { busy = busy || t.x + toteSpan.back < gate.x1 + 0.002; });
    const want = release || busy ? 0 : GATE_LIFT, step = GATE_LIFT / GATE_TIME * dt;
    // after a gap in frames the totes jumped, so the stopper jumps too
    if (resync) gateLift = want;
    else gateLift = want > gateLift ? Math.min(want, gateLift + step) : Math.max(want, gateLift - step);
    parts.Y3_Gate.position.y = parts.Y3_Gate.userData.y0 + gateLift;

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
  keepTargetNearPlant();
  renderer.shadowMap.needsUpdate = true;
  composer.render(dt);

  // equipment labels
  if ($("show-labels").checked) {
    const w = view.clientWidth, h = view.clientHeight;
    // screen position of a plant point, or null when it is behind the camera
    const px = (p) => { v3.copy(p).project(camera); return v3.z < 1 ? [(v3.x + 1) / 2 * w, (1 - v3.y) / 2 * h] : null; };
    leaders.style.display = "";
    for (const l of labels) {
      const a = px(l.anchor), b = a && px(l.head);
      const show = a && b ? "" : "none";
      l.el.style.display = l.line.style.display = l.dot.style.display = show;
      if (show) continue;
      const c = [b[0] + l.dir * SHOULDER, b[1]];
      l.line.setAttribute("points", [a, b, c].map((p) => p[0].toFixed(1) + "," + p[1].toFixed(1)).join(" "));
      l.dot.setAttribute("cx", a[0].toFixed(1));
      l.dot.setAttribute("cy", a[1].toFixed(1));
      l.el.style.transform = `translate(${c[0].toFixed(0)}px, ${c[1].toFixed(0)}px) translate(${l.dir > 0 ? "2px" : "calc(-100% - 2px)"}, -50%)`;
    }
  } else {
    leaders.style.display = "none";
    for (const l of labels) l.el.style.display = "none";
  }
}

// on-screen arrows: a click moves one step, holding the button keeps moving
for (const [id, dx, dy] of [["pan-left", -1, 0], ["pan-right", 1, 0], ["pan-up", 0, 1], ["pan-down", 0, -1]]) {
  const b = $(id);
  let timer = 0;
  const stop = () => { clearInterval(timer); timer = 0; };
  b.addEventListener("pointerdown", (e) => {
    e.preventDefault();
    pan(dx, dy);
    stop();
    timer = setInterval(() => pan(dx * 0.4, dy * 0.4), 40);
  });
  for (const ev of ["pointerup", "pointerleave", "pointercancel"]) b.addEventListener(ev, stop);
}

$("reset-view").addEventListener("click", () => {
  camera.position.set(-1.0, 2.3, -4.2);
  controls.target.set(1.85, 0.55, 0);
});

// for debugging from the browser console: the page's own tote state
window.plant3d = {
  totes, queued, leaving, frameStats,
  get simOff() { return simOff; }, get gateLift() { return gateLift; },
  get gate() { return gate; }, get toteSpan() { return toteSpan; }, get queueFront() { return queueFront; },
};
poll();
frame();
