# The `.mktbe` file format (version `MKTBE01`)

One file per material signature, for example `KRSvKN.mktbe`. Every number is little-endian.

## Signatures

A name is `K<white pieces>vK<black pieces>`. The letters are `R` Rua, `S` Khon, `N` Ma, `M` Met and
`P` Bia, sorted in this order (`R` < `S` < `N` < `M` < `P`). Only one orientation of each material
is stored:

- White has more pieces, or
- both sides have the same number of pieces and White's sorted list is not greater than Black's
  (compare type by type in the order above).

To look up a position whose material is stored the other way round:

1. swap the colours,
2. mirror every square vertically (`sq ^ 56`),
3. swap the side to move.

## Squares and index

Squares: `sq = 8 * rank + file`, so a1 = 0, h1 = 7, a8 = 56. Rank 1 is White's back rank.

Slots: the white Khun, the black Khun, then White's pieces in signature order, then Black's.
For `n` pieces in total the table has `size = 32 * 64^(n-1)` entries per side to move:

```
m   = (file(wk) >= 4) ? 7 : 0            // left-right mirror: the white Khun on files a-d
idx = rank(wk ^ m) * 4 + file(wk ^ m)    // 0..31
for every other slot i (in order):  idx = idx * 64 + (sq[i] ^ m)
```

Pieces of the same type are not sorted, so every permutation has its own entry with the same value.
Entries that are not legal positions hold `INVALID`:

- two pieces on one square,
- the side not to move in check,
- a Bia outside its relative ranks 3-5.

## File layout

```
char[8]  magic      "MKTBE01\0"
u64      size       entries per side to move (32 * 64^(n-1))
u32      log2 block block size in entries (15 for the published files: 32,768 entries)
u32      reserved   0
then twice, first for White to move, then for Black to move:
  u64    nblocks    ceil(size / block)
  u64    offsets[nblocks + 1]   byte offsets of the blocks, from the first byte after this array
  ...    nblocks independent zstd frames; frame b decodes to the entries [b * block, (b+1) * block)
```

To read one entry, decompress the single block that holds it. The engine caches the decoded blocks.

## Values

One byte per entry, from the side to move's point of view:

| byte | meaning |
|---|---|
| `255` | draw: no forced result (or longer than 253 plies) |
| `254` | invalid index |
| odd `d` (1..253) | the side to move wins, distance `d` plies |
| even `d` (0..252) | the side to move loses, distance `d` plies (`0`: checkmated) |

What `d` measures depends on the material. This is how the Thai counting rules (2569) fit into
one byte (rule numbers refer to `makruk/docs/MAKRUK_RULES.md` in
[platoo-engine](https://github.com/kiraro33/platoo-engine)):

- **Pieces' honor tables.** Exactly one side has only its Khun and no Bia is on the board.
  `d` is the plain distance to mate. The chasing side wins in the game only if `d` is not more than
  the plies it has left in the count (R5.6). Otherwise the game is a draw.
- **Board's honor tables.** Both sides have a piece and no Bia is on the board. `d` is the smallest
  board-count horizon `h = 128 - countPly` at which the side to move wins (odd) or loses (even).
  With a horizon of `h` plies the result holds if `d <= h`, else the game is a draw. With no count
  running, read it with `h = 127`.
  - A mate at ply `t` needs `h >= t`.
  - A capture at ply `t` that leaves the opponent bare and then wins the pieces' honor count
    needs `h >= t + 2` (R4.5).
- **Tables with Bia.** No count runs while a Bia is on the board (R4.11), so the value is final.
  `d` is the distance to mate, or to the move that removes the last Bia and wins the count that
  starts with it.

So the table answers both "who wins with best play" and "can it be done inside the count".
A prober must apply the horizon of the actual position: Platoo does this in `src/tbprobe.cpp`.

## Checking a file

`mktb probe -d <dir> "<fen>"` prints the value of a position. `mktb sample <SIG> <count> <seed> -d <dir>`
prints random legal positions with their values and legal moves. `tools/verify_engine.py` and
`tools/tb_engine_test.py` check tables and an engine's probing against each other.
