// SPDX-License-Identifier: GPL-3.0-only WITH GPL-3.0-linking-exception
const assert = require('node:assert/strict');
const fs = require('node:fs');
const { performance } = require('node:perf_hooks');

const wasm = new WebAssembly.Instance(new WebAssembly.Module(fs.readFileSync('sim\\tape.wasm'))).exports;
wasm.sim_init();
wasm.sim_skip_splash();
const io = new Uint32Array(wasm.memory.buffer, wasm.sim_slot_io_ptr(), 2 + 16 + 9 * 256);
const mixes = Array(8).fill(200);
function importSlot(slot, format, words) {
    io.fill(0);
    io.set(words);
    assert.equal(wasm.sim_slot_import(slot, format), 0);
}
function exportSlot(slot) {
    const ptr = wasm.sim_slot_export(slot);
    const words = new Uint32Array(wasm.memory.buffer, ptr, 2 + 16 + 9);
    return Array.from(words.slice(0, 18 + 9 * words[1]));
}
// Formats 1-4 have eight pad mixes and call the synth pad 8; format 5 has 16 mixes and synth pad 16.
const synthPad = (w) => w.map((x, i) => (i === 1 ? ((x & ~255) | 16) >>> 0 : x));
importSlot(0, 0, [5, 1, 100, 100 << 8]);
assert.equal(exportSlot(0)[18], 100);
importSlot(1, 1, [5, 1, ...mixes, 101, 100 << 8]);
assert.equal(exportSlot(1)[18], 101);
const legacy = [102, 8 | (100 << 8) | (12 << 16) | (3 << 24), 87 | (78 << 8), 5000];
importSlot(2, 2, [5, 1, ...mixes, ...legacy]);
assert.deepEqual(exportSlot(2).slice(18), [...synthPad(legacy), 0, 0, 0, 0, 0]);
const rich = [103, 8 | (100 << 8) | (7 << 16) | (2 << 24), 77 | (41 << 8), 7000,
    1 | (71 << 8) | (51 << 16) | (26 << 24),
    52 | (123 << 8) | (56 << 16) | (58 << 24), 89].map(x => x >>> 0);
importSlot(3, 3, [5, 1, ...mixes, ...rich]);
assert.deepEqual(exportSlot(3).slice(18), [...synthPad(rich), 0, 0]);
io.set([5, 1, ...mixes, ...rich]); io[14] = 2;
assert.equal(wasm.sim_slot_import(4, 3), -1);
const motion = [...rich];
motion[4] = (motion[4] & ~255) | 2;
motion.push((0x81 | (255 << 8) | (127 << 16) | (63 << 24)) >>> 0, 128);
importSlot(4, 4, [5, 1, ...mixes, ...motion]);
assert.deepEqual(exportSlot(4).slice(18), synthPad(motion));
io.set([5, 1, ...mixes, ...motion]); io[17] = (io[17] & ~255) | 128;
assert.equal(wasm.sim_slot_import(5, 4), -1);
io.set([5, 1, ...mixes, ...motion]); io[18] = 256;
assert.equal(wasm.sim_slot_import(5, 4), -1);
io.set([5, 1, ...mixes, ...rich]); io[16] = 0x100;
assert.equal(wasm.sim_slot_import(4, 3), -1);

importSlot(6, 5, [5, 1, ...Array(16).fill(200), 104, 12 | (100 << 8), 0, 0, 3000, 0, 0, 0, 0, 0]);
assert.equal(exportSlot(6)[18 + 1] & 255, 12);
io.fill(0); io.set([5, 1, ...Array(16).fill(200), 104, 17 | (100 << 8)]);
assert.equal(wasm.sim_slot_import(6, 5), -1);
io.fill(0); io.set([5, 1, ...mixes, 105, 12 | (100 << 8)]);
assert.equal(wasm.sim_slot_import(6, 1), -1);

wasm.sim_input(0, 1 << 10, 0);
wasm.sim_update(0);
wasm.sim_input((1 << 27) - 1, 0, 0);
wasm.sim_update(1);
const start = performance.now();
wasm.sim_render(128);
const first = performance.now() - start;
const steadyStart = performance.now();
for (let i = 0; i < 200; ++i) wasm.sim_render(128);
const steady = (performance.now() - steadyStart) / 200;
const audio = new Float32Array(wasm.memory.buffer, wasm.sim_audio_ptr(), 256);
assert(audio.every(x => Number.isFinite(x) && x >= -1 && x <= 1));
assert(audio.some(x => Math.abs(x) > 0.01));
console.log(`Slot formats 1–5 passed; 27 voices: first block ${first.toFixed(2)} ms, steady ${steady.toFixed(2)} ms/block`);
