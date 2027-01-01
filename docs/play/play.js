// The page round HEAVY ROLLA: the FM-1's panel, the keyboard, the screen and the sound.
const $ = (s, el = document) => el.querySelector(s), $$ = (s, el = document) => [...el.querySelectorAll(s)];
const say = text => { $("#message").textContent = text; $("#message").hidden = !text; };
const OCT_DOWN = 0, OCT_UP = 1, FX = 2, EDIT = 6, GLO = 7, HOME = 8, SAVE = 9, PLAY = 12, REC = 13;
const WHITE = [0, 2, 4, 6, 7, 9, 11, 12, 14, 16, 18, 19, 21, 23, 24, 26], BLACK = [1, 3, 5, 8, 10, 13, 15, 17, 20, 22, 25];
const SELECT = 0, ALGORITHM = 1, PRESETS = 6, SPOTS = "heavyrolla-spots";

// ── The computer keyboard, by where the keys are ──
const KEYS = {
  ArrowLeft: ["button", OCT_DOWN], ArrowRight: ["button", OCT_UP], ArrowUp: ["button", GLO], ArrowDown: ["button", REC],
  Space: ["button", PLAY], Enter: ["button", PLAY], KeyQ: ["button", SAVE], KeyW: ["button", HOME], KeyE: ["button", EDIT], KeyR: ["button", FX],
};
["KeyA", "KeyS", "KeyD", "KeyF", "KeyG", "KeyH", "KeyJ", "KeyK", "KeyZ", "KeyX", "KeyC", "KeyV", "KeyB", "KeyN", "KeyM", "Comma"].forEach((c, i) => KEYS[c] = ["key", WHITE[i]]);
["Digit1", "Digit2", "Digit3", "Digit4", "Digit5", "Digit6", "Digit7", "Digit8", "Digit9", "Digit0", "Minus"].forEach((c, i) => KEYS[c] = ["key", BLACK[i]]);
const TURNS = { KeyT: [PRESETS, -1], KeyY: [PRESETS, 1], KeyU: [SELECT, 1] };

// ── What is held: by finger, mouse or key ──
const held = new Map();                                   // who → ["button" or "key", number]
let core = null, node = null, context = null, gain = null, starting = null, files = null, spots = null;
let waiting = [];                                         // what was pressed while the sound was starting
function send(m) { if (node) node.port.postMessage(m); else if (starting) waiting.push(m); }
function holdChanged() {
  let buttons = 0, keys = 0;
  for (const [kind, n] of held.values()) if (kind === "button") buttons |= 1 << n; else keys |= 1 << n;
  send({ hold: [buttons, keys] });
  for (const el of controls) el.classList.toggle("down", !!((el.dataset.button ? buttons >> el.dataset.button : keys >> el.dataset.key) & 1));
}
function press(who, what) { begin(); held.set(who, what); holdChanged(); }
function release(who) { if (held.delete(who)) holdChanged(); }
function turn(knob, detents) { begin(); if (detents) send({ turn: [knob, detents] }); }

// ── Sound: browsers only allow it after the first click or key, so until then the logo runs silently here ──
async function begin() {
  if (starting || !files) { context?.state === "suspended" && context.resume(); return; }
  starting = true;
  try {
    const Context = window.AudioContext || window.webkitAudioContext;
    context = new Context({ sampleRate: 44100, latencyHint: "interactive" });
    if (navigator.audioSession) navigator.audioSession.type = "playback";      // iPhone: also with the ring switch on silent
    context.resume();
    await context.audioWorklet.addModule("core.js");
    await context.audioWorklet.addModule("worklet.js");
    const n = new AudioWorkletNode(context, "heavy-rolla", { numberOfInputs: 0, outputChannelCount: [2],
      processorOptions: { wasm: files.wasm, pack: files.pack, spots, seed: Math.random() * 2 ** 32 } });
    n.onprocessorerror = () => say("The sound stopped. Reload the page to carry on.");
    n.port.onmessage = ({ data }) => { draw(data.screen); show(data.state); if (data.spots) keep(data.spots); };
    gain = context.createGain(); volume(level);
    n.connect(gain).connect(context.destination);
    core = null; node = n;
    for (const m of waiting) send(m);                     // even a tap that is over by now
    waiting = [];
  } catch (e) { console.error(e); starting = null; waiting = []; say("This browser can't play the sound. Try the latest Chrome, Edge, Safari or Firefox."); }
}
function keep(bytes) { spots = bytes; try { localStorage.setItem(SPOTS, btoa(String.fromCharCode(...bytes))); } catch { /* private window */ } }
let level = 0.8;
function volume(v) {
  level = Math.min(1, Math.max(0, v));
  if (gain) gain.gain.setTargetAtTime(level * level * 1.5, context.currentTime, 0.01);
  point($("[data-volume]"), -140 + 280 * level, Math.round(level * 100), `${Math.round(level * 100)}%`);
}

// ── The screen ──
const canvas = $("#screen"), paint = canvas.getContext("2d"), image = paint.createImageData(240, 240), pixels = new Uint32Array(image.data.buffer);
const rgb = new Uint32Array(65536);
for (let v = 0; v < 65536; v++) { const r = v >> 11, g = v >> 5 & 63, b = v & 31; rgb[v] = 0xff000000 | (b << 3 | b >> 2) << 16 | (g << 2 | g >> 4) << 8 | (r << 3 | r >> 2); }
function draw(screen) { for (let i = 0; i < 57600; i++) pixels[i] = rgb[screen[i]]; paint.putImageData(image, 0, 0); }

// ── The panel ──
const controls = $$("[data-button]:not(:disabled),[data-key]");
function point(el, angle, now, text) { el.style.setProperty("--turn", `${angle}deg`); el.setAttribute("aria-valuenow", now); el.setAttribute("aria-valuetext", text); }
const sides = [["low pass", "high pass"], ["mangle", "snare roll"], ["stretch", "flanger"], ["slow siren", "fast siren"]];
let playing = false, started = false;
function show(s) {
  $$("[data-fx]").forEach((el, k) => {
    point(el, s[k] * 1.4, s[k], s[k] ? `${sides[k][+(s[k] > 0)]} ${Math.abs(s[k])}%` : "off");
  });
  point($(`[data-turn="${PRESETS}"]`), (s[4] - 150) * 1.5, s[4], `${s[4]} beats a minute`);
  point($(`[data-turn="${ALGORITHM}"]`), -140 + 2.8 * s[5], s[5], `${s[5]}%`);
  point($(`[data-turn="${SELECT}"]`), s[6] * 45, s[6], `colour ${s[6] + 1}`);
  const lights = BigInt(s[8] >>> 0) | BigInt(s[9] >>> 0) << 32n;
  for (const el of controls) el.classList.toggle("lit", !!(lights >> BigInt(el.dataset.button ?? 14 + +el.dataset.key) & 1n));
  playing = !!s[7]; started = !!s[11];
}
for (const el of controls) {
  const what = el.dataset.button ? ["button", +el.dataset.button] : ["key", +el.dataset.key];
  el.addEventListener("pointerdown", e => { if (e.button) return; e.preventDefault(); el.setPointerCapture(e.pointerId); press(e.pointerId, what); });
  for (const end of ["pointerup", "pointercancel", "lostpointercapture"]) el.addEventListener(end, e => release(e.pointerId));
  // A screen reader, or Enter on the focused button: a tap.
  el.addEventListener("click", e => { if (e.detail === 0) { press("click", what); setTimeout(release, 120, "click"); } });
}
for (const el of $$(".knob")) {
  const by = n => "volume" in el.dataset ? (begin(), volume(level + n * 0.04)) : turn(+(el.dataset.turn ?? 2 + +el.dataset.fx), n);
  let at = 0, left = 0;
  el.addEventListener("pointerdown", e => { if (e.button) return; e.preventDefault(); el.setPointerCapture(e.pointerId); at = e.clientX - e.clientY; left = 0; el.classList.add("down"); });
  el.addEventListener("pointermove", e => {
    if (!el.hasPointerCapture(e.pointerId)) return;
    left += e.clientX - e.clientY - at; at = e.clientX - e.clientY;      // right or up turns it up
    const n = Math.trunc(left / 5); left -= n * 5; if (n) by(n);
  });
  el.addEventListener("lostpointercapture", () => el.classList.remove("down"));
  let wheel = 0;
  el.addEventListener("wheel", e => { e.preventDefault(); wheel -= e.deltaMode ? e.deltaY * 20 : e.deltaY; const n = Math.trunc(wheel / 20); wheel -= n * 20; if (n) by(n); }, { passive: false });
  el.addEventListener("keydown", e => { const n = { ArrowUp: 1, ArrowRight: 1, ArrowDown: -1, ArrowLeft: -1 }[e.key]; if (n) { e.preventDefault(); e.stopPropagation(); by(n); } });
}
canvas.addEventListener("pointerdown", e => { e.preventDefault(); if (!started) press("screen", ["button", PLAY]); });
addEventListener("pointerup", () => release("screen")); addEventListener("pointercancel", () => release("screen"));
addEventListener("keydown", e => {
  if (e.ctrlKey || e.metaKey || e.altKey || e.target.closest?.("a")) return;
  const t = TURNS[e.code], k = KEYS[e.code];
  if (t) { e.preventDefault(); turn(...t); }
  if (!k) return;
  e.preventDefault();
  if (!e.repeat) press(e.code, k);
});
addEventListener("keyup", e => release(e.code));
const letGo = () => { held.clear(); holdChanged(); };
addEventListener("blur", letGo);
document.addEventListener("visibilitychange", () => { if (document.hidden) letGo(); else if (context) context.resume(); });
document.addEventListener("contextmenu", e => { if (e.target.closest(".body")) e.preventDefault(); });

// ── Load, and run the logo ──
async function load() {
  try {
    try { const s = localStorage.getItem(SPOTS); if (s) spots = Uint8Array.from(atob(s), c => c.charCodeAt(0)); } catch { /* private window */ }
    const get = async u => { const r = await fetch(u); if (!r.ok) throw new Error(`${u}: ${r.status}`); return r.arrayBuffer(); };
    const [wasm, pack] = await Promise.all([get("heavyrolla.wasm"), get("../heavyrolla.pack")]);
    core = new HeavyRolla(await WebAssembly.compile(wasm), pack, spots, 1);
    files = { wasm, pack };
    say(""); document.body.classList.add("ready");
    let then = performance.now(), owed = 0;
    requestAnimationFrame(function logo(now) {
      if (!core) return;                                  // the real one has taken over
      owed = Math.min(owed + (now - then) * 44.1, 8820); then = now;
      let fresh = false;
      for (; owed >= 128; owed -= 128) fresh = core.run() || fresh;
      if (fresh) { draw(core.screen()); show(core.state()); }
      requestAnimationFrame(logo);
    });
  } catch (e) { console.error(e); say("HEAVY ROLLA didn't load. Check your connection, then reload the page."); }
}
volume(level);
load();
