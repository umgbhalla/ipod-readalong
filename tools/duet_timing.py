"""Audit caption joins and recover only exact, independently timed sentences."""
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


def read_review(path, hashes):
    """Accept only explicit millisecond intervals for these three sources."""
    data = json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=_unique_keys)
    if not isinstance(data, dict) or set(data) != set(hashes) | {"intervals"}:
        raise ValueError("need the three source hashes and intervals")
    for name, digest in hashes.items():
        if data[name] != digest:
            raise ValueError(f"review does not match {name}")
    if not isinstance(data["intervals"], list):
        raise ValueError("expected a list of intervals")
    result = {}
    fields = {"tid", "start_ms", "end_ms"}
    for row in data["intervals"]:
        if not isinstance(row, dict) or set(row) not in (fields, fields | {"heard"}):
            raise ValueError("expected tid, start_ms, end_ms and optional heard transcript")
        tid, start, end = row["tid"], row["start_ms"], row["end_ms"]
        if not isinstance(tid, str) or not tid or tid in result:
            raise ValueError(f"missing or duplicate text ID {tid}")
        if type(start) is not int or type(end) is not int or start < 0 or end - start < 120:
            raise ValueError(f"invalid interval for {tid}")
        heard = row.get("heard")
        if "heard" in row and (not isinstance(heard, str) or not words(heard)):
            raise ValueError(f"empty or invalid heard transcript for {tid}")
        result[tid] = Review(start, end, heard)
    return result


def scan(paragraphs, para_info, cues, chapters, reviewed):
    """Leave every caption as is unless an exact join was also reviewed."""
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

    candidates, recovered = [], []
    for prev, s, nxt in zip(spans, spans[1:], spans[2:]):
        if (s.tid not in missed or seen[s.tid] != 1 or s.end <= s.start or
                prev.chapter != s.chapter or nxt.chapter != s.chapter):
            continue
        review = reviewed.get(s.tid)
        heard = review.heard if review else None
        margin = 6 if heard else 2
        if s.start < margin or s.end + margin > len(book):
            continue
        phrase = book[s.start-margin:s.end+margin]
        if text.unique(phrase) != s.start-margin:
            continue
        if heard:
            # The twelve surrounding words occur together in the captions.
            # A listener separately transcribed the intervening recording.
            if s.tid not in single_joins or words(heard) != book[s.start:s.end]:
                raise ValueError(f"no matching single omission for {s.tid}")
            left, right = single_joins[s.tid]
            context = cues[left:right+1]
        else:
            i = captions.unique(phrase)
            if i is None:
                continue
            left, right = origins[i+margin], origins[i+len(phrase)-margin-1]
            context = cues[origins[i]:origins[i+len(phrase)-1]+1]
        if any(c.get("p") not in para_info or abs(c["p"] - s.paragraph) > 1 or
               para_info[c["p"]]["ci"] != s.chapter or c.get("kind") != "match"
               for c in cues[left:right+1]):
            continue
        lo = round(1000 * cues[left]["t"])
        hi = round(1000 * cues[right]["end"])
        if not heard:
            candidate = dict(tid=s.tid, start_ms=lo, end_ms=hi)
            candidates.append(candidate)
        if prev.tid not in covered or nxt.tid not in covered:
            continue
        rows = chapters[s.chapter]["rows"]
        joined = [(j, a, b) for j, (a, b) in enumerate(zip(rows, rows[1:]))
                  if a["kind"] == b["kind"] == "text"
                  and (a["text_id"], b["text_id"]) == (prev.tid, nxt.tid)
                  and a["end"] == b["start"] and lo <= a["end"] <= hi]
        if len(joined) != 1:
            continue
        j, a, b = joined[0]
        if not heard:
            candidate["join_ms"] = a["end"]
        if review is None:
            continue
        start, end = review.start, review.end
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
        rows.insert(j+1, dict(ci=s.chapter, text_id=s.tid, kind="text",
                              start=start, end=end, dkind="reviewed"))
        recovered.append(dict(tid=s.tid, start_ms=start, end_ms=end))
        if heard:
            recovered[-1]["uncaptioned"] = True
    unused = set(reviewed) - {r["tid"] for r in recovered}
    if unused:
        raise ValueError(f"no unique joined match for {sorted(unused)}")
    return {"original_missing": len(missed), "caption_omissions": skipped,
            "omitted_ids": sum(len(row["ids"]) for row in skipped),
            "candidates": candidates, "recovered": recovered}
