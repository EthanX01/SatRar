# SatRAR

C++ implementations of Wu, Lin, Huang, and Huang, ASP-DAC 2009. Active development is in `satrar-circuit-v2` on `satrar-v4`.

| Directory | What it is |
|---|---|
| `satrar-cpp` | Clause-based SatRAR. AIG circuits are encoded to CNF and propagated with watched clauses. |
| `satrar-circuit-v2` | Gate-native SatRAR. Search and fault reasoning use `GateNet`, `SolverSession`, and `GateRules`. ABC `&cec` certifies rewrites. |

Open this root in Codex, Cursor, or Antigravity. The [project rules](AGENTS.md), [Git and device handoff workflow](docs/GIT_WORKFLOW.md), and [optimization roadmap](satrar-circuit-v2/docs/OPTIMIZATION_ROADMAP.md) describe the implementation scope and validation requirements.

Generated `build/` and `build-msvc/` directories are not part of the repository.
