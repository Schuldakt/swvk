# Brief for porting agents

Standing instructions for an agent that ports one part of DXVK into SWVK while other agents
work in the same tree. The orchestrator gives each agent its task, its files and its build
folder; everything here applies on top of that.

## Read first

1. `CLAUDE.md`: the project rules. They are binding. Never add a `NOLINT` beyond the standing
   exceptions it lists and never edit `.clang-tidy`. If a rule cannot be met, stop on that item
   and report which rule and why.
2. `docs/PORT_HANDOFF.md` in full: state, the growing device and its recipes, the fake Vulkan
   driver, scope decisions, deliberate differences from upstream, and every convention under
   "Conventions learned the hard way".
3. For the shader translator: `docs/DXBC_SPIRV_HANDOFF.md`. For the D3D9 frontend:
   `docs/D3D9_HANDOFF.md`.
4. The ported files your task builds on, and their tests. Your code has to look like them.

## The project in one paragraph

SWVK is a restyled rebuild of DXVK's Direct3D 9 path for one 64-bit game. It is built only on
Windows with Clang, the Windows SDK and Microsoft's standard library; no other platform,
compiler or standard library matters. Upstream DXVK at `C:\Users\Schuldakt\Desktop\Repos\dxvk`
(read-only, commit `104cf5c7`) is the reference for behavior: keep it exactly unless a
difference is a clear bug fix, and report every difference. Not ported: other frontends,
interop, shared resources and D3DKMT, sparse binding, `importBuffer`, pipeline-statistics and
transform-feedback queries, 32-bit-only code, D3D8-only code.

## Working rules

- Touch only the files your task names, plus your own lines in the CMake files it names. Other
  agents edit those CMake files too: re-read right before each edit and change only your lines.
- Never edit `device.hxx`, `objects.hxx`, `device.cxx`, `tests/support/fake_vulkan.hxx`,
  `tests/support/check.hxx` or `docs/PORT_HANDOFF.md`. The orchestrator makes those changes;
  say in your report exactly what you need added.
- Do not commit, stash, or run any git command that changes the index or working tree. Do not
  install software.
- Register a source in a CMake source list only once it compiles: every agent's build compiles
  every registered source, so one broken file stops everybody.
- Renames: `Dxvk*` types become `Swvk*` (D3D9 frontend classes keep `D3D9*`), enumerators are
  `k` + CamelCase, flag enums are masks `1U << n` used with `dakt::Flags`, private members
  `m_lower_case`, public members camelBack, pointer-plus-count parameters become spans.
- Drop something as unused only after grepping upstream `src/dxvk`, `src/d3d9` and, for the
  translator, `sm3`, `spirv`, the passes and DXVK's built-in shaders. List every removal with
  its evidence.
- Tests: one per source file, in the style of the existing ones. Create the `test::Checker`
  first (its constructor keeps a failed library assertion from opening a message box), and
  start the `main` of any standalone program with the same calls. Device-dependent code is
  tested on the fake driver; fakes for a new area of Vulkan go in their own header
  `tests/support/fake_vulkan_<area>.hxx` in their own namespace with an `install()` function.
  Give fake devices small memory heaps.
- Code that talks to Vulkan also gets a test on the real driver in `tests/real/`, registered
  with `swvk_add_gpu_test` (see "Tests on the real driver" in `CLAUDE.md` and
  `tests/support/real_vulkan.hxx`). Any validation message fails it; fix the cause, never
  filter. Run it on all descriptor models with `test::real::forEachModel()`.
- Where code has real logic, prove it against upstream: a differential harness that compiles
  the unmodified upstream source and the port side by side (examples under `tools/port/diff/`
  and `tests/dxbc-spirv/diff/`), or the upstream formula restated in the test over many inputs.
  Report the number of comparisons and mismatches.
- Scratch files go in your own subfolder of the scratchpad, never its top level. Run Python
  with `-I`.

## Build and checks

Use only the build folder you were given (`<dir>` below; never `build/`). From the repository
root, in Git Bash:

```sh
clang-format -i <files>
cmake --preset dev -B <dir> [-DSWVK_BUILD_D3D9=ON]
cmake --build <dir> 2>&1 | grep -E 'error|warning: |FAILED|undefined' | sort -u | head -40
ctest --test-dir <dir> 2>&1 | grep -E 'tests passed|Failed|\*\*\*'
clang-tidy -p <dir> <file> 2>&1 | grep -E '^[^ ].*:[0-9]+:[0-9]+: (error|warning)' | sort -u
```

Reconfigure after adding files. Done for a file means: it builds with no warnings; clang-tidy
prints nothing for the source and for its test (headers are linted through the files that
include them, templates only when a test instantiates them); its tests pass; behavior matches
upstream. Errors or test failures in files that are not yours mean another agent is mid-edit:
wait a minute and retry, or build and run only your targets, and say which you did. With many
agents building at once a slow build is not a hang.

## Picking up interrupted work

Earlier agents were stopped without warning. Files of your task may already exist, complete,
half-written or untested, and nothing says which. Before writing anything, establish the
state: what exists, what is registered in the CMake lists, what builds, what lints, which
tests exist and pass. Trust nothing that you have not built, linted and tested yourself. Then
finish what is unfinished; rewrite only what is wrong.

## Report

End with: what is done and how it was verified (exact command results, check counts,
comparisons and mismatches); what is not done or not registered, and why; name mappings that
are not the mechanical rename; removals and deliberate differences; upstream bugs found (fix
only clear bugs, and say so); exactly what the orchestrator has to add to the device, the
objects bag or the base fake; what the next porter must know; any rule you could not meet. Be
exact about verified versus unverified.
