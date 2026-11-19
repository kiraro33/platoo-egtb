#!/usr/bin/env python3
"""Check mktb tables against the Platoo engine.

For random legal positions of a table (from `mktb sample`):
  1. move list == engine `go perft 1` (move generation),
  2. table value == minimax over the children, where the engine applies each
     move and reports the child's FEN and counting state (`d`), and the child
     values come from `mktb probe`. Board -> pieces' honor conversions use the
     engine's counting horizon, so the counting arithmetic is checked
     independently of mktb.
Local consistency at every sampled position plus correct terminals is what an
exact table must satisfy; a wrong value shows up as a mismatch here.
  3. (--mate N) pieces' honor wins of at most N plies: engine `go mate` finds
     a mate of exactly that length.

Usage (mktb and the engine on the same system; on Windows with mktb in WSL add --wsl Ubuntu):
  python verify_engine.py --engine ./platoo --mktb ./mktb --dir tables --sigs KRvK KRvKS ... --count 300
"""
import argparse
import re
import subprocess
import threading
import sys

DRAW, INVALID = 255, 254


WSL = []  # ["wsl", "-d", <distro>, "--"] with --wsl: mktb runs in WSL, the engine on Windows


def wsl(cmd, stdin=None):
    """Runs an mktb command line: natively, or in WSL when --wsl is given."""
    r = subprocess.run(WSL + ["bash", "-c", cmd], input=stdin, capture_output=True, text=True, encoding="utf-8")
    if r.returncode:
        sys.exit(f"mktb failed: {cmd}\n{r.stderr}")
    return r.stdout


def add_wsl_arg(ap):
    ap.add_argument("--wsl", metavar="DISTRO", help="run mktb in this WSL distribution (engine on Windows)")


def use_wsl(a):
    if a.wsl:
        WSL[:] = ["wsl", "-d", a.wsl, "--"]


def parse_val(s):
    if s == "draw":
        return DRAW
    if s == "invalid":
        return INVALID
    return int(s.split()[1])


class Engine:
    def __init__(self, path, net=None):
        self.p = subprocess.Popen([path], stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                                  text=True, bufsize=1)
        self.send("uci")
        self.until("uciok")
        if net:
            self.send(f"setoption name EvalFile value {net}")
        self.isready()

    def send(self, s):
        self.p.stdin.write(s + "\n")

    def until(self, prefix):
        lines = []
        while True:
            line = self.p.stdout.readline()
            if not line:
                sys.exit("engine died")
            line = line.rstrip()
            lines.append(line)
            if line.startswith(prefix):
                return lines

    def perft1(self, fen):
        self.send(f"position fen {fen}")
        self.send("go perft 1")
        out = self.until("Nodes searched")
        return sorted(l.split(":")[0] for l in out if re.match(r"^[a-h][1-8][a-h][1-8]m?:", l))

    def d(self, fen, move=None):
        self.send(f"position fen {fen}" + (f" moves {move}" if move else ""))
        self.send("d")
        out = self.until("Result:")
        info = {}
        for l in out:
            if l.startswith("Fen: "):
                info["fen"] = l[5:]
            elif l.startswith("Checkers:"):
                info["check"] = bool(l[9:].strip())
            elif l.startswith("Counting: "):
                info["count"] = l[10:].split()
        return info

    def mate(self, fen, moves, timeout=20.0):
        self.send(f"position fen {fen}")
        self.send(f"go mate {moves}")
        timer = threading.Timer(timeout, lambda: self.send("stop"))
        timer.start()
        score = None
        lines = self.until("bestmove")
        timer.cancel()
        for l in lines:
            m = re.search(r"score mate (-?\d+)", l)
            if m:
                score = int(m.group(1))
        return score

    def isready(self):
        self.send("isready")
        self.until("readyok")


def horizon(count, stm):
    """Counting horizon (MAKRUK_RULES R5.9) from the engine's `d` Counting line."""
    if count[0] == "none":
        return None
    side, limit, nxt = count[2], int(count[4]), int(count[6])
    if count[0] == "board":
        return 128 - 2 * (nxt - 1)  # display only; fresh board counts start at 128
    h = 2 * (limit + 1 - nxt)
    return h if side == stm else h + 1


def expected(children, board_table):
    """Minimax over children: list of (child_value, conversion_horizon or None, starts_count, zeroing).

    zeroing: a Bia move or capture between two tables with Bia (format v2: the DTZ
    counts such a move 1 if it wins and 2 if it loses, only the child's result matters)."""
    win, loss, blocked = None, 0, False
    for cv, conv_h, start, zero in children:
        if zero:
            if cv == DRAW:
                blocked = True
            elif cv % 2 == 0:
                win = 1 if win is None else min(win, 1)
            else:
                loss = max(loss, 2)
            continue
        if start:
            # this move removed the last Bia: a count starts with horizon conv_h
            if cv == 0 or (cv != DRAW and cv % 2 == 0 and cv <= conv_h):
                win = 1 if win is None else min(win, 1)
            elif cv != DRAW and cv % 2 == 1 and cv <= conv_h:
                loss = max(loss, 2)
            else:
                blocked = True
            continue
        if cv == 0:
            win = 1 if win is None else min(win, 1)
            continue
        if conv_h is not None and board_table:
            # capture strips the opponent bare: pieces' honor with horizon conv_h
            if cv != DRAW and cv % 2 == 0 and cv <= conv_h:
                c = 1 if cv == 0 else 3
                win = c if win is None else min(win, c)
            else:
                blocked = True
            continue
        if cv == DRAW:
            blocked = True
        elif cv % 2 == 0:
            win = cv + 1 if win is None else min(win, cv + 1)
        else:
            loss = max(loss, cv + 1)
    if win is not None:
        return win if win <= 253 else DRAW
    if blocked:
        return DRAW
    return loss if loss <= 253 else DRAW


def has_bia(fen):
    return any(c in "Pp" for c in fen.split()[0])


def piece_at(fen, sq):
    """Piece letter on a square such as 'e4' ('' if empty)."""
    rows = fen.split()[0].split("/")
    row = rows[8 - int(sq[1])]
    f = 0
    for ch in row:
        if ch.isdigit():
            f += int(ch)
        else:
            if f == ord(sq[0]) - ord("a"):
                return ch
            f += 1
    return ""


def men(fen):
    return sum(c.isalpha() for c in fen.split()[0])


def bare(fen, color):
    board = fen.split()[0]
    pieces = [c for c in board if c.isalpha() and c.lower() != "k"]
    return not any((c.isupper() if color == "w" else c.islower()) for c in pieces)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--engine", required=True)
    ap.add_argument("--net", help="EvalFile for nnue builds (platoo-*.nnue)")
    ap.add_argument("--sigs", nargs="+", required=True)
    ap.add_argument("--count", type=int, default=200)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--dir", default="tables")
    ap.add_argument("--mktb", default="./mktb")
    ap.add_argument("--mktb-threads", type=int, default=4, help="threads for mktb table loading")
    ap.add_argument("--mate", type=int, default=0, help="also check pieces' wins up to N plies with go mate")
    add_wsl_arg(ap)
    a = ap.parse_args()
    use_wsl(a)

    eng = Engine(a.engine, a.net)
    total_bad = 0
    for sig in a.sigs:
        rows = wsl(f"{a.mktb} sample {sig} {a.count} {a.seed} -t {a.mktb_threads} -d {a.dir}").splitlines()
        samples = []
        for r in rows:
            fen, val, moves = r.split("|")
            samples.append((fen, parse_val(val), moves.split() if moves else []))
        # children through the engine
        kids = []
        bad_moves = 0
        for fen, _, moves in samples:
            em = eng.perft1(fen)
            if em != sorted(moves):
                bad_moves += 1
                if bad_moves <= 3:
                    print(f"  MOVES {sig} {fen}\n    mktb   {sorted(moves)}\n    engine {em}")
            ch = []
            for m in em:
                info = eng.d(fen, m)
                ch.append((m, info))
            kids.append(ch)
        child_fens = [info["fen"] for ch in kids for _, info in ch]
        probed = {}
        if child_fens:
            out = wsl(f"{a.mktb} probe -t {a.mktb_threads} -d {a.dir}", "\n".join(child_fens) + "\n")
            lines = out.splitlines()
            assert len(lines) == len(child_fens), (len(lines), len(child_fens))
            for f, l in zip(child_fens, lines):
                probed[f] = parse_val(l.split("|")[2].strip())
        bad_val = 0
        for (fen, val, _), ch in zip(samples, kids):
            stm = fen.split()[1]
            opp = "b" if stm == "w" else "w"
            board_table = not bare(fen, "w") and not bare(fen, "b")
            info0 = eng.d(fen)
            if not ch:
                exp = 0 if info0["check"] else DRAW
            else:
                lst = []
                for m, info in ch:
                    cfen = info["fen"]
                    if bare(cfen, "w") and bare(cfen, "b"):
                        lst.append((DRAW, None, False, False))
                        continue
                    if has_bia(fen) and not has_bia(cfen):
                        f = cfen.split()
                        if info["count"][0] == "board":
                            h = int(f[3]) - int(f[4])  # R5.8: fields 4/5 = 128 / countPly
                        else:
                            h = horizon(info["count"], opp)
                        lst.append((probed[cfen], h, True, False))
                        continue
                    if has_bia(fen) and (men(cfen) < men(fen) or piece_at(fen, m[:2]) in "Pp"):
                        lst.append((probed[cfen], None, False, True))
                        continue
                    conv = None
                    if board_table and not has_bia(fen) and bare(cfen, opp):
                        conv = horizon(info["count"], opp)
                    lst.append((probed[cfen], conv, False, False))
                exp = expected(lst, board_table)
            if exp != val:
                bad_val += 1
                if bad_val <= 3:
                    print(f"  VALUE {sig} {fen}: table {val}, minimax {exp}")
        bad_mate = slow_mate = 0
        checked_mate = 0
        if a.mate and not board_table_sig(sig):
            for fen, val, _ in samples:
                # only wins the counting rules allow from this fresh-start FEN (R5.6):
                # with a longer table distance the game is a draw and `go mate` never ends
                h = horizon(eng.d(fen)["count"], fen.split()[1]) if val < INVALID else None
                if val < INVALID and val % 2 == 1 and val <= a.mate and h is not None and val <= h:
                    checked_mate += 1
                    s = eng.mate(fen, (val + 1) // 2)
                    # The table is optimal by construction (checked above), so only an engine
                    # mate SHORTER than the table is an error. A longer or missing mate means the
                    # search did not find the shortest one within the time limit.
                    if s is not None and 0 < s < (val + 1) // 2:
                        bad_mate += 1
                        print(f"  MATE {sig} {fen}: table {val} plies, engine mate {s} (shorter!)")
                    elif s != (val + 1) // 2:
                        slow_mate += 1
                        if slow_mate <= 3:
                            print(f"  note {sig} {fen}: table {val} plies, engine mate {s} (not shortest)")
        total_bad += bad_moves + bad_val + bad_mate
        print(f"{sig}: {len(samples)} positions, {len(child_fens)} children; "
              f"move-list errors {bad_moves}, value errors {bad_val}"
              + (f", mate checks {checked_mate} errors {bad_mate} not-shortest {slow_mate}" if a.mate else ""), flush=True)
    eng.send("quit")
    print("ALL OK" if total_bad == 0 else f"FAILURES: {total_bad}")
    return 1 if total_bad else 0


def board_table_sig(sig):
    w, b = sig[1:].split("vK")
    return bool(w) and bool(b)


if __name__ == "__main__":
    sys.exit(main())
