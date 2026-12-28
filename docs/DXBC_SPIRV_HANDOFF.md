# dxbc-spirv port: handoff

Status of the port of DXVK's shader translator (`subprojects/dxbc-spirv`) as of 2026-12-25.
`CLAUDE.md` holds the project rules and `docs/PORT_HANDOFF.md` the conventions of the whole port;
both apply here. This file is enough to continue the translator.

Upstream is `../dxvk/subprojects/dxbc-spirv`. Order: `util` → `ir` → `ir/passes` → `sm3` →
`spirv`. The `dxbc` directory (D3D10/11 front end) and `tools` are not ported.

## Status

Everything in scope is ported and always built. The chain
from Shader Model 2 and 3 bytecode to SPIR-V is `sm3::Converter` → `ir::legalizeIr` →
`spirv::SpirvBuilder`; `lower_io` is called by `shader_ir` around it, not by `legalizeIr`.

All 50 tests `dxbc_spirv_*` pass, the build has no warnings with `-DSWVK_WARNINGS_AS_ERRORS=ON`, and
`clang-tidy` prints nothing for the 60 sources and 50 tests. Each part matches upstream, apart from
the bug fixes that its section lists.

| Upstream | Here (`<dxbc-spirv/...>`) | Compared with upstream by | Section |
| -------- | ------------------------- | ------------------------- | ------- |
| `util` | `util/*.hxx`, `<util/bit.hxx>`, `<bit>`, `<core/flags>` | `run.sh` (not `byte_reader` and `log`) | this file up to "Conventions" |
| `ir` | `ir/*.hxx` | `run.sh` | the same |
| `ir/passes`, 21 passes and `lower_io` | `ir/passes/*.hxx` | `run_passes_a.sh`, `_b.sh`, `_c.sh` | Passes, group A to C |
| `ir_legalize.*` | `ir/legalize.hxx` | `run_legalize.sh` | Legalize and end to end |
| `spirv` | `spirv/*.hxx` | `run_spirv.sh`, `run_legalize.sh` | SPIR-V back end |
| `sm3` | `sm3/*.hxx` | `run_sm3.sh` | SM3 front end |
| `util_console.h`, `util_md5.*`, `util_debug.h` | | | not ported, see "Removed" |

## Next

1. Compare the chain with the port's own front end at its start. `run_legalize.sh` takes its input
   from upstream's; `run_sm3.sh` shows that both front ends emit the same IR.
2. Measure the time to translate real shaders of the game in an optimized build (see "Instruction
   size"). Only correctness has been checked.
3. Decide whether `scratch`, `lower_min16` and the parts for Shader Model 5 stay (see group A).

## Build and checks

```sh
cmake --preset dev -B build-dxbc                              # after adding files
cmake --build build-dxbc
ctest --test-dir build-dxbc
clang-tidy -p build-dxbc <file>
tests/dxbc-spirv/diff/run.sh [quick]                          # Git Bash
```

`tests/dxbc-spirv/diff/run.sh` compiles upstream and the port into one program. The driver runs
both on upstream's own test shaders (564 modules, half of them after some upstream passes), on
1,500 random control flow graphs, on random builder edits and on random constants. It compares
serialized bytes, disassembly with all kinds of options, dominance, divergence, types, hashes and
the text of every enumerator. Last full run: 23,517,820 checks, 0 mismatches. That includes all
2^32 inputs of the 32-bit to 16-bit float conversion.

To check a pass, add to `module()` in `driver.cxx`: run upstream's pass on `ub` and the port on
`pb`, and compare `ser(ub)` with `ser(pb)`. SSA IDs match on both sides after deserializing, and
new ones are handed out in the same order, so equal bytes and equal IDs are a fair expectation as
long as the port adds and removes instructions in upstream's order. Many passes assert on shaders
that are not in the form `legalizeIr` gives them, so feed them in that order.

The driver is dense throwaway code and is not linted or built by CMake.

## Mapping of names

- Namespace `dxbc_spv::X` → `dakt::swvk::dxbc_spv::X`.
- Enumerators `eFoo` → `kFoo`, `Count` / `eCount` → `kCount`, `eFlagEnum` → `kNone` (0).
- `float16_t` → `Float16`; `f32tof16` → `f32ToF16`; `f16tof32` → `f16ToF32`.
- `ScalarTypeBits`, `OpCodeBits`, `Type::MaxStructMembers`, ... → `kScalarTypeBits`, ...
- `small_vector<T, N>` → `SmallVector<T, N>`. It has no `at()`, and its iterators are not pointers.

Operands and instructions:

| Upstream | Here |
| -------- | ---- |
| `Op::FAdd(type, a, b)` | `Op::makeFAdd(type, a, b)`: `make` + upstream's name, no exceptions |
| `SsaDef(op.getOperand(i))` | `op.getOperand(i).as<SsaDef>()` |
| `uint32_t(operand)`, `BuiltIn(operand)`, `UavFlags(operand)` | `operand.as<uint32t>()`, ... |
| `Operand(const Op*)` | `Operand(op.getDef())` |
| `op.setResultType(t)` | `op.setType(t)` |
| `BasicType::from(T(), n)` | `BasicType::of<T>(n)` |
| `Op(code, flags, type, n, nullptr)` | `Op(code, flags, type, n)` |
| `Op(code, flags, type, n, operands)` | `Op(code, flags, type, span)` |

- **`Type` and `BasicType` constructors are `explicit`** (`cppcoreguidelines-explicit-constructor`).
  Where upstream passes a `ScalarType` or `BasicType` as a type, write `Type(ScalarType::kF32)`.
  Comparing a `Type` or `BasicType` with a `ScalarType` or `BasicType` works directly, and
  `addStructMember` takes either.

Builder:

- `auto [a, b] = builder.getUses(def); for (auto i = a; i != b; i++)` →
  `for (const Op& use : builder.getUses(def))`. `getDeclarations()` and `getCode()` return the
  same kind of range. Structured bindings still work.
- `Builder::iterator` → `Builder::Iterator`, `use_iterator` → `UseIterator`.
- `builder = Builder()` → `builder.clear()`; a builder cannot be copied or moved.
- `builder.resetCursor()` → `builder.setCursor(SsaDef())`.

Flags (`dakt::Flags`):

- `flags & Flag::eX` as a condition → `flags.test(Flag::kX)`.
- `flags - Flag::eX` → `flags & ~Flag::kX`, or `flags.clr(Flag::kX)`.
- `for (auto c : mask)` → `for (const auto Bit : util::eachFlag(mask))`.
- `flags.first()` → `util::firstFlag(flags)`.
- `uint8_t(mask)` → `mask.raw()`. `popcnt(uint8_t(mask))` → `util::componentCount(mask)`.
- A flag set of an enum in `ir` prints with `<<`. Elsewhere, call `util::printFlags()`.

Utilities:

- `popcnt`, `tzcnt`, `lzcnt*`, `findmsb` → `<bit>` or `<util/bit.hxx>`. `align`, `bextract`,
  `bextractSigned`, `binsert` and the float conversions are in `util/bit.hxx`, take unsigned types
  only, and have the same arguments. `bextractSigned<int8_t, uint32_t>` → `bextractSigned<int8t>`.
- `compareCaseInsensitive` → `str::compareCaseInsensitive` from `<util/string.hxx>`.
- `hash_combine` → `util::hashCombine`.
- `composite`, `buildVector`, `Serializer::serialize`, `Deserializer`, `vle::encode`,
  `vle::decode` and `ByteReader` take spans in place of pointer and size.
- `reader.getData(0)` → `reader.getData()`, a span of the whole range.

## Design decisions

- **Asserts:** `dxbc_spv_assert(x)` → `assert(x)`; `dxbc_spv_unreachable()` → `assert(false)`
  followed by the return that upstream has. A function-like macro would break
  `cppcoreguidelines-macro-usage`, and a function would evaluate its argument in release builds.
- **Logging:** upstream has a virtual, thread-local logger, which DXVK implements to add the shader
  name and forward to its own logger. Here `util::logError(...)`, `logWarn(...)`, `logDebug(...)`
  and `logMessage(level, ...)` go to the project's logger directly. `util::LogContext` sets the
  shader name for the current thread; `shader_ir` creates one in place of `DxvkDxbcSpirvLogger`.
- **Container layers** have 256 elements, upstream's have 4,096. `SmallVector` takes longer to
  construct than upstream's, and every new layer constructs all its elements: an empty builder took
  250 µs with large layers (19 µs upstream) and takes 9 µs now.
- **Instruction size:** an `Op` has 208 bytes (144 upstream), because `SmallVector` holds a
  memory resource. Building a shader of 3,000 instructions takes about 335 µs, upstream 205 to
  270 µs, in one run of an optimized build on the owner's machine. If shader compilation turns out
  to be slow, this is the first place to look.
- **Use iterators** keep an index, not a pointer into the list, so that they survive the list being
  moved to a larger allocation. Editing uses while iterating can still skip some, as upstream.

## Differences in behavior

Upstream bugs fixed:

- `castConstant` used the size of the whole vector to sign-extend each component, so signed
  vectors were not sign-extended, and vectors over 8 bytes shifted by more than 63 bits. The bits
  of each component within its type are the same as before.
- The deserializer rejects a shader with missing instructions before it links operands, where
  upstream runs into an assert. It also rejects counts that exceed the data before allocating.
- The deserializer keeps the flags of undefined values apart. Upstream adds them without flags
  first, which merges two that only differ in flags.
- Converting 1 or -1 with `convertUintToFloatRtz` shifted by 64 bits, and the lowest 64-bit integer
  was negated as a signed number. The results are the ones x86 gave.
- A float constant that is out of range of a 64-bit integer converts to the lowest integer. In
  upstream this is undefined, and the same on x86.

Other:

- Unknown values of `BuiltIn` and `TessPartitioning` always print as decimal.
- `RovScopes` and the like can be printed even if upstream never does.

## Removed

Checked with a search of `ir/passes`, `sm3`, `spirv`, `src/dxvk` and `src/d3d9`:

- `ByteWriter`: only the `write()` methods of `sm3` use it, and only tests and tools call those.
  Do not port `sm3::Builder` nor the `write()` methods of `ShaderInfo`, `Operand`, `Instruction`.
- `util_md5` (DXBC container hash), `util_console` and `Disassembler::Options::coloredOutput`
  (tools), `FourCC::toString` and its hash.
- Unused functions: `Builder::reorderAfter`, `getInstructions`, `resetCursor`;
  `DominanceGraph::strictlyDominates`, `strictlyPostDominates`; `BasicType::isDescriptorType`;
  `makePatchPrimitive`; `findBlockTerminator`; `extractConsecutiveComponents`; `findlsb`;
  `operator""_f16`.

Kept although nothing in scope calls them: about 45 `Op::make...` functions for instructions that
the passes and the SPIR-V back end still handle (atomics, tessellation, geometry shaders). They are
one line each. Whoever ports the last user of such an opcode can decide.

## Conventions found here

- `performance-enum-size` wants `uint8t` for nearly every enum. Cast to `uint32t` when printing.
- `readability-enum-initial-value`: give either all enumerators a value or none, also `kCount`.
- `cppcoreguidelines-avoid-const-or-ref-data-members`: store `const Builder*`, not a reference.
- `cppcoreguidelines-prefer-member-initializer`: a member that depends on work done in the
  constructor body is set in a function that the body calls.
- `clang-analyzer-optin.core.EnumCastOutOfRange` fires on casts to an enum that the analyzer can
  follow. Store the enum itself, also in a bit field (`ScalarType m_base_type : 5`).
- `readability-function-cognitive-complexity` (limit 25) rejects upstream's large functions. A
  `switch` counts once, so a `switch` that calls one function per case passes.
- `modernize-use-ranges`: pass a range straight to `dakt::ranges::any_of(builder.getUses(def), ...)`.
- `bugprone-unchecked-optional-access`: check optionals in the function that reads them.
- `bugprone-inc-dec-in-conditions`: no `++iter` inside a combined check in tests.
- A `const auto` local has no Hungarian prefix, whatever its type is: `const auto Char`, but
  `const char cChar`.
- `tests/dxbc-spirv/test_shader.hxx` has a small pixel shader with a branch and a loop.
- Do not run Python scripts from the shared scratchpad folder: Python imports modules from there
  first, and a file called `copy.py` or `re.py` runs in place of the standard one.

## Passes, group A

All twelve are done: they build, lint clean, have an in-repo test
`tests/dxbc-spirv/pass_<name>_test.cxx`, and match upstream. No change to the foundation was needed.

`tests/dxbc-spirv/diff/run_passes_a.sh 1300 4` with `COVERAGE=1`: 7,289 input modules (321 test
shaders of upstream, 6,000 synthetic, 968 compiled from HLSL), each with 4 option sets.

| Pass | Comparisons | Mismatches | Checks in the test |
| ---- | ----------- | ---------- | ------------------ |
| `cfg_convert` | 29,156 | 0 | 12 |
| `cfg_cleanup` | 92,071 | 0 | 8 |
| `function` (shared temps / parameters) | 29,148 / 28,759 | 0 | 10 |
| `ssa` (run / trivial phi / exit phi) | 29,148 / 90,001 / 27,078 | 0 | 10 |
| `lower_min16` | 29,148 | 0 | 6 |
| `scalarize` (run / composites) | 29,148 / 75,367 | 0 | 17 |
| `lower_consume` (run / cast chains) | 27,859 / 75,367 | 0 | 9 |
| `scratch` | 27,859 | 0 | 18 |
| `propagate_types` | 27,859 | 0 | 5 |
| `propagate_resource_types` | 27,859 | 0 | 13 |
| `buffer_kind` | 27,859 | 0 | 13 |
| `remove_unused` (run / float modes) | 117,860 / 27,078 | 0 | 8 |

The driver runs `legalizeIr` with upstream's passes and compares each ported pass on a copy of its
input. After an assert of upstream it skips the rest of that module: 8 in `cfg_cleanup`, 1,289 in
`scratch` (the bug below), 781 in `arithmetic`. It builds the synthetic modules itself (`Synthetic`):
the HLSL corpus hardly reaches array copies, vector phis, sparse feedback and typed atomics.
Not compared, because no input reaches it: partial vector loads with sparse feedback (in-repo test
only), and flattening an LDS array of arrays with dynamic indices (no test).

**Order of nested calls.** Clang with Microsoft's ABI evaluates arguments from right to left. When
upstream nests two `builder.add...()` or `makeConstant()` calls in one argument list, the last one
is emitted first. Write them as statements in that order, or the IDs differ. This is not visible
with inputs that do not reach the code, and other compilers give upstream another order.

For `legalize`:

- Entry points have upstream's names: `XPass::runPass(builder, options)` and the `run...Pass`
  functions. Option structs are `XPass::Options` with the same fields and defaults.
- `bool` results: `CleanupControlFlowPass::runPass`, `CleanupScratchPass::runPass`,
  `FunctionCleanupPass::runRemoveParameterPass`, `SsaConstructionPass::runResolveTrivialPhiPass`,
  `ScalarizePass::runResolveRedundantCompositesPass`, `LowerConsumePass::runResolveCastChainsPass`.
- `legalize()` in `driver_passes_a.cxx` shows the order. Upstream combines results with `|=`, so
  every pass of a loop runs; do not write `||`.

Differences from upstream:

- `scratch`: loads flagged as in bounds, or any load without bound checks, read an empty vector
  when a small array with a dynamic index is unpacked. Fixed.
- `scratch`: elements after the 32nd of a constant buffer copy are always verified. Upstream shifts
  by 32 or more there. A copy from LDS that is out of bounds is rejected.
- `propagate_resource_types`: a partial vector load with sparse feedback got the type of a
  moved-from instruction (void). It keeps its type now.
- `scalarize`: vectors of types without a size (booleans) no longer divide by zero.

Upstream bugs kept, since fixing them changes the output:

- `scratch`, `extractBaseAndOffset`: looks at the first operand of an addition twice. Copies from a
  dynamically indexed range of a constant buffer are usually not detected.
- `scratch`: the fallback load of an LDS copy does not address the component of a vector array.
- `scratch`: the conversion after the constant buffer helper tests for equal types, where different
  ones look intended. `baseIndex` counts elements but indexes scalars, so a sparse copy to a vector
  array is not detected.

Removed, called nowhere in upstream: the static `runResolveCbvToScratchCopyPass`,
`runPromoteConstantScratchToConstantArrayPass`, `runUnpackArrayPass`, `runBoundCheckingPass` and
`runPartialVectorLoadRewritePass`. The member functions behind them exist.

The SM3 front end creates no scratch or LDS variables and no `ConstantLoad`, so `scratch` finds
nothing to do in D3D9 shaders. Whether to drop it is a scope decision for the owner.

## Passes, group C

`lower_io`, `descriptor_indexing`, `buffer_indexing`, `derivative` and `sync` are done: they build,
lint clean, are registered, have an in-repo test `tests/dxbc-spirv/pass_<name>_test.cxx`, and were
read against upstream line by line. No change to the foundation was needed.

`tests/dxbc-spirv/diff/run_passes_c.sh [shaders] [option sets] [filter]` compares them with
upstream. Last full run (`1300 4`): 2,061 input modules (321 test shaders of upstream, 1,340 of
1,352 random HLSL shaders, 400 HLSL shaders that select resources or buffer elements with an
index), 1,831,666 comparisons, 0 mismatches:

| Pass | Module comparisons | Lines reached |
| ---- | ------------------ | ------------- |
| `lower_io` | 149,047, and 1,572,615 of maps, locations and queries | 98 % |
| `descriptor_indexing` | 41,180 | 97 % |
| `buffer_indexing` | 16,472 | 97 % |
| `derivative` | 19,408 | 97 % |
| `sync` | 32,944 | 98 % |

The inputs go through upstream's own earlier passes. Each pass also runs on randomly changed copies
(derivatives anywhere, atomics with other operations, overlapping registers, other types of phis and
indices). `lower_io` runs in the orders of DXVK's `getCode()` and `convertShader()` with random
linkage, and in upstream's own tests of it. A bug planted in each pass is found. The script checks
that the generated shaders are complete, because the HLSL compiler sometimes crashes.

Clang evaluates arguments from right to left here. In these passes that only matters in two places
in `lower_io.cxx`, which have a comment.

### `lower_io`

It is not part of `legalizeIr`. `shader_ir` calls it, before and after. Names that are not the
mechanical rename:

| Upstream | Here |
| -------- | ---- |
| `IoLocation(..., uint8_t mask)`, getters return `uint8_t` | all `uint32t` |
| `getSemanticInfo(const char*, ...)` | takes a `string_view` |
| `resolveXfbOutputs(count, entries, stream)` | `resolveXfbOutputs(span, stream)` |
| `swizzleOutputs(count, swizzles)` | `swizzleOutputs(span)` |
| `resolveMismatchedIo`, `demoteMultisampledSrv` return `bool` | `void`: upstream always returns true |
| `IoXfbInfo`, `IoOutputSwizzle`, `IoSemantic`, `std::hash<IoXfbInfo>` | same members and hash values |

- `lowerSampleCountToSpecConstant` and `lowerLegacyBuiltInToCbv` are not ported. Only upstream's
  command line compiler calls them.
- `resolveSemanticIo` followed by `resolveMismatchedIo` throws `std::out_of_range`, as upstream, if
  an input has more components than fit behind the first component of the matching output. The D3D9
  front end always starts at component 0, so this does not happen there.
- Specialization constants have to be lowered with `lowerSpecConstantsToCbv` before a shader without
  linkage goes to the SPIR-V back end. The returned definition is null if there are none.

### For `legalize`

- Everything goes through the static `runPass(builder, options)`. Option structs have upstream's
  members and defaults. Only `descriptor_indexing`, `buffer_indexing` and `derivative` return
  whether they changed something; `sync` returns nothing.
- `derivative` returns false if all it did was to give a sample instruction zero derivatives, as
  upstream.
- `DerivativePass` objects must only be created for pixel shaders; `runPass` checks the stage.

### Differences from upstream

Bugs fixed. The script applies the same fixes to the upstream copy that it compares with;
`UNPATCHED=1` leaves them out.

- `descriptor_indexing`: with a fallback value and a phi of another type than the resource, the
  select had the type of the resource although its operands have the type of the phi.
- `buffer_indexing`: a load whose address is a vector that is neither constant nor put together from
  scalars stayed in the list with index 0, and could be merged with others. No input of the
  comparison reaches this fix or the one before; the in-repo tests do.
- `derivative`: instructions that the pass had just added have no block yet and counted as available
  everywhere. A derivative that depends on an implicit sample with a phi as bias was then moved
  above the phi. Found by the random shaders (upstream asserts).
- `derivative`: a load from an input attachment ended the check of all other operands. Nothing in
  the translator creates that instruction, so the comparison does not cover it.

Other: a derivative that depends on a specialization constant stays where it is, as in upstream's
release builds; its debug builds assert.

## SPIR-V back end

Done (2026-12-25). `spirv_types.h`, `spirv_mapping.*` and `spirv_builder.*` are
`<dxbc-spirv/spirv/{types,mapping,builder}.hxx>` in namespace `dakt::swvk::dxbc_spv::spirv`. No
file of the foundation was changed.

| Source in `src/dxbc-spirv/spirv/` | Contents |
| --------------------------------- | -------- |
| `builder.cxx` | public methods, dispatch, entry points, modes, capabilities, names, constant buffer limits |
| `builder_type.cxx` | IDs of definitions, types, constants |
| `builder_declare.cxx` | specialization constants, push data, inputs, outputs, built-ins, resources |
| `builder_memory.cxx` | buffers, pointers, variables, atomics, access chains, special built-in loads |
| `builder_image.cxx` | image loads, stores, samples, queries |
| `builder_arithmetic.cxx` | conversions, arithmetic, derivatives, interpolation, float modes |
| `builder_control_flow.cxx` | functions, blocks, barriers, interlock |

### Checks

- `tests/dxbc-spirv/spirv_*_test.cxx`, one per source, on `spirv_module_test.hxx`: a shader to add
  instructions to, and a module to search. 141 checks.
- `tests/dxbc-spirv/diff/run_spirv.sh [shaders [option sets]]`, with `COVERAGE=1` and
  `SPIRV_VAL=<path of spirv-val>` as options. It feeds the same IR to upstream and the port and
  compares the words, for upstream's test shaders as they are and after `legalizeIr`, for compiled
  random HLSL (Shader Model 2, 3 and 5), and for the hand-made IR in `manual()`, which reaches what
  no shader does. Last run with `1300 12`: 31,676 modules, 65,710,734 words, 173 different
  opcodes, 0 mismatches. With `400 8` and coverage, the only lines that are not reached in the
  port are those behind `assert(false)`. In upstream there are also a few dead functions and
  branches, see "Not ported".
- 45 test shaders are left out because upstream's own passes assert on them.
- The HLSL compiler crashes now and then, so shaders are generated in batches; a batch that
  crashed only has fewer shaders.
- `spirv-val` (Vulkan 1.3, scalar layout): all 1,401 modules of Shader Model 2 and 3 are valid. In
  total 6,849 are valid and 999 are not, all of them word for word what upstream emits:
  534 Shader Model 5 modules where the IR after upstream's passes has arrays of void; 151 with
  dual-source blending turned on at random for shaders with more outputs; 247 of the hand-made ones,
  which are invalid on purpose (push data that overlaps, 64-bit images, missing modes, barriers
  without memory); 49 and 3 from the first two items below, 3 from the third; 12 from a sample index
  input without `Flat` in upstream's `test_spirv_input_target_ms`.

### Upstream bugs that are kept

The module has to match upstream, and none of these is reached by Direct3D 9 shaders:

- An array of constant buffers that is declared as storage buffers because of `maxCbvSize` or
  `maxCbvCount` gets pointers of the class `Uniform` (`emitDescriptorLoad`). The module is invalid.
- Negative specialization constants of 8 and 16 bits are not sign-extended.
- Every `RovScopedLockBegin` adds the execution mode again.

### Not ported

Never called upstream: `makeConstNull`, `makeUndef`, `pickStrongestScope`. Undefined values are
`OpConstantNull`, as upstream. `makeConstI32` is `makeConstWord(ir::ScalarType::kI32, ...)`. The memory semantics argument of `emitAtomic` is gone:
all callers pass none. `getSpirvBinary(size_t&, void*)` is gone, since only upstream's tools use it.

### Using it

- `SpirvBuilder(builder, mapping, options)`, `buildSpirvBinary()` once, `getSpirvBinary()` returns a
  `dakt::vector<uint32t>`. The IR builder and the mapping are stored as pointers, and the table of
  IDs is sized in the constructor: do not edit the IR between constructing and building.
- `ResourceMapping::mapDescriptor(type, regSpace, regIndex)` returns `{.set, .binding}`.
  `mapPushData(stages)` returns the base offset that is added to the offset of a `DclPushData`. For
  upstream's `stages && stages == stages.first()` use `util::firstFlag(stages)` from
  `<dxbc-spirv/util/flags.hxx>`. Both are called while building, not before.
- `Options` has upstream's fields, names and defaults. The supported modes are `ir::RoundModes` and
  `ir::DenormModes`. They have no initializer, so assign fields one by one; a partial designated
  initializer warns.
- The IR has to be lowered: scoped control flow, `Tmp*`, `ConsumeAs`, legacy float instructions, dot
  products, `UMSad`, minimum precision types and the `kLegacy*` and `kSampleCount` built-ins assert.

## Passes, group B

`eval`, `conditions`, `cse`, `arithmetic`: all done and registered. No change to the foundation was
needed. `conditions` uses `remove_unused`; `arithmetic` uses `conditions`, `lower_consume`,
`remove_unused` and `scalarize` (group A).

`arithmetic` is split by topic. A transform is a free function that takes an `ArithmeticContext` and an
instruction, and returns the definition to continue with, or nothing if it did not apply.

| File (`ir/passes/`) | Contents |
| ------------------- | -------- |
| `arithmetic` | `ArithmeticPass`: main loop, multiply-add splitting and fusing, invariance |
| `arithmetic_context` | `ArithmeticContext` (editing, float flags), constant helpers, all transforms |
| `arithmetic_fold` | constant folding |
| `arithmetic_normalize` | operand order, built-in comparisons, sign casts, packed 16-bit floats |
| `arithmetic_identity`, `_identity_bool`, `_identity_select` | `resolveIdentity...` |
| `arithmetic_select` | upstream's `select...` functions |
| `arithmetic_lowering`, `arithmetic_functions` | early and late lowering, functions it builds |

For `legalize`: `ArithmeticPass::runPass` and the other static functions have upstream's names.
`Options` have the same members. As upstream, `lowerUdiv` is never read: division is always lowered.

Order of instructions: where upstream adds instructions inside the arguments of a call, the order
depends on the compiler. The port has the order of Clang on Windows (right to left), so bytes and SSA
IDs match an upstream built the same way.

Differential harness: `BUILD=<dir> tests/dxbc-spirv/diff/run_passes_b.sh [first seed] [seeds]`
(`driver_passes_b.cxx`). Inputs: upstream's test shaders, random HLSL shaders (`SHADERS=<n>`) through
upstream's front ends, both through `legalizeIr`'s steps with three option sets; every foldable op
over edge values; every op with constants and an unknown value, also as vectors; random structured
modules, also with all passes of the group in a row on one builder. The HLSL compiler can crash, so the
corpus is made in batches, incomplete ones are replaced, and its size is checked before every use. An
assertion in upstream throws: such a module is skipped and counted.

Last full run (`SHADERS=1200`, seeds 0 to 19999), 0 mismatches and the same SSA IDs everywhere:

| Pass | Comparisons | Input modules |
| ---- | ----------- | ------------- |
| `eval` | 84,785 | 23,489 |
| `conditions` | 57,816 | 23,480 |
| `cse` | 57,885 | 23,480 |
| `arithmetic`, main pass | 103,718 | 52,891 |
| `arithmetic`, invariance / early / late | 13,335 / 24,510 / 51,311 | the same numbers |
| all in a row | 20,000 | 20,000 |

A module counts once per option set. Behind them are 250 test shaders, 913 compiled shaders (924 of 1,200
sources compile, the front end takes 913), 457,102 folded operations, 21,831 modules with one
instruction and constants, 6,000 with patterns that the others never contain, and 20,000 random ones.
They reach 98.9% of the lines of the four passes (`COVERAGE=1`).

`patch_passes_b.py` applies the fixes below to a copy of upstream before comparing; `UNPATCHED=1` leaves
them out. It also limits the steps of upstream's main loop, which random code can keep busy forever.

Upstream bugs fixed:

- `conditions`: `x < 0` and `x > MAX` (never true) were taken for ranges that contain every number.
- `arithmetic`: adding a vector constant whose last component is zero was removed as a whole.
- `arithmetic`: after folding `findmsb(x) == 32` the pass continued at the removed instruction.

Without these fixes and the one in `castConstant`, 8 of the 913 compiled shaders, all Shader Model 5, end up with a different order
or numbering but the same number of instructions. No Shader Model 2 or 3 shader is affected by any fix
(`FINAL=1` and `UNPATCHED=1` print what to compare).

Kept as upstream although it is wrong: `select(c0 || c1, floor(x), floor(x) + 1)` becomes `trunc(x)`
when `c0` fits, without a look at `c1`. A strict check was tried and made two of the Shader Model 2 and 3
shaders 10 instructions longer, because `c1` often compares a copy of `x` that CSE has not merged yet.

Kept as upstream: `SShr` of 64-bit constants sign-extends from bit 31, and shift amounts and bit field
positions of 64-bit constants wrap at 32. A constant clamp with swapped bounds is undefined in upstream
and gives the upper bound here, like the lowered instruction.

## SM3 front end

Status on 2026-12-25: complete. All files of upstream's `sm3/` are ported and registered, lint
prints nothing for the sources and tests, and the comparison with upstream has no mismatch.
No file of the foundation was changed.

| Upstream | Here (`<dxbc-spirv/sm3/...>`) | Notes |
| -------- | ----------------------------- | ----- |
| `sm3_types` | `types.hxx` | |
| `sm3_parser` | `parser.hxx` | bit fields of the tokens are in namespace `token` |
| `sm3_disasm` | `disasm.hxx` | one function, `disassembleOp()` |
| part of `sm3_converter` | `context.hxx` | see "Structure" |
| `sm3_control_flow` | `control_flow.hxx` | also `endScopedIf()`, `endScopedLoop()`, `endScopedSwitch()` |
| `sm3_registers`, `sm3_resources`, `sm3_io_map` | same names | |
| `sm3_converter` | `converter.hxx`, `converter.cxx`, `converter_arithmetic.cxx`, `converter_control_flow.cxx`, `converter_output.cxx` (alpha test, fog, clip planes), `converter_texture.cxx` | |

### Structure

Upstream's `Converter` is a friend of its three helpers, which call back into it. Here the shared
state is `ShaderContext` (options, shader info, constant names, entry point) in `context.hxx`, and
the helpers hold a pointer to it. The split stays: it avoids circular includes and friends.

### How to use it

| Upstream | Here |
| -------- | ---- |
| `Converter(reader, options).convertShader(builder)` | the same; one call per object, empty builder |
| `options.name = str.c_str()` | `options.name = str`, a view that must outlive the converter |
| `options.isSWVP` | `options.isSwvp`, vertex shaders only |
| `getVersion().first`, `.second` | `getVersion().major`, `.minor` |
| `dcl.getSemanticUsage()`, `getSemanticIndex()` | `dcl.getSemantic()` with `.usage` and `.index` |
| `getMatrixSize(op)->first`, `->second` | `->columns`, `->rows` |
| `operand.setWriteMask(m)` | `operand.withWriteMask(m)`; both return a copy |
| `op.getCommentData()`, `getCommentDataSize()` | `op.getCommentData()`, a span |
| `ShaderInfo`, `Parser`, `Instruction` from a `ByteReader` | the same |
| `IoMap::findFixedFunctionLocation`, `getFixedFunctionLocationCount` | the same, `constexpr` |
| `MaxFloatConstantsVS`, ... | `kMaxFloatConstantsVs`, ... |
| `eRasterOutFog`, `eMiscTypeFace` | `RasterizerOutIndex::kFog`, `MiscTypeIndex::kFace` |

- `Parser` converts to `false` after the end token, not for a bad shader. Check `ShaderInfo` and
  every `Instruction`, and stop at the first bad instruction. Neither the parser nor the converter
  checks the version token.
- The data of a comment is not copied. It is only valid as long as the bytecode is.
- DXVK always sets `includeDebugNames`, so debug names are part of the IR it works with.
- A sampler index above 31 throws `out_of_range` out of `convertShader()`, as upstream.
- `Operand()` is an invalid operand, for code that sets one conditionally.

### Order of nested calls

Clang with Microsoft's ABI evaluates call arguments from the last to the first. Where upstream
nests two calls that emit something in one argument list, the last one is emitted first. There are
16 such places upstream and the same 16 here, each with a comment. Do not pull the calls out into
locals. Braced lists are evaluated from first to last.

### Comparison

`tests/dxbc-spirv/diff/run_sm3.sh [iterations [seed [v]]]`; `COVERAGE=1` adds line coverage, `v`
prints every shader, and `diff_sm3.exe 1 1 v <words>` converts one shader given in hexadecimal.
It compares the parsed instructions field by field, the text of instructions, and for whole shaders
the serialized IR and the IDs, with random options. Inputs:

- 437 shaders that `d3dcompiler_47.dll` makes from the sources in `driver_sm3_hlsl.hxx`, profiles
  `vs_1_1` to `ps_3_0`, each with 8 sets of options;
- generated shaders of all versions, with every opcode but `Reserved0`. Upstream's `sm3::Builder`
  cannot be used for this: an `Instruction` has no way to add operands;
- in the release variant, random tokens for the parser, and generated shaders with flipped bits.
  Upstream crashes or corrupts memory on some of these, which are only counted.

Last full run, 20,000 generated shaders and seeds 2026 and 11 to 14: 0 mismatches in all of them,
18.5 million checks per seed with assertions and 44.7 million without. For seed 2026 that includes
23,256 whole shaders and 26,479 damaged ones. The run covers 98.57% of the lines and 97.54% of the
branches of `sm3/`; the rest is error messages, code for assertions and defaults of switches. Eight
errors that were put into the port on purpose were all found.

### Differences from upstream

Valid shaders:

- **Names:** upstream's `findConstantInfo` can return a constant of another register set, and
  misses some. This only changes debug names and error messages.
- `texkill` with a write mask that does not start with X (`r0.zw`) read components that do not
  exist, which gives instructions without an operand. It tests the right components here.
- **Conditions**, on purpose since 2026-12-26 (`loadCondition`, `loadPredicate`): `if !b0` and `if !p0.x`
  apply the `!`; `breakp p0.x` has a boolean condition and not a float; `(p0) texkill` applies the predicate,
  with its swizzle and `!`, to each component. Upstream ignores the first and the last, and fails an assertion
  in `legalizeIr` for the second. `callnz` and `breakp` with a `!`, `ifc`, `breakc`, `setp` and predicated
  writes were right. How the comparisons deal with it:
  - `run_sm3.sh` gives the port the shader without the `!` of `if`, and upstream `if p0.x, break, endif` for
    `breakp p0.x`. Both sides then have to agree, and the port has to add one negation for each `!`.
  - The patched copy (`patch_legalize.py`, "sm3") has the first two fixes, for `run_corpus.sh`,
    `shader_ir/run.sh` and `run_lowering.sh`. `run_corpus.sh` also checks that exactly the shaders with an
    `if !b` differ from the original.
  - No generator makes a predicated `texkill`. Only the tests cover it.

Invalid shaders:

- `if`, `breakp` and `callnz` with another modifier than `!` fail. Upstream accepts the first two.
- A source register that cannot be read, or an empty write mask, always fails the conversion.
  Upstream logs an error and often goes on with a missing operand.
- A vertex shader without a position or a pixel shader (2.0 and up) without `oC0` fails. Upstream
  dereferences a null pointer.
- `endloop` that ends a `rep` fails.
- Texture registers past `t7` in pixel shaders 1.1 to 1.3 do not overwrite other memory.
- Opcodes 49 to 63, which do not exist, have no operands. Upstream gives them those of others.
- `ConstantTable` sorts with a stable sort.

Upstream behavior that looks wrong and is kept, because it changes the IR of valid shaders:

- `m4x4 r0.yz, ...` and the like store the first rows, not the ones of the write mask.
- With a pixel shader 3.0, relative addressing of inputs does not apply point sprites.

### Removed

- `write()` of `ShaderInfo`, `Operand` and `Instruction`, and `sm3::Builder`: no caller outside of
  `sm3/`, checked in `src/d3d9`, `src/dxvk`, `ir`, `spirv`.
- Line numbers, indentation and colors of the disassembler. The converter is its only user, for
  error messages, and turns them off.
- `IoMap::emitFogStore`, `ControlFlow::getConstruct()` without arguments: no caller.
- In `IoMap`: writable input variables, and dynamic loads of inputs that are not vectors. Neither
  can occur.

## Legalize and end to end

`ir/legalize.hxx` has `CompileOptions` with upstream's members and defaults, and
`legalizeIr(builder, options)`. The order of the passes, the loops and the options are upstream's. The
function is split into four steps in `legalize.cxx`. In its main loop, `moveCode()` runs once, when the
other transforms make no more progress for the first time. Results are combined with `|=`.

`tests/dxbc-spirv/legalize_test.cxx` (22 checks) legalizes small shaders that a front end could emit, and
checks that nothing is left that the back end rejects, and that the SPIR-V module is well-formed.

### Comparison

`tests/dxbc-spirv/diff/run_legalize.sh [shaders [option sets [random modules]]]`
(`driver_legalize.cxx`, `patch_legalize.py`), about 3 minutes. Each module runs through upstream's
`legalizeIr` and the port's in one go. The serialized IR and the SSA IDs have to match. Then each back end
builds the result of its own `legalizeIr`, and the words have to match. Last run with the defaults:

| Input | Modules | IR comparisons | SPIR-V comparisons |
| ----- | ------- | -------------- | ------------------ |
| HLSL, Shader Model 2 | 158 | 790 | 1,896 |
| HLSL, Shader Model 3 | 505 | 2,525 | 6,060 |
| HLSL, Shader Model 5 | 639 | 2,556 | 7,668 |
| HLSL, Shader Model 5, indexed resources | 400 | 1,600 | 4,800 |
| Upstream's test shaders | 321 | 1,224 | 3,666 |
| Random scoped code (group B's instructions) | 6,000 | 23,939 | 69,401 |
| Random arrays and buffers (group A) | 6,000 | 23,194 | 62,130 |
| Single instructions and patterns (group B) | 29,411 | 117,644 | 352,932 |
| Hand-made modules of the back end | 491 | 1,932 | 5,796 |
| **Total** | **43,925** | **175,404, 0 mismatches** | **514,349, 0 mismatches** |

- That is 264,883,293 words. SSA IDs are the same everywhere.
- Option set 0 has the defaults, set 1 what DXVK uses in `convertShader`, the others are random. Each result
  is built with 3 sets of back end options.
- Shaders with Direct3D 9 built-ins run with a stand-in for the pass of DXVK that replaces them, and once
  more without it. Those runs (663) only compare IR, and so do
  1,466 of the random arrays and buffers, whose results have parts that the back end does not take.
- Modules that already have blocks skip `ConvertControlFlowPass` on both sides, because it would drop
  their branches. The driver compiles `legalize.cxx` a second time without that step for them.
- 959 runs are left out because upstream asserts in `legalizeIr`, none of them with a compiled shader. 14
  compiled shaders are not taken by upstream's Shader Model 5 front end.
- `legalize.cxx` was changed on purpose to check the harness: a `||` in place of `|=`, no invariance pass, and
  default options for `scalarize` were found as mismatches; leaving out `moveCode()` ended the driver early.

The generators of the other drivers are not copied. `patch_legalize.py` cuts them out of the files, and
stops if they have changed.

### Fixes in the upstream copy

`patch_legalize.py` applies all of them to a copy. Each can be switched off at run time. The driver uses
that to run every module without any fix as well, and to search the fixes that explain a difference.
"Runs" are the ones where the fix is needed for the result of the port.

| Part | Fix | Runs that differ | Runs that assert without it |
| ---- | --- | ---------------- | --------------------------- |
| foundation | `castConstant` sign-extends each component of a vector | 272, 5 compiled | |
| foundation | floats out of the range of a 64-bit integer convert to the lowest one | 0 | |
| foundation | `convertUintToFloatRtz` of 1, and of the lowest integer | 0 | |
| foundation | the deserializer keeps the flags of undefined values apart | 0 | |
| `scratch` | unpacked load without bound check read an empty vector | | 1,075, 222 compiled |
| `scratch` | elements after the 32nd of a constant buffer copy are verified | 0 | |
| `scratch` | a copy from shared memory that is out of bounds is rejected | 0 | |
| `propagate_resource_types` | type of a partial vector load with sparse feedback | 0 | |
| `scalarize` | vectors of booleans divided by zero | | 1,628, crash |
| `conditions` | `x < 0` and `x > MAX` are not ranges with every number | 9 | 3 |
| `arithmetic` | `findmsb(x) == 32` continued at the removed instruction | 107, 87 compiled | 12, 9 compiled |
| `arithmetic` | a vector constant is not zero if only its last component is | 137 | |
| `arithmetic` | constant clamp with swapped bounds gives the upper one | 0 | |
| `descriptor_indexing` | type of the select for a fallback value | 0 | |
| `buffer_indexing` | a load with an address that is not understood is dropped | 0 | |
| `derivative` | an instruction that was just added is not available everywhere | 0 | |
| `derivative` | a load from an input attachment does not end the check | 0 | |

A fix with 0 is not reached here in a way that changes the result; the section of the pass says what
covers it. The copy also limits the steps of upstream's main arithmetic loop, which is not a fix.

### Against the original

`UNPATCHED=1` compiles upstream without any change, and needs an earlier run without it for its list. Of
174,730 runs, 525 (171 modules) give another result, and 2,029 end in an assertion. Each of these is a
run that the patched copy explains with a fix, or where it asserts as well. 1,633 runs are skipped, because
the original divides by zero or does not end.

- 26 of the 1,702 compiled shaders give another result, all Shader Model 5. No Shader Model 2 or 3 shader
  is affected by any fix.
- 205 Shader Model 5 shaders also assert, only with random options: the options of DXVK keep the bound
  checks of `scratch`.

## SWTOR corpus

Done on 2026-12-25: the translator on all 1,755 shaders of the game. Results, open decisions and how to
update the test are in `docs/SWTOR_SHADER_CORPUS.md`. This answers items 2 to 4 of "Next".

- `tests/dxbc-spirv/diff/run_corpus.sh` (`driver_corpus.cxx`) compares the chain with upstream, starting with
  the port's own front end: 21,060 runs, 84,240 modules, 0 mismatches, with the patched upstream and with the
  unmodified one. With `SPIRV_VAL`: 13,173 modules, all valid. `TIME=<n>` measures both sides, `STATS=1` prints
  what the shaders use (`tools/swtor/corpus_stats.cxx`).
- `run_sm3.sh <random option sets> <seed> corpus <folder>` compares the parser and the front end on files:
  27,042,059 checks, 0 mismatches. The script did not link any more since `legalize.cxx` exists, because that
  needs `ir/passes`; it compiles them now.
- `tests/dxbc-spirv/swtor_corpus_test.cxx` has the label `corpus` and is skipped without the shaders. In a debug
  build it takes some minutes on all processors; `ctest -LE corpus` leaves it out.
- `if !b0` ignoring the `!` made 16 pixel shaders of the game sample textures at the wrong coordinates. It is
  fixed, see "Conditions" above. The two kept behaviors of the front end do not occur.
- None of the fixes in `patch_legalize.py` changes a shader of the game. `scratch`, `buffer_kind`,
  `buffer_indexing`, `descriptor_indexing`, `derivative`, `sync` and `eval` never change anything, `lower_min16`
  changes one shader.
- The 172 shaders of the interface, which are in `swtor.exe` and only in the API trace, are checked in the same
  way: 0 mismatches at every level, all modules valid. They are Shader Model 3 too, so shaders of older models
  are only covered by compiled and generated ones. Pass `<repository>/swtor_shader_dump/shaders_trace` as the
  folder to `run_corpus.sh` and `run_sm3.sh`; the regression test takes it by itself.
- On real shaders, the port needs 12 % less time than upstream. The larger `Op` costs time all the same: a
  `SmallVector` without a memory resource saved another 26 % in an experiment.
