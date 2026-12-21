"""Audit captions and recover only exact, independently timed sentences."""
from __future__ import annotations

from collections import Counter, defaultdict
from dataclasses import dataclass
from itertools import groupby
import json
import re

TOKEN = re.compile(r"[^\W_]+(?:['’][^\W_]+)*")


def words(text):
    return [m[0].casefold().replace("’", "").replace("'", "") for m in TOKEN.finditer(text)]


@dataclass(frozen=True)
class Span:
    paragraph: int
    chapter: int
    tid: str
    start: int
    end: int


class Phrases:
    """Index phrase starts, keeping repeated phrases distinguishable."""

    def __init__(self, tokens):
        self.tokens = tokens
        self.starts = defaultdict(list)
        for i in range(len(tokens) - 3):
            self.starts[tuple(tokens[i:i+4])].append(i)

    def unique(self, phrase):
        if len(phrase) < 4:
            return None
        found = None
        for i in self.starts.get(tuple(phrase[:4]), ()):
            if self.tokens[i:i+len(phrase)] == phrase:
                if found is not None:
                    return None
                found = i
        return found


def _unique_keys(pairs):
    data = {}
    for key, value in pairs:
        if key in data:
            raise ValueError(f"duplicate reviewed key {key}")
        data[key] = value
    return data


@dataclass(frozen=True)
class Review:
    start: int
    end: int
    heard: str | None
    caption: str | None = None
    cue: int | None = None


def _edits(rows, name, key, ids, numbers):
    """An edit must pin both printed IDs and its original position exactly."""
    if not isinstance(rows, list):
        raise ValueError(f"expected a list of {name}")
    result = {}
    for row in rows:
        if (not isinstance(row, dict) or set(row) != set(ids + numbers)
                or any(type(row[k]) is not int or row[k] < 0 for k in numbers)
                or any(not isinstance(row[k], str) or not row[k] for k in ids)
                or row[ids[0]] == row[ids[1]] or row[key] in result):
            raise ValueError(f"invalid or repeated entry in {name}")
        result[row[key]] = row
    return result


def read_review(path, hashes):
    """Check both new cuts and corrections against these three sources."""
    data = json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=_unique_keys)
    required = set(hashes) | {"intervals"}
    if not isinstance(data, dict) or set(data) - {"continuations", "boundaries"} != required:
        raise ValueError("need the three source hashes and intervals")
    for name, digest in hashes.items():
        if data[name] != digest:
            raise ValueError(f"review does not match {name}")
    if not isinstance(data["intervals"], list):
        raise ValueError("expected a list of intervals")
    result = {}
    fields = {"tid", "start_ms", "end_ms"}
    for row in data["intervals"]:
        if not isinstance(row, dict) or set(row) not in (
                fields, fields | {"heard"}, fields | {"heard", "caption"}, fields | {"heard", "cue"}):
            raise ValueError("expected tid, start_ms, end_ms and optional heard with caption or cue")
        tid, start, end = row["tid"], row["start_ms"], row["end_ms"]
        if not isinstance(tid, str) or not tid or tid in result:
            raise ValueError(f"missing or duplicate text ID {tid}")
        if type(start) is not int or type(end) is not int or start < 0 or end - start < 120:
            raise ValueError(f"invalid interval for {tid}")
        heard = row.get("heard")
        if "heard" in row and (not isinstance(heard, str) or not words(heard)):
            raise ValueError(f"empty or invalid heard transcript for {tid}")
        caption = row.get("caption")
        if "caption" in row and (not isinstance(caption, str) or not words(caption)):
            raise ValueError(f"empty or invalid caption for {tid}")
        cue = row.get("cue")
        if "cue" in row and (type(cue) is not int or cue < 0):
            raise ValueError(f"invalid source cue for {tid}")
        result[tid] = Review(start, end, heard, caption, cue)
    approved = _edits(data.get("continuations", []), "continuations", "cue",
                      ("from_tid", "tid"), ("cue", "start_ms", "end_ms"))
    boundaries = _edits(data.get("boundaries", []), "boundaries", "old_ms",
                        ("left_tid", "right_tid"), ("old_ms", "new_ms"))
    return result, approved, boundaries


def _same_sentence(cues, i, para_info, tid):
    """Require an interior word gap in one sentence at one paragraph location."""
    left, right = cues[i-1], cues[i+1]
    p = left.get("p")
    if p not in para_info or left.get("kind") != "match":
        return False
    # A sub-120 ms unmarked tail may repeat the next exact anchor.
    # It stays in place and cannot stand in for that anchor.
    j = i + 1
    if right.get("kind") == "near" and j + 1 < len(cues):
        j += 1
        marks = cues[j].get("marks")
        if (right.get("marks") or right.get("p") != p or
                not isinstance(marks, list) or not marks or right.get("word") != marks[0] or
                round(1000 * (right["end"] - right["t"])) >= 120):
            return False
        right = cues[j]
    if right.get("kind") != "match" or right.get("p") != p:
        return False
    for k in range(i-1, j):
        a, b = cues[k], cues[k+1]
        if not round(a["t"] * 1000) < round(a["end"] * 1000) == round(b["t"] * 1000):
            return False
    for c in (left, right):
        marks = c.get("marks")
        if (type(c.get("word")) is not int or not isinstance(marks, list) or len(marks) < 2 or
                any(type(m) is not int or not 0 <= m < para_info[p]["words"] for m in marks) or
                any(a >= b for a, b in zip(marks, marks[1:]))):
            return False
    lm, rm = left["marks"], right["marks"]
    return any(s["tid"] == tid and s["start"] <= min(left["word"], lm[-2])
               and left["word"] <= lm[-1] and lm[-1] + 1 < rm[0] <= right["word"]
               and max(right["word"], rm[1]) < s["end"]
               for s in para_info[p]["sentences"])


def continuations(cues, para_info, chapters, approved):
    """Report isolated out-and-back jumps. A listener decides if an aside
    was real. Only replace a whole cue with the sentence on both sides."""
    asides = {(round(c["t"] * 1000), round(c["end"] * 1000)): i
              for i, c in enumerate(cues) if c.get("kind") == "aside" and 0 < i < len(cues) - 1}
    candidates, applied = [], []
    for ch in chapters:
        rows = ch["rows"]
        spoken = {r["text_id"] for r in rows if r["dkind"] == "match" and r["kind"] == "text"}
        selected = []
        for j in range(1, len(rows) - 1):
            left, jump, right = rows[j-1:j+2]
            if jump["dkind"] != "aside" or jump["text_id"] not in spoken:
                continue
            tid = left["text_id"]
            start, end = jump["start"], jump["end"]
            i = asides.get((start, end))
            if (i is None or tid == jump["text_id"] or tid != right["text_id"]
                    or left["end"] != start or end != right["start"]
                    or not _same_sentence(cues, i, para_info, tid)):
                continue
            item = dict(cue=i, from_tid=jump["text_id"], tid=tid, start_ms=start, end_ms=end)
            candidates.append(item)
            if approved.get(i) == item:
                selected.append(j)
                applied.append(item)
        # Discover on the same unmodified rows with or without a review.
        for j in reversed(selected):
            rows[j-1]["end"] = rows[j+1]["end"]
            del rows[j:j+2]
    if len(applied) != len(approved):
        raise ValueError("unmatched continuation review")
    return {"continuation_candidates": candidates, "continued": applied}


def move_boundaries(cues, chapters, approved):
    """Move a shared edge inside two adjoining captions after listening."""
    if not approved:
        return []
    joins = {}
    for a, b in zip(cues, cues[1:]):
        old = round(1000 * b["t"])
        if old in approved and old == round(1000 * a["end"]):
            if old in joins:
                raise ValueError(f"ambiguous caption boundary at {old}")
            joins[old] = a, b
    applied = []
    for ch in chapters:
        rows = ch["rows"]
        for j, (left, right) in enumerate(zip(rows, rows[1:])):
            old = left["end"]
            if old not in joins or right["start"] != old:
                continue
            edit = approved[old]
            new = edit["new_ms"]
            a, b = joins[old]
            lo, hi = round(1000 * a["t"]), round(1000 * b["end"])
            # A chapter heading can have a short approximate first caption.
            marks = a.get("marks")
            heading = (j == 0 and left["start"] == lo and a.get("kind") == "near"
                       and isinstance(marks, list) and len(marks) >= 2 and a.get("word") == marks[0])
            if (not lo < old < hi or new == old or left["kind"] != "text" or right["kind"] != "text"
                    or left["text_id"] != edit["left_tid"] or right["text_id"] != edit["right_tid"]
                    or (left["dkind"] != "match" and not heading) or right["dkind"] != "match"
                    or (a.get("kind") != "match" and not heading) or b.get("kind") != "match"
                    or new < max(left["start"], lo) + 120 or new > min(right["end"], hi) - 120):
                raise ValueError(f"invalid reviewed boundary at {old}")
            left["end"] = right["start"] = new
            applied.append(edit)
    if len(applied) != len(approved):
        raise ValueError("unmatched boundary review")
    return applied


def _one_correction(heard, caption):
    """Allow one substituted, omitted, split or joined word in a manual review."""
    if min(len(heard), len(caption)) < 2 or heard == caption:
        return False
    i = 0
    while i < min(len(heard), len(caption)) and heard[i] == caption[i]:
        i += 1
    if len(heard) == len(caption):
        return heard[i+1:] == caption[i+1:]
    if len(heard) == len(caption) + 1 and heard[i+1:] == caption[i:]:
        return True
    # A word boundary may differ. Never discard an extra caption word.
    if len(heard) < len(caption):
        heard, caption = caption, heard
    return (len(heard) == len(caption) + 1 and i < len(caption)
            and heard[i] + heard[i+1] == caption[i] and heard[i+2:] == caption[i+1:])


def _corrected_join(s, text, captions, origins, caption):
    """Pin the supplied caption verbatim between two unique six-word flanks."""
    left, right = text.tokens[s.start-6:s.start], text.tokens[s.end:s.end+6]
    if (text.unique(left) != s.start-6 or text.unique(right) != s.end or
            not _one_correction(text.tokens[s.start:s.end], caption)):
        return None
    a, b = captions.unique(left), captions.unique(right)
    if a is None or b is None or b != a + 6 + len(caption) or captions.tokens[a+6:b] != caption:
        return None
    first, last = origins[a+5], origins[b]
    if last == first + 1:
        return first, last
    return None


def _caption_start(s, nxt, text, captions, origins, cues):
    """Locate an exact sentence at the head of the next sentence's caption."""
    # Require at least eight consecutive words inside this one caption,
    # including five or more from the immediately following sentence.
    end = max(s.start + 8, s.end + 5)
    if (s.end - s.start < 2 or s.end != nxt.start or end > nxt.end or
            not s.paragraph <= nxt.paragraph <= s.paragraph + 1):
        return None
    phrase = text.tokens[s.start:end]
    i = captions.unique(phrase)
    if i is None or text.unique(phrase) != s.start:
        return None
    source = origins[i]
    if (i and origins[i-1] == source) or origins[i+len(phrase)-1] != source:
        return None
    c = cues[source]
    if c.get("kind") == "match" and c.get("p") == nxt.paragraph:
        return round(1000 * c["t"]), round(1000 * c["end"])
    return None


def _insert(rows, index, part, reviewed, recovered):
    additions = []
    for s in part:
        cut = reviewed[s.tid]
        additions.append(dict(ci=s.chapter, text_id=s.tid, kind="text",
                              start=cut.start, end=cut.end, dkind="reviewed"))
        recovered.append(dict(tid=s.tid, start_ms=cut.start, end_ms=cut.end))
    rows[index:index] = additions


def _pinned_caption(prev, s, nxt, review, text, captions, origins, cues):
    """Locate a whole spoken line and four adjoining words of a printed neighbour."""
    target = text.tokens[s.start:s.end]
    if len(target) < 2 or words(review.heard) != target:
        return None
    for flank, before in ((prev, True), (nxt, False)):
        if (not flank or flank.chapter != s.chapter or flank.end - flank.start < 4
                or abs(flank.paragraph - s.paragraph) > 1):
            continue
        lo, hi = (s.start - 4, s.end) if before else (s.start, s.end + 4)
        phrase = text.tokens[lo:hi]
        pos = captions.unique(phrase)
        if pos is None or text.unique(phrase) != lo:
            continue
        start = pos + s.start - lo
        end = start + len(target)
        first, last = origins[start], origins[end-1]
        if first != review.cue or last > first + 1:
            continue
        local = [w for c in cues[first:last+1] for w in words(c["text"])]
        if sum(local[j:j+len(target)] == target for j in range(len(local)-len(target)+1)) != 1:
            continue
        # A cut later than the raw caption start gives the prefix back
        # to the preceding row. Require the printed final word there.
        prefix = start > 0 and origins[start-1] == first
        if (prefix != (review.start > round(1000 * cues[first]["t"])) or
                (prefix and (not prev or not prev.end or
                             captions.tokens[start-1] != text.tokens[prev.end-1]))):
            continue
        context = origins[pos:start] if before else origins[end:end+4]
        if all(cues[k].get("p") == flank.paragraph and cues[k].get("kind") in ("match", "aside")
               for k in context):
            return first, last
    return None


def _pinned_cut(rows, prev, nxt, review, bounds, cues):
    """Split the caption at a verified edge. Preserve unrelated audio and gaps."""
    first, last = bounds
    b = cues[last]
    edge, stop = round(1000 * b["t"]), round(1000 * b["end"])
    start, end = review.start, review.end
    if end - edge < 120 or end > stop or (first != last and edge - start < 120):
        return None
    matches = [j for j, r in enumerate(rows) if r["start"] == edge and r["end"] >= stop]
    if len(matches) != 1:
        return None
    j = matches[0]
    right = rows[j]
    kinds = ("match", "aside")
    if right["kind"] == "unmatched":
        # The entire source caption must read the target, even if the
        # packer combined several audio-only captions into a single row.
        if (first != last or b.get("kind") != "audio" or b.get("p") is not None
                or words(b["text"]) != words(review.heard) or start > edge):
            return None
    elif (not nxt or right["text_id"] != nxt.tid or right["dkind"] not in kinds
          or b.get("kind") not in kinds or b.get("p") != nxt.paragraph or stop - end < 120):
        return None
    if end != right["end"] and right["end"] - end < 120:
        return None
    if start != edge:
        if not j or not prev:
            return None
        left = rows[j-1]
        prior = cues[last-1] if last else None
        if (not prior or left["end"] != edge or left["text_id"] != prev.tid
                or left["dkind"] not in kinds or prior.get("kind") not in kinds
                or prior.get("p") != prev.paragraph or round(1000 * prior["end"]) != edge
                or start - max(left["start"], round(1000 * prior["t"])) < 120):
            return None
        left["end"] = start
    if end == right["end"]:
        del rows[j]
    else:
        right["start"] = end
    return j


def _windows(spans, reviewed):
    """Group consecutive reviews. Keep reporting individual unchecked candidates."""
    i = 1
    while i + 1 < len(spans):
        j = i + 1
        if spans[i].tid in reviewed:
            while (j < len(spans) and spans[j].chapter == spans[i].chapter
                   and spans[j].tid in reviewed):
                j += 1
        if j < len(spans):
            yield spans[i-1], spans[i:j], spans[j]
        i = j


def scan(paragraphs, para_info, cues, chapters, reviewed):
    """Leave every row as is unless a listener supplied a verified cut."""
    book, spans, spoken, origins = [], [], [], []
    for p, info in para_info.items():
        start = len(book)
        book.extend(words(paragraphs[p]["text"]))
        for s in info["sentences"]:
            spans.append(Span(p, info["ci"], s["tid"], start + s["start"],
                              min(len(book), start + s["end"])))
    for i, c in enumerate(cues):
        w = words(c["text"])
        spoken.extend(w)
        origins.extend([i] * len(w))
    text, captions = Phrases(book), Phrases(spoken)
    seen = Counter(s.tid for s in spans)
    covered = {row["text_id"] for ch in chapters for row in ch["rows"] if row["kind"] == "text"}
    missed = {s.tid for s in spans} - covered
    skipped, single_joins = [], {}
    # Look for six words on each side, adjacent in the actual captions.
    # Do not assign any of the omitted passages to an adjacent cue.
    for (_, present), group in groupby(spans, key=lambda s: (s.chapter, s.tid in covered)):
        part = list(group)
        if present:
            continue
        first, last = part[0], part[-1]
        if first.start < 6 or last.end + 6 > len(book):
            continue
        i = captions.unique(book[first.start-6:first.start] + book[last.end:last.end+6])
        if i is None:
            continue
        a, b = origins[i+5], origins[i+6]
        if b > a+1 or round(1000 * cues[b]["t"]) > round(1000 * cues[a]["end"]):
            continue
        if any(cues[j].get("p") is None or abs(cues[j]["p"] - p) > 1
               for j, p in ((a, first.paragraph), (b, last.paragraph))):
            continue
        ids = [s.tid for s in part if seen[s.tid] == 1]
        if ids:
            skipped.append({"ids": ids, "caption_pair": [a, b]})
            if len(part) == 1 and b == a + 1:
                single_joins[first.tid] = a, b

    pinned = {tid: cut for tid, cut in reviewed.items() if cut.cue is not None}
    reviewed = {tid: cut for tid, cut in reviewed.items() if cut.cue is None}
    candidates, recovered = [], []
    for prev, part, nxt in _windows(spans, reviewed):
        s, last = part[0], part[-1]
        if (prev.chapter != s.chapter or nxt.chapter != s.chapter or
                any(t.tid not in missed or seen[t.tid] != 1 or t.end <= t.start for t in part)):
            continue
        review = reviewed.get(s.tid)
        heard = review.heard if review else None
        if len(part) > 1 and any(reviewed[t.tid].heard for t in part):
            raise ValueError("a reviewed group needs an exact caption match")
        rows = chapters[s.chapter]["rows"]
        if heard and words(heard) != book[s.start:s.end]:
            raise ValueError(f"transcript differs from printed sentence for {s.tid}")
        if heard and not review.caption and s.tid not in single_joins:
            # A listener verified the very first sample boundary too. Take
            # time only from the head of the successor, never from a gap,
            # an unmatched row or the tail of the preceding sentence.
            head = _caption_start(s, nxt, text, captions, origins, cues)
            if (head is None or prev.tid not in covered or nxt.tid not in covered
                    or seen[nxt.tid] != 1 or head[0] != review.start or review.end + 120 > head[1]):
                continue
            matches = [j for j, row in enumerate(rows) if row["kind"] == "text"
                       and row["text_id"] == nxt.tid and row["start"] == review.start
                       and row["end"] >= head[1]]
            if len(matches) != 1:
                continue
            j = matches[0]
            rows[j]["start"] = review.end
            _insert(rows, j, part, reviewed, recovered)
            recovered[-1]["caption_start"] = True
            continue
        margin = 6 if heard else 2
        if s.start < margin or last.end + margin > len(book):
            continue
        phrase = book[s.start-margin:last.end+margin]
        if text.unique(phrase) != s.start-margin:
            continue
        if heard:
            # The supplied transcript must match the entire printed sentence.
            # Check the original caption separately, including both flanks.
            pair = (_corrected_join(s, text, captions, origins, words(review.caption))
                    if review.caption else single_joins.get(s.tid))
            if pair is None:
                raise ValueError(f"no matching reviewed join for {s.tid}")
            left, right = pair
            context = cues[left:right+1]
        else:
            i = captions.unique(phrase)
            if i is None:
                continue
            left, right = origins[i+margin], origins[i+len(phrase)-margin-1]
            context = cues[origins[i]:origins[i+len(phrase)-1]+1]
        if any(c.get("p") not in para_info or not s.paragraph - 1 <= c["p"] <= last.paragraph + 1 or
               para_info[c["p"]]["ci"] != s.chapter or c.get("kind") != "match"
               for c in cues[left:right+1]):
            continue
        lo = round(1000 * cues[left]["t"])
        hi = round(1000 * cues[right]["end"])
        bounds = []
        gap_endpoints = None
        if not heard:
            offset = i + margin - s.start
            for t in part:
                first_cue = cues[origins[offset+t.start]]
                last_cue = cues[origins[offset+t.end-1]]
                bounds.append(dict(tid=t.tid, start_ms=round(1000 * first_cue["t"]),
                                   end_ms=round(1000 * last_cue["end"])))
            candidates.extend(bounds)
            # A caption can start with a complete missed sentence after
            # a real pause. Only split the start of that one matched cue.
            # Both neighbours must be accounted for and the pause stays
            # empty, even if the listener marked some leading silence.
            if (review and len(part) == 1 and left == right and left > 0 and
                    origins[i + margin - 1] == left - 1 and
                    origins[i + len(phrase) - margin] == left and
                    lo <= review.start < review.end <= hi):
                before = cues[left - 1]
                stop = round(1000 * before["end"])
                if (stop < lo and before.get("kind") == "match" and
                        before.get("p") == prev.paragraph and cues[left]["p"] == nxt.paragraph):
                    gap_endpoints = stop, lo
        if prev.tid not in covered or nxt.tid not in covered:
            continue
        joined = [(j, a, b) for j, (a, b) in enumerate(zip(rows, rows[1:]))
                  if a["kind"] == b["kind"] == "text"
                  and (a["text_id"], b["text_id"]) == (prev.tid, nxt.tid)
                  and (lo <= a["end"] == b["start"] <= hi or
                       ((a["end"], b["start"]) == gap_endpoints and hi <= b["end"]))]
        if len(joined) != 1:
            continue
        j, a, b = joined[0]
        if a["end"] == b["start"]:
            for candidate in bounds:
                candidate["join_ms"] = a["end"]
        if review is None:
            continue
        start, end = review.start, reviewed[last.tid].end
        # Each sentence needs its own reviewed cut within the exact phrase.
        # A pair can share a caption, but never a sample or a text ID.
        cursor = start
        for candidate in bounds:
            cut = reviewed[candidate["tid"]]
            if (cut.start < cursor or cut.start >= candidate["end_ms"]
                    or cut.end <= candidate["start_ms"]):
                raise ValueError(f"out of order or outside caption for {candidate['tid']}")
            cursor = cut.end
        if heard:
            join = a["end"]
            if (not start < join < end or round(1000 * cues[left]["end"]) != join or
                    round(1000 * cues[right]["t"]) != join):
                raise ValueError(f"heard interval must straddle the caption join for {s.tid}")
        # The start or end of a spoken word can cross a caption edge.
        # Stay inside the matched context and the two original text rows.
        if (start - a["start"] < 120 or b["end"] - end < 120 or
                start >= hi or end <= lo or start < round(1000 * context[0]["t"]) or
                end > round(1000 * context[-1]["end"])):
            raise ValueError(f"interval outside joined context for {s.tid}")
        cursor = start
        for c in context:
            cs, ce = round(1000 * c["t"]), round(1000 * c["end"])
            if ce <= start or cs >= end:
                continue
            if (cs > cursor or c.get("kind") != "match" or c.get("p") not in para_info or
                    para_info[c["p"]]["ci"] != s.chapter):
                raise ValueError(f"gap or unconfirmed speech at {s.tid}")
            cursor = max(cursor, ce)
        if cursor < end:
            raise ValueError(f"incomplete context for {s.tid}")
        # Shorten neighbours only. A positive gap is never assigned to text.
        a["end"] = min(start, a["end"])
        b["start"] = max(end, b["start"])
        _insert(rows, j + 1, part, reviewed, recovered)
        if heard:
            recovered[-1]["corrected_caption" if review.caption else "uncaptioned"] = True
    for i, s in enumerate(spans):
        if s.tid not in pinned or s.tid not in missed or seen[s.tid] != 1:
            continue
        cut = pinned[s.tid]
        prev = spans[i-1] if i else None
        nxt = spans[i+1] if i+1 < len(spans) else None
        bounds = _pinned_caption(prev, s, nxt, cut, text, captions, origins, cues)
        if bounds is None:
            continue
        rows = chapters[s.chapter]["rows"]
        j = _pinned_cut(rows, prev, nxt, cut, bounds, cues)
        if j is not None:
            _insert(rows, j, [s], pinned, recovered)
            recovered[-1]["cue"] = cut.cue
    unused = (set(reviewed) | set(pinned)) - {r["tid"] for r in recovered}
    if unused:
        raise ValueError(f"no unique joined match for {sorted(unused)}")
    return {"original_missing": len(missed), "caption_omissions": skipped,
            "omitted_ids": sum(len(row["ids"]) for row in skipped),
            "candidates": candidates, "recovered": recovered}
