"""Compare profiled F11 positions with NanoEmu's latched 240x432 RGB frames."""
from functools import lru_cache
import re

HEADER = b"P6\n240 432\n255\n"
PRESENT = re.compile(r"present (\d+) bridge TE (\d+) region 0,0-240,432")
SCREEN = re.compile(r"t=([\d.]+) s TE (\d+) screen .*screen-(\d+)\.ppm")


def strips(rgb, kind):
    """Orient the RGB planes from the edge being uncovered."""
    if kind == 1:
        return [(rgb[i::720], rgb[i+1::720], rgb[i+2::720]) for i in range(0, 720, 3)]
    rows = [(rgb[i:i+720:3], rgb[i+1:i+720:3], rgb[i+2:i+720:3])
            for i in range(0, len(rgb), 720)]
    return rows[::-1] if kind == 2 else rows


@lru_cache(maxsize=257)
def palette(k):
    rb = bytes(((v * 8 + v // 4) * k) // 256 for v in range(32))
    g = bytes(((v * 4 + v // 16) * k) // 256 for v in range(64))
    return rb, g, rb


def matches(image, reader, offset):
    """Test every channel against the RGB565 palette at the proposed dim
    and shadow levels. The translated reader must equal its previous pixels."""
    size = len(image)
    if not 0 <= offset <= size:
        return False
    overlap = min(len(reader), size - offset)
    if image[offset:offset+overlap] != reader[:overlap]:
        return False
    dim = 256 - (110 * (size - offset) // size) * 256 // 255
    for i, line in enumerate(image):
        if i >= offset:
            k = 256
        else:
            f = max(0, 11 + i - offset)
            k = dim * (255 - 96 * f * f // 100) // 255
        if any(plane.translate(None, allowed) for plane, allowed in zip(line, palette(k))):
            return False
    return True


def presented(folder, log, group):
    steps = group["steps"]
    if not steps or len(steps) != group["count"]:
        raise ValueError("LCD grading needs a full RA_TR_PROFILE trace")
    if steps[-1][0] < steps[0][0]:
        raise ValueError("use a short replay before timer wrap for LCD grading")
    reader, result = [], []
    previous = -1
    for t, pulse, filename in log:
        # The dump clock is rounded to the nearest ms. A position can wait
        # for the next stock composition and flip, or be superseded.
        if t < steps[0][0] - 500 or t > steps[-1][0] + 50_000:
            continue
        raw = (folder / "frames" / filename).read_bytes()
        if not raw.startswith(HEADER) or len(raw) != len(HEADER) + 240 * 432 * 3:
            raise ValueError(f"invalid LCD dump {filename}")
        image = strips(raw[len(HEADER):], group["kind"])
        ids = [i for i, (us, d, _) in enumerate(steps)
               if i > previous and -500 <= t - us <= 50_000 and matches(image, reader, d)]
        if not ids and t > steps[-1][0]:
            continue  # the normal LVGL redraw after teardown
        if len(ids) != 1:
            raise ValueError(f"{filename} has {len(ids)} matching slide positions")
        previous = ids[0]
        _, d, phase = steps[previous]
        if len(reader) < len(image) - d:
            reader = image[d:]
        result.append((pulse, d, phase))
    if len(result) < 2:
        raise ValueError("too few matched LCD frames")
    return result


def screens(folder):
    """Return the frames that reached both the LCD bridge and the console."""
    raw = (folder / "boot.err").read_text()
    bridge = {(int(n), int(te)) for n, te in PRESENT.findall(raw)}
    matched = {int(n) for n in re.findall(r"console (\d+) match\b", raw)}
    log = []
    for t, te, n in SCREEN.findall(raw):
        if (int(n), int(te)) not in bridge or int(n) not in matched:
            raise ValueError(f"missing full bridge or console match for {n}")
        log.append((round(float(t) * 1_000_000), int(te), f"screen-{n}.ppm"))
    return log


SHEETS = (5, 6)


def presented_sheet(folder, log, group):
    """The drawer (kinds 5 and 6) rises or drops over a dimming page, so no
    single translated picture matches it: count each LCD frame inside the
    profiled span that differs from the one before it as one presented
    position (a repeated picture is no new frame)."""
    steps = group["steps"]
    if not steps or len(steps) != group["count"]:
        raise ValueError("LCD grading needs a full RA_TR_PROFILE trace")
    if steps[-1][0] < steps[0][0]:
        raise ValueError("use a short replay before timer wrap for LCD grading")
    result, previous = [], None
    for t, pulse, filename in log:
        if t < steps[0][0] - 500 or t > steps[-1][0] + 50_000:
            continue
        raw = (folder / "frames" / filename).read_bytes()
        if not raw.startswith(HEADER) or len(raw) != len(HEADER) + 240 * 432 * 3:
            raise ValueError(f"invalid LCD dump {filename}")
        if raw != previous:
            result.append((pulse, len(result), 0))
        previous = raw
    if len(result) < 2:
        raise ValueError("too few changed LCD frames")
    return result


def audit(folder, groups):
    log = screens(folder)
    print("LCD   Frames/App  FirstTE LastTE  Skipped  Longest60  Panel_fps Worst_ms")
    rates = []
    for j, g in enumerate(groups, 1):
        frames = (presented_sheet if g["kind"] in SHEETS else presented)(folder, log, g)
        start, end = frames[0][0], frames[-1][0]
        streak = longest = 1
        for a, b in zip(frames, frames[1:]):
            if b[0] <= a[0]:
                raise ValueError("multiple frames on one LCD pulse or unordered log")
            streak = streak + 1 if b[0] == a[0] + 1 else 1
            longest = max(streak, longest)
        missed = end - start + 1 - len(frames)
        fps = 60 * (len(frames) - 1) / (end - start)
        rates.append(fps)
        worst = max(b[0] - a[0] for a, b in zip(frames, frames[1:]))
        print(f"{j:3}   {len(frames):4}/{g['count']:<4} {start:7} {end:6} "
              f"{missed:8} {longest:10} {fps:10.2f} {worst * 1000 / 60:8.2f}")
    return rates
