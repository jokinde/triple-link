// Block 3 verification harness for TRIPLE LINK (not part of the firmware).
// Loads the .wasm like tools/wasmtest.mjs does, but also reads the SDK 31
// ask counters (@72 tempo n, @80 play n) and the SDK 20 pad LED table,
// which wasmtest does not report. Scenarios:
//  A pads 8x8: pad toggle on track B step 5 -> note-on on CH7 at that step;
//    playhead LED moves; control-row mute LED reflects state.
//  B Link leader: no asks before a user action; PLAY button asks play,
//    tempo encoder asks tempo; with LINK LEAD off, STOP asks nothing.
//  C base 16 pads regression: pad 5 toggles selected track A step 5.
//  D strum: IN 1 bursts produce arp note-ons on the selected channel only
//    while STRUM is on; silence produces none.
//  E stage tap toggles a step (track C step 10 -> CH11 note-on).
import fs from 'fs';
const wasmFile = process.argv[2];
const sr = 48000, block = 128;
let inst;
const files = new Map();
let device = null;
inst = new WebAssembly.Instance(new WebAssembly.Module(fs.readFileSync(wasmFile)), { env: {
  vibe_host_log: () => {},
  vibe_host_request: () => {},
  vibe_host_store: (op, np, nl, dp, len) => {
    const name = Buffer.from(inst.exports.memory.buffer, np, nl).toString(), f = files.get(name);
    if (op === 0) { if (!f) return -1; const n = Math.min(len, f.length); new Uint8Array(inst.exports.memory.buffer, dp, n).set(f.subarray(0, n)); return n; }
    if (op === 1) { files.set(name, Buffer.from(new Uint8Array(inst.exports.memory.buffer, dp, len))); return 0; }
    if (op === 2) return f ? f.length : -1;
    if (op === 14) {
      const d = device; if (!d || len < 52) return -1;
      const b = new Uint8Array(inst.exports.memory.buffer, dp, 52); b.fill(0);
      b.set([d.keys ?? 25, d.pads ?? 16, 0, 0, 0, 0, d.pad_cols ?? 0, d.pad_rows ?? 0]);
      b[16] = 480 & 255; b[17] = 480 >> 8; b[18] = 320 & 255; b[19] = 320 >> 8;
      return 1;
    }
    return -1;
  } } });
const e = inst.exports;
const mem = () => new DataView(e.memory.buffer);
function midiDrain(out, b) {
  const base = e.vibe_wasm_midi_out(), dv = mem(), w = dv.getUint32(base, true);
  let r = dv.getUint32(base + 4, true);
  for (; r !== w; r = (r + 1) >>> 0) {
    const q = base + 16 + (r % 256) * 6, frame = dv.getUint16(q, true), st = dv.getUint8(q + 2), len = dv.getUint8(q + 5);
    out.push({ t: +((b * block + frame) / sr).toFixed(5), bytes: [st, dv.getUint8(q + 3), dv.getUint8(q + 4)].slice(0, len) });
  }
  dv.setUint32(base + 4, w, true);
}
function askCounts() {
  const p = e.vibe_wasm_transport(), dv = mem();
  return { tempo: dv.getUint32(p + 72, true), play: dv.getUint32(p + 80, true), playVal: dv.getInt32(p + 76, true) };
}
function padLed(pad) {
  const p = e.vibe_wasm_pad_leds(), dv = mem();
  const n = dv.getUint32(p, true);
  const rgb = dv.getUint32(p + 4 + pad * 4, true);
  const lvl = dv.getFloat32(p + 4 + 128 * 4 + pad * 4, true);
  return { n, rgb, lvl };
}
let B = 0;                       // global block counter
const midi = [];
let dawOn = false, dawBeat0 = 0;
function run(seconds, inputFn) {
  const total = Math.ceil(seconds * sr / block);
  for (let i = 0; i < total; i++, B++) {
    const t = B * block / sr;
    if (dawOn) {                 // host transport (Link/DAW): playing at 120 bpm from beat 0
      const p = e.vibe_wasm_transport(), dv = mem();
      dv.setInt32(p, 1, true); dv.setInt32(p + 4, 1, true); dv.setFloat32(p + 8, 120, true);
      dv.setInt32(p + 12, 4, true); dv.setInt32(p + 16, 4, true);
      const beat = (t - dawBeat0) * 2;
      dv.setFloat64(p + 24, beat, true); dv.setFloat64(p + 32, Math.floor(beat / 4) * 4, true);
      dv.setInt32(p + 40, 0, true);
    } else {                     // no host: has=0 so the firmware's own clock leads
      const p = e.vibe_wasm_transport(), dv = mem();
      dv.setInt32(p, 0, true); dv.setInt32(p + 4, 0, true);
    }
    if (inputFn) {
      const io = new Float32Array(e.memory.buffer, e.vibe_wasm_io(), 256 * 4);
      for (let f = 0; f < block; f++) io[f] = inputFn(t + f / sr);
    }
    e.vibe_wasm_audio(block, inputFn ? 1 : 0);
    midiDrain(midi, B);
    if (B % 12 === 0) e.vibe_wasm_draw();
  }
}
const ev = (type, id, down, value = 0) => e.vibe_wasm_event(type, id, down, value, 0);
const paramSet = (i, v) => e.vibe_wasm_param_set(i, v);
const noteOns = (ch, from = 0) => midi.filter(m => m.t >= from && (m.bytes[0] & 0xF0) === 0x90 && m.bytes[2] > 0 && (m.bytes[0] & 15) + 1 === ch);
const results = [];
const check = (name, ok, detail) => results.push({ name, ok, detail });

// ---- A: pads 8x8 ----
device = { pads: 64, pad_cols: 8, pad_rows: 8 };
e.vibe_wasm_init(sr);
run(0.2);
ev(1, 21, 1, 0.9); ev(1, 21, 0, 0);        // pad 21 = track B (row 2), step 5 -> toggle ON (default B step5 off)
run(0.1);
const ledB5 = padLed(21);
check('A1 pad B5 LED on after toggle', ledB5.lvl > 0.5, JSON.stringify(ledB5));
ev(3, 23, 1);                               // PLAY button
const headPads = new Set();
for (let i = 0; i < 16; i++) { run(0.125); for (let p = 0; p < 16; p++) if (padLed(p).rgb === 0xFFFFFF) headPads.add(p); }
const bOn = noteOns(7, 0.3);
check('A2 CH7 note-ons while playing', bOn.length >= 8, 'count=' + bOn.length);
// step timing: 120bpm -> step = 0.125 s; play started ~0.3 s; step5 of bar1 ~0.3+5*0.125=0.925 (allow host-less own clock drift)
const nearStep5 = bOn.filter(m => Math.abs(m.t - 0.925) < 0.06 || Math.abs(m.t - (0.925 + 2)) < 0.06);
check('A3 toggled B step 5 sounds (CH7)', nearStep5.length >= 1, JSON.stringify(bOn.map(m => m.t).slice(0, 20)));
check('A4 playhead LED moves across pads', headPads.size >= 8, 'white pads seen: ' + [...headPads].join(','));
ev(1, 52, 1, 0.9); ev(1, 52, 0, 0);        // row 6 col 4 = mute A
run(0.1);
check('A5 mute-A pad LED dims', padLed(52).lvl < 0.3, JSON.stringify(padLed(52)));
ev(3, 22, 1);                               // STOP

// ---- B: Link leader (fresh instance state continues; host transport on) ----
dawOn = true; dawBeat0 = B * block / sr;
const before = askCounts();
run(1.0);
const afterIdle = askCounts();
check('B1 no asks without user action', afterIdle.play === before.play && afterIdle.tempo === before.tempo, JSON.stringify({ before, afterIdle }));
ev(3, 23, 1);                               // PLAY press
run(0.05);
const afterPlay = askCounts();
check('B2 PLAY asks play=1', afterPlay.play === afterIdle.play + 1 && afterPlay.playVal === 1, JSON.stringify(afterPlay));
ev(4, 0, 0, 3);                             // tempo encoder +3
run(0.05);
const afterTempo = askCounts();
check('B3 tempo encoder asks tempo', afterTempo.tempo === afterPlay.tempo + 1, JSON.stringify(afterTempo));
paramSet(26, 0);
run(0.05);
ev(3, 22, 1);                               // STOP press
run(0.05);
const afterStop = askCounts();
check('B4 lead off: STOP asks nothing', afterStop.play === afterTempo.play, JSON.stringify(afterStop));
paramSet(26, 1);
dawOn = false;

// ---- E: stage tap (track C step 2, off by default -> tap turns it on) ----
const tE = B * block / sr;
ev(3, 23, 1);                               // PLAY (own clock)
run(0.1);
ev(19, 0, 1, (116 + 2 * 128 + 40) * 4096 + (150 + 2 * 50 + 23));   // stage DOWN on C lane step 2
run(2.1);
const cOn = noteOns(11, tE);
const nearC2 = cOn.filter(m => Math.abs(m.t - (tE + 2 * 0.125)) < 0.07 || Math.abs(m.t - (tE + 2 * 0.125 + 2)) < 0.07);
check('E1 stage tap turns C step 2 on (CH11)', nearC2.length >= 1, 'count=' + cOn.length + ' ' + JSON.stringify(cOn.map(m => m.t)));
ev(3, 22, 1);

// ---- D: strum ----
paramSet(27, 1);
run(0.05);
const tD = B * block / sr;
const burst = (t) => { const ph = (t - tD) % 0.5; return ph < 0.08 ? Math.sin(2 * Math.PI * 110 * t) * 0.8 * (1 - ph / 0.08) : 0; };
run(2.0, burst);
const strumOn = midi.filter(m => m.t >= tD && (m.bytes[0] & 0xF0) === 0x90 && m.bytes[2] > 0);
check('D1 strum bursts -> note-ons', strumOn.length >= 3, 'count=' + strumOn.length + ' ' + JSON.stringify(strumOn.slice(0, 6)));
const tD2 = B * block / sr;
run(1.0, () => 0);
const silentOn = midi.filter(m => m.t >= tD2 && (m.bytes[0] & 0xF0) === 0x90 && m.bytes[2] > 0);
check('D2 silence -> no strum notes', silentOn.length === 0, 'count=' + silentOn.length);
paramSet(27, 0);
const tD3 = B * block / sr;
run(1.0, (t) => burst(t + (tD - tD3)));
const offOn = midi.filter(m => m.t >= tD3 && (m.bytes[0] & 0xF0) === 0x90 && m.bytes[2] > 0);
check('D3 strum off -> bursts ignored', offOn.length === 0, 'count=' + offOn.length);

// ---- C: base 16 pads (re-init with base device) ----
device = null;
files.clear();
e.vibe_wasm_init(sr);
run(0.2);
ev(1, 5, 1, 0.9); ev(1, 5, 0, 0);          // base pad 5 toggles selected track A step 5 (off by default)
run(0.1);
const tC = B * block / sr;
ev(3, 23, 1);
run(2.1);
const aOn = noteOns(5, tC);
const nearA5 = aOn.filter(m => Math.abs(m.t - (tC + 5 * 0.125)) < 0.06 || Math.abs(m.t - (tC + 5 * 0.125 + 2)) < 0.06);
check('C1 base pad 5 toggles A step 5 (CH5)', nearA5.length >= 1, JSON.stringify(aOn.map(m => m.t).slice(0, 16)));
check('C2 base LED pad 5 on', padLed(5).lvl > 0.5, JSON.stringify(padLed(5)));

let fail = 0;
for (const r of results) { console.log((r.ok ? 'PASS' : 'FAIL') + ' ' + r.name + ' :: ' + r.detail); if (!r.ok) fail++; }
console.log(fail === 0 ? 'BLOCK3 ALL PASS' : 'BLOCK3 FAILURES: ' + fail);
process.exit(fail === 0 ? 0 : 1);
