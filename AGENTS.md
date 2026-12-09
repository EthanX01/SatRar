# EdaLab project instructions

Open the repository root in Codex, Cursor, and Antigravity. Read this file at the start of each task. Check `git status --short --branch` and `git rev-parse --short HEAD` before editing. Preserve existing edits and report any overlap with the assigned scope.

## SatRAR implementation and verification

Apply this section to every SatRAR code, test, or experiment change. The active line is `satrar-circuit-v2` on branch `satrar-v4`.

- Put new work in `satrar-circuit-v2`. Leave `satrar-v3` and `satrar-cpp` unchanged unless the user explicitly asks for those trees.
- Search, mandatory assignments, and redundancy reasoning go through the gate-native solver: `GateNet`, `SolverSession`, and `GateRules`. Do not add a CNF encoder, MiniSat, or CaDiCaL path for that reasoning.
- `GateRules` is the propagation model. Each combinational gate has its own rule: AND, NAND, OR, NOR, XOR, XNOR, NOT, and BUF. Extend a gate by adding its rule and an exhaustive truth-table check. Do not replace a gate with an AIG rewrite and call that the solver.
- Equivalence confirmation stays ABC `&cec` in `EquivalenceChecker`. A candidate is accepted only when ABC reports that the networks are equivalent. A counterexample must replay to a different output before it is rejected.
- `rar_search` enumerates alternatives for one pin on the current circuit. An optimizer that rewrites and searches again is a separate command. Do not turn the one-pin enumeration into that loop unless the user asks for the optimizer.
- Optimizer certification stays ABC `&cec` on every published checkpoint: reload each periodic and final BENCH or sequential `.aag` from disk and confirm equivalence against the original circuit before publishing. Default mode uses checkpoint-only ABC `&cec` (`--checkpoint-only-cec`) with automatic rollback to the last certified circuit on checkpoint failure; pass `--step-cec` when strict per-step addition and removal ABC `&cec` is required. Preserve ordered PI and PO interfaces, DFF `(Q, D)` / AIGER latch `(Q, D, init)` correspondence, and next-state output mapping. A timeout, unavailable backend, or unusable result gives no equivalence proof. Keep the last certified checkpoint.
- Keep native BENCH gate counts, 2-input AIG AND counts, and DFF/latch counts distinct. Count native combinational gates after BENCH round-trip serialization, and live 2-input AND nodes after compact `.aag` round-trip serialization (`M = I + L + A`). Use MFFC, reference counts, and lookahead scores to rank candidates. Compute mandatory assignments and redundancy evidence in the corresponding gate-native revision and fault context. Projection cache reuse is limited to a single immutable revision and the same dominator output and stuck-at polarity.
- Report native gate counts, original and result paths, input hash, Git revision, machine, toolchain and ABC version, flags, seed, budget, and verification status for comparison runs. Use the same host and run timing comparisons sequentially. Mark skipped tests and timeouts explicitly.

## Git and cross-tool handoff

- `satrar-v4` is the SatRAR integration branch. Base new tasks on its latest verified commit and use `work/<topic>` branches. Use one writer per worktree. Use a separate Git worktree and build directory for concurrent edits.
- Fetch at session start and at each device or AI handoff. Update the active branch by fast-forward when the intended upstream can be fast-forwarded. Review divergence before integrating it. Commit scoped changes at a verified milestone and before switching devices. Publish the topic branch when authorized and record the exact commit and validation state. Merge to `satrar-v4` after review and applicable tests pass.
- This file holds durable repository rules. Update it in the same change that alters an invariant, supported workflow, or verification requirement. Review it at every project milestone and at least every two weeks during active work. Put changing priorities in the roadmap and run-specific state in the handoff note or PR. Write short, scoped, testable rules in UTF-8 with repository-relative paths and state the required verification.
- Read [Git workflow](docs/GIT_WORKFLOW.md) for checkout, build, branch, and handoff commands. Read the [optimization roadmap](satrar-circuit-v2/docs/OPTIMIZATION_ROADMAP.md) before starting an optimization. Both Windows (`yosys-abc.exe`) and macOS (`yosys-abc` / official UC Berkeley `abc` via POSIX `fork`/`exec` and `SATRAR_ABC_EXE`) support ABC `&cec` certification.

# Paper review guidance

Apply these instructions only when creating or revising a paper review in this workspace. For unrelated work, ignore this section. The detailed workflow and acceptance checks live in `paper_review_template/PAPER_REVIEW_GUIDE.md`; keep that guide and the LaTeX template aligned.

- Start new reviews with `.\paper_review_template\review_tool.cmd new "<Paper Title>" "<output folder>"` from the workspace root. This creates a named `.tex` file, a `figures/` folder, and a per-paper evidence worksheet without overwriting existing files.
- Name each review source `Paper_Review_<Paper_Title_With_Underscores>.tex`.
- Preserve this section order: Paper Summary (Problem, Related Work, Methodology, Result/Contribution); Core Contributions and Critical Evaluation; Figure Analysis; Strengths and Weaknesses; Terminology and Important Concepts; Earlier Systems and Comparison; Key Takeaway; Source. Optional method or experiment catalogs may go between Core Contributions and Figure Analysis.
- Write in simple, direct English. Aim for about 300 words across the four-part summary.
- Include an actual source figure whenever it is available. Explain its goal/setup, result, and what it supports and does not support; preserve readable labels and caption context. If no figure is available in the supplied source, explain that in Figure Analysis.
- Ground factual claims in the supplied paper and record the page, section, table, or figure in `review_evidence.md`. Distinguish author statements, measured results, and review interpretation. Do not invent results, citations, or architecture details.
- In terminology notes and comparisons, explain earlier architectures only to the level the paper supports. Explicitly mark systems the paper only names.
- Keep strengths and weaknesses concrete, concise, and supported by the paper. Before delivery, run `.\paper_review_template\review_tool.cmd check "<review .tex>"` and compile/inspect the review PDF.
