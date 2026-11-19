#!/usr/bin/env python3
"""Check the engine's table probing against `mktb sample`.

For random positions of each signature the engine (TBPath set) searches to depth 1.
Its root score comes from the tables (root move ranking), so it must match the
mktb value read with the counting horizon of the position:
  - win/draw/loss must agree,
  - pieces' honor (exact DTM): `score mate N` with N = (d + 1) / 2, or -d / 2,
  - the best move's child must have the best table value (checked through mktb probe;
    with Bia the value is the DTZ of format v2).
Indexing, colour flip and mirror errors show up as mismatches.

  python tb_engine_test.py --engine ./platoo --mktb ./mktb --tbpath tables --dir tables \
      --sigs KRvK KSMvKN KRPvK --count 200
  (on Windows with mktb in WSL: add --wsl Ubuntu and give --dir as a WSL path)
"""
import argparse
import re
import sys

from verify_engine import DRAW, INVALID, Engine, add_wsl_arg, horizon, men, parse_val, piece_at, use_wsl, wsl


def has_bia(fen):
    return any(c in "Pp" for c in fen.split()[0])


def bare(fen, color):
    pieces = [c for c in fen.split()[0] if c.isalpha() and c.lower() != "k"]
    return not any((c.isupper() if color == "w" else c.islower()) for c in pieces)


def go(eng, fen):
    eng.send(f"position fen {fen}")
    eng.send("go depth 1")
    score, best = None, None
    for l in eng.until("bestmove"):
        m = re.search(r"score (cp|mate) (-?\d+)", l)
        if m:
            score = (m.group(1), int(m.group(2)))
        if l.startswith("bestmove"):
            best = l.split()[1]
    return score, best


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--engine", required=True)
    ap.add_argument("--net")
    ap.add_argument("--tbpath", required=True)
    ap.add_argument("--sigs", nargs="+", required=True)
    ap.add_argument("--count", type=int, default=200)
    ap.add_argument("--seed", type=int, default=7)
    ap.add_argument("--dir", default="tables")
    ap.add_argument("--mktb", default="./mktb")
    ap.add_argument("--mktb-threads", type=int, default=4)
    add_wsl_arg(ap)
    a = ap.parse_args()
    use_wsl(a)

    eng = Engine(a.engine, a.net)
    eng.send(f"setoption name TBPath value {a.tbpath}")
    eng.isready()
    total_bad = 0
    for sig in a.sigs:
        rows = wsl(f"{a.mktb} sample {sig} {a.count} {a.seed} -t {a.mktb_threads} -d {a.dir}").splitlines()
        bad = checked = 0
        best_children = []
        for r in rows:
            fen, val, moves = r.split("|")
            v = parse_val(val)
            if not moves or v == INVALID:
                continue
            stm = fen.split()[1]
            if has_bia(fen):
                h = 10**9
            elif bare(fen, "w") or bare(fen, "b"):
                h = horizon(eng.d(fen)["count"], stm)
            else:
                h = 128  # fresh board count from a FEN without counting fields (R5.8)
            exp = 0 if v == DRAW or v > h else (1 if v % 2 else -1)
            dtm = not has_bia(fen) and (bare(fen, "w") or bare(fen, "b"))
            score, best = go(eng, fen)
            checked += 1
            kind, n = score
            got = (1 if n > 0 else -1 if n < 0 else 0) if kind == "mate" else (
                1 if n >= 10000 else -1 if n <= -10000 else 0 if n == 0 else None)
            ok = got == exp
            if ok and dtm and exp != 0:
                ok = kind == "mate" and n == ((v + 1) // 2 if exp > 0 else -(v // 2))
            if not ok:
                bad += 1
                if bad <= 5:
                    print(f"  {sig} {fen}: table {val} (h {h}), engine {kind} {n} best {best}")
            best_children.append((fen, best, v, h))
        # the chosen move keeps the table result (child value through mktb)
        kids = []
        for fen, best, v, h in best_children:
            kids.append(eng.d(fen, best)["fen"])
        out = wsl(f"{a.mktb} probe -t {a.mktb_threads} -d {a.dir}", "\n".join(kids) + "\n").splitlines() if kids else []
        bad_move = 0
        for ((fen, best, v, h), line), kid in zip(zip(best_children, out), kids):
            cv = parse_val(line.split("|")[2].strip())
            if v != DRAW and v <= h and v % 2 == 1:
                # a win: the move's cost in the parent's metric (mktb) equals the table value
                opp_loses = cv != DRAW and cv % 2 == 0
                if has_bia(fen) and (men(kid) < men(fen) or piece_at(fen, best[:2]) in "Pp"):
                    good = v == 1 and opp_loses  # a winning zeroing move (DTZ 1, format v2)
                elif not has_bia(fen) and not bare(fen, "w") and not bare(fen, "b") and (bare(kid, "w") or bare(kid, "b")):
                    good = v in (1, 3) and opp_loses  # board -> pieces' honor
                else:
                    good = cv == v - 1
                if not good:
                    bad_move += 1
                    if bad_move <= 5:
                        print(f"  MOVE {sig} {fen}: table {v}, played {best} -> child {cv}")
        total_bad += bad + bad_move
        print(f"{sig}: {checked} positions, score errors {bad}, move errors {bad_move}", flush=True)
    eng.send("quit")
    print("ALL OK" if total_bad == 0 else f"FAILURES: {total_bad}")
    return 1 if total_bad else 0


if __name__ == "__main__":
    sys.exit(main())
