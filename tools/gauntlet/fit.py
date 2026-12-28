#!/usr/bin/env python3
"""One rating for an engine from a gauntlet against anchored opponents.

  tools/gauntlet/fit.py <games.pgn> [--anchors tools/gauntlet/anchors.tsv] [--engine ironfang]

anchors.tsv: tab-separated, columns read by header: name (PGN player name), version, rating / error
(CCRL 40/15) and blitz / blitz_error (CCRL Blitz), chosen with --list; the rest is for run.sh.
A rating of '-' marks an unrated guest: its games stay out of the fit, and the guest is rated
from the fitted rating afterwards (error: its games and the fitted rating's error).

Model: logistic Elo, E(d) = 1 / (1 + 10^(-d/400)), each opponent fixed at its list rating. The
maximum-likelihood rating R solves sum_i n_i E(R - R_i) = total score (draws count half).
Errors (95%, like fastchess and the rating lists):
  games:   from the scores of the openings, per opponent, propagated through the slope of the
           expected score. All games from one opening against one opponent count as one group:
           both colours belong together, and an opening that is played again brings little news;
  anchors: each opponent's list error, weighted by its share of the slope (taken independent);
  total:   the two in quadrature.
Per opponent it also prints the performance rating and its error; chi2 of the performances
against R (k-1 degrees of freedom) says whether the opponents agree with one number.
"""
import argparse
import math
import re
import sys
from collections import defaultdict
from pathlib import Path

Z95 = 1.959964


def expected(d):
    return 1.0 / (1.0 + 10.0 ** (-d / 400.0))


def slope(d):
    e = expected(d)
    return e * (1.0 - e) * math.log(10.0) / 400.0


def perf(score):
    score = min(max(score, 1e-6), 1 - 1e-6)
    return -400.0 * math.log10(1.0 / score - 1.0)


def read_games(pgn, engine):
    """(opponent, pair key, engine's score, opening) per game. A pair = both colours of one opening:
    fastchess with -repeat gives both games the same Round tag and FEN. Rounds start from 1 in every
    file, so the file is part of the key. The opening is its FEN and the moves marked as book."""
    games = []
    text = Path(pgn).read_text(errors="replace")
    for block in re.split(r"\n(?=\[Event )", text):
        tags = dict(re.findall(r'^\[(\w+) "([^"]*)"\]', block, re.M))
        if not tags or tags.get("Result") not in ("1-0", "0-1", "1/2-1/2"):
            continue
        white, black = tags.get("White"), tags.get("Black")
        if engine not in (white, black):
            continue
        opp = black if white == engine else white
        res = {"1-0": 1.0, "0-1": 0.0, "1/2-1/2": 0.5}[tags["Result"]]
        score = res if white == engine else 1.0 - res
        moves = re.sub(r"\s+", " ", block.split("\n\n", 1)[1] if "\n\n" in block else "")
        opening = (tags.get("FEN", ""), " ".join(re.findall(r"(\S+) \{book\}", moves)))
        games.append((opp, (str(pgn), tags.get("Round"), tags.get("FEN", "")), score, opening))
    return games


def group_variance(games):
    """Variance of the total score of (key, score, opening) games, with one group per opening."""
    groups = defaultdict(list)
    for _, score, opening in games:
        groups[opening].append(score)
    if len(groups) < 2:
        return 0.0
    mean = sum(score for _, score, _ in games) / len(games)
    spread = sum((sum(g) - len(g) * mean) ** 2 for g in groups.values())
    return spread * len(groups) / (len(groups) - 1)


def read_anchors(path, scale):
    """name -> (version, rating, error) on the chosen list; rating None = unrated guest."""
    lines = [l for l in Path(path).read_text().splitlines() if l.strip() and not l.startswith("#")]
    head = lines[0].split("\t")
    col = {h.split(" ")[0]: i for i, h in enumerate(head)}
    r_col, e_col = (col["rating"], col["error"]) if scale == "rating" else (col["blitz"], col["blitz_error"])
    anchors = {}
    for line in lines[1:]:
        c = line.split("\t")
        rated = c[r_col] != "-"
        anchors[c[0]] = (c[col["version"]], float(c[r_col]) if rated else None, float(c[e_col]) if rated else None)
    return anchors


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("pgn", nargs="+")
    ap.add_argument("--anchors", default=str(Path(__file__).with_name("anchors.tsv")))
    ap.add_argument("--engine", default="ironfang", help="PGN player name of the engine to rate")
    ap.add_argument("--only", help="comma-separated opponents to fit on (default all)")
    ap.add_argument("--list", choices=("rating", "blitz"), default="rating",
                    help="anchor ratings: rating = CCRL 40/15, blitz = CCRL Blitz")
    a = ap.parse_args()

    anchors = read_anchors(a.anchors, a.list)
    games = [g for p in a.pgn for g in read_games(p, a.engine)]
    if a.only:
        keep = set(a.only.split(","))
        games = [g for g in games if g[0] in keep]
    by_opp = defaultdict(list)
    for opp, key, score, opening in games:
        by_opp[opp].append((key, score, opening))
    missing = sorted(set(by_opp) - set(anchors))
    if missing:
        sys.exit(f"fit: {', '.join(missing)} not in {a.anchors}")
    guests = {o: by_opp.pop(o) for o in list(by_opp) if anchors[o][1] is None}

    rows = []  # opponent, rating, list error, n games, score, variance of the total score
    for opp, gs in sorted(by_opp.items(), key=lambda kv: -anchors[kv[0]][1]):
        pairs = defaultdict(list)
        for key, s, _ in gs:
            pairs[key].append(s)
        full = [sum(v) for v in pairs.values() if len(v) == 2]
        n = len(gs)
        score = sum(s for _, s, _ in gs)
        var = group_variance(gs)
        ptnml = [sum(1 for x in full if x == k / 2) for k in range(5)]
        wins = sum(1 for _, s, _ in gs if s == 1.0)
        losses = sum(1 for _, s, _ in gs if s == 0.0)
        rows.append(dict(opp=opp, version=anchors[opp][0], rating=anchors[opp][1], err=anchors[opp][2],
                         n=n, score=score, var=var, w=wins, l=losses, d=n - wins - losses, ptnml=ptnml))

    total = sum(r["score"] for r in rows)
    n_all = sum(r["n"] for r in rows)
    if n_all == 0:
        sys.exit("fit: no games")
    # Newton on f(R) = sum n_i E(R - R_i) - total
    R = sum(r["rating"] * r["n"] for r in rows) / n_all
    for _ in range(100):
        f = sum(r["n"] * expected(R - r["rating"]) for r in rows) - total
        df = sum(r["n"] * slope(R - r["rating"]) for r in rows)
        step = max(min(f / df, 200.0), -200.0)
        R -= step
        if abs(step) < 1e-9:
            break
    df = sum(r["n"] * slope(R - r["rating"]) for r in rows)
    sd_games = math.sqrt(sum(r["var"] for r in rows)) / df
    sd_anchor = math.sqrt(sum((r["n"] * slope(R - r["rating"]) / df * r["err"] / Z95) ** 2 for r in rows))
    sd_total = math.hypot(sd_games, sd_anchor)

    print(f"{'opponent':<14} {'version':<14} {'list':>6} {'games':>5} {'W-D-L':>12} {'score':>6} "
          f"{'diff':>12} {'perf':>6}  ptnml")
    chi2 = 0.0
    for r in rows:
        s = r["score"] / r["n"]
        d = perf(s)
        sd_d = math.sqrt(r["var"]) / (r["n"] * slope(d)) if r["var"] > 0 else float("inf")
        sd_p = math.hypot(sd_d, r["err"] / Z95)
        chi2 += ((r["rating"] + d - R) / sd_p) ** 2
        print(f"{r['opp']:<14} {r['version']:<14} {r['rating']:>6.0f} {r['n']:>5} "
              f"{r['w']:>4}-{r['d']}-{r['l']:<4} {100 * s:>5.1f}% {d:>+6.0f}+-{Z95 * sd_d:<4.0f} "
              f"{r['rating'] + d:>6.0f}  {'-'.join(map(str, r['ptnml']))}")
    k = len(rows)
    print(f"\n{a.engine}: {R:.0f} +- {Z95 * sd_total:.0f} (95%; games +- {Z95 * sd_games:.0f}, "
          f"anchors +- {Z95 * sd_anchor:.0f}), {n_all} games, score {100 * total / n_all:.1f}%")
    groups = len({(r["opp"], g[2]) for r in rows for g in by_opp[r["opp"]]})
    print(f"openings: {groups} different ones, counted per opponent, in {n_all} games")
    for opp, gs in sorted(guests.items()):
        n = len(gs)
        score = sum(sc for _, sc, _ in gs) / n
        sd_score = math.sqrt(group_variance(gs)) / n
        d = perf(score)
        sd_d = sd_score / slope(d) if sd_score > 0 else float("inf")
        wins = sum(1 for _, sc, _ in gs if sc == 1.0)
        losses = sum(1 for _, sc, _ in gs if sc == 0.0)
        print(f"guest {opp} ({anchors[opp][0]}): {R - d:.0f} +- {Z95 * math.hypot(sd_d, sd_total):.0f} "
              f"({n} games vs {a.engine}, {wins}-{n - wins - losses}-{losses}, {100 * score:.1f}%, "
              f"{a.engine} {d:+.0f} +- {Z95 * sd_d:.0f})")
    if k > 1:
        print(f"agreement: chi2 {chi2:.1f} on {k - 1} dof (about {k - 1} +- {math.sqrt(2 * (k - 1)):.1f} "
              f"if one number fits all opponents)")


if __name__ == "__main__":
    main()
