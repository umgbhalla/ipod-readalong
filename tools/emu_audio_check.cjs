#!/usr/bin/env node
'use strict';
// emu_audio_check.cjs: QMP driver for tools/emu_audio_check.py (S6).
// Opens ReadAlong in a running NanoEmu (same taps as emulator-bootstrap/run_demo.sh),
// lets .autoopen start playback, samples {guest us, PCM bytes} once a second,
// polls the resident trace ring out of guest RAM and writes:
//   OUT/events.jsonl   samples and driver events
//   OUT/trace.txt      merged ring entries in the device 'start trace' format
//   OUT/trace-ring.bin last raw ring image (16 + 256 x 16 bytes)
//   OUT/end.png        final screenshot
// Emulator only. Never talks to a physical iPod.
//
//   node tools/emu_audio_check.cjs --kit KIT --run RUN --out OUT --pcm PCM [--play-s 20] [--pause-test]
const fs = require('node:fs');
const path = require('node:path');

const BOOT_REPORT = 0x086c9b84;
const BOOT_MAGIC = 0x32505452;       // 'RTP2'
const TRACE_MAGIC = 0x48425452;      // 'RTBH'
const RING_BYTES = 16 + 16 * 256;
const SCAN_LO = 0x08d00000, SCAN_HI = 0x0a000000;
const PLAY_BTN = [60, 410];          // ra_ui.c chrome_play_btn (0,388,132x44)

function parseArgs(argv) {
  const a = { playS: 20, pauseTest: false, ringEvery: 5 };
  for (let i = 0; i < argv.length; i++) {
    const k = argv[i];
    const v = () => argv[++i];
    if (k === '--kit') a.kit = v();
    else if (k === '--run') a.run = v();
    else if (k === '--out') a.out = v();
    else if (k === '--pcm') a.pcm = v();
    else if (k === '--play-s') a.playS = Number(v());
    else if (k === '--ring-every') a.ringEvery = Number(v());
    else if (k === '--pause-test') a.pauseTest = true;
    else if (k === '--scroll-test') a.scrollTest = true;
    else if (k === '--help' || k === '-h') a.help = true;
    else throw Error('unknown argument ' + k);
  }
  return a;
}

function words(text) {
  // HMP 'xp /Nwx' lines look like "0000000008d00000: 0x48425452 0x00000010 ..."
  const out = [];
  for (const line of String(text).split('\n')) {
    const c = line.indexOf(':');
    if (c < 0) continue;
    for (const m of line.slice(c + 1).matchAll(/0x([0-9a-fA-F]{8})/g)) out.push(parseInt(m[1], 16) >>> 0);
  }
  return out;
}

function wordsToBuf(ws) {
  const b = Buffer.alloc(ws.length * 4);
  ws.forEach((w, i) => b.writeUInt32LE(w >>> 0, i * 4));
  return b;
}

function decodeRing(buf) {
  const magic = buf.readUInt32LE(0), idx = buf.readUInt32LE(4), count = buf.readUInt32LE(8);
  if (magic !== TRACE_MAGIC) return null;
  const cap = (buf.length - 16) / 16;
  const slot = s => {
    const o = 16 + s * 16;
    const tag = buf.subarray(o, o + 8).toString('latin1').replace(/[ \0]+$/, '');
    return [tag, buf.readUInt32LE(o + 8), buf.readUInt32LE(o + 12)];
  };
  return { idx, count, cap, slot };
}

const hex8 = v => '0x' + (v >>> 0).toString(16).padStart(8, '0');

async function main() {
  const a = parseArgs(process.argv.slice(2));
  if (a.help || !a.kit || !a.run || !a.out) {
    console.log('usage: node emu_audio_check.cjs --kit KIT --run RUN --out OUT --pcm PCM [--play-s 20] [--pause-test] [--scroll-test]');
    process.exit(a.help ? 0 : 2);
  }
  const { connect, sleep } = require(path.join(path.resolve(a.kit), 'nano.cjs'));
  fs.mkdirSync(a.out, { recursive: true });
  const evPath = path.join(a.out, 'events.jsonl');
  fs.writeFileSync(evPath, '');
  const q = await connect(a.run);
  const t0 = Date.now();
  const pcmBytes = () => { try { return fs.statSync(a.pcm).size; } catch { return 0; } };
  async function event(kind, extra = {}) {
    let guest_us = null;
    try { guest_us = await q.guestUsec(); } catch {}
    const e = { t_ms: Date.now() - t0, kind, guest_us, pcm_bytes: pcmBytes(), ...extra };
    fs.appendFileSync(evPath, JSON.stringify(e) + '\n');
    return e;
  }

  // ---- trace ring -------------------------------------------------------
  let ringAddr = null, lastCount = 0, lost = 0, polls = 0;
  const merged = [];
  let lastHeader = null;
  async function locateRing() {
    try {
      const rep = words(await q.xp(hex8(BOOT_REPORT), 128));
      if (rep.length >= 85 && rep[0x2c / 4] === BOOT_MAGIC) {
        const p = rep[0x150 / 4];
        if (p >= SCAN_LO && p < SCAN_HI - RING_BYTES) return { addr: p, how: 'boot-report' };
      }
    } catch {}
    // Fallback: dump DRAM and scan for the ring magic.
    const dump = path.join(a.out, 'dram-scan.bin');
    try {
      await q.qmp('pmemsave', { val: SCAN_LO, size: SCAN_HI - SCAN_LO, filename: path.resolve(dump) });
      const d = fs.readFileSync(dump);
      const needle = Buffer.alloc(4); needle.writeUInt32LE(TRACE_MAGIC);
      for (let o = d.indexOf(needle); o >= 0; o = d.indexOf(needle, o + 4)) {
        if (o % 4) continue;
        const idx = d.readUInt32LE(o + 4), count = d.readUInt32LE(o + 8);
        if (idx < 256 && count >= idx && count < 0x10000000 && (count < 256 ? idx === count : true)) {
          fs.unlinkSync(dump);
          return { addr: SCAN_LO + o, how: 'dram-scan' };
        }
      }
      fs.unlinkSync(dump);
    } catch {}
    return null;
  }
  async function pollRing(label) {
    if (ringAddr === null) {
      const loc = await locateRing();
      if (!loc) { await event('ring_missing', { label }); return; }
      ringAddr = loc.addr;
      await event('ring_found', { addr: hex8(ringAddr), how: loc.how });
    }
    let buf;
    try { buf = wordsToBuf(words(await q.xp(hex8(ringAddr), RING_BYTES / 4))); } catch (e) {
      await event('ring_read_error', { error: String(e.message || e) }); return;
    }
    if (buf.length < RING_BYTES) { await event('ring_short', { bytes: buf.length }); return; }
    const r = decodeRing(buf);
    if (!r) { await event('ring_bad_magic', { magic: hex8(buf.readUInt32LE(0)) }); return; }
    polls++;
    fs.writeFileSync(path.join(a.out, 'trace-ring.bin'), buf);
    let fresh = r.count - lastCount;
    if (fresh < 0) { fresh = Math.min(r.count, r.cap); lastCount = 0; }   // ring reset (reboot)
    if (fresh > r.cap) { lost += fresh - r.cap; fresh = r.cap; }
    for (let k = fresh; k >= 1; k--) merged.push(r.slot(((r.idx - k) % r.cap + r.cap) % r.cap));
    lastCount = r.count;
    lastHeader = r;
    writeTrace();
  }
  function writeTrace() {
    const head = lastHeader
      ? 'HBTR idx=' + lastHeader.idx + ' count=' + lastHeader.count + ' merged=' + merged.length + ' lost=' + lost +
        '  (' + polls + ' ring polls, oldest first)'
      : 'HBTR idx=0 count=0  (no ring read)';
    const lines = merged.map(([t, v1, v2]) => t.padEnd(8) + ' ' + hex8(v1) + ' ' + hex8(v2));
    fs.writeFileSync(path.join(a.out, 'trace.txt'), [head, ...lines].join('\n') + '\n');
  }

  // ---- drive ------------------------------------------------------------
  await event('start');
  await sleep(800);
  await q.tap(139, 110, 180); await sleep(700);           // language
  await q.tap(180, 50, 180); await sleep(6500);           // Done -> Home
  for (let i = 1; i <= 6; i++) { await q.swipe(210, 216, 25, 216, 350); await sleep(850); }
  await q.tap(180, 215, 180);                              // ReadAlong icon (page 7)
  await event('nav_done');
  await pollRing('after_nav');

  // .autoopen opens book 0 and starts playback; wait for I2S bytes to flow.
  const audioWaitMs = 20000;
  let started = null;
  const base = pcmBytes();
  for (let w = 0; w < audioWaitMs; w += 500) {
    await sleep(500);
    if (pcmBytes() > Math.max(base, 44) + 8192) { started = await event('audio_flowing'); break; }
  }
  if (!started) await event('audio_not_flowing', { waited_ms: audioWaitMs });

  await event('play_begin');
  const playMs = a.playS * 1000;
  const tPlay = Date.now();
  let nextRing = Date.now() + a.ringEvery * 1000;
  // F12 --scroll-test: real touch drags on the reader while narration plays
  // (slow drags, flings, a catch, overscroll at the top, the strip tap that
  // glides back). The trace ring carries RASCROLL/RASCRLD for the report.
  const scrollPlan = a.scrollTest ? [
    [3, async () => { for (let i = 0; i < 3; i++) { await q.swipe(120, 330, 120, 150, 700); await sleep(300); } }, 'scroll_slow'],
    [7, async () => { await q.swipe(120, 330, 120, 200, 110); await sleep(150); await q.tap(120, 250, 80); }, 'scroll_fling_catch'],
    [10, async () => { await q.swipe(120, 330, 120, 160, 120); await sleep(1500); await q.swipe(120, 160, 120, 330, 120); }, 'scroll_fling_both'],
    [14, async () => { for (let i = 0; i < 4; i++) { await q.swipe(120, 140, 120, 360, 150); await sleep(200); } }, 'scroll_overscroll_top'],
    [17, async () => { await q.tap(180, 410, 120); }, 'scroll_follow_tap'],
  ] : [];
  let planAt = 0;
  while (Date.now() - tPlay < playMs) {
    await sleep(1000);
    await event('sample');
    while (planAt < scrollPlan.length && Date.now() - tPlay >= scrollPlan[planAt][0] * 1000) {
      const [, fn, name] = scrollPlan[planAt++];
      await event(name + '_begin');
      await fn();
      await event(name + '_end');
    }
    if (Date.now() >= nextRing) { await pollRing('play'); nextRing = Date.now() + a.ringEvery * 1000; }
  }
  await event('play_end');
  await pollRing('play_end');

  if (a.pauseTest) {
    await q.tap(PLAY_BTN[0], PLAY_BTN[1], 150);
    await event('pause_tap');
    for (let i = 0; i < 3; i++) { await sleep(1000); await event('sample'); }
    await q.tap(PLAY_BTN[0], PLAY_BTN[1], 150);
    await event('resume_tap');
    for (let i = 0; i < 5; i++) { await sleep(1000); await event('sample'); }
    await pollRing('after_pause_test');
  }
  try { await q.shot(path.join(a.out, 'end.png')); } catch (e) { await event('shot_error', { error: String(e.message || e) }); }
  await event('done', { ring_polls: polls, ring_lost: lost, entries: merged.length });
  writeTrace();
  q.close();
}

main().catch(e => { console.error(e && e.stack || e); process.exit(1); });
