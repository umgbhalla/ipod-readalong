#!/usr/bin/env python3
"""trace_check.py: grade a ReadAlong trace ring dump (S4).

Reads a trace in any of these forms:
  * the device text printed by NanoApps 'start trace N'
    (optional "HBTR idx=.. count=.." header, then "TAG 0x%08x 0x%08x" per line,
    oldest first); evidence/device/*.txt excerpts are this form;
  * JSON lines {"tag": "RAPOS", "v1": 123, "v2": 1};
  * a raw ring image (16-byte 'RTBH' header + 256 x 16-byte slots), as dumped
    from emulator RAM by tools/emu_audio_check.py.

Checks (A1 in docs/expectation-spec.md: playhead at the selected speed,
no stalls, no underruns):
  speed     RAPOS v1 (media ms) advances at the audible rate. Bit 0 of v2
            means playing. Its upper half is 50 or 200 percent, zero for
            legacy 1x. Grade each speed independently within --tol.
            RAPOS has no timestamp: the app logs it on the first
            100 ms poll at least 1000 ms after the previous one, so the true
            interval is 1000..~1100 ms. The report gives the nominal rate
            (cadence-ms) and the slow bound (cadence-ms + slack-ms). If a
            RATICK tag (v1 = uptime ms, v2 = pos ms; the app logs it next to
            each playing RAPOS, about every 1 s) gives at least --min-samples intervals, its
            real timestamps set the rate instead; RAPOS is still scanned for
            stalls, backward steps and jumps.
  stalls    any RAPOS that does not advance while playing (outside a pause or
            seek) fails; a jump above 2 x cadence warns.
  errors    any RAERR fails (playback aborted); RAHWERR or RADEC fail when
            repeated (>= --repeat, default 2) and warn when seen once.
  underruns RAUND v1 is the cumulative underrun count and v2 >> 16 the
            cumulative starve count (a long gap that dropped the queue and
            refilled it with a fade); either one > 0 fails. Without
            RAUND/RAPERF the count is UNKNOWN (warning; a failure with
            --require-perf).
  perf      RAPERF / RASEG worst values are reported when present. Packing
            follows app/ra_audio.c (see app/AUDIO_IMPLEMENTATION.md):
              RAPERF v1 = max loop ms << 16 | avg loop ms,
                     v2 = max tick (0.1 ms units) << 16 | min lead ms
              RASEG  v1 = kind << 24 | segment,
                     v2 = slowest OS call (0.1 ms units) << 16 | total OS ms
                     (kind 5: v2 = OS heap largest block, bytes)
              RAUND  v1 = underruns, v2 = starves << 16 | position s
  frames    RACAD (v1 frames, v2 us per 5 s window while playing) gives fps;
            RAUI (v1 worst, v2 mean frame us) the frame cost. Reported.
  words     RAWORD v1 = word underline moves, v2 = worst us << 16 | mean us
            (lifetime); a worst move above --max-word-us (default 2000) fails.

Exit status: 0 pass, 1 fail, 2 unreadable trace or not enough data.
Stdlib only.
"""
from __future__ import annotations

import argparse
import json
import re
import struct
import sys
from pathlib import Path

TRACE_MAGIC = 0x48425452          # 'RTBH' little-endian
RING_SLOTS = 256
RING_BYTES = 16 + 16 * RING_SLOTS

# NanoEmu preserves non-printable 8-byte stock tags as 16 hex digits.
LINE_RE = re.compile(r"^\s*([A-Za-z0-9_.\-]{1,8}|[0-9a-fA-F]{16})\s+0x([0-9a-fA-F]{1,8})\s+0x([0-9a-fA-F]{1,8})\s*$")
HEADER_RE = re.compile(r"^\s*HBTR\s+idx=(\d+)\s+count=(\d+)(?:\s+merged=(\d+)\s+lost=(\d+))?")

# Tags that begin or end a playing run of RAPOS samples. Each one resets the
# speed baseline (a seek moves the position, a pause freezes it).
BOUNDARY_TAGS = {"RAPLAY", "RASTART", "RARESUM", "RASEEK", "RAPAUS", "RASTOP",
                 "RAEND", "RACLOSE", "RAOPEN"}


# Packing of the S3 perf markers, as app/ra_audio.c writes them (perf_account,
# seg_trace, und_check; table in app/AUDIO_IMPLEMENTATION.md). Kept in one
# place so a layout change is a one-line edit.
def unpack_raperf(v1, v2):
    return {"max_loop_ms": v1 >> 16, "avg_loop_ms": v1 & 0xFFFF,
            "max_tick_ms": (v2 >> 16) / 10.0, "min_lead_ms": v2 & 0xFFFF}


SEGK_PF_OFF = 5


def unpack_raseg(v1, v2):
    kind = v1 >> 24
    out = {"kind": kind, "seg": v1 & 0xFFFFFF}
    if kind == SEGK_PF_OFF:
        # prefetch off: v2 is the OS heap's largest block, not timings
        out.update({"max_call_ms": None, "total_ms": None, "heap_largest": v2})
    else:
        out.update({"max_call_ms": (v2 >> 16) / 10.0, "total_ms": v2 & 0xFFFF})
    return out


# One word underline move redraws two 2 px strips (ui/ra_ui.c word_sync);
# its device cost must stay far inside a 16 ms frame.
MAX_WORD_US = 2000


def unpack_raword(v1, v2):
    """RAWORD (app/readalong.c after_frame, lifetime): v1 = underline moves,
    v2 = worst move us << 16 | mean move us (each saturating at 0xffff)."""
    return {"moves": v1, "max_us": v2 >> 16, "mean_us": v2 & 0xFFFF}


def unpack_raund(v1, v2):
    return {"underruns": v1, "starves": v2 >> 16, "pos_s": v2 & 0xFFFF}


RASEG_KINDS = {0: "sync-play", 1: "sync-seek", 2: "prefetch-done", 3: "prefetch-miss",
               4: "prefetch-fail", 5: "prefetch-off"}


class TraceError(Exception):
    pass


def decode_ring(data: bytes):
    """Decode a raw ring image into ([(tag, v1, v2)], header), oldest first."""
    if len(data) < 16:
        raise TraceError("ring image shorter than its header")
    magic, idx, count, _ = struct.unpack_from("<IIII", data, 0)
    if magic != TRACE_MAGIC:
        raise TraceError("ring magic is %08x, not 'RTBH'" % magic)
    cap = (len(data) - 16) // 16
    if cap <= 0:
        raise TraceError("ring image has no slots")
    n = min(count, cap)
    entries = []
    for k in range(n):
        s = (idx - n + k) % cap
        o = 16 + s * 16
        tag = data[o:o + 8].rstrip(b" \x00").decode("ascii", "replace")
        v1, v2 = struct.unpack_from("<II", data, o + 8)
        entries.append((tag, v1, v2))
    return entries, {"idx": idx, "count": count, "slots": cap}


def parse_text(text: str):
    entries, header, skipped = [], None, 0
    for raw in text.splitlines():
        line = raw.strip()
        if not line:
            continue
        m = HEADER_RE.match(line)
        if m:
            header = {"idx": int(m.group(1)), "count": int(m.group(2))}
            if m.group(3) is not None:      # merged from several polls (emu_audio_check)
                header["merged"] = int(m.group(3))
                header["lost"] = int(m.group(4))
            continue
        if line.startswith("{"):
            try:
                obj = json.loads(line)
                entries.append((str(obj["tag"]), int(obj["v1"]) & 0xFFFFFFFF, int(obj["v2"]) & 0xFFFFFFFF))
                continue
            except (ValueError, KeyError, TypeError):
                skipped += 1
                continue
        m = LINE_RE.match(line)
        if m:
            entries.append((m.group(1), int(m.group(2), 16), int(m.group(3), 16)))
        else:
            skipped += 1
    return entries, header, skipped


def load(path: Path):
    data = path.read_bytes()
    if len(data) >= 16 and struct.unpack_from("<I", data, 0)[0] == TRACE_MAGIC:
        entries, header = decode_ring(data)
        return entries, header, 0
    try:
        text = data.decode("utf-8")
    except UnicodeDecodeError as exc:
        raise TraceError("not a text trace or ring image: %s" % exc)
    return parse_text(text)


def _stats(values):
    if not values:
        return None
    s = sorted(values)

    def pct(p):
        return s[min(len(s) - 1, int(round(p * (len(s) - 1))))]
    return {"n": len(s), "min": s[0], "median": pct(0.5), "p95": pct(0.95), "max": s[-1]}


def playing_runs(entries):
    """Split RAPOS samples into runs of consecutive playing samples.

    A run ends at any boundary tag or at a RAPOS with playing == 0.
    Returns [[(index, pos_ms), ...], ...]."""
    runs, cur = [], []
    for i, (tag, v1, v2) in enumerate(entries):
        if tag == "RAPOS":
            if v2 & 1:
                cur.append((i, v1))
                continue
            if cur:
                runs.append(cur)
            cur = []
        elif tag in BOUNDARY_TAGS:
            if cur:
                runs.append(cur)
            cur = []
    if cur:
        runs.append(cur)
    return runs


def ratick_runs(entries):
    runs, cur = [], []
    for i, (tag, v1, v2) in enumerate(entries):
        if tag == "RATICK":
            cur.append((i, v1, v2))
        elif tag in BOUNDARY_TAGS or (tag == "RAPOS" and not (v2 & 1)):
            if cur:
                runs.append(cur)
            cur = []
    if cur:
        runs.append(cur)
    return runs


def grade(entries, *, cadence_ms=1000, slack_ms=100, tol=0.05, min_samples=5,
          warmup=1, repeat=2, require_perf=False, require_hwpos=False,
          strict_cadence=False, max_loop_ms=None, min_lead_ms=None,
          max_word_us=MAX_WORD_US):
    """Grade decoded trace entries [(tag, v1, v2)]. Returns a report dict with
    'status' in {'pass', 'fail', 'nodata'}, 'failures' and 'warnings'."""
    failures, warnings, notes = [], [], []
    counts = {}
    for tag, _, _ in entries:
        counts[tag] = counts.get(tag, 0) + 1
    rep = {"entries": len(entries), "tags": counts}

    # ---- speed (A1) -------------------------------------------------------
    deltas, stalls, jumps, backwards, per_run = [], [], [], [], []

    def trimmed(run):
        # Drop the first 'warmup' intervals: the first sample after a start
        # lands before the queue has played its first block.
        return run[warmup:] if len(run) > warmup + 1 else run

    # A request can precede its audible effect by the entire PCM queue.
    # Pair the timestamp with the adjacent RAPOS at the same position.
    # A wrapped ring does not need the original Settings request.
    percent = {}
    for i, (tag, pos, flags) in enumerate(entries):
        if tag != "RAPOS" or not (flags & 1):
            continue
        pct = (flags >> 16) or 100
        if pct not in (50, 100, 200):
            failures.append("invalid RAPOS speed %d at entry %d" % (pct, i))
            pct = 100
        percent[i] = pct
        for j in (i - 1, i + 1):
            if 0 <= j < len(entries) and entries[j][0] == "RATICK" and entries[j][2] == pos:
                percent[j] = pct

    def by_speed(runs):
        # Only the interval straddling a speed change has no single rate.
        # It still participates in the stall, backwards and jump checks.
        for run in runs:
            group = []
            for item in trimmed(run):
                if group and percent.get(item[0], 100) != percent.get(group[0][0], 100):
                    yield group
                    group = []
                group.append(item)
            if group:
                yield group

    tick_runs = list(by_speed(ratick_runs(entries)))
    # RATICK (app: with each playing RAPOS, about every 1 s) is used when it gives enough
    # intervals on its own; short runs fall back to the RAPOS cadence grade.
    timestamped = sum(max(0, len(r) - 1) for r in tick_runs) >= min_samples
    mode = ("timestamped (RATICK)" if timestamped else
            "cadence-inferred (RAPOS every %d ms, +%d ms slack)" % (cadence_ms, slack_ms))

    # RAPOS (every ~1 s) is always scanned for stalls, backward steps and
    # jumps; it only sets the rate when there is no usable RATICK.
    position_runs = playing_runs(entries)
    for run in position_runs:
        use = trimmed(run)
        for (ia, pa), (ib, pb) in zip(use, use[1:]):
            dp = pb - pa
            if dp < 0:
                backwards.append({"index": ib, "pos_ms": pb, "delta": dp})
            if dp <= 0:
                stalls.append({"index": ib, "pos_ms": pb, "delta": dp})
            elif dp * 100 > 2 * cadence_ms * max(percent[ia], percent[ib]):
                jumps.append({"index": ib, "pos_ms": pb, "delta": dp})

    totals = {}
    positive = quantized = 0
    for use in tick_runs if timestamped else by_speed(position_runs):
        pct = percent.get(use[0][0], 100)
        rp = rt = ri = 0
        for a, b in zip(use, use[1:]):
            dt = ((b[1] - a[1]) & 0xFFFFFFFF) if timestamped else cadence_ms
            if dt == 0:
                continue
            dp = b[-1] - a[-1]
            deltas.append(dp)
            if dp > 0:
                positive += 1
                quantized += dp % (320 * pct // 100) == 0
            rp += dp
            rt += dt
            ri += 1
        if rt:
            per_run.append({"start_index": use[0][0], "samples": ri + 1,
                            "rate": rp / rt, "expected": pct / 100})
            pos, elapsed = totals.get(pct, (0, 0))
            totals[pct] = pos + rp, elapsed + rt
    intervals = len(deltas)
    sum_dpos = sum(deltas)
    sum_dt = sum(elapsed for _, elapsed in totals.values())

    speed = {"mode": mode, "intervals": intervals, "sum_pos_ms": sum_dpos,
             "delta_ms": _stats(deltas), "runs": per_run, "rate": None}
    rep["speed"] = speed
    nodata = intervals < min_samples or sum_dt <= 0
    if not nodata:
        rate = sum_dpos / sum_dt
        speed["rate"] = round(rate, 4)
        expected = sum(pct * elapsed for pct, (_, elapsed) in totals.items()) / (100 * sum_dt)
        speed["expected"] = round(expected, 4)
        ok = True
        for pct, (pos, elapsed) in totals.items():
            if abs(pos * 100 / (elapsed * pct) - 1.0) > tol:
                failures.append("A1 speed %.3f outside %.2fx with %.1f%% tolerance (%s)"
                                % (pos / elapsed, pct / 100, 100 * tol, mode))
                ok = False
        if not timestamped:
            slow = sum_dpos / (intervals * (cadence_ms + slack_ms))
            speed["rate_slow_bound"] = round(slow, 4)
            speed["conclusive"] = ok and all(
                abs(pos * 100 * cadence_ms / (elapsed * pct * (cadence_ms + slack_ms)) - 1.0) <= tol
                for pct, (pos, elapsed) in totals.items())
            if ok and not speed["conclusive"]:
                msg = ("A1 speed %.3f at %d ms cadence but %.3f at %d ms: RAPOS has no timestamp, "
                       "so the grade is not conclusive (S3 should add a timestamped tag)"
                       % (rate, cadence_ms, slow, cadence_ms + slack_ms))
                (failures if strict_cadence else warnings).append(msg)
        if positive and quantized > 0.8 * positive:
            warnings.append("quantized-320: %d of %d position steps are whole 320 ms blocks; "
                            "in-block hardware position is not being used" % (quantized, positive))

    speed["stalls"] = stalls
    speed["jumps"] = jumps
    if stalls:
        failures.append("stall: %d RAPOS sample(s) did not advance while playing (first at entry %d, pos %d ms)"
                        % (len(stalls), stalls[0]["index"], stalls[0]["pos_ms"]))
    if backwards:
        failures.append("position went backwards %d time(s) without a seek" % len(backwards))
    if jumps:
        warnings.append("jump: %d position step(s) above %d ms (largest %d ms)"
                        % (len(jumps), 2 * cadence_ms, max(j["delta"] for j in jumps)))

    # ---- errors -----------------------------------------------------------
    errs = [{"index": i, "code": v1, "detail": v2} for i, (t, v1, v2) in enumerate(entries) if t == "RAERR"]
    if errs:
        failures.append("RAERR x%d (codes %s)" % (len(errs), sorted({e["code"] for e in errs})))
    for tag in ("RAHWERR", "RADEC"):
        n = counts.get(tag, 0)
        if n >= repeat:
            failures.append("%s repeated x%d" % (tag, n))
        elif n:
            warnings.append("%s seen once" % tag)
    rep["errors"] = {"RAERR": errs, "RAHWERR": counts.get("RAHWERR", 0), "RADEC": counts.get("RADEC", 0)}
    if counts.get("RAPOS") and not counts.get("RAHWPOS"):
        msg = "no RAHWPOS: hardware in-block position never read (position is block-quantized)"
        (failures if require_hwpos else warnings).append(msg)

    # ---- underruns and perf ----------------------------------------------
    raund = [(i, unpack_raund(v1, v2)) for i, (t, v1, v2) in enumerate(entries) if t == "RAUND"]
    raperf = [unpack_raperf(v1, v2) for (t, v1, v2) in entries if t == "RAPERF"]
    raseg = [unpack_raseg(v1, v2) for (t, v1, v2) in entries if t == "RASEG"]
    if raund:
        underruns = max(u["underruns"] for _, u in raund)
        starves = max(u["starves"] for _, u in raund)
        rep["underruns"] = underruns
        rep["starves"] = starves
        if underruns > 0:
            first = next(i for i, u in raund if u["underruns"] > 0)
            failures.append("RAUND: %d underrun(s) (first at entry %d)" % (underruns, first))
        if starves > 0:
            first = next(i for i, u in raund if u["starves"] > 0)
            pos_s = next(u["pos_s"] for i, u in raund if i == first)
            failures.append("RAUND: %d starve(s): queue dropped and refilled after a gap "
                            "(first at entry %d, pos %d s)" % (starves, first, pos_s))
        if underruns == 0 and starves == 0:
            notes.append("RAUND present with zero underruns and starves")
    elif raperf:
        rep["underruns"] = 0
        rep["starves"] = 0
        notes.append("underruns: RAPERF present and no RAUND, so 0")
    else:
        rep["underruns"] = "UNKNOWN"
        rep["starves"] = "UNKNOWN"
        msg = "underruns UNKNOWN: no RAUND/RAPERF tags (S3 markers not in this build)"
        (failures if require_perf else warnings).append(msg)
    if raperf:
        perf = {"samples": len(raperf),
                "worst_max_loop_ms": max(p["max_loop_ms"] for p in raperf),
                "worst_avg_loop_ms": max(p["avg_loop_ms"] for p in raperf),
                "worst_max_tick_ms": max(p["max_tick_ms"] for p in raperf),
                "worst_min_lead_ms": min(p["min_lead_ms"] for p in raperf)}
        rep["raperf"] = perf
        if max_loop_ms is not None and perf["worst_max_loop_ms"] > max_loop_ms:
            failures.append("RAPERF max loop %d ms > budget %d ms" % (perf["worst_max_loop_ms"], max_loop_ms))
        if min_lead_ms is not None and perf["worst_min_lead_ms"] < min_lead_ms:
            failures.append("RAPERF min lead %d ms < %d ms" % (perf["worst_min_lead_ms"], min_lead_ms))
        if perf["worst_min_lead_ms"] == 0:
            warnings.append("RAPERF min lead reached 0 ms (queue ran dry at least once)")
    if raseg:
        by_kind = {}
        for s in raseg:
            k = RASEG_KINDS.get(s["kind"], str(s["kind"]))
            by_kind[k] = by_kind.get(k, 0) + 1
        timed = [s for s in raseg if s["max_call_ms"] is not None]
        rep["raseg"] = {"samples": len(raseg), "by_kind": by_kind}
        if timed:
            worst = max(timed, key=lambda s: s["max_call_ms"])
            rep["raseg"].update({"worst_call_ms": worst["max_call_ms"], "worst_seg": worst["seg"],
                                 "worst_total_ms": worst["total_ms"],
                                 "max_total_ms": max(s["total_ms"] for s in timed)})
        off = [s for s in raseg if s["kind"] == SEGK_PF_OFF]
        if off:
            rep["raseg"]["prefetch_off_heap_largest"] = off[-1]["heap_largest"]
            warnings.append("RASEG: prefetch off (second buffer not allocated, heap largest %d B)"
                            % off[-1]["heap_largest"])
        if by_kind.get("prefetch-fail"):
            warnings.append("RASEG: %d prefetch reader failure(s) (fell back to sync reads)"
                            % by_kind["prefetch-fail"])
        blocking = by_kind.get("sync-play", 0) + by_kind.get("prefetch-miss", 0)
        if blocking:
            warnings.append("RASEG: %d blocking segment read(s) during playback (S2 not effective)" % blocking)

    # ---- frames and the word underline (UI cost while playing) ------------
    racad = [(v1, v2) for (t, v1, v2) in entries if t == "RACAD" and v2]
    raui = [(v1, v2) for (t, v1, v2) in entries if t == "RAUI"]
    if racad:
        fps = [f * 1e6 / span for f, span in racad]
        rep["frames"] = {"windows": len(racad), "fps_min": round(min(fps), 2),
                         "fps_mean": round(sum(f for f, _ in racad) * 1e6 / sum(s for _, s in racad), 2),
                         "fps_max": round(max(fps), 2)}
        if raui:
            rep["frames"].update({"worst_frame_us": max(m for m, _ in raui),
                                  "mean_frame_us": round(sum(a for _, a in raui) / len(raui))})
    raword = [unpack_raword(v1, v2) for (t, v1, v2) in entries if t == "RAWORD"]
    if raword:
        last = raword[-1]
        rep["words"] = {"samples": len(raword), "moves": last["moves"],
                        "worst_move_us": max(w["max_us"] for w in raword), "mean_move_us": last["mean_us"]}
        if max_word_us is not None and rep["words"]["worst_move_us"] > max_word_us:
            failures.append("RAWORD: a word underline move cost %d us > budget %d us"
                            % (rep["words"]["worst_move_us"], max_word_us))

    if nodata and not failures:
        rep["status"] = "nodata"
        failures.append("not enough playing RAPOS samples (%d interval(s), need %d)" % (intervals, min_samples))
    else:
        rep["status"] = "fail" if failures else "pass"
    rep["failures"] = failures
    rep["warnings"] = warnings
    rep["notes"] = notes
    return rep


def format_report(rep, name="trace"):
    out = ["trace_check: %s  (%d entries)" % (name, rep["entries"])]
    sp = rep["speed"]
    out.append("  A1 speed: %s" % sp["mode"])
    if sp.get("rate") is not None:
        line = "    rate %.3f over %d intervals (%d ms of position)" % (sp["rate"], sp["intervals"], sp["sum_pos_ms"])
        if "rate_slow_bound" in sp:
            line += "; slow bound %.3f%s" % (sp["rate_slow_bound"], "" if sp.get("conclusive") else " (inconclusive)")
        out.append(line)
    else:
        out.append("    no rate: %d interval(s)" % sp["intervals"])
    if sp.get("delta_ms"):
        d = sp["delta_ms"]
        out.append("    step ms: min %d median %d p95 %d max %d (n=%d)" % (d["min"], d["median"], d["p95"], d["max"], d["n"]))
    for r in sp["runs"]:
        out.append("    run @%d: %d samples, rate %.3f (expected %.2fx)" %
                   (r["start_index"], r["samples"], r["rate"], r["expected"]))
    out.append("  stalls: %d  jumps: %d" % (len(sp["stalls"]), len(sp["jumps"])))
    e = rep["errors"]
    out.append("  errors: RAERR %d  RAHWERR %d  RADEC %d" % (len(e["RAERR"]), e["RAHWERR"], e["RADEC"]))
    out.append("  underruns: %s  starves: %s" % (rep["underruns"], rep.get("starves", "UNKNOWN")))
    if "raperf" in rep:
        p = rep["raperf"]
        out.append("  RAPERF (%d): worst loop %d ms (avg %d), worst tick %.1f ms, min lead %d ms"
                   % (p["samples"], p["worst_max_loop_ms"], p["worst_avg_loop_ms"],
                      p["worst_max_tick_ms"], p["worst_min_lead_ms"]))
    else:
        out.append("  RAPERF: absent")
    if "raseg" in rep:
        s = rep["raseg"]
        if "worst_call_ms" in s:
            out.append("  RASEG (%d): slowest OS call %.1f ms (seg %d, %d ms total), max total %d ms; kinds %s"
                       % (s["samples"], s["worst_call_ms"], s["worst_seg"], s["worst_total_ms"],
                          s["max_total_ms"], s["by_kind"]))
        else:
            out.append("  RASEG (%d): kinds %s" % (s["samples"], s["by_kind"]))
    else:
        out.append("  RASEG: absent")
    if "frames" in rep:
        f = rep["frames"]
        out.append("  frames (%d windows): %.2f fps mean, %.2f..%.2f; worst frame %s us, mean %s us"
                   % (f["windows"], f["fps_mean"], f["fps_min"], f["fps_max"],
                      f.get("worst_frame_us", "?"), f.get("mean_frame_us", "?")))
    if "words" in rep:
        w = rep["words"]
        out.append("  RAWORD (%d): %d underline moves, worst %d us, mean %d us"
                   % (w["samples"], w["moves"], w["worst_move_us"], w["mean_move_us"]))
    for w in rep["warnings"]:
        out.append("  WARN  " + w)
    for f in rep["failures"]:
        out.append("  FAIL  " + f)
    out.append("RESULT: %s" % rep["status"].upper())
    return "\n".join(out)


def main(argv=None):
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("trace", type=Path, help="trace text, JSONL or raw ring image")
    ap.add_argument("--json", action="store_true", help="print the report as JSON")
    ap.add_argument("--cadence-ms", type=int, default=1000, help="RAPOS logging interval (default 1000)")
    ap.add_argument("--slack-ms", type=int, default=100, help="extra interval for the slow bound (default 100)")
    ap.add_argument("--tol", type=float, default=0.05, help="speed tolerance (default 0.05)")
    ap.add_argument("--min-samples", type=int, default=5, help="minimum RAPOS intervals (default 5)")
    ap.add_argument("--warmup", type=int, default=1, help="intervals dropped at the start of each run (default 1)")
    ap.add_argument("--repeat", type=int, default=2, help="RAHWERR/RADEC count that fails (default 2)")
    ap.add_argument("--require-perf", action="store_true", help="fail when RAUND/RAPERF are absent")
    ap.add_argument("--require-hwpos", action="store_true", help="fail when RAHWPOS is absent")
    ap.add_argument("--strict-cadence", action="store_true",
                    help="fail when the cadence-inferred grade is inconclusive")
    ap.add_argument("--max-loop-ms", type=int, default=None, help="fail when RAPERF max loop exceeds this")
    ap.add_argument("--min-lead-ms", type=int, default=None, help="fail when RAPERF min lead drops below this")
    ap.add_argument("--max-word-us", type=int, default=MAX_WORD_US,
                    help="fail when one RAWORD underline move costs more (default %d us)" % MAX_WORD_US)
    args = ap.parse_args(argv)
    try:
        entries, header, skipped = load(args.trace)
    except (OSError, TraceError) as exc:
        print("trace_check: cannot read %s: %s" % (args.trace, exc), file=sys.stderr)
        return 2
    if not entries:
        print("trace_check: no trace entries in %s" % args.trace, file=sys.stderr)
        return 2
    rep = grade(entries, cadence_ms=args.cadence_ms, slack_ms=args.slack_ms, tol=args.tol,
                min_samples=args.min_samples, warmup=args.warmup, repeat=args.repeat,
                require_perf=args.require_perf, require_hwpos=args.require_hwpos,
                strict_cadence=args.strict_cadence, max_loop_ms=args.max_loop_ms,
                min_lead_ms=args.min_lead_ms, max_word_us=args.max_word_us)
    rep["header"] = header
    rep["skipped_lines"] = skipped
    if header and "lost" in header:
        if header["lost"]:
            rep["warnings"].append("ring polls missed %d entries (merged %d)" % (header["lost"], header["merged"]))
    elif header and header.get("count", 0) > RING_SLOTS:
        rep["warnings"].append("ring wrapped: count %d > %d slots, older entries lost" % (header["count"], RING_SLOTS))
    if args.json:
        print(json.dumps(rep, indent=2))
    else:
        print(format_report(rep, str(args.trace)))
    return {"pass": 0, "fail": 1}.get(rep["status"], 2)


if __name__ == "__main__":
    raise SystemExit(main())
