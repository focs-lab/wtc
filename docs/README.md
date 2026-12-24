# Documentation

| File | What it is |
| --- | --- |
| `vision.md` | Why the project exists and the transformations it intends to perform |
| `audit.md` | Known defects in the current code: September 2026 for the queue analysis, October for the layout passes |
| `glossary.md` | The terms and abbreviations this repository uses |
| `gate.md` | The first gate: one producer, one consumer, proved on real C++ and measured |
| `mvp.md` | What the compiler does now, with a command and its remarks for each transformation |
| `evaluation.md` | The evaluation: its questions, baselines and method, the results so far, and the threats to them |
| `corpus.md` | What people pad by hand, counted across 17 codebases, and what the false-sharing analysis finds on memcached |
| `census-dynamic.md` | Which mutexes and `shared_ptr` counts only one thread touches, counted at run time in six programs under two loads each: the ceiling for removing a mutex or an atomic count by proving the object confined |
| `related-work.md` | What the compiler does against where each technique was done before, claim by claim, with checked citations; papers collected earlier are linked from `related-works/` |
| `declared-topology-audit.md` | Hand-declared queue topologies read in DPDK's examples and in users of four SPSC libraries: which hold, which only by convention, and what a compiler check needs |
| `delegation.md` | Running the critical sections of a hot mutex on a server thread while it is contended: what the pass delegates, the legality proof and its refusals, the runtime and where it runs a section, the contract and its assumptions, and LevelDB |
| `path-report.md` | `--report-path`: what memory a latency path touches and which other threads touch it, what the report leaves out, and how it compares with a reading by hand |
| `fusion-report.md` | `--report-fusion`: what is in the way of running a queue's consumer on its producer's thread, what the report leaves out, and how it compares with a reading by hand |
| `fuse.md` | `--fuse`: running a queue's consumer on its producer's thread, what is refused and what is on the user's word |
| `progress.md` | What the compiler knows of each operation's progress (level, bound, allocation, kernel, first use, element code), the table it reads, and the assumptions behind it |
| `correctness.md` | Why substituting a queue preserves the program: a lemma for each implementation the specialisation substitutes for the general-purpose queue, under its precondition, and what has none, the facts the analyses must prove, and what is assumed rather than derived |
| `paper-outline.md` | The paper's outline around topology and ownership, the experiments it needs with the leg behind each, and the claims no measurement supports yet |
| `toolchain.md` | Building and sharing the ClangIR-enabled Clang the project needs |

## What is deliberately not here

Grant applications are not committed to this repository. `vision.md` carries
their technical content with the funding apparatus removed: no funding
roles, no institution, no budget, no staffing, no work packages, no
timeline, no milestones, no impact section. If you need the applications
themselves, they are held outside the repository.

Nothing in this directory should be assumed confidential. Nothing that is
confidential should be added to it.
