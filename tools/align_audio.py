#!/usr/bin/env python3
"""Build one offline ReadAlong package from a DRM-free EPUB and audiobook."""
from __future__ import annotations

import argparse
from bisect import bisect_left
from collections import Counter, defaultdict
from dataclasses import replace
from difflib import SequenceMatcher
import hashlib
import json
from pathlib import Path
import re
import subprocess
import sys
import tempfile
import zipfile

if __package__:
    from . import stream_prep
else:
    import stream_prep

sys.path.insert(0, str(Path(__file__).resolve().parents[1] / "host"))
import readalong_pack as hp


SMALL = ("zero one two three four five six seven eight nine ten eleven twelve "
         "thirteen fourteen fifteen sixteen seventeen eighteen nineteen").split()
TENS = "zero ten twenty thirty forty fifty sixty seventy eighty ninety".split()
NUMBERS = frozenset(SMALL + TENS + ["hundred", "thousand", "million", "billion", "percent"])
DENOMINATORS = dict(zip(
    "half third fourth fifth sixth seventh eighth ninth tenth eleventh twelfth".split(), SMALL[2:13]))
DENOMINATORS["quarter"] = "four"
CALLOUT = re.compile(
    r"\b(?:fig(?:ure)?s?\.?|tables?)\s+\d+(?:[.\-–]\d+)*[a-z]?"
    r"(?:\s*(?:and|&|to|[-–])\s*\d+(?:[.\-–]\d+)*[a-z]?)*\b", re.I)
NOTE = re.compile(r"""(?<=[a-zA-Z][.!?,;:])(?:[”"’'])?\d{1,3}(?=\s|$)|\[\d{1,3}\]""")
OPERATORS = str.maketrans({"=": " equals ", "×": " times ", "÷": " divided by ",
                           "+": " plus ", "−": " minus ", "±": " plus or minus ",
                           "≤": " less than or equal to ", "≥": " greater than or equal to ",
                           "≠": " not equal to ", "√": " square root "})


def quantity_text(text):
    """Punctuation can specify a quantity. Expand it before tokenization."""
    text = text.translate(OPERATORS)
    text = re.sub(r"(?<=\d)\s*/\s*(?=\d)", " over ", text)
    if not any(c.isdigit() for c in text) and "per cent" not in text.casefold():
        return text
    text = re.sub(r"\b\d{1,3}(?:,\d{3})+\b", lambda m: m[0].replace(",", ""), text)
    text = re.sub(r"(?<=\d)\s*%", " percent ", text)
    text = re.sub(r"\bper cent\b", "percent", text, flags=re.I)
    return re.sub(r"\b(\d+)\.(\d+)\b", lambda m: m[1] + " point " + " ".join(m[2]), text)


def cardinal(n):
    if n < 20:
        return [SMALL[n]]
    if n < 100:
        return [TENS[n // 10]] + ([SMALL[n % 10]] if n % 10 else [])
    for unit, word in ((1_000_000_000, "billion"), (1_000_000, "million"),
                       (1_000, "thousand"), (100, "hundred")):
        if n >= unit:
            before, after = divmod(n, unit)
            return cardinal(before) + [word] + (cardinal(after) if after else [])


def spoken_words(text, english=True):
    """Use cardinal forms in prose only. Keep the published text and IDs intact."""
    if english:
        text = quantity_text(text)
    tokens = hp.norm_words(text.replace("’", "").replace("'", ""))
    if not english:
        return tokens
    result = []
    for token in tokens:
        if re.fullmatch(r"0|[1-9][0-9]{0,11}", token):
            n = int(token)
            if 1100 <= n < 2000 and n % 100 >= 10:
                result.extend(cardinal(n // 100) + cardinal(n % 100))
            else:
                result.extend(cardinal(n))
        else:
            result.append(token)
    return result


def narration_text(text, spoken_labels):
    """Ignore silent editorial references, preserving prose and its quantities."""
    text = NOTE.sub(" ", text)

    def keep_if_read(match):
        label = match.group()
        return label if tuple(spoken_words(label)[:2]) in spoken_labels else " "

    return CALLOUT.sub(keep_if_read, text)


def quantities_agree(printed, heard, english):
    """Allow a lone recognition error in anchored prose, never competing values."""
    def numbers(tokens):
        result = []
        previous = None
        for t in tokens:
            if english and previous == "one" and t in DENOMINATORS:
                result.extend(("over", DENOMINATORS[t]))
                previous = t
                continue
            operator = previous in NUMBERS and t in ("point", "plus", "minus", "over", "times", "divided")
            if t.isdigit() or (english and (t in NUMBERS or operator)):
                result.append(t)
            previous = t
        return result

    print_values, spoken_values = numbers(printed), numbers(heard)
    if print_values == spoken_values:
        return True
    if (not english or min(len(printed), len(heard)) < 7 or
            abs(len(print_values) - len(spoken_values)) != 1):
        return False
    longer, shorter = sorted((print_values, spoken_values), key=len, reverse=True)
    if not any(longer[:k] + longer[k+1:] == shorter for k in range(len(longer))):
        return False
    # "to" / "two" and similar transcriptions sound alike. A different
    # printed and spoken number is always a conflict, even on a long line.
    match = SequenceMatcher(None, printed, heard, autojunk=False)
    if match.ratio() < .90:
        return False
    sounds = {"one": ("a", "an", "won"), "two": ("to", "too"), "four": ("for",),
              "eight": ("ate",), "zero": ("oh",)}
    for kind, i, j, a, b in match.get_opcodes():
        if kind == "equal":
            continue
        left, right = printed[i:j], heard[a:b]
        if numbers(left) == numbers(right):
            continue
        # A compound such as "everyone" can be transcribed as two words.
        if min(len(left), len(right)) == 1 and "".join(left) == "".join(right):
            continue
        if len(left) == len(right) == 1 and (left[0] in sounds.get(right[0], ()) or
                                            right[0] in sounds.get(left[0], ())):
            continue
        if (left and right) or list(left or right) != ["one"] or i < 3 or len(printed) - j < 3:
            return False
    return True


def excluded(text, english=False):
    """An equation or a detached marker cannot advance the prose cursor."""
    if re.search(r"[∫∑^]", text) or re.fullmatch(r"\[(?:Image|Figure) .+\]", text.strip()):
        return "equation_or_marker"
    if re.search(r"[=√±≤≥≠×÷]|\d\s*[+*/−]\s*\d", text):
        # Give an inline expression the context of the surrounding prose.
        # A bare formula or a line of variable names has no such evidence.
        if not english or len(re.findall(r"\b[a-zA-Z]{2,}\b", text)) < 4:
            return "equation_or_marker"
    if not any(c.isalpha() for c in text):
        return "standalone_number_or_symbol"
    if english:
        text = quantity_text(text)
    if re.search(r"\d[.,:]\d|[−-]\d|\d\s*%", text):
        return "complex_number"
    return None


def unused_speech(sentences, spoken, pairs, windows):
    """Yield up to four uninterrupted caption fragments inside a known chapter."""
    ordered = sorted(pairs, key=lambda p: p[1])
    for left, right in zip(ordered, ordered[1:]):
        chapter = sentences[left[0]].chapter_idx
        if sentences[right[0]].chapter_idx != chapter:
            continue
        for a in range(left[2] + 1, right[1]):
            words = ()
            for b in range(a, min(right[1], a + 4)):
                if not spoken[b] or (b > a and windows and
                        windows[b].start_ms - windows[b-1].end_ms >= hp.PAUSE_SPLIT_MS):
                    break
                words += tuple(spoken[b])
                yield chapter, a, b, words


def exact_asides(sentences, printed, spoken, pairs, windows=None):
    """A narrator may read a boxed aside out of print order within a chapter."""
    # Tables of contents and indexes often repeat prose from another
    # chapter. Only the chapter enclosing this gap can own the highlight.
    keys = [(s.chapter_idx, tuple(words)) for s, words in zip(sentences, printed)]
    targets = Counter(keys)
    remaining = {key: i for i, key in enumerate(keys)
                 if targets[key] == 1 and len(key[1]) >= 3 and len("".join(key[1])) >= 12}
    for i, *_ in pairs:
        remaining.pop(keys[i], None)
    # Count all occurrences, including those already used by another
    # sentence. A phrase in an unrelated chapter is not ambiguous here.
    if not pairs or not remaining:
        return
    readings = Counter()
    pos = 0
    for j, words in enumerate(spoken):
        while pos + 1 < len(pairs) and pairs[pos+1][1] <= j:
            pos += 1
        readings[sentences[pairs[pos][0]].chapter_idx, tuple(words)] += 1
    found = []
    for chapter, a, b, words in unused_speech(sentences, spoken, pairs, windows):
        key = chapter, words
        elsewhere = readings[key] - (1 if a == b else 0)
        if key in remaining and not elsewhere:
            found.append((remaining[key], a, b, 1.0))
    ids = Counter(p[0] for p in found)
    usage = Counter(j for _, a, b, _ in found for j in range(a, b+1))
    for p in found:
        if ids[p[0]] == 1 and all(usage[j] == 1 for j in range(p[1], p[2]+1)):
            yield p


def between_anchors(sentences, printed, spoken, windows, pairs, english):
    """Bound a second look at fragmented or differently spelled narration."""
    for left, right in zip(pairs, pairs[1:]):
        if (left[0] + 1 >= right[0] or left[2] + 1 >= right[1]
                or sentences[left[0]].chapter_idx != sentences[right[0]].chapter_idx):
            continue
        options = []
        for i in range(left[0] + 1, right[0]):
            target = printed[i]
            if not target:
                continue
            letters = "".join(target)
            for a in range(left[2] + 1, right[1]):
                words = []
                for b in range(a, right[1]):
                    if not spoken[b] or (b > a and
                            windows[b].start_ms - windows[b-1].end_ms >= hp.PAUSE_SPLIT_MS):
                        break
                    words.extend(spoken[b])
                    heard = "".join(words)
                    if len(heard) > 1.36 * len(letters):
                        break
                    if len(letters) > 1.36 * len(heard) or not quantities_agree(target, words, english):
                        continue
                    # Word boundaries are unreliable for compounds and
                    # contractions. Compare spelling too, only in this gap.
                    if (len(letters) < 10 or len(target) < 2) and letters != heard:
                        continue
                    score = SequenceMatcher(None, letters, heard, autojunk=False).ratio()
                    if score >= .85 and (score >= .95 or hp._pair_score(target, words)):
                        options.append((score, i, a, b))
        chosen = []
        for score, i, a, b in sorted(options, reverse=True):
            if any(not ((i < x and b < y) or (i > x and a > z)) for x, y, z in chosen):
                continue
            if any(abs(score - other) < .05 and
                   ((i == x and (b < y or a > z)) or (i != x and a <= z and b >= y))
                   for other, x, y, z in options):
                continue
            chosen.append((i, a, b))
            yield (i, a, b, score)


def moved_prose(sentences, printed, spoken, windows, pairs, english):
    """Recover a relocated passage with minor ASR errors and two matching ends."""
    taken = {i for i, *_ in pairs}
    by_phrase = defaultdict(set)
    for i, words in enumerate(printed):
        if i not in taken and len(words) >= 6:
            for k in range(len(words) - 2):
                by_phrase[sentences[i].chapter_idx, tuple(words[k:k+3])].add(i)
    found = []
    for chapter, a, b, words in unused_speech(sentences, spoken, pairs, windows):
        candidates = set()
        for k in range(len(words) - 2):
            candidates.update(by_phrase.get((chapter, words[k:k+3]), ()))
        for i in candidates:
            line = printed[i]
            if not quantities_agree(line, words, english):
                continue
            sm = SequenceMatcher(None, line, words, autojunk=False)
            if sm.ratio() < .80:
                continue
            blocks = sm.get_matching_blocks()
            first, tail = blocks[0], blocks[-2]
            if (max(first.a, first.b) <= 1 and len(line)-tail.a-tail.size <= 1
                    and len(words)-tail.b-tail.size <= 1):
                found.append((i, a, b, sm.ratio()))
    for i, a, b, score in found:
        if not any(s > score - .05 and (i == x or (a <= z and b >= y))
                   and (i, a, b) != (x, y, z) for x, y, z, s in found):
            yield i, a, b, score


def word_stream(rows):
    text, boundaries = [], set()
    for words in rows:
        boundaries.add(len(text))
        text.extend(words or [None])
    boundaries.add(len(text))
    return text, boundaries


def phrase_index(rows, length, *, agree_on_breaks=False):
    """A repeated quote may establish punctuation but never a unique location."""
    text, boundaries = word_stream(rows)
    unique = {}
    for i in range(len(text) - length + 1):
        phrase = tuple(text[i:i + length])
        if None in phrase:
            continue
        if phrase not in unique:
            unique[phrase] = i
        elif unique[phrase] is not None:
            prev = unique[phrase]
            if not agree_on_breaks or any((prev+k in boundaries) != (i+k in boundaries)
                                          for k in range(length+1)):
                unique[phrase] = None
    return unique, boundaries, text


def split_at(window, tokens, cuts, english):
    """Retain the recorded edges of words. Only interpolate inside a subtitle."""
    if not cuts:
        return [(window, tokens)]
    parts = window.parts or [window]
    first = count = 0
    start = end = window.start_ms
    result = []
    for part in parts:
        words = spoken_words(part.text, english)
        if not words:
            continue
        if words != tokens[count:count + len(words)]:
            return [(window, tokens)]
        for k in range(len(words)):
            if count + k not in cuts:
                continue
            if k == 0:
                a, b = min(end, part.start_ms), part.start_ms
            else:
                frac = len(" ".join(words[:k])) / len(" ".join(words))
                a = b = part.start_ms + round(frac * (part.end_ms - part.start_ms))
            if a - start < 100 or window.end_ms - b < 100:
                continue
            left = tokens[first:count+k]
            result.append((hp.Window(" ".join(left), left, start, a), left))
            first, start = count + k, b
        count += len(words)
        end = part.end_ms
    if count != len(tokens) or not result:
        return [(window, tokens)]
    tail = tokens[first:]
    result.append((hp.Window(" ".join(tail), tail, start, window.end_ms), tail))
    return result


def sentence_windows(printed, windows, spoken, english):
    """Transfer breaks only when all printed occurrences agree on their position."""
    width = 5
    book, boundaries, text = phrase_index(printed, width, agree_on_breaks=True)
    speech, edges = word_stream(spoken)
    cuts, joins = set(), set()
    previous = None
    for j in range(len(speech) - width + 1):
        i = book.get(tuple(speech[j:j+width]))
        if i is None:
            continue
        # Short recognition errors can hide the break between two matched
        # phrases. Use equal offsets for substitutions. After an insertion
        # or omission, transfer only the breaks touching matching words.
        if previous:
            prev_i, prev_j = previous
            p0, s0 = prev_i + width, prev_j + width
            if (0 < i-p0 <= 12 and 0 < j-s0 <= 12 and
                    None not in text[p0:i] and None not in speech[s0:j]):
                if i-p0 == j-s0 <= 3:
                    blocks = [(0, 0, i-p0)]
                else:
                    blocks = SequenceMatcher(None, text[p0:i], speech[s0:j]).get_matching_blocks()[:-1]
                for x, y, size in blocks:
                    for k in range(size + 1):
                        if p0+x+k in boundaries:
                            cuts.add(s0+y+k)
                        elif 0 < k < size and s0+y+k in edges:
                            joins.add(s0+y+k)
        previous = i, j
        for k in range(width + 1):
            if i + k in boundaries:
                cuts.add(j + k)
            elif 2 <= k <= width - 2 and j + k in edges:
                joins.add(j + k)
    result = []
    pos = 0
    for window, tokens in zip(windows, spoken):
        inside = {k for k in range(1, len(tokens)) if pos + k in cuts}
        parts = split_at(window, tokens, inside, english)
        if (pos in joins and pos not in cuts and result
                and window.start_ms - result[-1][0].end_ms < hp.PAUSE_SPLIT_MS):
            prev, left = result.pop()
            first, right = parts[0]
            text = left + right
            parts[0] = (hp.Window(" ".join(text), text, prev.start_ms, first.end_ms), text)
        result.extend(parts)
        pos += max(1, len(tokens))
    return [w for w, _ in result], [t for _, t in result]


def spoken_list_items(sentences, printed, spoken):
    """Split a spoken list number from the opening words of its item."""
    labels = {}
    for i, s in enumerate(sentences[:-1]):
        if (not re.fullmatch(r"[0-9]{1,3}\.", s.text)
                or sentences[i+1].chapter_idx != s.chapter_idx or len(printed[i+1]) < 3):
            continue
        labels[i] = spoken_words(s.text)
    if not labels:
        return {}
    index, _, _ = phrase_index(spoken, 4)
    confirmed = {}
    for i, words in labels.items():
        if index.get(tuple((words + printed[i+1])[:4])) is not None:
            printed[i] = words
            confirmed[i] = words
    return confirmed


def repeated_readings(sentences, repeated, spoken, windows, pairs, english):
    """One-word repeats and list numbers need both neighbours to identify them."""
    ranges = {i: (a, b) for i, a, b, _ in pairs}
    used = {j for a, b in ranges.values() for j in range(a, b+1)}
    found = {}
    for i, sentence in enumerate(sentences):
        if i in ranges:
            continue
        words = repeated.get(i)
        if not words and english and re.fullmatch(r"[0-9]{1,3}\.", sentence.text):
            words = spoken_words(sentence.text)
        if not words:
            continue
        neighbours = defaultdict(list)
        for k in (i - 1, i + 1):
            if k in ranges and sentences[k].chapter_idx == sentences[i].chapter_idx:
                a, b = ranges[k]
                j = b+1 if k < i else a-1
                if 0 <= j < len(windows):
                    gap = (windows[j].start_ms - windows[b].end_ms if k < i else
                           windows[a].start_ms - windows[j].end_ms)
                    neighbours[j].append(gap)
        matches = [j for j, gaps in neighbours.items() if j not in used and spoken[j] == words
                   and ((len(gaps) == 2 and max(gaps) <= 2000)
                        or (i in repeated and len(words) >= 2 and min(gaps) <= hp.PAUSE_SPLIT_MS))]
        if len(matches) == 1:
            found[i] = matches[0]
    claims = Counter(found.values())
    for i, j in found.items():
        if claims[j] == 1:
            yield i, j, j, 1.


def continuous_reading(windows, spoken, a, b, similarity):
    """A short breath may interrupt one sentence without ending the reading."""
    if any(not spoken[j] for j in range(a, b+1)):
        return False
    gap = max((windows[j+1].start_ms - windows[j].end_ms for j in range(a, b)), default=0)
    if gap <= hp.PAUSE_SPLIT_MS:
        return True
    # Across a longer pause, require every word in order and separately
    # credible speech durations. Never bridge a pause with a fuzzy match.
    return (gap <= 1500 and similarity == 1 and
            all(windows[j].end_ms - windows[j].start_ms >= 100 * len(spoken[j])
                for j in range(a, b+1)))


def align(book, windows):
    sentences = hp.build_align_sentences(book)
    if not sentences:
        raise hp.PackError("EPUB has no narratable sentences")
    english = (book.language or "en").lower().split("-")[0] == "en"
    seen = Counter(s.text_id for s in sentences)
    reasons = {}
    printed, spoken = [], []
    repeats = 0
    for w in windows:
        tokens = spoken_words(w.text, english)
        if len(tokens) >= 12 and max(Counter(tokens).values()) * 2 > len(tokens):
            repeats += 1
            tokens = []
        label = english and re.fullmatch(r"[0-9]{1,3}\.?", w.text)
        spoken.append([] if not label and excluded(w.text, english) else tokens)

    spoken_labels = {(a, b) for words in spoken for a, b in zip(words, words[1:])
                     if a in ("figure", "figures", "fig", "figs", "table", "tables")}
    repeated = {}
    for s in sentences:
        text = narration_text(s.text, spoken_labels) if english else s.text
        reason = excluded(text, english)
        words = [] if reason else spoken_words(text, english)
        if not reason and seen[s.text_id] > 1:
            reason = "repeated_text"
            repeated[s.index] = words
            if len(words) < 2:
                words = []
        if reason:
            reasons[s.text_id] = reason
        printed.append(words)

    labels = spoken_list_items(sentences, printed, spoken) if english else {}
    windows, spoken = sentence_windows(printed, windows, spoken, english)
    # Keep detached numbers out of the global match. The same number may
    # occur in different chapters or in unrelated technical prose.
    for i in labels.keys() | repeated.keys():
        printed[i] = []

    pairs = []
    for i, a, b, similarity in hp.match_windows(printed, spoken):
        # Short matches must be exact.
        if (similarity < (1 if len(printed[i]) < 5 else .72)
                or not continuous_reading(windows, spoken, a, b, similarity)):
            reasons[sentences[i].text_id] = "weak_or_discontinuous"
            continue
        if not quantities_agree(printed[i], [t for w in spoken[a:b+1] for t in w], english):
            reasons[sentences[i].text_id] = "number_mismatch"
            continue
        pairs.append((i, a, b, similarity))
    # A single short label on an otherwise silent contents or index page
    # cannot establish a chapter on the playback clock.
    anchors = Counter(sentences[i].chapter_idx for i, *_ in pairs)
    # The contents page can repeat a chapter title verbatim. If its only
    # reading leads directly into that chapter's prose, open the chapter.
    for k, (i, a, b, similarity) in enumerate(pairs[:-1]):
        j, start, *_ = pairs[k+1]
        chapter = sentences[i].chapter_idx
        if (anchors[chapter] == 1 and sentences[j].chapter_idx == chapter + 1
                and sentences[j].chapter_sentence_idx == 1 and start == b + 1
                and printed[i] == printed[j-1]):
            pairs[k] = (j-1, a, b, similarity)
            anchors[chapter + 1] += 1
    pairs = [p for p in pairs if len(printed[p[0]]) >= 3
             or anchors[sentences[p[0]].chapter_idx] > 1 or len(book.chapters) == 1]
    pairs = sorted(pairs + list(between_anchors(sentences, printed, spoken, windows, pairs, english)))
    asides = list(exact_asides(sentences, printed, spoken, pairs, windows))
    pairs.extend(asides)
    pairs.extend(list(repeated_readings(sentences, repeated, spoken, windows, pairs, english)))
    pairs.extend(list(moved_prose(sentences, printed, spoken, windows, pairs, english)))
    starts = {i: a for i, a, _, _ in pairs}
    used = {j for _, a, b, _ in pairs for j in range(a, b+1)}
    for i, words in labels.items():
        j = starts.get(i+1, 0)
        if (j > 0 and j-1 not in used
                and windows[j].start_ms - windows[j-1].end_ms <= hp.PAUSE_SPLIT_MS
                and spoken[j-1] == words and spoken[j][:3] == printed[i+1][:3]):
            pairs.append((i, j-1, j-1, 1.))
    alignment, stats = hp.alignment_from_pairs(book, sentences, windows, pairs)
    stats["exact_recoveries"] = len(asides)
    for s in sentences:
        reasons.setdefault(s.text_id, "no_reliable_match")
    return alignment, reasons, repeats, stats


def score(alignment, reasons, reference=None, tolerance_ms=500, duplicates=None):
    """Count every printed sentence, including silent and repeated prose."""
    cues = [q for ch in alignment["chapters"] for q in ch["cues"]]
    rows = {q["text_id"]: q for q in cues}
    if duplicates is None:
        printed = len(cues) + sum(len(ch.get("unmatched_epub", [])) for ch in alignment["chapters"])
        duplicates = max(0, printed - len(reasons))
    if reference is not None and (not reference or set(reference) - set(reasons)):
        raise hp.PackError("empty timing reference or text IDs from another edition")
    failures = Counter()
    # One printed occurrence per independent clock. A single-interval
    # reference cannot certify a second reading.
    timed_repeats = len(cues) - len(rows) if reference is None else 0
    if duplicates > timed_repeats:
        failures["repeated_text"] += duplicates - timed_repeats
    for tid, reason in reasons.items():
        if tid not in rows:
            failures[reason] += 1
        elif reference is not None:
            if tid not in reference:
                failures["unexpected_highlight"] += 1
            elif any(abs(rows[tid][k] - reference[tid][k]) > tolerance_ms
                     for k in ("start_ms", "end_ms")):
                failures["mistimed"] += 1
    total = len(reasons) + duplicates
    correct = total - sum(failures.values())
    return dict(score_pct=round(100 * correct / total, 2), credited=correct, sentences=total,
                basis="reference" if reference is not None else "transcript_estimate",
                tolerance_ms=tolerance_ms if reference is not None else None,
                failures=dict(sorted(failures.items())))


def playable(alignment):
    """The C reader requires a nonempty audio range for each chapter.

    Keep silent sentences in every narrated chapter. A wholly silent
    chapter has no place on the playback clock. Leave it in the denominator
    and let cmd_pack report it among the skipped spine items.
    """
    return {**alignment, "chapters": [ch for ch in alignment["chapters"] if ch["cues"]]}


def overlay_reference(book, epub, audio):
    """Only trust a publisher clock for the identical recording."""
    if not all(c.media_overlay_id for c in book.chapters):
        return None
    try:
        cues, tracks = hp.parse_smil_overlays(book, str(epub))
    except hp.PackError:
        return None
    if len(tracks) != 1:
        return None
    with zipfile.ZipFile(epub) as archive:
        if tracks[0] not in archive.namelist():
            return None
        digest = hashlib.sha256()
        with archive.open(tracks[0]) as f:
            for block in iter(lambda: f.read(1 << 20), b""):
                digest.update(block)
        if digest.hexdigest() != hp.sha256_file(str(audio)):
            return None
    return {c["text_id"]: c for group in cues.values() for c in group}


def trim_pauses(windows, silences):
    """Split adjoining ASR windows at a nearby measured pause, preserving silence."""
    ends = [b for _, b in silences]
    result = list(windows)
    for j in range(1, len(result)):
        left, right = result[j-1:j+1]
        if right.start_ms - left.end_ms > 200:
            continue
        k = bisect_left(ends, right.start_ms - 350)
        if k == len(ends):
            continue
        start, end = silences[k]
        if (end > right.start_ms + 350 or start < left.start_ms + 120
                or end > right.end_ms - 120 or start > left.end_ms):
            continue
        result[j-1] = replace(left, end_ms=start)
        result[j] = replace(right, start_ms=end)
    return result


def word_windows(entries, limit=None):
    """Rejoin whisper.cpp -sow -ml 1 fragments before splitting sentences."""
    words = []
    for entry in entries:
        raw = entry["text"]
        if not raw.strip() or raw.strip().startswith("[_"):
            continue
        times = hp._get_times_ms(entry, "ASR word")
        if times is None:
            raise hp.PackError("missing ASR word timestamps")
        a, b = times
        if a < 0 or b < a:
            raise hp.PackError("invalid ASR word timestamps")
        if limit is not None:
            if a >= limit:
                break
            b = min(limit, b)
        if words and not raw[0].isspace():
            words[-1].text += raw
            words[-1].end_ms = max(words[-1].end_ms, b)
        elif a < b:
            words.append(hp.TimedWord(raw.strip(), a, b))
    windows = []
    for w in hp._stream_words_to_windows(words):
        # ASR can emit multiple punctuation boundaries at the very same
        # instant. Keep them together instead of inventing an intervening time.
        if windows and windows[-1].start_ms == w.start_ms:
            prev = windows.pop()
            w = hp.Window(prev.text + " " + w.text, prev.words + w.words,
                          prev.start_ms, max(prev.end_ms, w.end_ms), prev.parts + w.parts)
        windows.append(w)
    return windows


def cached_windows(path):
    if path.suffix.lower() == ".json":
        data = json.loads(path.read_text(encoding="utf-8-sig"))
        entries = data.get("transcription") if isinstance(data, dict) else None
        if (isinstance(entries, list) and entries
                and all(isinstance(e, dict) and isinstance(e.get("text"), str)
                        and len(e["text"].split()) <= 1 and "offsets" in e for e in entries)
                and any(e["text"][:1].isspace() for e in entries)):
            return word_windows(entries)
    # A subtitle line commonly ends mid-sentence. Join consecutive fragments
    # without crossing the same pauses used for word-level input.
    raw = hp.load_transcript(str(path))
    return raw if any(w.parts for w in raw) else hp._stream_words_to_windows(raw)


def transcribe(audio, model, language, duration, work):
    """Bound local decoding to ten minutes of PCM, discarding each chunk."""
    if not model.is_file():
        raise hp.PackError("supply --model with a local whisper.cpp model or --transcript")
    wav = work / "speech.wav"
    result = []
    for offset in range(0, duration, 600000):
        length = min(duration - offset, 600000)
        proc = subprocess.run(["ffmpeg", "-nostdin", "-hide_banner", "-nostats", "-y",
                               "-ss", str(offset / 1000), "-i", str(audio), "-t", str(length / 1000),
                               "-vn", "-ar", "16000", "-ac", "1", "-af",
                               "silencedetect=noise=-40dB:d=0.30", str(wav)],
                              stderr=subprocess.PIPE, text=True, check=True)
        marks = re.findall(r"silence_(?:start|end): ([\d.]+)", proc.stderr)
        quiet = [(round(float(a)*1000), round(float(b)*1000)) for a, b in zip(marks[::2], marks[1::2])]
        output = work / "speech"
        subprocess.run(["whisper-cli", "-ng", "-t", "2", "-m", str(model), "-l", language,
                        "-sow", "-ml", "1", "-ojf", "-of", str(output), str(wav)],
                       check=True, stdout=subprocess.DEVNULL)
        data = json.loads(output.with_suffix(".json").read_text(encoding="utf-8"))
        if language == "auto" and data["transcription"]:
            language = data.get("result", {}).get("language") or "auto"
        for w in trim_pauses(word_windows(data["transcription"], length), quiet):
            parts = [replace(p, start_ms=offset + p.start_ms, end_ms=offset + p.end_ms)
                     for p in w.parts]
            result.append(replace(w, start_ms=offset + w.start_ms, end_ms=offset + w.end_ms, parts=parts))
    return result, language


def build(args):
    epub, audio, out = args.epub, args.audio, args.out
    if out.exists():
        raise hp.PackError("choose a new output directory")
    if audio.suffix.lower() in (".m4p", ".aax", ".aa"):
        raise hp.PackError("DRM-protected audio is not accepted")
    book = hp.read_epub(str(epub))
    if args.language:
        book.language = args.language
    if not any(c.doc.sentences for c in book.chapters):
        raise hp.PackError("EPUB has no narratable sentences")
    if args.book_id:
        book_id = hp.slugify_book_id(args.book_id)
    else:
        try:
            book_id = hp.slugify_book_id(epub.stem)
        except hp.PackError:
            book_id = "book-" + hp.sha256_file(str(epub))[:12]
    duration = hp.resolve_pack_duration(str(audio), None)
    out.parent.mkdir(parents=True, exist_ok=True)
    with tempfile.TemporaryDirectory(dir=out.parent) as td:
        work = Path(td)
        source = "whisper"
        if args.transcript:
            raw = cached_windows(args.transcript)
            fmt = hp._detect_transcript_format(str(args.transcript),
                                               args.transcript.read_text(encoding="utf-8-sig"))
            source = fmt if fmt in hp.ALIGNMENT_SOURCES else "manual"
        else:
            language = (args.language or "auto").lower().split("-")[0]
            raw, book.language = transcribe(audio, args.model, language, duration, work)
        windows, _ = hp.normalize_windows(raw, duration)
        alignment, reasons, repeats, stats = align(book, windows)
        if args.reference:
            truth = hp.load_alignment_file(str(args.reference))
            reference = {c["text_id"]: c for ch in truth for c in ch["cues"]}
            if any(c["end_ms"] > duration for c in reference.values()):
                raise hp.PackError("reference exceeds the duration of this recording")
        else:
            reference = overlay_reference(book, epub, audio)
        quality = score(alignment, reasons, reference, tolerance_ms=300,
                        duplicates=stats["sentences"] - len(reasons))
        quality["unmatched_narration_spans"] = stats["unmatched_narration_spans"]
        quality["repetitive_captions"] = repeats
        quality["exact_recoveries"] = stats["exact_recoveries"]
        quality["language"] = book.language
        if {"unexpected_highlight", "mistimed"}.intersection(quality["failures"]):
            raise hp.PackError("timing reference rejected highlights " + json.dumps(quality, sort_keys=True))
        text = work / "alignment.json"
        text.write_text(json.dumps(playable(alignment)), encoding="utf-8")
        pkg = work / "package"
        pack = hp.build_parser().parse_args([
            "pack", "--alignment", str(text), "--alignment-source", source,
            "--epub", str(epub), "--audio", str(audio), "--out", str(pkg),
            "--book-id", book_id, "--dedupe-sentences"])
        stream = stream_prep.prepare(audio, pkg / "audio")
        hp.cmd_pack(pack, stream=stream)
        # Fresh Whisper words already carry absolute offsets across audio chunks.
        # Subtitle windows also have parts, but their times cover entire captions.
        timed = [(p.text, p.start_ms, p.end_ms) for w in raw for p in w.parts
                 if isinstance(p, hp.TimedWord)]
        if timed:
            hp.build_package_words(str(pkg), str(args.transcript or "whisper"), timed=timed)
        elif args.transcript and fmt != "srt":
            hp.build_package_words(str(pkg), str(args.transcript))
        report = pkg / "alignment-report.json"
        data = json.loads(report.read_text(encoding="utf-8"))
        data["quality"] = quality
        report.write_text(json.dumps(data, ensure_ascii=False, indent=2) + "\n", encoding="utf-8")
        hp.validate_reader_package(str(pkg))
        pkg.rename(out)
    return quality


def main(argv=None):
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--epub", required=True, type=Path)
    parser.add_argument("--audio", required=True, type=Path)
    parser.add_argument("--out", required=True, type=Path)
    parser.add_argument("--book-id")
    parser.add_argument("--language", help="override automatic speech language or cached transcript's EPUB language")
    parser.add_argument("--reference", type=Path, help="independent full-book ALIGNMENT.json to grade against")
    source = parser.add_mutually_exclusive_group()
    source.add_argument("--transcript", type=Path, help="existing timed JSON or SRT instead of local ASR")
    source.add_argument("--model", type=Path, default=Path.home()/".whisper-models/ggml-base.bin")
    try:
        quality = build(parser.parse_args(argv))
    except (OSError, ValueError, hp.PackError, stream_prep.Mp3Error, subprocess.CalledProcessError) as exc:
        parser.error(str(exc))
    print(json.dumps(quality, sort_keys=True))


if __name__ == "__main__":
    main()
