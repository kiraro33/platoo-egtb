# platoo-egtb: Makruk endgame tablebases

Exact endgame tables for **Makruk (Thai chess)** with up to **5 pieces** (both Khuns included), under
the Thai counting rules of 2569 (นับศักดิ์กระดาน / นับศักดิ์หมาก). Every position of every material
is solved: who wins, and whether the win fits inside the count.

- **Tables (download):** [huggingface.co/datasets/kiraro33/platoo-egtb-5men](https://huggingface.co/datasets/kiraro33/platoo-egtb-5men)
  holds 145 `.mktbe` files (5 with 3 pieces, 30 with 4, 110 with 5), 10.5 GB.
- **Engine:** [platoo-engine](https://github.com/kiraro33/platoo-engine) reads them. Build it with `tb=yes`,
  then `setoption name TBPath value <folder>`.
- **This repository:** the generator `mktb`, the [file format](FORMAT.md), and tools to check
  tables against an engine.

## Use the tables

```
huggingface-cli download kiraro33/platoo-egtb-5men --repo-type dataset --local-dir makruk-egtb
sha256sum -c makruk-egtb/SHA256SUMS            # optional check
```

Then, in Platoo:

```
setoption name TBPath value /path/to/makruk-egtb
```

When the root position is in the tables, Platoo prints a line like the one below. GUIs and bots
can use it to accept or offer draws.

```
info string tb <win|draw|loss> <plies> raw <win|draw|loss> <bia|board|pieces|bare>
```

- The first result already applies the count; `raw` is the result without any count.
- The last word says which counting rule the position is under.

## Build and run the generator

```
bash build.sh                        # needs g++ (C++20), zstd, liblzma; see the script
./mktb gen KRvK KSMvKN -d tables     # single tables (sub-tables are made on demand)
bash generate_all.sh tables          # everything up to 5 pieces, then .mktbe for the engine
./mktb probe -d tables "8/8/8/4k3/8/8/8/R3K3 w - - 0 1"
```

Commands:

| command | what it does |
|---|---|
| `gen <SIG...>` | generate tables (`.mktbz`, xz blocks) |
| `pack <SIG...>` | write the engine format `.mktbe` (zstd blocks, checked by reading back) |
| `probe [fen...]` | print the value of positions (also reads `.mktbe`) |
| `sample <SIG> <n> <seed>` | print random legal positions with their values and legal moves |

Options:

- `-t` sets the threads.
- `-d` sets the table folder.

Resources for all 145 tables:

- Memory: at most 4.5 GB (peak, KSPvKP).
- Time: about 2.5 hours on a 24-thread machine.

How it works:

- Forward-iterative retrograde analysis, one byte per position, for both sides to move.
- Captures and Bia promotions (to Met) lead into smaller tables, which `mktb` generates first.

## Checks

- `tools/verify_engine.py` compares, at random positions, the table's moves with the engine's
  `go perft 1`. It also checks that each table value equals the minimax over its children, where
  the engine applies every move and reports the counting state.
- `tools/tb_engine_test.py` checks the engine's own table probing (root scores, mate distances,
  best moves) against `mktb`.

Both need a Platoo binary. See the usage notes at the top of each script.

## License

- The code (`mktb.cpp`, scripts) is GPL-3.0, like Platoo and Stockfish (see `COPYING`).
- The generated tables on Hugging Face are CC BY 4.0.

---

## ภาษาไทย

ฐานข้อมูลเผด็จหมากรุกไทยแบบสมบูรณ์ ครอบคลุมทุกตำแหน่งที่มีหมากไม่เกิน 5 ตัว (รวมขุนทั้งสองฝ่าย) ตามกติกาการนับศักดิ์กระดานและนับศักดิ์หมากปี 2569 แต่ละตำแหน่งบอกได้ทั้งผลแพ้ชนะ และบอกได้ว่าชนะทันภายในการนับหรือไม่

- **ดาวน์โหลดไฟล์:** [Hugging Face](https://huggingface.co/datasets/kiraro33/platoo-egtb-5men) มี 145 ไฟล์ ขนาด 10.5 GB
- **ใช้กับเอนจิน:** [Platoo](https://github.com/kiraro33/platoo-engine) คอมไพล์ด้วย `tb=yes` แล้วสั่ง `setoption name TBPath value <โฟลเดอร์>`
- **repo นี้มี:**
  - โปรแกรมสร้างไฟล์ `mktb`
  - เอกสารรูปแบบไฟล์ ([FORMAT.md](FORMAT.md), ภาษาอังกฤษ)
  - สคริปต์ตรวจความถูกต้อง
