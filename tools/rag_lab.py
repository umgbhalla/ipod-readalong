#!/usr/bin/env python3
"""Rag lab: compare line-breaking variants for ReadAlong book text.

Renders real paragraphs from private book packages at the device column
widths (portrait 200 px, landscape 276 px of text) with the repo fonts at
device sizes and LVGL's integer glyph advances, for four variants:

  a  greedy      what LVGL's label wrap does today (first fit)
  b  balanced    whole-row dynamic programming over the break points
                 (Knuth-Plass minimum raggedness, Good Rag costs), same
                 line count as greedy, spacing untouched
  c  b + words   also word spacing within +-20 % per line
  d  c + track   also tracking within +-20/1000 em (Inter only; on Vibes
                 Mono tracking breaks the monospace grid)

The algorithm follows Good Rag (good-rag 0.4.2, MIT, Jean Chen,
https://goodrag.design); see docs/research/good-rag.md.

A row is what the reader draws as one label: one sentence (F12). Breaks
are only allowed at spaces, so a device implementation can swap a space
for '\n' in place and keep every byte offset.

Book text and renders are private: the tool reads private/<book>/package-*
and writes only to --out, which must be outside the repository.

  python3 tools/rag_lab.py --out /tmp/rag [--books a,b] [--n 6]
"""
import argparse
import math
import os
import sys

from PIL import Image, ImageDraw, ImageFont

ROOT = os.environ.get('RAG_LAB_ROOT') or os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
FONTS = {
    'vibes': (os.path.join(ROOT, 'fonts/vibes-mono/VibesMono-Regular.ttf'), 14, 20),
    'inter': (os.path.join(ROOT, 'third_party/fonts/inter/Inter-Regular.ttf'), 16, 20),
}
LABEL_FONT = os.path.join(ROOT, 'third_party/fonts/inter/Inter-SemiBold.ttf')
LAYOUTS = {'portrait': (240, 20, 200), 'landscape': (316, 24, 276)}  # panel w, text x, measure
VARIANTS = ['a', 'b', 'c', 'd']
VNAME = {'a': 'greedy', 'b': 'balanced', 'c': '+words', 'd': '+track'}

# ---- Good Rag costs (paraphrased from goodrag.js, MIT) -----------------------
STRONG_AFTER = set('a an the my your his her its our their this these those every each no mr mrs ms dr st mt vs p pp fig'.split())
PREP_AFTER = set('of to in on at by for with from into onto upon about over under than via per like'.split())
MEDIUM_AFTER = set('and or but nor as if so i we you he she it they is am are was were be been not very more most such'.split())
K_NATURAL = dict(dent=3, space=80, jump=60, strong=25, prep=14, medium=4, name=10)
K_METICULOUS = dict(dent=8, space=16, jump=20, strong=25, prep=5, medium=1, name=4)
WORD_CAP = 0.20     # +-20 % of a space
TRACK_CAP = 0.020   # +-20/1000 em


def clean(w):
    s = w.lower().lstrip('(["\'‘“').rstrip(')]"\'’”')
    return s


def is_cap(w):
    w = w.lstrip('"\'‘“(')
    return bool(w) and w[0].isupper()


def ends_sentence(w):
    return w.rstrip('"\'’”)')[-1:] in ('.', '!', '?')


def bond(words, i):
    """Class of breaking after words[i]: 'strong', 'prep', 'medium', 'name' or ''."""
    if i + 1 >= len(words):
        return ''
    w, nx = words[i], words[i + 1]
    c = clean(w)
    punct = c[-1:] in ',;:.!?'
    if nx[:1] in ('–', '—', '-'):
        return 'strong'
    if not punct and c in STRONG_AFTER:
        return 'strong'
    if c.rstrip('.') in ('mr', 'mrs', 'ms', 'dr', 'st', 'mt', 'no', 'p', 'pp', 'fig') and c.endswith('.'):
        return 'strong'
    if not punct and w[:1].isdigit() and all(ch.isdigit() or ch in '.,:/%' for ch in w):
        return 'strong'
    if len(w) == 1 and (w.isalpha() or w == '&'):
        return 'strong'
    if not punct and c in PREP_AFTER:
        return 'prep'
    if not punct and c in MEDIUM_AFTER:
        return 'medium'
    if i > 0 and is_cap(w) and is_cap(nx) and not ends_sentence(words[i - 1]) and not punct:
        return 'name'
    return ''


# ---- device metrics (LVGL: advance + kerning in 1/16 px, rounded per glyph) ----
class Metrics:
    def __init__(self, path, size):
        self.font = ImageFont.truetype(path, size)
        self.size = size
        self.cache = {}

    def _len(self, s):
        v = self.cache.get(s)
        if v is None:
            v = self.cache[s] = self.font.getlength(s)
        return v

    def adv(self, ch, nx):
        a = self._len(ch)
        if nx:
            a += self._len(ch + nx) - self._len(ch) - self._len(nx)   # kerning
        q = int(a * 16 + 0.5)
        return (q + 8) >> 4

    def advances(self, s):
        return [self.adv(s[i], s[i + 1] if i + 1 < len(s) else '') for i in range(len(s))]

    def width(self, s):
        return sum(self.advances(s))


# ---- break variants ---------------------------------------------------------
def tokens(text):
    return text.split()


def greedy(words, wid, sp, W):
    """LVGL-like first fit at spaces and after ASCII hyphens; returns line word ranges
    or None when LVGL would break inside a token (then every variant keeps LVGL)."""
    lines, a, L = [], 0, -1
    # LVGL also breaks after '-' inside a word; model hyphen joints as part-words
    for i, w in enumerate(words):
        add = wid[i] + (sp if i > a else 0)
        if i > a and L + add > W:
            lines.append((a, i))
            a, L = i, wid[i]
        else:
            L = (L + add) if i > a else wid[i]
        if wid[i] > W:
            return None
    lines.append((a, len(words)))
    return lines


def greedy_lvgl_lines(text, m, W):
    """Number of lines LVGL makes (break chars ' ' and '-'), for the line budget."""
    parts, cur = [], ''
    for ch in text:
        cur += ch
        if ch == ' ' or ch == '-':
            parts.append(cur)
            cur = ''
    if cur:
        parts.append(cur)
    n, line = 1, ''
    for p in parts:
        t = (line + p)
        if m.width(t.rstrip(' ')) <= W or not line:
            line = t
        else:
            n += 1
            line = p
    return n


def solve(words, wid, sp, W, k, mode, em):
    """Good Rag style whole-row DP with exactly k lines.
    mode b: breaks only; c: + word spacing; d: + tracking. Returns (lines, fits)."""
    n = len(words)
    K = K_NATURAL if mode == 'b' else K_METICULOUS
    pw = [0]
    pc = [0]
    for i in range(n):
        pw.append(pw[-1] + wid[i])
        pc.append(pc[-1] + len(words[i]))
    bonds = [K.get(bond(words, i), 0) if bond(words, i) else 0 for i in range(n)]

    def gapcost(d):
        o = max(0.0, d - 4)
        return d * d + K['dent'] * o * o

    best = None
    for e in range(0, 11):
        edge = W - W * e / 100.0

        def line(a, b):
            gaps = b - a - 1
            L = pw[b] - pw[a] + gaps * sp
            last = b == n
            letters = pc[b] - pc[a] + gaps
            wr = gaps * sp * WORD_CAP if mode in 'cd' else 0
            tr = letters * em * TRACK_CAP if mode == 'd' else 0
            reach = wr + tr
            u = 0.0
            if L > edge:
                if L > W and reach == 0:
                    return None
                if reach == 0:
                    return None
                u = -(L - edge) / reach
                if u < -1.0001:
                    return None
            elif not last and reach > 0:
                u = min(1.0, (edge - L) / reach)
            ws = u * (WORD_CAP * sp) if gaps and mode in 'cd' else 0.0
            ls = u * TRACK_CAP * em if mode == 'd' else 0.0
            Leff = L + gaps * ws + letters * ls
            if Leff > W + 0.01:
                return None
            c = K['space'] * u * u if reach else 0.0
            if not last:
                c += gapcost((edge - Leff) / W * 100) + bonds[b - 1]
            if last and n > 3:
                # Good Rag rule 1: a one-word last line never (lonelyWordPenalty)
                c += (2000000 if b - a == 1 else 0) + (60 if L < 0.25 * W else 0)
            return c, u, L, Leff, ws, ls

        # dp[j][(a,b)] = (cost, u, prevkey)
        dp = [dict() for _ in range(k + 1)]
        for b in range(1, n + 1):
            q = line(0, b)
            if q is None:
                if b > 1:
                    break
                continue
            dp[1][(0, b)] = (q[0], q[1], None, q)
        for j in range(1, k):
            for (a, b), st in dp[j].items():
                if b >= n:
                    continue
                for c2 in range(b + 1, n + 1):
                    q = line(b, c2)
                    if q is None:
                        if c2 > b + 1:
                            break
                        continue
                    jump = 0 if c2 == n else K['jump'] * (st[1] - q[1]) ** 2
                    tot = st[0] + q[0] + jump
                    cur = dp[j + 1].get((b, c2))
                    if cur is None or tot < cur[0]:
                        dp[j + 1][(b, c2)] = (tot, q[1], (a, b), q)
        ends = [(v[0], key) for key, v in dp[k].items() if key[1] == n]
        if not ends:
            continue
        c, key = min(ends)
        c += e * e * 1.5
        if best is None or c < best[0]:
            lines, fits, j = [], [], k
            while key is not None:
                v = dp[j][key]
                lines.insert(0, key)
                fits.insert(0, v[3])
                key = v[2]
                j -= 1
            best = (c, lines, fits)
    return None if best is None else (best[1], best[2])


def layout_row(text, m, W, variant):
    """One sentence row. Returns dict(lines=[(a,b)], ws=[px per gap], ls=[px per char], words, fallback)."""
    words = tokens(text)
    wid = [m.width(w) for w in words]
    sp = m.width(' ')
    g = greedy(words, wid, sp, W)
    k_lvgl = greedy_lvgl_lines(text, m, W)
    out = dict(words=words, wid=wid, sp=sp, fallback=False)
    plain = [dict(L=sum(wid[a:b]) + (b - a - 1) * sp, ws=0.0, ls=0.0) for a, b in (g or [])]
    if variant == 'a' or g is None:
        out.update(lines=g or [(0, len(words))], fits=plain or [dict(L=0, ws=0, ls=0)], fallback=g is None)
        return out
    # the device keeps LVGL's line count, so heights and scroll positions do not move
    k = min(len(g), k_lvgl)
    r = solve(words, wid, sp, W, k, variant, m.size)
    if r is None:
        out.update(lines=g, fits=plain, fallback=True)
        return out
    lines, q = r
    out.update(lines=lines, fits=[dict(L=x[2], ws=x[4], ls=x[5]) for x in q])
    return out


# ---- scoring (Good Rag "rough", per row) ---------------------------------------
def leff(row, i):
    a, b = row['lines'][i]
    f = row['fits'][i]
    gaps = b - a - 1
    letters = sum(len(w) for w in row['words'][a:b]) + gaps
    return f['L'] + gaps * round_gap(f['ws']) + letters * f['ls']


def round_gap(ws):
    return ws  # positions are rounded when drawn; score uses the plan


def rough(row, W, em):
    lines = row['lines']
    n = len(lines) - 1
    if n < 1:
        return None
    Ls = [leff(row, i) for i in range(n)]
    hi, lo = max(Ls), min(Ls)
    sq = sum(((hi - L) / W * 100) ** 2 for L in Ls) / n
    jump = 0.0
    bad = 0.0
    for i in range(n):
        if i:
            jump = max(jump, abs(row['fits'][i]['ls'] - row['fits'][i - 1]['ls']) / em * 1000)
        b = bond(row['words'], lines[i][1] - 1)
        bad += 6 if b == 'strong' else 1.5 if b == 'prep' else 0
    la, lb = lines[n]
    lastL = row['fits'][n]['L']
    s = (hi - lo) / W * 100 + math.sqrt(sq) + jump * 0.12 + bad
    stub = lastL / W < 0.25
    lone = lb - la < 2
    s += (10 if stub else 0) + (20 if lone else 0)
    return dict(score=s, stub=stub, lone=lone, bad=bad, n=n)


# ---- data -------------------------------------------------------------------
def paragraphs(pkg):
    out = []
    chdir = os.path.join(pkg, 'chapters')
    for fn in sorted(os.listdir(chdir)):
        if not fn.endswith('.txt'):
            continue
        with open(os.path.join(chdir, fn), encoding='utf-8') as f:
            raw = f.read()
        for block in raw.split('\n\n'):
            sents = [s.strip() for s in block.split('\n') if s.strip()]
            body = ' '.join(sents)
            if 3 <= len(sents) <= 6 and 280 <= len(body) <= 760 and all(len(s.split()) >= 4 for s in sents):
                out.append((fn, sents))
    return out


def pick(cands, n):
    if len(cands) <= n:
        return cands
    step = len(cands) / float(n)
    return [cands[int(step * i + step / 2)] for i in range(n)]


# ---- drawing ----------------------------------------------------------------
INK = (34, 34, 38)
RED = (214, 40, 40)
PAPER = (250, 248, 243)


def draw_row(dr, m, row, x0, y, pitch, W, mark=True):
    words, wid, sp = row['words'], row['wid'], row['sp']
    asc = m.font.getmetrics()[0]
    n = len(row['lines'])
    ends = []
    for i, (a, b) in enumerate(row['lines']):
        f = row['fits'][i]
        x = float(x0)
        for j in range(a, b):
            w = words[j]
            adv = m.advances(w)
            for ci, ch in enumerate(w):
                dr.text((round(x), y + (pitch - 20) // 2 + 2), ch, font=m.font, fill=INK)
                x += adv[ci] + f['ls']
            if j < b - 1:
                x += sp + f['ws'] + f['ls']
        ends.append(round(x))
        y += pitch
    if mark and n > 1:
        hi = max(ends[:-1])
        for i in range(n - 1):
            if ends[i] < hi - 1:
                yy = y - (n - i) * pitch + pitch // 2 + 1
                dr.line([(ends[i] + 2, yy), (hi, yy)], fill=RED, width=2)
            b = bond(words, row['lines'][i][1] - 1)
            if b in ('strong', 'prep'):
                yy = y - (n - i) * pitch + pitch // 2 + 1
                dr.ellipse([ends[i] + 2, yy - 3, ends[i] + 8, yy + 3], outline=RED, width=2)
        la, lb = row['lines'][-1]
        if lb - la < 2:
            yy = y - pitch + pitch - 2
            dr.line([(x0, yy), (ends[-1], yy)], fill=RED, width=2)
    return y


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument('--out', required=True, help='output directory (outside the repository)')
    ap.add_argument('--books', default='thinking-in-systems,art-of-doing-science')
    ap.add_argument('--package', default='package-rc4')
    ap.add_argument('--n', type=int, default=6, help='paragraphs per book')
    ap.add_argument('--all', action='store_true', help='score every candidate paragraph (no render)')
    args = ap.parse_args()
    out = os.path.abspath(args.out)
    if out == ROOT or out.startswith(ROOT + os.sep):
        sys.exit('rag_lab: --out must be outside the repository (book text is private)')
    os.makedirs(out, exist_ok=True)
    paras = []
    for b in args.books.split(','):
        c = paragraphs(os.path.join(ROOT, 'private', b, args.package))
        paras += [(b,) + p for p in (c if args.all else pick(c, args.n))]
    mets = {k: Metrics(p, s) for k, (p, s, _) in FONTS.items()}
    label = ImageFont.truetype(LABEL_FONT, 11)
    combos = [('vibes', v) for v in 'abc'] + [('inter', v) for v in 'abcd']
    stats = {}
    for lay, (pw_, x0, W) in LAYOUTS.items():
        panels = []
        for (book, fn, sents) in paras:
            rowp = []
            for fk, v in combos:
                m = mets[fk]
                rows = [layout_row(s, m, W, v) for s in sents]
                sc = [rough(r, W, m.size) for r in rows]
                sc = [s for s in sc if s]
                st = stats.setdefault((lay, fk, v), dict(score=0.0, rows=0, lone=0, stub=0, bad=0, fallback=0, lines=0, paras=0, wsmax=0.0))
                ps = sum(s['score'] for s in sc) / len(sc) if sc else 0.0
                st['score'] += ps
                st['paras'] += 1
                st['rows'] += len(sc)
                st['lone'] += sum(s['lone'] for s in sc)
                st['stub'] += sum(s['stub'] for s in sc)
                st['bad'] += sum(s['bad'] for s in sc)
                st['fallback'] += sum(r['fallback'] for r in rows)
                st['lines'] += sum(len(r['lines']) for r in rows)
                for r in rows:
                    for f in r['fits']:
                        st['wsmax'] = max(st['wsmax'], abs(f['ws']) / r['sp'] * 100 if r['sp'] else 0)
                rowp.append((fk, v, rows, ps))
            panels.append((book, fn, rowp))
        if args.all:
            continue
        # render: one band per paragraph, one panel per (font, variant)
        bands = []
        for book, fn, rowp in panels:
            hmax = 0
            for fk, v, rows, ps in rowp:
                pitch = FONTS[fk][2]
                h = sum(len(r['lines']) * pitch + 10 for r in rows)
                hmax = max(hmax, h)
            bands.append(hmax + 24)
        img = Image.new('RGB', (pw_ * len(combos) + 8 * (len(combos) - 1), sum(bands) + 28), (225, 223, 218))
        dr = ImageDraw.Draw(img)
        for ci, (fk, v) in enumerate(combos):
            dr.text((ci * (pw_ + 8) + 6, 8), '%s %s %s' % (fk.capitalize(), v, VNAME[v]), font=label, fill=INK)
        y = 28
        for bi, (book, fn, rowp) in enumerate(panels):
            for ci, (fk, v, rows, ps) in enumerate(rowp):
                px = ci * (pw_ + 8)
                dr.rectangle([px, y, px + pw_ - 1, y + bands[bi] - 4], fill=PAPER)
                dr.text((px + 6, y + 3), '#%d rag %.1f' % (bi + 1, ps), font=label, fill=RED if ps > 0 else INK)
                m = mets[fk]
                pitch = FONTS[fk][2]
                yy = y + 20
                for r in rows:
                    yy = draw_row(dr, m, r, px + x0, yy, pitch, W) + 10
            y += bands[bi]
        img.save(os.path.join(out, 'rag-compare.png' if lay == 'portrait' else 'rag-compare-%s.png' % lay))
    # table
    print('| layout | font | variant | mean rag | rows | lone last word | stub | bad-break pts | fallback rows | lines | max word-space change |')
    print('|---|---|---|---|---|---|---|---|---|---|---|')
    for (lay, fk, v), st in stats.items():
        print('| %s | %s | %s %s | %.1f | %d | %d | %d | %.1f | %d | %d | %.0f%% |' % (
            lay, fk, v, VNAME[v], st['score'] / max(1, st['paras']), st['rows'], st['lone'], st['stub'],
            st['bad'], st['fallback'], st['lines'], st['wsmax']))


if __name__ == '__main__':
    main()
