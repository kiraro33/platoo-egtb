# Makruk table file formats

Two versions exist. **Version 2** (`.mkts` / `.mktr`, below) is the current one: a tighter index and
"don't care" entries make it several times smaller, so 6-men tables fit. **Version 1** (`.mktbe`) is the
format of the first public 5-men set; it is described at the end.

# Version 2: `.mkts` and `.mktr`

Version 2 keeps every result of version 1 exact under the Thai counting rules 2569. What changes is how
positions are numbered and what is stored for positions whose value a prober can work out itself.

## Files

One or two files per material signature (signatures and their stored orientation as in version 1,
see "Signatures" below):

| file | read by | content |
|---|---|---|
| `<SIG>.mkts` | search and root | pawnless: the full 1-byte value of version 1; with Bia: WDL |
| `<SIG>.mktr` | root only | with Bia: distance to the next Bia move or capture (DTZ). Pawnless tables have none |

## Index

Squares are numbered as in version 1 (`sq = 8 * rank + file`). The pieces are placed in this order:

1. **The Khun pair.** One number `kk` for both Khuns. The two Khuns never stand on the same or on
   adjacent squares.
   - **Symmetry.** Tables without Khon and without Bia use all 8 symmetries of the board (mirror
     left-right, mirror up-down, flip along a1-h8). The white Khun is moved into the triangle a1-d1-d4
     (`file <= 3`, `rank <= file`). If it is on the diagonal (`rank == file`), the black Khun is moved
     on or below the diagonal (`rank <= file`). If both Khuns are on the diagonal, both choices (with and
     without the flip) are encoded and the smaller index is the one used: 462 Khun pairs.
   - Tables with a Khon or a Bia only use the left-right mirror (a Khon and a Bia move towards the
     opponent, so up-down and diagonal mirrors change the game): the white Khun on files a-d,
     1,806 Khun pairs.
   - `kk` counts the allowed pairs in the order (white Khun square, black Khun square), both
     ascending.
2. **Bia groups,** first the white Bia, then the black Bia. A Bia stands on its relative ranks 3-5:
   24 squares, numbered 0-23 from the lowest rank (White: a3 = 0 ... h5 = 23; Black: a4 = 0 ... h6 = 23).
3. **The other groups:** White's Rua, Khon, Ma, Met, then Black's in the same order.

All pieces of one colour and type form a **group** of `k` pieces, stored as one combination (their order
does not matter). For a group:

- **Bia groups:** the 24 Bia squares are the domain `D = 24`. Squares taken by earlier pieces are not
  removed (an overlap is an unused entry).
- **Other groups:** the domain is the 64 squares minus the squares of all earlier pieces,
  `D = 64 - (pieces placed before this group)`. A square `s` gets the reduced number
  `r = s - (number of earlier pieces on squares below s)`.
- With the reduced numbers sorted, `r_0 < r_1 < ... < r_(k-1)`, the group's rank is
  `rank = C(r_0, 1) + C(r_1, 2) + ... + C(r_(k-1), k)` (combinatorial number system), from 0 to
  `C(D, k) - 1`.

```
idx = kk
for every group g in the order above:  idx = idx * C(D_g, k_g) + rank_g
size = (number of Khun pairs) * product of C(D_g, k_g)     (entries per side to move)
```

Every position has exactly one index. An index that decodes to overlapping pieces, to a position whose
canonical index is another one (the second choice of a both-on-the-diagonal pair), or to an illegal
position (the side not to move in check) is **unused**: a prober never reads it, and the file holds
whatever compresses best there.

Examples: `KRRvKM` 462 x C(62,2) x C(60,1) = 52,417,520 entries; `KSNMvKR` 1,806 x 62 x 61 x 60 x 59
= 24,179,233,680; `KRPvKN` 1,806 x 24 x 61 x 60 = 158,644,320 (version 1: 34,359,738,368 for every
6-men table).

## File layout

```
char[8]  magic      "MKTB2S\0\0" (.mkts) or "MKTB2R\0\0" (.mktr)
u8       kind       0 pieces' honor, 1 board's honor, 2 Bia WDL (.mkts), 3 Bia DTZ (.mktr),
                    4 Bia DTZ with two bytes per entry (.mktr, only when a DTZ exceeds 253)
u8       sides      bit 0: White to move stored, bit 1: Black to move stored
u8       symmetry   0 left-right only, 1 all 8
u8       pieces     number of pieces, Khuns included
u32      log2 block block size in entries (15: 32,768)
u64      size       entries per side to move
then for every stored side, White to move first:
  u64    nblocks    ceil(size / block)
  u64    offsets[nblocks + 1]   byte offsets of the blocks, from the first byte after this array
  ...    nblocks independent zstd frames; frame b decodes to the entries [b * block, (b+1) * block)
```

The published files store both sides to move (`sides = 3`).

## Values

**`.mkts` of pawnless tables (kinds 0 and 1):** the byte of version 1, with the same meaning (odd `d`: the
side to move wins, even `d`: it loses, `255`: draw; pieces' honor `d` = plies to mate, board's honor `d` =
smallest board-count horizon, see "Values" in version 1). `d` is never reduced to win/draw/loss: whether
a win counts depends on `d <= h`.

**`.mkts` of tables with Bia (kind 2):** `0` the side to move loses, `1` draw, `2` the side to move wins.
No count runs while a Bia is on the board (R4.11), so this result is final.

**`.mktr` (kind 3):** the side to move wins (odd `d`) or loses (even `d`, `0`: checkmated) and `d` is the
number of plies to the next **zeroing move** (a Bia move, a promotion or a capture) on the best line: the
winner zeroes as soon as possible, the loser as late as possible. A zeroing move that wins counts 1, one
that loses counts 2. Draws hold any value (read the `.mkts` first). The root plays the winning move with
the smallest `d`: every zeroing move is irreversible and between two of them `d` falls by one each ply, so
the win is reached. The `d` is not a distance to mate.

**`.mktr` (kind 4):** the same `d`, two bytes per entry (little-endian, `65535` = draw; a block decodes
to `2 * block` bytes). The generator writes kind 4 only for a table where some `d` exceeds 253 (no count
runs while a Bia is on the board, so such a long win is still a win); every other table keeps kind 3.

### Don't care, and how to read a value

The stored value of a used entry may differ from the true value where a **capture** is a best move.
A prober gets the true value like this:

```
value(pos) = best(capture_value(pos), stored(pos))
capture_value(pos) = best, over the legal captures m of pos, of cost(m, value(pos after m))
                     (no capture: "none", worse than every value)
```

Every capture leads to a table with fewer pieces, so the recursion ends. `best` takes the better value for
the side to move:

- pawnless: a win with a smaller `d` > a win with a larger `d` > draw > a loss with a larger `d` > a loss
  with a smaller `d`;
- WDL: win > draw > loss.

`cost(m, c)` turns the value `c` of the position after the capture (for the opponent) into a value for
the side to move, exactly as the generator does (`move_cost` in `mktb.cpp`). Let `N` be the number of
pieces after the capture and `L` the counting limit of the chasing side's pieces then (R4.7: two Rua 8,
a Rua 16, two Khon 22, a Khon 44, two Ma 32, else 64).

| capture | pawnless table (kinds 0, 1) | table with Bia (kind 2) |
|---|---|---|
| leaves both sides bare | draw | draw |
| the opponent is checkmated (`c` = 0) | win 1 | win |
| board's honor to pieces' honor (the opponent is now bare) | win 3 if `c` is an even `d <= 2 * max(0, L - N)`, else draw | n/a |
| takes the last Bia, both sides keep a piece | n/a | `c` (board's honor, horizon 127): win if `c` even and `<= 127`, loss if `c` odd and `<= 127`, else draw |
| takes the last Bia, the opponent is now bare | n/a | win if `c` even and `<= 2 * max(0, L - N)`, else draw |
| the bare Khun takes the last Bia | n/a | loss if `c` odd and `<= 2 * (L - N) - 1`, else draw |
| any other capture | win `c + 1` if `c` is a loss, loss `c + 1` if `c` is a win (a loss `> 253` is a draw), draw if `c` is a draw | the opposite of `c`'s WDL |

A capture with promotion is one capture; the position after it has a Met in place of the Bia.

The generator writes the true value wherever `best(capture_value, true value)` would be wrong otherwise,
and elsewhere the value that compresses best (now: the value of the entry before it when allowed, else the
true value). Unused entries take the value of the entry before them.

## Generation

- Pawnless tables: retrograde analysis by levels as in version 1, the metric of version 1.
- Tables with Bia, two passes. Pass A finds win/draw/loss: a zeroing move whose result is already known
  counts as win 1 or loss 2, one into a position of the same table that is not decided yet is open. Pass B
  then computes the exact DTZ with every zeroing result known. Both passes must give the same
  win/draw/loss for every position, else the generator stops.
- Every file is read back after writing and every used entry is resolved as above and compared with the
  table in memory.
- Sub-tables are read from their `.mkts` files and resolved once when loaded.

# Version 1: `.mktbe` (`MKTBE01`)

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

Storing `d > 253` as a draw loses nothing. No count horizon is longer than 129 plies (board's honor:
`128 - countPly`; pieces' honor: `2 * (L + 1 - next) + 1` with `L <= 64` and `next >= 1`, where 1
only occurs in a position set up from a FEN), and with no count running the prober uses `h = 127`,
so a distance above 129 is a draw in every position the tables can be asked about. The analysis by levels is exact for every `d <= 253`, because a value depends
only on smaller values. Tables with Bia have no count; there the generator works with 16-bit values
(DTZ up to 65533) and writes a `.mktr` of kind 4 when a DTZ exceeds 253.
A prober must apply the horizon of the actual position: Platoo does this in `src/tbprobe.cpp`.

## Checking a file

`mktb probe -d <dir> "<fen>"` prints the value of a position. `mktb sample <SIG> <count> <seed> -d <dir>`
prints random legal positions with their values and legal moves. `tools/verify_engine.py` and
`tools/tb_engine_test.py` check tables and an engine's probing against each other.
