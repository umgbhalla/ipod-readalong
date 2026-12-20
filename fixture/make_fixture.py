#!/usr/bin/env python3
"""Regenerate "The Lantern Keeper" read-along fixture (CC0, fully original).

Outputs, into --out-dir (default: fixture/src):
  the-lantern-keeper.epub   EPUB 3 with Media Overlays (SMIL) and embedded MP3
  narration.mp3             44.1 kHz mono MP3 (128 kbps) of the same audio
  words.json                word-level timings in ms (bridge words tagged unmatched)
  storyteller_sample.json   Storyteller/ghost-story style transcript (seconds)

Only Python's standard library plus `say` (macOS) and `ffmpeg` are used.
Pass --wav-dir DIR to skip `say` and reuse pre-existing per-clip WAV files
(<sentence-id>.wav and bridge.wav), e.g. on a machine without a usable voice.
"""

from __future__ import annotations

import argparse
import array
import html
import json
import re
import shutil
import subprocess
import sys
import tempfile
import wave
import zipfile
from pathlib import Path

# --------------------------------------------------------------------------
# Fixture constants (change these only on purpose: timings are regenerated)
# --------------------------------------------------------------------------

BOOK_ID = "the-lantern-keeper"
BOOK_TITLE = "The Lantern Keeper"
BOOK_AUTHOR = "ReadAlong Fixture Authors"
BOOK_LANGUAGE = "en"
BOOK_UUID = "6f0c5d2e-4a8b-5c1d-9e2f-7a3b4c5d6e7f"
BOOK_MODIFIED = "2026-12-20T00:00:00Z"
ZIP_DATE = (2026, 12, 20, 0, 0, 0)

SAMPLE_RATE = 44100
CHANNELS = 1
SAMPLE_WIDTH = 2
MP3_BITRATE = "128k"
DEFAULT_VOICE = "Samantha"
DEFAULT_RATE = 150  # words per minute passed to `say -r` (some voices quantize this)

# Timeline layout (milliseconds).
PAD_MS = 600            # silence between narrated sentences inside a chapter
GAP_MS = 1200           # explicit silent gap between chapter 1 and the bridge
AFTER_BRIDGE_MS = 500   # silence between the spoken bridge and chapter 2
TAIL_MS = 500           # trailing silence after the final sentence

# Clip trimming / word-timing heuristics (samples are 16-bit signed PCM).
VOICE_THRESHOLD = 350   # |sample| >= threshold counts as speech (~ -39 dBFS)
LEAD_PAD_MS = 25        # kept before first speech sample of each clip
TAIL_PAD_MS = 25        # kept after last speech sample of each clip
MIN_SILENCE_MS = 20     # shortest internal pause considered a word boundary
SNAP_WINDOW_MS = 140    # snap a proportional word boundary to a pause this near
MIN_WORD_MS = 45        # never place two word boundaries closer than this

# Story text.  Every sentence is original and dedicated to the public domain.
# Sentence ids are s<chapter number>-<sentence number>.
STORY = [
    {
        "id": "ch01",
        "number": 1,
        "title": "The Light on the Point",
        "paragraphs": [
            [
                "Every evening, just as the sun slipped behind the hills, Mara climbed the winding path to the old stone lighthouse.",
                "She carried a small brass lantern carefully in her right hand.",
            ],
            [
                "At the top of the tower, she trimmed the wick and lit the great lamp.",
                "Its warm golden beam swept slowly across the quiet harbor and the sleeping boats.",
            ],
            [
                "The fishermen on the shore knew that the lantern keeper was watching over them.",
            ],
        ],
    },
    {
        "id": "ch02",
        "number": 2,
        "title": "A Storm on the Water",
        "paragraphs": [
            [
                "One cold night, a fierce wind shook the tower and rain tapped on the glass.",
                "Mara kept the flame steady through the long hours while tall waves broke on the rocks below.",
            ],
            [
                "She whispered a quiet promise to the dark and restless water.",
                "Near dawn, a small fishing boat followed the golden beam safely home.",
            ],
            [
                "Mara smiled, trimmed the wick, and waited for the next evening.",
            ],
        ],
    },
]

# Sentence s2-3 is present in the EPUB but deliberately NOT narrated: it has no
# audio and no entry in words.json / storyteller_sample.json.  This is the
# "EPUB sentence without timing" direction of the fixture.
UNNARRATED_IDS = {"s2-3"}

# Spoken bridge between the chapters.  It IS narrated (and present in words.json
# tagged "unmatched": true and in storyteller_sample.json) but is NOT in the
# EPUB.  This is the "narration without EPUB text" direction of the fixture.
BRIDGE_KEY = "bridge"
BRIDGE_TEXT = "The story continues."
BRIDGE_AFTER_CHAPTER = "ch01"

VOICE_PREFERENCES = [
    "Samantha", "Karen", "Moira", "Tessa", "Flo", "Reed", "Rocko", "Eddy",
    "Daniel", "Grandma", "Grandpa", "Fred", "Albert", "Kathy", "Ralph", "Junior",
]

CSS = """\
@charset "UTF-8";

body {
  font-family: Georgia, "Iowan Old Style", "Times New Roman", serif;
  line-height: 1.55;
  margin: 1.5em auto;
  max-width: 34em;
  padding: 0 1em;
  color: #1d2430;
  background: #fbf8f1;
}

h1 {
  font-size: 1.5em;
  line-height: 1.25;
  margin: 0 0 1.2em;
  color: #22324a;
}

.chapter-label {
  display: block;
  font-size: 0.62em;
  font-weight: normal;
  letter-spacing: 0.12em;
  text-transform: uppercase;
  color: #8a5a1f;
  margin-bottom: 0.35em;
}

p {
  margin: 0 0 1em;
  text-align: justify;
}

.sentence {
  border-radius: 0.2em;
  padding: 0.05em 0;
  transition: background-color 120ms ease-in-out;
}

.sentence:target,
.sentence.playing {
  background-color: #ffe9a8;
}

nav ol {
  line-height: 1.8;
}
"""


# --------------------------------------------------------------------------
# Small helpers
# --------------------------------------------------------------------------

def ms_to_samples(ms: float) -> int:
    return int(round(ms * SAMPLE_RATE / 1000.0))


def samples_to_ms(samples: int) -> int:
    return int(round(samples * 1000.0 / SAMPLE_RATE))


def run(cmd: list[str]) -> str:
    proc = subprocess.run(cmd, stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
    if proc.returncode != 0:
        raise RuntimeError(
            "command failed (%d): %s\n%s" % (proc.returncode, " ".join(cmd), proc.stderr.strip())
        )
    return proc.stdout


def esc(text: str) -> str:
    return html.escape(text, quote=True)


def sha256_file(path: Path) -> str:
    h = hashlib.sha256()
    with path.open("rb") as fh:
        for chunk in iter(lambda: fh.read(1 << 16), b""):
            h.update(chunk)
    return h.hexdigest()


def smil_clock(ms: int) -> str:
    ms = int(ms)
    hours, ms = divmod(ms, 3_600_000)
    minutes, ms = divmod(ms, 60_000)
    seconds, ms = divmod(ms, 1000)
    return "%d:%02d:%02d.%03d" % (hours, minutes, seconds, ms)


def json_text(obj) -> str:
    return json.dumps(obj, indent=2, ensure_ascii=True) + "\n"


# --------------------------------------------------------------------------
# Book model
# --------------------------------------------------------------------------

def build_book():
    """Return (chapters, sentences_by_id, ordered sentence list)."""
    chapters = []
    by_id = {}
    ordered = []
    for ch in STORY:
        number = ch["number"]
        index = 0
        paragraphs = []
        for para in ch["paragraphs"]:
            para_sentences = []
            for text in para:
                index += 1
                sid = "s%d-%d" % (number, index)
                sent = {
                    "id": sid,
                    "chapter_id": ch["id"],
                    "chapter_number": number,
                    "text": text,
                    "narrated": sid not in UNNARRATED_IDS,
                }
                if sid in by_id:
                    raise ValueError("duplicate sentence id " + sid)
                by_id[sid] = sent
                ordered.append(sent)
                para_sentences.append(sent)
            paragraphs.append(para_sentences)
        chapters.append(
            {
                "id": ch["id"],
                "number": number,
                "title": ch["title"],
                "paragraphs": paragraphs,
                "sentences": [s for para in paragraphs for s in para],
            }
        )
    missing = UNNARRATED_IDS - set(by_id)
    if missing:
        raise ValueError("UNNARRATED_IDS not found in story: %s" % sorted(missing))
    for text in [s["text"] for s in ordered] + [BRIDGE_TEXT]:
        if not text.isascii():
            raise ValueError("fixture text must be ASCII for UTF-16 offset arithmetic: %r" % text)
    return chapters, by_id, ordered


# --------------------------------------------------------------------------
# Voice selection and clip synthesis
# --------------------------------------------------------------------------

def available_voices():
    """Return {base_name: (say_name, locale)} parsed from `say -v '?'`."""
    try:
        out = run(["say", "-v", "?"])
    except (OSError, RuntimeError) as exc:
        raise RuntimeError("`say` is not available: %s" % exc) from exc
    voices = {}
    for line in out.splitlines():
        if not line.strip() or line.lower().startswith("name"):
            continue
        left = line.split("#", 1)[0]
        toks = left.split()
        loc_idx = None
        for i, tok in enumerate(toks):
            if re.fullmatch(r"[a-z]{2,3}_[A-Z]{2}", tok):
                loc_idx = i
                break
        if loc_idx is None or loc_idx == 0:
            continue
        full_name = " ".join(toks[:loc_idx])
        locale = toks[loc_idx]
        base = re.sub(r"\s*\(.*\)$", "", full_name)
        voices.setdefault(base, (full_name, locale))
        voices.setdefault(full_name, (full_name, locale))
    return voices


def resolve_voice(requested, explicit: bool) -> str:
    voices = available_voices()
    if requested in voices:
        return voices[requested][0]
    if explicit:
        bases = sorted({k for k in voices if "(" not in k})
        raise RuntimeError(
            "voice %r is not installed. Available base voices: %s"
            % (requested, ", ".join(bases) or "(none)")
        )
    for cand in VOICE_PREFERENCES:
        if cand in voices:
            print("note: voice %r unavailable; using %r" % (requested, voices[cand][0]), file=sys.stderr)
            return voices[cand][0]
    english = sorted(k for k in voices if "(" not in k and voices[k][1].startswith("en"))
    if english:
        print("note: voice %r unavailable; using %r" % (requested, voices[english[0]][0]), file=sys.stderr)
        return voices[english[0]][0]
    raise RuntimeError(
        "no English `say` voice found; pass --voice NAME or --wav-dir DIR with existing clips"
    )


def read_wav(path: Path) -> array.array:
    with wave.open(str(path), "rb") as w:
        if w.getnchannels() != 1 or w.getsampwidth() != 2 or w.getframerate() != SAMPLE_RATE:
            raise ValueError("unexpected WAV format in %s" % path)
        data = array.array("h")
        data.frombytes(w.readframes(w.getnframes()))
    if sys.byteorder != "little":
        data.byteswap()
    return data


def write_wav(path: Path, samples: array.array) -> None:
    data = array.array("h", samples)
    if sys.byteorder != "little":
        data.byteswap()
    with wave.open(str(path), "wb") as w:
        w.setnchannels(CHANNELS)
        w.setsampwidth(SAMPLE_WIDTH)
        w.setframerate(SAMPLE_RATE)
        w.writeframes(data.tobytes())


def trim_clip(samples: array.array, label: str) -> array.array:
    """Keep from LEAD_PAD_MS before the first speech sample to TAIL_PAD_MS after the last."""
    loud = [i for i, x in enumerate(samples) if abs(x) >= VOICE_THRESHOLD]
    if not loud:
        raise RuntimeError("synthesized clip %r is silent" % label)
    start = max(0, loud[0] - ms_to_samples(LEAD_PAD_MS))
    end = min(len(samples), loud[-1] + 1 + ms_to_samples(TAIL_PAD_MS))
    return array.array("h", samples[start:end])


def synthesize_clip(key: str, text: str, wav_dir, voice: str, rate: int, tmp: Path) -> array.array:
    norm = tmp / ("%s.norm.wav" % key)
    if wav_dir is not None:
        src = Path(wav_dir) / ("%s.wav" % key)
        if not src.is_file():
            raise FileNotFoundError("missing pre-synthesized clip for %s: %s" % (key, src))
        run(["ffmpeg", "-v", "error", "-y", "-i", str(src), "-ar", str(SAMPLE_RATE),
             "-ac", str(CHANNELS), "-c:a", "pcm_s16le", str(norm)])
    else:
        raw = tmp / ("%s.raw.wav" % key)
        run(["say", "-v", voice, "-r", str(rate), "--data-format=LEI16@%d" % SAMPLE_RATE,
             "-o", str(raw), text])
        run(["ffmpeg", "-v", "error", "-y", "-i", str(raw), "-ar", str(SAMPLE_RATE),
             "-ac", str(CHANNELS), "-c:a", "pcm_s16le", str(norm)])
    return trim_clip(read_wav(norm), key)


# --------------------------------------------------------------------------
# Word timing inside a clip
# --------------------------------------------------------------------------

def internal_pauses(clip: array.array, min_ms: int = MIN_SILENCE_MS):
    """Return [(start, end)] sample spans of internal silences (|x| < threshold)."""
    n = len(clip)
    if n == 0:
        return []
    above = [abs(x) >= VOICE_THRESHOLD for x in clip]
    try:
        first = above.index(True)
    except ValueError:
        return []
    last = n - 1 - above[::-1].index(True)
    min_len = ms_to_samples(min_ms)
    pauses = []
    i = first + 1
    while i < last:
        if not above[i]:
            j = i
            while j < last and not above[j]:
                j += 1
            if j - i >= min_len:
                pauses.append((i, j))
            i = j
        else:
            i += 1
    return pauses


def word_boundaries(clip: array.array, words: list[str]) -> list[int]:
    """Sample offsets [0, ..., len(clip)] for len(words) words.

    Start from character-proportional boundaries, then snap each internal
    boundary to the midpoint of a nearby pause (if one exists within
    SNAP_WINDOW_MS).  This keeps timings monotonic and inside the clip while
    using real pauses where the synthesizer provides them.
    """
    n = len(words)
    length = len(clip)
    if n <= 1:
        return [0, length]
    min_word = ms_to_samples(MIN_WORD_MS)
    total_chars = sum(len(w) for w in words)
    proportional = [0]
    cumulative = 0
    for w in words[:-1]:
        cumulative += len(w)
        proportional.append(int(round(length * cumulative / total_chars)))
    proportional.append(length)

    window = ms_to_samples(SNAP_WINDOW_MS)
    pause_mids = [
        (a + b) // 2
        for a, b in internal_pauses(clip, min_ms=MIN_SILENCE_MS)
        if (b - a) >= ms_to_samples(22)
    ]

    bounds = [0]
    for k in range(1, n):
        target = proportional[k]
        lo = bounds[-1] + min_word
        hi = length - (n - k) * min_word
        best = None
        best_dist = None
        for mid in pause_mids:
            if mid <= lo or mid >= hi:
                continue
            dist = abs(mid - target)
            if dist <= window and (best_dist is None or dist < best_dist):
                best = mid
                best_dist = dist
        bounds.append(best if best is not None else min(max(target, lo), hi))
    bounds.append(length)
    return bounds


def clip_words(clip: array.array, text: str, start_ms: int, end_ms: int):
    """Return list of {text,start_ms,end_ms} for a placed clip."""
    words = text.split()
    bounds = word_boundaries(clip, words)
    out = []
    n = len(words)
    for i, word in enumerate(words):
        if i == 0:
            ws = start_ms
        else:
            ws = start_ms + samples_to_ms(bounds[i])
        if i == n - 1:
            we = end_ms
        else:
            we = start_ms + samples_to_ms(bounds[i + 1])
        ws = max(start_ms, min(ws, end_ms))
        we = max(ws, min(we, end_ms))
        out.append({"text": word, "start_ms": ws, "end_ms": we})
    # Guarantee non-decreasing, positive-length words inside [start_ms, end_ms].
    for i in range(1, len(out)):
        if out[i]["start_ms"] < out[i - 1]["end_ms"]:
            out[i]["start_ms"] = out[i - 1]["end_ms"]
            if out[i]["end_ms"] < out[i]["start_ms"]:
                out[i]["end_ms"] = out[i]["start_ms"]
    out[-1]["end_ms"] = end_ms
    return out


# --------------------------------------------------------------------------
# Timeline assembly
# --------------------------------------------------------------------------

def build_timeline(chapters, clips):
    """Concatenate clips into one PCM track and return (pcm, spans, words, sent_audio)."""
    pcm = array.array("h")
    spans = []
    words_out = []
    sent_audio = {}
    state = {"cursor": 0}

    def place(key, sentence_id, text, chapter_id, unmatched=False):
        clip = clips[key]
        start = state["cursor"]
        end = start + len(clip)
        pcm.extend(clip)
        state["cursor"] = end
        start_ms = samples_to_ms(start)
        end_ms = samples_to_ms(end)
        rel_words = clip_words(clip, text, start_ms, end_ms)
        for w in rel_words:
            entry = {"text": w["text"], "start_ms": w["start_ms"], "end_ms": w["end_ms"]}
            if unmatched:
                entry["unmatched"] = True
            else:
                entry["sentence_id"] = sentence_id
            words_out.append(entry)
        if unmatched:
            spans.append(
                {
                    "kind": "unmatched",
                    "label": "spoken_bridge_between_chapters",
                    "text": text,
                    "start_ms": start_ms,
                    "end_ms": end_ms,
                }
            )
        else:
            spans.append(
                {
                    "kind": "text",
                    "text_id": sentence_id,
                    "chapter_id": chapter_id,
                    "start_ms": start_ms,
                    "end_ms": end_ms,
                }
            )
            sent_audio[sentence_id] = {
                "sentence_id": sentence_id,
                "chapter_id": chapter_id,
                "text": text,
                "start_ms": start_ms,
                "end_ms": end_ms,
                "duration_ms": end_ms - start_ms,
                "words": rel_words,
            }

    def silence(ms, label=None):
        n = ms_to_samples(ms)
        start = state["cursor"]
        pcm.extend(array.array("h", [0]) * n)
        state["cursor"] += n
        start_ms = samples_to_ms(start)
        end_ms = samples_to_ms(state["cursor"])
        if label:
            spans.append({"kind": "gap", "label": label, "start_ms": start_ms, "end_ms": end_ms})
        return start_ms, end_ms

    ch1, ch2 = chapters
    narrated_ch1 = [s for s in ch1["sentences"] if s["narrated"]]
    for i, sent in enumerate(narrated_ch1):
        place(sent["id"], sent["id"], sent["text"], ch1["id"])
        if i < len(narrated_ch1) - 1:
            silence(PAD_MS)

    # Explicit ~1.2 s silent gap, then the spoken (unmatched) bridge.
    silence(GAP_MS, label="silent_gap_before_bridge")
    place(BRIDGE_KEY, None, BRIDGE_TEXT, None, unmatched=True)
    silence(AFTER_BRIDGE_MS, label="silent_gap_after_bridge")

    narrated_ch2 = [s for s in ch2["sentences"] if s["narrated"]]
    for i, sent in enumerate(narrated_ch2):
        place(sent["id"], sent["id"], sent["text"], ch2["id"])
        if i < len(narrated_ch2) - 1:
            silence(PAD_MS)
    silence(TAIL_MS)

    return pcm, spans, words_out, sent_audio


# --------------------------------------------------------------------------
# EPUB 3 + Media Overlays
# --------------------------------------------------------------------------

def xml_chapter(ch):
    paras = []
    for para in ch["paragraphs"]:
        spans = " ".join(
            '<span id="%s" class="sentence">%s</span>' % (s["id"], esc(s["text"])) for s in para
        )
        paras.append("      <p>%s</p>" % spans)
    body = "\n".join(paras)
    return (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        "<!DOCTYPE html>\n"
        '<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops"'
        ' xml:lang="en" lang="en">\n'
        "  <head>\n"
        '    <meta charset="utf-8"/>\n'
        "    <title>%s</title>\n"
        '    <link rel="stylesheet" type="text/css" href="style.css"/>\n'
        "  </head>\n"
        "  <body>\n"
        '    <section epub:type="chapter" role="doc-chapter" aria-labelledby="%s-title">\n'
        '      <h1 id="%s-title"><small class="chapter-label">Chapter %d</small>%s</h1>\n'
        "%s\n"
        "    </section>\n"
        "  </body>\n"
        "</html>\n"
    ) % (
        esc(ch["title"]),
        ch["id"],
        ch["id"],
        ch["number"],
        esc(ch["title"]),
        body,
    )


def xml_nav():
    items = "\n".join(
        '        <li><a href="%s.xhtml">%s</a></li>' % (ch["id"], esc(ch["title"])) for ch in STORY
    )
    return (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        "<!DOCTYPE html>\n"
        '<html xmlns="http://www.w3.org/1999/xhtml" xmlns:epub="http://www.idpf.org/2007/ops"'
        ' xml:lang="en" lang="en">\n'
        "  <head>\n"
        '    <meta charset="utf-8"/>\n'
        "    <title>Contents</title>\n"
        '    <link rel="stylesheet" type="text/css" href="style.css"/>\n'
        "  </head>\n"
        "  <body>\n"
        '    <nav epub:type="toc" id="toc" role="doc-toc">\n'
        "      <h1>Contents</h1>\n"
        "      <ol>\n"
        "%s\n"
        "      </ol>\n"
        "    </nav>\n"
        "  </body>\n"
        "</html>\n"
    ) % items


def xml_smil(ch, sent_audio):
    pars = []
    for i, sent in enumerate(ch["sentences"]):
        audio = sent_audio.get(sent["id"])
        if audio is None:
            continue  # deliberately un-narrated sentence: no <par>
        pars.append(
            '      <par id="par-%s">\n'
            '        <text src="../%s.xhtml#%s"/>\n'
            '        <audio src="../audio/narration.mp3" clipBegin="%s" clipEnd="%s"/>\n'
            "      </par>"
            % (
                sent["id"],
                ch["id"],
                sent["id"],
                smil_clock(audio["start_ms"]),
                smil_clock(audio["end_ms"]),
            )
        )
    return (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        '<smil xmlns="http://www.w3.org/ns/SMIL" xmlns:epub="http://www.idpf.org/2007/ops" version="3.0">\n'
        "  <body>\n"
        '    <seq id="seq-%s" epub:textref="../%s.xhtml">\n' % (ch["id"], ch["id"])
        + "\n".join(pars)
        + "\n    </seq>\n"
        "  </body>\n"
        "</smil>\n"
    )


def xml_opf(chapters, sent_audio, audio_duration_ms):
    metadata = [
        '    <dc:identifier id="pub-id">urn:uuid:%s</dc:identifier>' % BOOK_UUID,
        '    <dc:title id="title">%s</dc:title>' % esc(BOOK_TITLE),
        '    <meta refines="#title" property="title-type">main</meta>',
        "    <dc:language>%s</dc:language>" % BOOK_LANGUAGE,
        '    <dc:creator id="creator">%s</dc:creator>' % esc(BOOK_AUTHOR),
        '    <meta refines="#creator" property="role" scheme="marc:relators">aut</meta>',
        "    <dc:publisher>%s</dc:publisher>" % esc(BOOK_AUTHOR),
        "    <dc:rights>CC0 1.0 Universal (public domain dedication)</dc:rights>",
        "    <dc:description>An original two-chapter read-along fixture with EPUB 3 Media Overlays,"
        " synthesized narration, and word-level timing data. Dedicated to the public domain under CC0.</dc:description>",
        '    <meta property="dcterms:modified">%s</meta>' % BOOK_MODIFIED,
        '    <meta property="schema:accessMode">textual</meta>',
        '    <meta property="schema:accessMode">auditory</meta>',
        '    <meta property="schema:accessibilityFeature">synchronizedAudioText</meta>',
        '    <meta property="schema:accessibilityHazard">none</meta>',
    ]
    manifest = [
        '    <item id="nav" href="nav.xhtml" media-type="application/xhtml+xml" properties="nav"/>',
        '    <item id="css" href="style.css" media-type="text/css"/>',
    ]
    spine = []
    total_overlay_ms = 0
    for ch in chapters:
        idx = ch["number"]
        manifest.append(
            '    <item id="%s" href="%s.xhtml" media-type="application/xhtml+xml" media-overlay="overlay%d"/>'
            % (ch["id"], ch["id"], idx)
        )
        manifest.append(
            '    <item id="overlay%d" href="overlays/%s.smil" media-type="application/smil+xml"/>'
            % (idx, ch["id"])
        )
        spine.append('    <itemref idref="%s"/>' % ch["id"])
        clip_start = min(sent_audio[s["id"]]["start_ms"] for s in ch["sentences"] if s["id"] in sent_audio)
        clip_end = max(sent_audio[s["id"]]["end_ms"] for s in ch["sentences"] if s["id"] in sent_audio)
        overlay_ms = clip_end - clip_start
        total_overlay_ms += overlay_ms
        metadata.append(
            '    <meta property="media:duration" refines="#overlay%d">%s</meta>' % (idx, smil_clock(overlay_ms))
        )
    metadata.append('    <meta property="media:duration">%s</meta>' % smil_clock(total_overlay_ms))
    manifest.append('    <item id="audio" href="audio/narration.mp3" media-type="audio/mpeg"/>')

    return (
        '<?xml version="1.0" encoding="UTF-8"?>\n'
        '<package xmlns="http://www.idpf.org/2007/opf" version="3.0" unique-identifier="pub-id"'
        ' xml:lang="en" prefix="media: http://www.idpf.org/epub/vocab/overlays/# schema: http://schema.org/">\n'
        '  <metadata xmlns:dc="http://purl.org/dc/elements/1.1/">\n'
        + "\n".join(metadata)
        + "\n  </metadata>\n"
        "  <manifest>\n"
        + "\n".join(manifest)
        + "\n  </manifest>\n"
        "  <spine>\n"
        + "\n".join(spine)
        + "\n  </spine>\n"
        "</package>\n"
    )


CONTAINER_XML = (
    '<?xml version="1.0" encoding="UTF-8"?>\n'
    '<container version="1.0" xmlns="urn:oasis:names:tc:opendocument:xmlns:container">\n'
    "  <rootfiles>\n"
    '    <rootfile full-path="OEBPS/package.opf" media-type="application/oebps-package+xml"/>\n'
    "  </rootfiles>\n"
    "</container>\n"
)


def write_epub(path: Path, chapters, sent_audio, audio_duration_ms, mp3_path: Path):
    entries = [
        ("mimetype", b"application/epub+zip", zipfile.ZIP_STORED),
        ("META-INF/container.xml", CONTAINER_XML.encode("utf-8"), zipfile.ZIP_DEFLATED),
        ("OEBPS/package.opf", xml_opf(chapters, sent_audio, audio_duration_ms).encode("utf-8"), zipfile.ZIP_DEFLATED),
        ("OEBPS/nav.xhtml", xml_nav().encode("utf-8"), zipfile.ZIP_DEFLATED),
        ("OEBPS/style.css", CSS.encode("utf-8"), zipfile.ZIP_DEFLATED),
    ]
    for ch in chapters:
        entries.append(
            ("OEBPS/%s.xhtml" % ch["id"], xml_chapter(ch).encode("utf-8"), zipfile.ZIP_DEFLATED)
        )
        entries.append(
            (
                "OEBPS/overlays/%s.smil" % ch["id"],
                xml_smil(ch, sent_audio).encode("utf-8"),
                zipfile.ZIP_DEFLATED,
            )
        )
    with zipfile.ZipFile(path, "w") as zf:
        for name, data, compress in entries:
            info = zipfile.ZipInfo(name, date_time=ZIP_DATE)
            info.compress_type = compress
            info.external_attr = 0o644 << 16
            info.create_system = 3
            zf.writestr(info, data)
        info = zipfile.ZipInfo("OEBPS/audio/narration.mp3", date_time=ZIP_DATE)
        info.compress_type = zipfile.ZIP_DEFLATED
        info.external_attr = 0o644 << 16
        info.create_system = 3
        zf.writestr(info, mp3_path.read_bytes())


# --------------------------------------------------------------------------
# words.json and storyteller_sample.json
# --------------------------------------------------------------------------

def build_words_document(chapters, spans, words_out, duration_ms):
    """words[] follows {"text", "start_ms", "end_ms"}; extras are additive:
    normal words carry "sentence_id"; bridge words carry "unmatched": true.
    "spans" mirrors the cue-table view (text / gap / unmatched)."""
    return {
        "book": {"id": BOOK_ID, "title": BOOK_TITLE, "language": BOOK_LANGUAGE},
        "audio": {
            "file": "narration.mp3",
            "sample_rate": SAMPLE_RATE,
            "channels": CHANNELS,
            "bitrate_kbps": int(MP3_BITRATE.rstrip("k")),
        },
        "duration_ms": duration_ms,
        "unmatched_epub_sentences": [
            s["id"] for ch in chapters for s in ch["sentences"] if not s["narrated"]
        ],
        "spans": spans,
        "words": words_out,
    }


def round_s(ms: int) -> float:
    return round(ms / 1000.0, 3)


def build_storyteller(chapters, sent_audio, bridge_span, bridge_words, duration_ms):
    """Storyteller / ghost-story style transcription document.

    Shape (all times in seconds, offsets are UTF-16 code units into "transcript"):
      {"transcript": str,
       "timeline": [{"type": "sentence", "text", "startTime", "endTime",
                     "startOffsetUtf16", "endOffsetUtf16", "confidence",
                     "timeline": [{"type": "word", "text", "startTime", "endTime",
                                   "startOffsetUtf16", "endOffsetUtf16", "confidence"}]}]}
    Narrated EPUB sentences and the unmatched spoken bridge appear here; the
    un-narrated EPUB sentence (s2-3) does not.
    """
    raw = []  # (text, start_ms, end_ms, [word dicts with start_ms/end_ms])
    for ch in chapters:
        for sent in ch["sentences"]:
            audio = sent_audio.get(sent["id"])
            if audio is None:
                continue
            raw.append((sent["text"], audio["start_ms"], audio["end_ms"], audio["words"]))
        if ch["id"] == BRIDGE_AFTER_CHAPTER:
            raw.append((BRIDGE_TEXT, bridge_span["start_ms"], bridge_span["end_ms"], bridge_words))

    transcript = " ".join(item[0] for item in raw)
    timeline = []
    cursor = 0
    for text, start_ms, end_ms, words in raw:
        if " ".join(w["text"] for w in words) != text:
            raise RuntimeError("word split does not rejoin to sentence text: %r" % text)
        sent_start = cursor
        sent_end = cursor + len(text)
        word_entries = []
        wcursor = sent_start
        for w in words:
            w_start = wcursor
            w_end = wcursor + len(w["text"])
            word_entries.append(
                {
                    "type": "word",
                    "text": w["text"],
                    "startTime": round_s(w["start_ms"]),
                    "endTime": round_s(w["end_ms"]),
                    "startOffsetUtf16": w_start,
                    "endOffsetUtf16": w_end,
                    "confidence": 1.0,
                }
            )
            wcursor = w_end + 1
        timeline.append(
            {
                "type": "sentence",
                "text": text,
                "startTime": round_s(start_ms),
                "endTime": round_s(end_ms),
                "startOffsetUtf16": sent_start,
                "endOffsetUtf16": sent_end,
                "confidence": 1.0,
                "timeline": word_entries,
            }
        )
        cursor = sent_end + 1
    return {
        "transcript": transcript,
        "timeline": timeline,
        "language": BOOK_LANGUAGE,
        "audioFile": "narration.mp3",
        "duration": round_s(duration_ms),
    }


# --------------------------------------------------------------------------
# Main
# --------------------------------------------------------------------------

def main(argv=None):
    ap = argparse.ArgumentParser(
        description='Regenerate "The Lantern Keeper" CC0 read-along fixture.'
    )
    ap.add_argument("--out-dir", default=str(Path(__file__).resolve().parent / "src"),
                    help="output directory (default: fixture/src)")
    ap.add_argument("--voice", default=None,
                    help="macOS `say` voice (default: %s, falling back to another English voice)" % DEFAULT_VOICE)
    ap.add_argument("--rate", type=int, default=DEFAULT_RATE,
                    help="speaking rate in words per minute for `say -r` (default: %d)" % DEFAULT_RATE)
    ap.add_argument("--wav-dir", default=None,
                    help="use pre-existing clips <sentence-id>.wav / bridge.wav from DIR instead of `say`")
    ap.add_argument("--mp3-bitrate", default=MP3_BITRATE,
                    help="MP3 bitrate for libmp3lame (default: %s)" % MP3_BITRATE)
    ap.add_argument("--keep-temp", action="store_true",
                    help="keep per-clip WAVs and intermediate files under fixture/.tmp/")
    args = ap.parse_args(argv)

    script_dir = Path(__file__).resolve().parent
    out_dir = Path(args.out_dir).resolve()
    out_dir.mkdir(parents=True, exist_ok=True)
    tmp_root = script_dir / ".tmp"
    tmp_root.mkdir(parents=True, exist_ok=True)
    tmp = Path(tempfile.mkdtemp(prefix="regen-", dir=str(tmp_root)))
    wav_dir = Path(args.wav_dir).resolve() if args.wav_dir else None

    try:
        chapters, by_id, ordered = build_book()

        voice = None
        if wav_dir is None:
            voice = resolve_voice(args.voice or DEFAULT_VOICE, args.voice is not None)
            synth_desc = "voice=%r, rate=%d wpm" % (voice, args.rate)
        else:
            synth_desc = "pre-synthesized WAV clips from %s" % wav_dir

        # 1. Synthesize (or load) one clip per narrated sentence plus the bridge.
        clips = {}
        for sent in ordered:
            if not sent["narrated"]:
                continue
            clips[sent["id"]] = synthesize_clip(sent["id"], sent["text"], wav_dir, voice, args.rate, tmp)
        clips[BRIDGE_KEY] = synthesize_clip(BRIDGE_KEY, BRIDGE_TEXT, wav_dir, voice, args.rate, tmp)

        # 2. Lay out the single PCM track, measure sentence and word timings.
        pcm, spans, words_out, sent_audio = build_timeline(chapters, clips)
        duration_ms = samples_to_ms(len(pcm))
        wav_path = tmp / "narration.wav"
        write_wav(wav_path, pcm)
        if args.keep_temp:
            write_wav(tmp / "narration.laidout.wav", pcm)

        # 3. Encode MP3, decode it again, and require bit-exact sample count so
        #    the measured timeline is the decoded MP3 clock (gapless LAME info).
        mp3_path = out_dir / "narration.mp3"
        run(["ffmpeg", "-v", "error", "-y", "-i", str(wav_path), "-map_metadata", "-1",
             "-ar", str(SAMPLE_RATE), "-ac", str(CHANNELS), "-c:a", "libmp3lame",
             "-b:a", args.mp3_bitrate, "-id3v2_version", "3",
             "-metadata", "title=%s" % BOOK_TITLE,
             "-metadata", "artist=%s (CC0)" % BOOK_AUTHOR,
             str(mp3_path)])
        decoded_path = tmp / "decoded.wav"
        run(["ffmpeg", "-v", "error", "-y", "-i", str(mp3_path), "-ar", str(SAMPLE_RATE),
             "-ac", str(CHANNELS), "-c:a", "pcm_s16le", str(decoded_path)])
        decoded = read_wav(decoded_path)
        if len(decoded) != len(pcm):
            raise RuntimeError(
                "MP3 round-trip changed the sample count (%d decoded vs %d source); "
                "timings would drift" % (len(decoded), len(pcm))
            )

        # 4. EPUB 3 with Media Overlays (embeds the same MP3 bytes).
        write_epub(out_dir / "the-lantern-keeper.epub", chapters, sent_audio, duration_ms, mp3_path)

        # 5. words.json
        words_doc = build_words_document(chapters, spans, words_out, duration_ms)
        (out_dir / "words.json").write_text(json_text(words_doc), encoding="utf-8", newline="\n")

        # 6. storyteller_sample.json
        bridge_span = next(s for s in spans if s["kind"] == "unmatched")
        bridge_words = [w for w in words_out if w.get("unmatched")]
        storyteller_doc = build_storyteller(
            chapters, sent_audio, bridge_span, bridge_words, duration_ms
        )
        (out_dir / "storyteller_sample.json").write_text(
            json_text(storyteller_doc), encoding="utf-8", newline="\n"
        )

        # Report
        print("wrote fixture to %s (%s)" % (out_dir, synth_desc))
        print("duration_ms=%d (%d samples @ %d Hz, %d channels)" % (duration_ms, len(pcm), SAMPLE_RATE, CHANNELS))
        for span in spans:
            if span["kind"] == "text":
                label = span["text_id"]
            elif span["kind"] == "unmatched":
                label = "UNMATCHED %r" % span["text"]
            else:
                label = "gap (%s)" % span["label"]
            print("  %-34s %6d..%-6d (%5d ms)" % (
                label, span["start_ms"], span["end_ms"], span["end_ms"] - span["start_ms"]))
        for ch in chapters:
            for sent in ch["sentences"]:
                if sent["id"] not in sent_audio:
                    print("  %-34s NOT NARRATED (EPUB only)" % sent["id"])
        print("words=%d (unmatched bridge words=%d)" % (len(words_out), len(bridge_words)))
    finally:
        if args.keep_temp:
            print("kept temp dir: %s" % tmp)
        else:
            shutil.rmtree(tmp, ignore_errors=True)
            try:
                tmp_root.rmdir()
            except OSError:
                pass
    return 0


if __name__ == "__main__":
    try:
        sys.exit(main())
    except (RuntimeError, ValueError, FileNotFoundError, OSError) as exc:
        print("error: %s" % exc, file=sys.stderr)
        sys.exit(1)
