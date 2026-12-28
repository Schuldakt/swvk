# SWTOR's shaders and the translator

What the 1,755 shaders of SWTOR use, how the shader translator handles them, and how to keep the
regression test up to date. As of 2026-12-25, for `shaders.bin` with the SHA-1
`40f8cdd5a8962a11ec75c551db5bccb6cb125f33`.

The shaders are in `swtor_shader_dump`, which is game data and not part of the repository; see the
README there. This file only has counts and file names. A file name is the hash of the content.

The game has 172 more shaders, for its interface, in its program. They are in `shaders_trace`, and
everything about them is in "Shaders of the interface". All other sections are about the 1,755.

## Summary

- The translator takes all 1,755 shaders. For 1,739 it gives the same result as upstream, bit for bit, also
  compared with an upstream without any change. All SPIR-V modules are valid.
- **The other 16 pixel shaders are wrong in upstream and right in the port:** upstream ignores the `!` of
  `if !b`. See "Decisions".
- None of the 17 bugs that were fixed in the passes changes the result of any shader of the game.
- 7 passes never change anything: `scratch`, `buffer_kind`, `buffer_indexing`,
  `descriptor_indexing`, `derivative`, `sync` and `eval`.
- An optimized build translates all shaders in about 11 seconds on one thread, 6.4 ms for the median
  and 19 ms for the slowest one. Upstream takes 14 % longer.

## Decisions

### `if !b`: upstream ignores the `!`, which 16 shaders have

Fixed on 2026-12-26.

| Behavior of upstream | Shaders of the game with it |
| --------------------------- | --------------------------- |
| `if !b0` ignores the `!` (fixed) | **16 pixel shaders, 2 places in each** |
| `if !p0.x`, `breakp p0.x` and `(p0) texkill` (fixed) | 0. No shader uses predicates. |
| `m4x4 r0.yz, ...` stores the first rows (kept) | 0. No shader has a matrix instruction. |
| indexed inputs of `ps_3_0` skip point sprites (kept) | 0. Only constants of vertex shaders are indexed. |

The shaders belong to the materials `AnimatedVFX`, `AnimatedVFXAlphaBlend`, `AnimatedVFXHueable` and
`AnimatedVFXAlphaBlendHueable`, in all variants (`minspec_`, `#firstPass`): 16 effects, 48 passes.

```text
ps_13edc20b471cd799  ps_4361c705563553e0  ps_5828f8462b565e3f  ps_645aaaa5fe0fa477
ps_693fc80b27eba8c9  ps_6e4941b5bb661177  ps_808702157628038f  ps_8b8f346f92574712
ps_95c92d1e1de17610  ps_a0deed214225f689  ps_adeee37a7ce48e90  ps_bc8adc9b09b49aed
ps_c47c4bacda1cf555  ps_e6bdd9ff9f754967  ps_e75f0b2d0a5aa5e2  ps_fe527151005a2553
```

An effect has up to four textures: distortion and layers 1 to 3. Each has a projection mode in
`TextureProjectionModes`, which the preshader turns into booleans and constants. Mode 2 takes polar
coordinates around the center of the texture, mode 3 those of a cylinder around the object, 4 and 5 two
others, and every other mode the coordinates of the mesh. In `ps_13edc20b471cd799`, `b1` says that the
distortion has mode 2, and `b9` that layer 3 has it:

```text
r2.xy = polar coordinates
if !b1                              the mode is not 2
  if b2   r2.xy = cylinder          mode 3
  else    r2.xy = mode 4, mode 5 or the coordinates of the mesh
sample the distortion with r2.xy
```

| Mode | What the shader says, and the port does | With the `!` ignored |
| ---- | -------------------- | -------------------- |
| 2 | polar coordinates | the coordinates of the mesh |
| all others | their own coordinates | polar coordinates |

So whenever such an effect has distortion (`DistortionEnable`) or a third layer (`Layer3Enable`), upstream
samples that texture in the wrong place, for every projection mode. Layers 1 and 2 are right: their code
is `if b3` with an `else`. How often the game turns distortion and the third layer on is not known
from the shaders.

Evidence: for all 16 shaders, the port gives upstream's IR if the `!` is removed from the bytecode. In upstream, `Converter::handleIf` loads the condition with `loadSrc`, which does not apply
modifiers, while `callnz` and `breakp` apply theirs. The old compiler that DXVK had before version
3.0 (`dxso_compiler.cpp`) did apply it, so this is a regression there.

The fix is one instruction, a `BNot` in `Converter::loadCondition`, which `if`, `breakp` and `callnz` share. It
changes the modules of exactly these 16 shaders, for both float emulations. Microsoft's Direct3D 9 (NVIDIA's
driver and the reference rasterizer) takes the same branches; `real_d3d9_condition_test` compares the pixels.
`dxbc_spirv_swtor_condition_test` checks that the 32 negations are there.

### Behavior that the port fixed

- `texkill` with a write mask that does not start at X: no shader. All 3,626 have the mask `.xyzw`.
- Names of constants: no difference in the IR of any shader. The text of 272 instructions in 55
  shaders, which only appears in error messages, has other names than upstream's
  (`ps_02310a4177f81d00`).

### Passes

Shaders that a pass changes, out of 212 vertex and 1,543 pixel shaders, with the options DXVK uses on
the owner's machine. The other float emulation gives the same numbers, except where noted. "Alt" is a
device with software vertex processing, and `d3d9.forceSamplerTypeSpecConstants`.

| Pass | vs | ps | Notes |
| ---- | -- | -- | ----- |
| `cfg_convert`, `cfg_cleanup`, `scalarize` | 212 | 1,543 | |
| `ssa`: construction / trivial phis / exit phis | 212 / 4 / 4 | 1,543 / 231 / 3 | |
| `function`: shared temporaries / parameters | 212 / 212 | 1,543 / 0 | |
| `arithmetic`: main / early / late / invariance | 212 / 212 / 212 / 212 | 1,543 / 1,535 / 1,535 / 0 | late: 1,534 with fast emulation |
| `remove_unused`, with the float modes | 212 | 1,543 | |
| `cse` | 212 | 1,534 | |
| `conditions` | 0 | 1,366 | 1,342 with fast emulation |
| `propagate_types` | 46 | 1,236 | |
| `lower_consume`: cast chains / the rest | 212 / 0 | 1,543 / 0 | the rest: 6 vertex shaders with "alt" |
| `propagate_resource_types` | 1 | 21 | |
| `lower_min16` | 0 | 1 | `ps_d026a51a5efec794` (SSAO), the only shader with `_pp` |
| `scratch`, `buffer_kind`, `buffer_indexing`, `descriptor_indexing`, `derivative`, `sync`, `eval` | 0 | 0 | |

`lower_io` is not in the table. It is not part of `legalizeIr`, and every shader needs it.

- **`scratch`, `buffer_kind`, `buffer_indexing`, `descriptor_indexing`, `sync`** can go as far as the
  game is concerned. They deal with resources that Direct3D 9 does not have.
- **`derivative`** never has anything to move in the shaders of the game, but it could in others with
  derivatives in branches. All derivatives of the game are in places where they are allowed.
- **`eval`** resolves instructions that depend on specialization constants or on undefined values.
- **`lower_min16` has to stay**, or the front end must not emit minimum precision types.

A pass with zeros was only measured with shaders of the game. The fixed-function shaders are GLSL and do
not go through the translator.

### Bugs fixed in the passes

With each of the 17 fixes for the passes in `patch_legalize.py` switched off on its own, and with all of them switched
off, all shaders give the same result: 0 of 3,510 runs differ for each fix (both float emulations), and
0 of 21,060 runs without any. The unmodified upstream also gives the same result in all 21,060 runs.
All of them start with the port's front end, so the two fixes for `sm3` do not matter here.

## Comparison with upstream

All on 1,755 shaders, with 0 mismatches. The 16 shaders with `if !b` are expected to differ from the
unmodified upstream: each comparison checks that exactly these do, and that nothing but the negation differs.

| What | Script | Amount |
| ---- | ------ | ------ |
| Instructions, field by field; IR and IDs of the front end | `run_sm3.sh 8 7 corpus <folder>` | 27,042,059 checks, 21,060 conversions, with and without assertions |
| Port's front end, then `legalizeIr`, without a break | `run_corpus.sh` | 7,020 |
| Bytecode to SPIR-V, upstream with the fixes | `run_corpus.sh` | 21,060 runs, 84,240 modules, 846,522,102 words |
| The same, upstream without any change | `UNPATCHED=1 run_corpus.sh` | the same numbers |
| Pixel shader with the outputs of its vertex shader | `run_corpus.sh` | 2,643 pairs of the manifest |
| `spirv-val`, Vulkan 1.3, scalar block layout | `SPIRV_VAL=... run_corpus.sh` | 13,173 modules, all valid |

- The options of the front end are the ones DXVK can have: strict and fast float emulation, each with and
  without "alt", and 8 random sets. On Windows, DXVK uses strict emulation on NVIDIA 565.57 and newer,
  and fast emulation on all other drivers.
- The options of `legalizeIr` and the back end are those of the owner's machine (RTX 4080, driver 621.47),
  those of a device with all float modes, and random ones.
- Between the front end and `legalizeIr` runs upstream's pass of `d3d9_shader.cpp`, for both sides, until
  it is ported. The IR goes through the serializer there, which gives new IDs. With the original IDs,
  upstream numbers and orders most modules differently (3,268 of 3,510 runs), with the same number
  of words. So a port of that pass must keep upstream's order of instructions to be comparable.
- In all 2,643 pairs the outputs of the vertex shader have everything that the pixel shader reads, at the
  same locations. `resolveSemanticIo` and `resolveMismatchedIo` are not needed for them.
- The pass that assigns bindings (`shader_ir.cxx`) is not part of this.
  `tools/port/diff/shader_ir/run.sh` compares it.

## Speed

`TIME=7 run_corpus.sh`, optimized build (`-O3 -DNDEBUG`), one thread on a Ryzen 7 9800X3D, the fastest of
7 repetitions. From bytecode to SPIR-V, without the pass of `d3d9_shader.cpp`. Other builds and tests kept
all cores busy, so the absolute times are too high; both sides ran in turns, so the ratio is fair.

| Milliseconds | Upstream | Port | Ratio |
| ------------ | -------- | ---- | ----- |
| All 1,755 shaders | 12,956 | 11,383 | 0.88 |
| Median, all / vs / ps | 7.13 / 1.40 / 8.02 | 6.42 / 1.32 / 7.08 | 0.90 / 0.95 / 0.88 |
| 99th percentile | 20.4 | 17.5 | 0.86 |
| Slowest of the port, `ps_3bd2824bbdac4827` | 20.4 | 19.2 | 0.94 |
| Slowest of upstream, `ps_5a81862848f3c107` | 24.8 | 18.7 | 0.75 |

| Stage, all shaders | Upstream | Port |
| ------------------ | -------- | ---- |
| Front end (parsing alone: 29 and 18) | 1,851 | 1,652 |
| `legalizeIr` | 9,824 | 8,341 |
| Serialize the IR | 150 | 166 |
| Load the IR, `lower_io` | 728 | 784 |
| SPIR-V back end | 304 | 269 |
| Free the memory | 98 | 171 |

| Passes with the most time | Upstream | Port |
| ------------------------- | -------- | ---- |
| `cse` | 2,379 | 2,342 |
| `arithmetic`, main pass | 2,214 | 1,683 |
| `scalarize` | 2,455 | 1,453 |
| `conditions` | 1,413 | 1,344 |
| `lower_consume`, cast chains | 819 | 784 |
| `ssa`, construction | 741 | 713 |
| `remove_unused` | 578 | 488 |
| `cfg_cleanup` | 347 | 366 |
| `lower_min16` | 366 | 347 |

The numbers of the passes are averages of all repetitions, from runs of their own, and add up to more
than the time of `legalizeIr` above.

- Each stage runs at another time. The front end, `legalizeIr` and the serializer run once for each shader,
  on a worker thread, and not at all if the shader cache has the result: 10.2 s for all shaders. Loading
  the IR, `lower_io` and the back end run for each pipeline: 1.05 s for all shaders, about 0.6 ms each.
- `legalizeIr` takes three quarters of the time, and 60 % of that is in four passes:
  `cse`, `arithmetic`, `scalarize` and `conditions`.
- The earlier note that building instructions takes up to 60 % longer than upstream does not show in real
  shaders.

### What to optimize

None of this has been changed.

1. **Storage of `SmallVector`: 26 % less time in total, measured.** Every `Op` has two of them, and each
   goes through a memory resource with virtual calls when it is constructed, moved and destroyed. In an
   experiment outside of the repository, a `SmallVector` with a plain buffer, a size and a pointer
   brought all shaders to 9,085 ms where upstream took 14,075 ms in the same run: a ratio of 0.65 in place
   of 0.88. The digests of the test stayed the same. The experiment used pointer arithmetic and
   `reinterpret_cast`, which the rules do not allow; a version for the repository could hold a
   `dakt::array` of the elements, which are trivially copyable here, and a vector for larger sizes.
   `SmallVector` is used by the whole project.
2. **`cse`: about 4 %, estimated.** It copies each instruction into a hash set. 6 % of all samples of a
   profiler are in that set; keeping only the ID there would avoid the copies.
3. **Passes with nothing to do: up to 5 %, estimated.** `lower_min16`, `derivative` and `eval` take 347,
   174 and 94 ms and change one shader together. `lower_min16` builds a new type for each instruction even
   if it has no minimum precision type. The five passes that Direct3D 9 does not need take 0.4 % together:
   removing them is about the amount of code, not about time.
4. **Lists of uses: up to 3 %, estimated.** `Builder::addUse` searches the whole list of a definition, which
   is long for constants like 0 and 1.

## What the shaders use

From `STATS=1 run_corpus.sh` (`tools/swtor/corpus_stats.cxx`), which prints all numbers. "Shaders" is the
number of shaders that have something at least once.

### Sizes

| Per shader | vs: median | vs: largest | ps: median | ps: largest |
| ---------- | ---------- | ----------- | ---------- | ----------- |
| Bytes | 2,460 | 14,624 (`vs_49a5d85c08f61c87`) | 10,896 | 36,884 (`ps_fe527151005a2553`) |
| Bytes without comments | 1,076 | 3,008 | 5,836 | 13,736 (`ps_fdcb05fa88aaef95`) |
| Arithmetic and flow control instructions | 57 | 162 (`vs_d2c6f83dff0cba55`) | 313 | 760 (`ps_fdcb05fa88aaef95`) |
| Texture samples | 0 | 0 | 19 | 49 (`ps_c17f84c987d1b6ce`) |
| Temporary registers | 4 | 13 | 15 | 28 |
| Depth of control flow | 0 | 2 | 5 | 8 |

### Opcodes

Occurrences, with the number of shaders in parentheses.

- **Vertex shaders:** `mad` 2,744 (211), `dcl` 2,142 (212), `mul` 2,100 (183), `dp4` 2,075 (210), `mov`
  1,739 (195), `dp3` 1,313 (161), `add` 1,097 (176), `def` 564 (212), `mova` 185 (99), `slt` 177 (82),
  `frc` 176 (60), `rsq` 176 (114), `nrm` 159 (85), `lrp` 126 (66), `rcp` 122 (105), `if`, `else` and
  `endif` 62 each (50), `sge` 36 (8), `sincos` 36 (26), `break_*` 8 (4), `min` 5 (5), `pow` 5 (5), `defi`,
  `rep` and `endrep` 4 each (4), `max` 1.
- **Pixel shaders:** `mul` 83,790 (1,515), `mad` 75,656 (1,511), `cmp` 71,570 (1,329), `mov` 62,338
  (1,533), `add` 61,716 (1,518), `def` 24,373 (1,513), `dcl` 24,327 (1,536), `dp3` 18,662 (1,458), `texldl`
  15,992 (1,324), `frc` 11,072 (1,151), `texld` 9,707 (1,497), `if` and `endif` 9,017 each (1,233), `lrp`
  8,276 (1,402), `else` 8,093 (1,117), `rcp` 7,382 (1,425), `dp4` 6,454 (1,075), `rsq` 4,887 (1,411), `nrm`
  3,970 (1,341), `texkill` 3,626 (1,383), `pow` 2,781 (1,309), `min` 2,079 (1,192), `max` 1,988 (997),
  `dp2add` 1,764 (1,280), `exp` 1,155 (387), `log` 1,149 (387), `texldd` 312 (104), `dsx` and `dsy` 120
  each (104), `abs` 24 (18), `sincos` 7 (3), `defi`, `rep` and `endrep` 3 each (3).

Never used: matrix instructions, `call`, `callnz`, `ret`, `loop`, `setp` and predication, `lit`, `dst`,
`crs`, `sgn`, `sub`, `expp`, `logp`, and everything of Shader Model 1.

### Registers

- **Float constants:** vertex shaders read up to c240, except two (see below). The application sets 17 of
  them for the median shader and at most 35, apart from indexed ones. Pixel shaders read at most 105
  (`ps_f5d9babaa5327c31`), up to c134. Shaders define up to 11 (vs) and 37 (ps) constants.
- **Boolean constants:** 50 vertex shaders use b0 and b1, 1,187 pixel shaders up to b12. No `defb`.
- **Integer constants:** only `i0` of the 7 shaders with a loop, always defined by the shader. The
  application never has to set one.
- **Samplers:** none in vertex shaders. Pixel shaders declare up to 16, 9 for the median. 2D: 12,372 (1,530
  shaders). Cube: 597 (583), on s5 and s12. 3D: 14 (14), on s8 and once on s4. s5, s12, s4 and s8 are 2D in
  other shaders. Every sampler that is read is declared, and the other way round.
- **Vertex shader inputs:** position0 in all; texcoord0 to 4, normal0, tangent0, binormal0, color0; color1 and
  color2 (50 shaders) have the bone indices and weights. At most 8, always `.xyzw`.
- **Vertex shader outputs:** position0, texcoord0 to 9, color0 (29). No fog and no point size.
- **Pixel shader inputs:** texcoord0 to 9, color0 (125), at most 10. `vPos` in 3 shaders
  (`ps_11d39bd8e5fe6402`, `ps_e15a67122c61a402`, `ps_35e53e9cd27cce1a`), `vFace` in none.
- **Pixel shader outputs:** oC0 in all, oC1 in 355. No oC2, oC3 or oDepth.

### Relative addressing

99 vertex shaders index float constants with `a0`; there is no `aL`, and nothing else is indexed.

| Array | Registers | Shaders |
| ----- | --------- | ------- |
| `BoneMatrixRotations`, `BoneMatrixTranslations` | c0 to c99, c100 to c199 | 48 |
| `WindMatrices` | c0 to c15 | 34 |
| `BillboardTexCoords` | 12 registers from c34 or c36 | 4 |
| `BoneMatrixPalette` | c0 to c299 | 2 |
| constants that the shader defines with `def` | c10 to c70 | 37 |

### Control flow

- Static `if b`: 58 (50 vertex shaders) and 4,047 (1,187 pixel shaders), 32 of the latter with `!`.
- Dynamic `if_lt`, `if_ne`, `if_ge`: 4 (4 vertex shaders) and 4,970 (pixel shaders).
- `rep`: 4 vertex shaders with 255 iterations and `break_ge`, `break_ne`; 3 pixel shaders with a fixed count
  and no `break`.

### Modifiers

- `_sat`: 192 (60) and 32,651 (1,479). `_pp`: 151, all in `ps_d026a51a5efec794`. No `_centroid`, no result
  shift.
- Source modifiers: negation, absolute value and both; `!` as described.
- All combinations of components occur as write masks. All 3,626 `texkill` test `.xyzw`.
- Texture instructions: `texldl` 15,992, `texld` 8,425, `texldp` 1,282 (641 shaders), `texldd` 312. No `texldb`,
  and no swizzle on a sampler.

### Comments and preshaders

Every shader has one `CTAB` comment. 1,618 shaders (143 vertex, 1,475 pixel) have one more, `PRES`: a
preshader of D3DX, up to 23,800 bytes. There are no others. The GPU's shader does not need it: without the
comment, the front end of the port emits the same IR for all 1,618, with all four option sets.

## Shaders of the interface

82 vertex and 90 pixel shaders that are in `swtor.exe` and not in `shaders.bin`, taken from the API trace
(`docs/SWTOR_API_TRACE.md`). They look like Scaleform and make 2,077,651 of the 5,192,965 draws of the
capture, 40 %, with 21 vertex and 10 pixel shaders in 23 pairs. The others are created and not drawn there.

**All are `vs_3_0` and `ps_3_0`**, so they do not test the paths for older shader models (fog, projected
samplers and texture coordinates of `ps_1_x`, point size). Nothing of the game does; for those there are only
the compiled HLSL and the generated shaders of `run_sm3.sh`, `run_shader.sh` and `run_lowering.sh`.

### Results

0 mismatches everywhere, and no defect was found in the port.

| What | Script | Amount |
| ---- | ------ | ------ |
| Instructions, IR and IDs of the front end | `run_sm3.sh 8 7 corpus <folder>` | 156,544 checks, 2,064 conversions, with and without assertions |
| Port's front end, then `legalizeIr` | `run_corpus.sh <folder>` | 688 |
| Bytecode to SPIR-V, upstream with the fixes | the same | 2,064 runs, 8,256 modules, 14,768,603 words |
| The same, upstream without any change | `UNPATCHED=1` | the same numbers |
| `spirv-val` on the modules of that chain | `SPIRV_VAL=...` | 1,152, all valid |
| Shader class of the backend | `tools/port/diff/shader_ir/run.sh`, "trace" | 1,376 runs, 9,216 modules, 15,780,075 words |
| Shader module with the lowering pass | `run_lowering.sh`, "trace" | the same amount |
| `spirv-val` on its modules | `run_lowering.sh`, "validated_trace" | 292 (172 alone, 120 linked), all valid |
| Validator and analysis | `run_shader.sh`, last part | 1,548 checks, no shader rejected |
| Pipelines on the RTX 4080 | `real_d3d9_shader_test trace` | 120 pairs, 240 pipelines on each of 3 descriptor models, 0 validation messages |

- The 120 pairs are the 23 that the game draws, and 97 for the shaders without a draw. Those got a partner
  that writes every input of the pixel shader; whether the game would pair them like that is not known. In
  `manifest_trace.json` the first are called `trace`, the others `matched`.
- No draw in the capture has an interface shader and only one stage, or transformed vertices. So there is
  nothing to pair with the fixed-function shaders.
- With `SPIRV_VAL`, `shader_ir/run.sh` reports 4 of 2,064 modules as invalid (and 149 of the 21,060 of the
  dump), all with a "conflicting input location". They are not combinations of the game: that script also
  links with random interfaces, in which it moves a semantic to another location, sometimes one that is taken.
  Upstream gives the same words. The modules with real partners are valid.
- None of the 17 fixes in the passes matters: 0 of 2,064 runs need one.

| Behavior of the front end | Interface shaders with it |
| ------------------------- | ------------------------- |
| `if !b0` ignores the `!` (fixed) | 0. There is no `if` at all. |
| `m4x4 r0.yz, ...` stores the first rows (kept) | 0. Matrices are multiplied with `dp4`. |
| indexed inputs of `ps_3_0` skip point sprites (kept) | 0. Only constants of vertex shaders are indexed. |
| `texkill` masks (fixed) | 0. No shader has `texkill`. |
| names of constants (fixed) | IR the same. 481 instructions in 65 shaders have other names in error messages. |

### What they use

| Per shader | vs: median | vs: largest | ps: median | ps: largest |
| ---------- | ---------- | ----------- | ---------- | ----------- |
| Bytes | 476 | 784 (`vs_a6ffff1ee9fe322b`) | 384 | 1,108 (`ps_9accbcbfc5d3547a`) |
| Bytes without comments | 292 | 596 | 236 | 744 |
| Arithmetic and flow control instructions | 11 | 25 | 7 | 39 |
| Texture samples | 0 | 0 | 2 | 5 (`ps_7383bbc51048eb47`) |
| Temporary registers | 1 | 2 | 2 | 7 |
| Depth of control flow | 0 | 0 | 0 | 2 |

- **Opcodes, vertex:** `dcl` 521 (82), `dp4` 366 (82), `mov` 220 (78), `mova` 143 (48), `add` 114 (48), `def`
  113 (66), `mad` 86 (46), `frc` 60 (48), `mul` 24 (24).
- **Opcodes, pixel:** `dcl` 399 (88), `add` 237 (72), `mov` 221 (74), `mad` 218 (78), `mul` 169 (62), `texld` 128
  (66), `def` 99 (67), `break_lt`, `rep` and `endrep` 42 each (22), `texldl` 38 (22), `dp4` 24 (5), `defi` 22 (22),
  `lrp` 12 (12), `cmp` 4 (1), `rcp` 2 (2), `dp3` 1, `frc` 1.
- **Constants:** vertex shaders use c0 to c239; the ones they define come right after their array (from c48,
  c96, c144, c192 or c240). Pixel shaders read up to 8, c0 to c7. No booleans. `i0` in 22 pixel shaders, always
  defined as 255.
- **Relative addressing:** 48 vertex shaders index `c[a0]`: 24 have the array `vfuniforms` with 48, 96, 144 or
  192 registers from c0, the other 24 `vfmuniforms` in c0 to c95 and 19 of those `vfuniforms` after it. The index is a batch number in a vertex color.
- **Control flow:** only `rep i0` with `break_lt`, in 22 pixel shaders (blur filters). 20 of them have one loop
  inside of another. Samples in loops are `texldl`. None of the 22 is drawn in the capture.
- **Samplers:** s0 to s3, always 2D: 76, 52, 19 and 8 shaders. 10 pixel shaders have none, and 4 start
  at s1. No vertex textures.
- **Inputs and outputs:** vertex shaders read position0, color0 to color2 and texcoord0, always `.xyzw`, and write
  position0, color0, color1 and texcoord0 to texcoord3. Pixel shaders read color0, color1 and texcoord0 to
  texcoord3, 5 at most; two read none. They only write oC0.
- **Modifiers:** negation of sources, 4 `_sat`. No `_pp`, no `_centroid`, no predicates.

New compared with the 1,755 shaders: color1 from vertex to pixel shader (12 pixel shaders read it), `break` in
pixel shaders, loops in loops, and pixel shaders without any input.

Never used, here as well: everything before Shader Model 3, matrix instructions, `texkill`, fog, point size and
depth outputs, `vPos`, `vFace`, `if`, `call`, `loop`, predication, `aL`, indexed inputs or outputs.

### In the capture

| Draws | Vertex shader | Pixel shader | Vertex layout |
| ----- | ------------- | ------------ | ------------- |
| 553,685 | `vs_755935dcea45e204` | `ps_61cd78c5140edd9a` | `UBYTE4N COLOR0, SHORT2 POSITION0` |
| 419,525 | `vs_8818bb4f0fd7788b` | `ps_62ba7fccad6e3a7e` | `D3DCOLOR COLOR0, FLOAT2 TEXCOORD0, FLOAT2 POSITION0` |
| 314,017 | `vs_b4cee872f6f6f600` | `ps_1172f3357619d71e` | `D3DCOLOR COLOR0, UBYTE4N COLOR1, SHORT2 POSITION0` |
| 175,603 | `vs_b0cbc3ed1b70d1b8` | `ps_e34aa5c341a81144` | `UBYTE4N COLOR0, SHORT2 POSITION0` |
| 162,468 | `vs_850f974aa8b8b03f` | `ps_af308c5c91a55348` | `SHORT2 POSITION0` |
| 154,162 | `vs_cc2e306ed7abf4ee` | `ps_af308c5c91a55348` | `SHORT2 POSITION0, UBYTE4 COLOR1` |
| 145,927 | `vs_80b9a6b55f9f573e` | `ps_1172f3357619d71e` | as the third, and `UBYTE4 COLOR2` in stream 1 |

All 23 pairs with their draws are in `manifest_trace.json`; `analyze_trace.py report` has layouts, states,
textures and constants under "extra shaders". What the frontend has to get right for them:

- **Positions have two components** (`SHORT2`, not normalized, or `FLOAT2`), and the shaders use `dp4` with all
  four. The missing ones have to be z = 0 and w = 1, or everything loses its translation.
- **Different color formats in one vertex:** `D3DCOLOR` (blue first) for color0 next to `UBYTE4N` for color1, and
  `UBYTE4` for batch numbers, which has to arrive as 0 to 255 and not as 0 to 1.
- **Instancing:** `INDEXEDDATA` with 1 to 8 instances on stream 0 and `INSTANCEDATA` 1 on stream 1, which has only
  the batch number.
- **Constants:** always from c0, in one call of 2 to 144 registers. The arrays are indexed, so they have to be in a
  buffer in whole. A shader with 48 registers defines c48, which another shader's upload covers: the definition of
  the shader wins.
- **Pixel constants are rare:** c0 for `ps_af308c5c91a55348`, c0 to c4 for `ps_a744065b4a23f1df`.
- **Textures:** one on s0, `DXT5`, `A8` or `A8R8G8B8`, nearly always clamped and linear, also between mips.
- **States:** always blended (`SRCALPHA` with `INVSRCALPHA` mostly; also `ONE`, `DESTCOLOR` with `ZERO`, and
  `REVSUBTRACT`), never an alpha test. `ps_af308c5c91a55348` draws the masks: stencil, with a write mask of 0.
- **No fixed-function vertex processing:** both stages are always bound.

## For the Direct3D 9 frontend

- **Preshaders** run on the CPU, in D3DX. Their results arrive as ordinary calls of
  `SetVertexShaderConstantF` and `SetPixelShaderConstantF`, and in 460 shaders of
  `SetVertexShaderConstantB` and `SetPixelShaderConstantB`. Changes of boolean constants are therefore
  common: they select code in 1,187 of 1,543 pixel shaders, and each combination is a value of a
  specialization constant.
- **Constants of indexed shaders:** 37 shaders index constants that they define themselves. Those have to be
  in the buffer, so the copy of shader-defined constants for dynamically indexed layouts matters.
- **Two vertex shaders need more than 256 constants:** `vs_7fc25dd931ce219e` and `vs_904a1c001e83ff98`, of the
  materials `WireFrame` and `WireFrameDepthFade`, read c300 to c303 and define c304. Upstream rejects them in
  `CreateVertexShader` on a device with hardware vertex processing. The translator takes them either way. They
  look like tools for developers.
- **Single passes:** the 12 passes with one stage all lack the vertex shader. They are in `ForceGhost`,
  `GaussianBlur` and `GaussianEdgeBlur`; their 6 pixel shaders only read `texcoord0.xy`. What the game
  has set as the vertex shader is not known: it can be the one from before, or fixed-function vertices.
- **Not needed by the game's own shaders:** vertex textures, integer constants, `vFace`, depth output, fog
  and point size from the vertex shader, more than two render targets.

## Regression test

`tests/dxbc-spirv/swtor_corpus_test.cxx` (`dxbc_spirv_swtor_corpus_test`, label `corpus`) translates all
shaders with the port's whole chain, checks that each module is well-formed, and compares a digest of all
modules. It is skipped if `swtor_shader_dump/shaders` does not exist.

```sh
ctest --test-dir <dir> -L corpus     # only this test
ctest --test-dir <dir> -LE corpus    # everything else
```

It uses all processors. An optimized build takes 2 seconds for both float emulations. A debug build only
checks the strict one, and still takes some minutes. For work on the translator, use an optimized one:

```sh
cmake --preset dev -B build-rel -DCMAKE_BUILD_TYPE=Release
cmake --build build-rel --target dxbc_spirv_swtor_corpus_test
ctest --test-dir build-rel -L corpus
```

`SWVK_SHADER_CORPUS=<folder>` takes the shaders from another folder, which needs `shaders` and
`manifest.json`.

If `shaders_trace` is in the same folder, the test also translates those 172 shaders, for both float
emulations in any build, and compares them with digests of their own (`kTrace` in the test, `kDump` for the
others). Without the folder it says so and checks the rest. `d3d9_shader_corpus_test` and
`real_d3d9_shader_test` do the same; with the argument `trace`, the latter takes only the interface.

The constants and render states become constant buffers in the test, which is simpler than what the
Direct3D 9 frontend does. The digests say that nothing changed, not that the result is right; that is what
the comparison with upstream is for.

### After an intended change of the translator

1. Find the shaders that changed. Run the optimized test before and after the change with
   `SWVK_SHADER_CORPUS_DIGESTS=<file>`, and compare the files `<file>.strict` and `<file>.fast`, and
   `<file>.trace.strict` and `<file>.trace.fast` for the interface: they have one line for each shader.
2. Run `tests/dxbc-spirv/diff/run_corpus.sh` with `SPIRV_VAL`, for `shaders` and for `shaders_trace`. If the change is a difference from upstream on
   purpose, only the expected shaders may be reported.
3. Copy the digests that the optimized test prints to `kDump` and `kTrace`.

### After a patch of the game

1. Follow "Regenerating" in `swtor_shader_dump/README.md`. Delete `shaders/` and `disassembly/` first.
2. Run `run_corpus.sh` with `SPIRV_VAL`, then `UNPATCHED=1`. Both must report no `MISMATCHES`.
3. Run `STATS=1 run_corpus.sh` and compare with this file, above all the group `pattern`.
4. Update `kSourceDigest` and `kDump` in the test, and the numbers here.
5. The interface shaders are in the program, which a patch replaces as well. For those, record a new trace and
   follow "Shaders from an API trace" in the same README, then update `kTrace`.
