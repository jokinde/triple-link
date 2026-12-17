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
let B = 0; let peak = 0;                       // global block counter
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
    { const io = new Float32Array(e.memory.buffer, e.vibe_wasm_io(), 256 * 3);
      for (let f = 0; f < block; f++) { peak = Math.max(peak, Math.abs(io[256 + f]), Math.abs(io[512 + f])); } }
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
// ---- PREVIEW toggle (0.3.1) ----
device = { pads: 16, pad_cols: 0, pad_rows: 0 };
e.vibe_wasm_init(sr);
run(0.2);
ev(3, 23, 1); ev(3, 23, 0);                 // PLAY (own clock)
peak = 0; const m0 = midi.length;
run(3);
const onPeak = peak, onNotes = midi.slice(m0).filter(m => (m.bytes[0] & 0xF0) === 0x90 && m.bytes[2] > 0).length;
check('P1 preview on: audio sounds + MIDI flows', onPeak > 0.1 && onNotes > 10, { onPeak, onNotes });
paramSet(28, 0);                            // preview OFF
run(1);                                     // let voices decay
peak = 0; const m1 = midi.length;
run(3);
const offPeak = peak, offNotes = midi.slice(m1).filter(m => (m.bytes[0] & 0xF0) === 0x90 && m.bytes[2] > 0).length;
check('P2 preview off: audio silent, MIDI unchanged', offPeak < 0.001 && offNotes === onNotes, { offPeak, offNotes, onNotes });
ev(19, 0, 1, 510 * 4096 + 836);              // stage PREVIEW button tap (x=836,y=76)
run(0.2); peak = 0;
run(2);
check('P3 stage button toggles preview back on', peak > 0.1, { peak });
paramSet(28, 0);
ev(3, 5, 1); ev(3, 5, 0);                   // F6 SAVE
run(0.2);
const saved = [...files.values()][0];
check('P4 store v3: 80 bytes, preview byte = 0', !!saved && saved.length === 80 && saved[4] === 3 && saved[79] === 0, saved ? { len: saved.length, v: saved[4], pv: saved[79] } : null);
let fails = 0;
for (const r of results) { console.log((r.ok ? 'PASS ' : 'FAIL ') + r.name + ' :: ' + JSON.stringify(r.detail)); if (!r.ok) fails++; }
console.log(fails ? 'PREVIEW FAILURES: ' + fails : 'PREVIEW ALL PASS');
process.exit(fails ? 1 : 0);
