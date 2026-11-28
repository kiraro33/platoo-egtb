<div align="center">

  <img src="assets/platoo-logo.png" alt="Platoo logo" width="220">

  <h3>platoo-egtb</h3>

  Makruk (Thai chess) endgame tablebases for the Platoo engine

  **English** | [ภาษาไทย](README.md)

</div>

Exact endgame tables for **Makruk (Thai chess)** with up to **6 pieces** (both Khuns included), under
the Thai counting rules of 2569 (นับศักดิ์กระดาน / นับศักดิ์หมาก). Every position of every material
is solved: who wins, in how many plies, and whether the win fits inside the count.

> [!TIP]
> **Try the tables online:** open the analysis page
> **[play.platoomakruk.in.th/analysis](https://play.platoomakruk.in.th/analysis)**. With 5 pieces or
> fewer on the board the engine plays from the tables (5-pieces v1) automatically.

## Sets

| Set | Files | Size | Download | Engine and how to use it |
|---|---|---|---|---|
| **5 pieces, v1** | 145 `.mktbe` | 10.5 GB | [kiraro33/platoo-egtb-5men](https://huggingface.co/datasets/kiraro33/platoo-egtb-5men) | [platoo-engine](https://github.com/kiraro33/platoo-engine) built with `make tb=yes` (v1 is the default), then `TBPath value <5men-v1>`. Also used by the online analysis page |
| **5 pieces, v2** | 145 `.mkts` + 61 `.mktr` | 4.5 GB | [kiraro33/platoo-egtb-5men-v2](https://huggingface.co/datasets/kiraro33/platoo-egtb-5men-v2) | platoo-engine built with `make tb=yes tbformat=v2`, then `TBPath value <5men-v2>` |
| **6 pieces, v2** | 365 tables | about 690 GB | on request (see below) | same `tbformat=v2` build, together with 5 pieces v2: `TBPath value <5men-v2>;<6men>` |

- An engine reads one format only: a `tbformat=v1` build ignores v2 files and the other way round (it
  prints which `tbformat` the folder needs). Changing `tbformat` needs `make objclean` first.
- Table support is a build option (`tb=yes`, needs zstd). The release binaries of platoo-engine are built
  without it, so build from source to use the tables.
- The 5-pieces sets hold 5 tables with 3 pieces, 30 with 4 and 110 with 5; the 6-pieces set adds 365.

**Getting the 6-pieces tables:** they are too large for a public download. Open an
[issue](https://github.com/kiraro33/platoo-egtb/issues) saying what you want to use them for and how you
can receive them (for example by sending a disk, or only some tables). You can also generate them
yourself with `mktb` from this repository.

## v1 and v2

Both versions give the same win/draw/loss for every position, with the count applied; every position
was compared. They differ in how the tables are stored:

| | v1 (`.mktbe`) | v2 (`.mkts` / `.mktr`) |
|---|---|---|
| Size of the 5-pieces set | 10.5 GB | 4.5 GB |
| Index | every placement | tighter: Khun pair by symmetry, identical pieces counted once, Bia only on the ranks it can stand on |
| Positions where a capture is best | stored | "don't care": the prober finds the value with a short capture search |
| Tables with Bia | distance to mate or to a won count | WDL for the search (`.mkts`) + distance to the next Bia move or capture (DTZ, `.mktr`) for the root |
| Pawnless tables | distance in plies | the same |
| 6 pieces | no | yes |

- An engine reads only one format. Use the set that matches your engine.
- With Bia, the "mate in N" a v2 engine shows at the root counts plies to the next Bia move or
  capture, not to mate. The moves still keep every won result inside the count.
- In a test match (5,762 games, 10+0.1) the same engine with v2 tables scored -2.0 ± 2.4 Elo against
  v1: no measurable difference.

## Use the tables

```
hf download kiraro33/platoo-egtb-5men-v2 --repo-type dataset --local-dir makruk-egtb-v2
sha256sum -c makruk-egtb-v2/SHA256SUMS         # optional check
```

(The v1 set is `kiraro33/platoo-egtb-5men`.) Then, in Platoo built with `tb=yes tbformat=v2` (`tb=yes` for the v1 set); separate several
folders with `;`:

```
setoption name TBPath value /path/to/makruk-egtb-v2
setoption name TBPath value /path/to/makruk-egtb-v2;/path/to/egtb-6men
```

When the root position is in the tables, Platoo prints a line like the one below. GUIs and bots
can use it to accept or offer draws.

```
info string tb <win|draw|loss> <plies> raw <win|draw|loss> <bia|board|pieces|bare>
```

- The first result already applies the count; `raw` is the result without any count.
- The last word says which counting rule the position is under.

## Build and run the generator

`mktb` in this repository writes format v2 (the v1 set on Hugging Face was made with commit `0abd073`).

```
bash build.sh                        # needs g++ (C++20) and zstd; see the script
./mktb gen KRvK KSMvKN -d tables     # single tables (sub-tables are made on demand)
bash generate_all.sh tables          # everything up to 5 pieces (generate_all.sh tables 64 6: up to 6, 64 threads)
./mktb probe -d tables "8/8/8/4k3/8/8/8/R3K3 w - - 0 1"
```

Commands:

| command | what it does |
|---|---|
| `gen <SIG...>` | generate tables: `<SIG>.mkts` (+ `.mktr` with Bia), read back and checked |
| `probe [fen...]` | print the value of positions |
| `sample <SIG> <n> <seed>` | print random legal positions with their values and legal moves |
| `compare <SIG...> -v1 <dir>` | compare every position with a v1 `.mktbe` |
| `info <SIG...>` | index size of a signature |

Options:

- `-t` sets the threads.
- `-d` sets the table folder.

Resources:

- All 145 5-pieces tables: about 1 hour on one cluster node.
- All 365 6-pieces tables: about 146 node-hours; the largest tables need up to 137 GB of memory, and
  the run needs several TB of scratch space.

How it works:

- Retrograde analysis for both sides to move.
- Captures and Bia promotions (to Met) lead into smaller tables, which `mktb` generates first.
- [FORMAT.md](FORMAT.md) describes both file formats.

## Checks

- `tools/verify_engine.py` compares, at random positions, the table's moves with the engine's
  `go perft 1`. It also checks that each table value equals the minimax over its children, where
  the engine applies every move and reports the counting state.
- `tools/tb_engine_test.py` checks the engine's own table probing (root scores, mate distances,
  best moves) against `mktb`.
- The 5-pieces v2 set was compared with v1 at every position (`mktb compare`): all results agree.

Both need a Platoo binary. See the usage notes at the top of each script.

## License

- The code (`mktb.cpp`, scripts) is GPL-3.0, like Platoo and Stockfish (see `COPYING`).
- The generated tables on Hugging Face are CC BY 4.0.
