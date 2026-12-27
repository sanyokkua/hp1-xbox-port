# The translator's tools

Python tools that turn an Xbox program (`default.xbe`) into C. Each one reads what the one before it wrote. They need Python 3.10 or later and
`capstone`. A port runs them through its own `tools/build_release.sh`; by hand, from this folder's parent:

| Step | Command | Writes |
|---|---|---|
| 1 | `python -m tools.xbe_parser <xbe> --json <file>` | header, sections, kernel imports, library versions |
| 2 | `python -m tools.disasm <xbe> -o <folder>` | `functions.json`, `xrefs.json`, `strings.json`, `labels.json`, `summary.json` |
| 3 | `python -m tools.func_id <xbe> -o <folder>` | which functions belong to the C runtime, RenderWare or the game |
| 4 | `python -m tools.recomp <xbe> --all --split 1000 --gen-dir <folder>` | the C files, the dispatch table and the stubs |

`--help` of each tool lists every option. Often needed:

| Tool | Option | What it does |
|---|---|---|
| `disasm` | `--text-only` | leaves the library sections out |
| `disasm` | `--extra-sections`, `--seed-functions` | more sections to search; known function starts ([when](../docs/pipeline/02-disassembly.md)) |
| `recomp` | `-f`, `--function` | one function only |
| `recomp` | `--mmio-sections` | sections whose code talks to the hardware's registers |
| `recomp` | `--coalesce-functions` | [functions with several entries](../docs/technical/function-coalescence.md) |

A call through a pointer goes through the dispatch table at run time. A target without a translation is reported by the running game; how it
becomes a seed: [indirect calls](../docs/technical/indirect-calls.md).

| Other tool | For |
|---|---|
| `seed_from_log`, `recomp/icall_feedback.py` | function starts that a run of the game has found |
| `doctor.py` | a report on what is missing after a translation |
| `symbolize.py`, `stackwalk.py` | from an address or a stack dump to the game's functions |
| `validate_ordinals.py`, `kernel_audit/` | the kernel functions: numbers and coverage |
| `abi_analysis/` | arguments and return values of functions |
| `conformance/` | compares translated code with the processor |
| `ghidra_naming/` | names of library functions, [with Ghidra](ghidra_naming/README.md) |

The C files are written anew by every translation: never edit them. A port changes a function with a hook in its `games/<id>/`.
