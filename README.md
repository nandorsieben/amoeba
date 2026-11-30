# 15×15 Freestyle Gomoku

Also known as Five in a row. The game is called Amőba in Hungarian.

## Game description

The 15×15 board starts empty. Black moves first. Players alternate placing
one stone on an empty intersection. Either player wins with five or more
consecutive stones horizontally, vertically, or diagonally. A full board
without a winner is a draw.

## Solver

### Compiling the solver

```sh
mkdir -p bin
g++ -O3 -std=c++20 go-moku_solver.cpp -o bin/go-moku_solver
```

### Solving a position

The endgame solver reads one whitespace-separated move history per line from
standard input and prints one JSON result per line. Moves alternate Black and
White, starting with Black. Coordinates run from `a1` to `o15`.

This example gives Black an immediate win and exports a proof DAG, a
directed acyclic graph that describes a winning strategy.

```sh
echo 'h8 a1 i8 a3 j8 a5 k8 a7' |
  bin/go-moku_solver 31 0 225 5000000 \
    --attacker=black --quiet=12 --quiet-depth=2 --proof-dag > proof.json
```

#### Solver options

```text
bin/go-moku_solver DEPTH CASE_MS TARGET_PLIES [NODE_LIMIT] [OPTIONS]
```

| Argument | Meaning |
| --- | --- |
| `DEPTH` | Tactical search depth, 1–31. |
| `CASE_MS` | Time budget per position in milliseconds. Use 0 for no time limit. |
| `TARGET_PLIES` | Absolute ply horizon from the empty board, 1–225. The move history counts toward it. |
| `NODE_LIMIT` | Search node budget, 1–8,000,000. Defaults to 400,000. |

#### Solver flags

| Option | Meaning |
| --- | --- |
| `--proof-dag` | Export a complete proof DAG when available. |
| `--proof-tree` | Export the solver's sparse search tree. |
| `--attacker=black` or `--attacker=white` | Search for a win by the specified side. Without this option, the solver tries the side to move and then the other side if needed. |
| `--quiet=WIDTH` | Try up to this many candidate quiet Black moves at the first level of the quiet search, from 0 to 225. The default is 0. |
| `--quiet-depth=DEPTH` | Quiet-move recursion depth, 1–3. The default is 1. Use a positive quiet width with this option. |
| `--prefer=MOVE` | Try this coordinate first in the quiet-move search when it is a candidate. Requires a positive quiet width. |
| `--expand-root` | Start with quiet-move search. Requires a positive quiet width. |
| `--rank-moves` | Return ranked legal moves for the side to move. |

## Playable file

The [browser game](https://nandorsieben.github.io/amoeba/play_go-moku.html)
lets you play as White. The [HTML source](play_go-moku.html) contains an opening
book and a WebAssembly build of the endgame solver.

### Opening database

The standalone opening database is in `go-moku_opening.json`.

### WebAssembly solver options

At an opening-book handoff, the HTML uses the equivalent of this native
command.

```sh
bin/go-moku_solver 31 0 225 5000000 \
  --attacker=black --quiet=12 --quiet-depth=2 --proof-dag
```

The WebAssembly build caps its heap at 768 MiB.

## Verifier

### Compiling the verifier

```sh
mkdir -p bin
g++ -O3 -std=c++17 go-moku_verifier.cpp -o bin/go-moku_verifier
```

### Checking a proof

The verifier reads one JSON document, either the solver result or the
proof itself. The following command checks `proof.json` from the solver example.

```sh
bin/go-moku_verifier < proof.json
```

The sample proof produces `"status":"verified"` and exit code 0.

### Verifier options

```text
bin/go-moku_verifier [--seconds N] [--max-plies N]
```

- `--seconds N` sets a positive checking time budget in seconds. The default is 10.
- `--max-plies N` overrides the absolute ply horizon, counting the moves
  already in the supplied history. Use a value greater than the history
  length and at most 225. Omit it to use the horizon in the proof.
- `--help` prints usage.

Exit code 1 means the proof was unverified.

## References

This release adapts RV2’s exact-five opening database and solver for
freestyle play. [RV2 project](https://github.com/maximrud/rv2)

L. V. Allis, H. J. van den Herik, and M. P. H. Huntjens, “Go-Moku Solved by
New Search Techniques.” In the original 1993 paper, the authors reported
that Black can force a win on a 15×15 board in both freestyle and
exact-five Go-Moku. [1993 AAAI Fall Symposium paper, Technical Report FS-93-02, pp. 1–9](https://cdn.aaai.org/Symposia/Fall/1993/FS-93-02/FS93-02-001.pdf)

The journal version appeared in *Computational Intelligence* 12(1), pp. 7–23, 1996. [DOI 10.1111/j.1467-8640.1996.tb00250.x](https://doi.org/10.1111/j.1467-8640.1996.tb00250.x)

## Acknowledgement

ChatGPT was used to develop these files. I thank OpenAI for providing complimentary access to ChatGPT through the “ChatGPT for Academic Researchers” program.
