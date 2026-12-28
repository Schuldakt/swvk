"""Prepares the comparison of the whole translator with upstream, see run_legalize.sh.

usage: patch_legalize.py <upstream subprojects/dxbc-spirv> <output folder> [--unpatched]

1. Copies upstream to <output folder>/dxbc-spirv, with every bug fix that the port has. A fix can be
   switched off at run time: SWVK_FIX(n) reads bit n of g_fixes. The driver uses that to find the fix
   that explains a difference between the port and the original. --unpatched copies without changes.
2. Collects the module generators and helpers of the other drivers in <output folder>/generators, so
   that they exist only once.
3. Writes the names of the fixes to <output folder>/generators/fixes.inc, and a mask of the ones in the
   Direct3D 9 front end to <output folder>/generators/front_end_fixes.inc.

Every patch has to match exactly once, so that a change in upstream does not go unnoticed. The same
goes for the parts of the other drivers.
"""

import pathlib
import re
import shutil
import sys

# Name, file, and the replacements. FIX stands for the condition that the fix is switched on.
FIXES = [
    ("foundation: castConstant sign-extends each component of a vector", "ir/ir_utils.cpp", [(
        "    uint64_t sign = uint64_t(1u) << ((8u * scalarType.byteSize()) - 1u);\n",
        "    uint64_t sign = uint64_t(1u) << ((8u * (FIX ? byteSize(scalarType.getBaseType()) : scalarType.byteSize())) - 1u);\n",
    )]),
    ("foundation: floats out of the range of a 64-bit integer convert to the lowest one", "ir/ir_utils.cpp", [(
        "    return std::make_pair(uint64_t(int64_t(d)), d);\n",
        "    if (FIX && !(d >= -9223372036854775808.0 && d < 9223372036854775808.0))\n"
        "      return std::make_pair(uint64_t(1u) << 63u, d);\n"
        "    return std::make_pair(uint64_t(int64_t(d)), d);\n",
    )]),
    ("foundation: convertUintToFloatRtz of 1, and of the lowest integer", "util/util_bit.h", [(
        "  T mantissa = T((v << (64u - msb)) >> (64u - MantissaBits));\n",
        "  T mantissa = (FIX && !msb) ? T(0u) : T((v << (64u - msb)) >> (64u - MantissaBits));\n",
    ), (
        "  T result = convertUintToFloatRtz<T, ExpBits, MantissaBits>(std::abs(v));\n",
        "  T result = convertUintToFloatRtz<T, ExpBits, MantissaBits>(FIX ? (v < 0 ? uint64_t(0u) - uint64_t(v) : uint64_t(v)) : uint64_t(std::abs(v)));\n",
    )]),
    ("foundation: the deserializer keeps the flags of undefined values apart", "ir/ir_serialize.cpp", [(
        "    auto result = op.isConstant()\n",
        "    auto result = op.isConstant() || (FIX && op.isUndef())\n",
    ), (
        "    if (!op.isConstant())\n      builder.rewriteOp",
        "    if (!op.isConstant() && !(FIX && op.isUndef()))\n      builder.rewriteOp",
    )]),
    ("scratch: unpacked load without bound check read an empty vector", "ir/passes/ir_pass_scratch.cpp", [(
        "    for (uint32_t a = 0u; a < scratchOp.getType().getArraySize(0u); a++) {\n"
        "      auto indexCond = m_builder.addBefore(loadOp.getDef(),\n",
        "    if (FIX)\n      scalars.resize(valueType.getVectorSize());\n\n"
        "    for (uint32_t a = 0u; a < scratchOp.getType().getArraySize(0u); a++) {\n"
        "      auto indexCond = m_builder.addBefore(loadOp.getDef(),\n",
    )]),
    ("scratch: elements after the 32nd of a constant buffer copy are verified", "ir/passes/ir_pass_scratch.cpp", [(
        "    if (storeMask && !(storeMask & (1u << i)))\n",
        "    if (storeMask && !(FIX && i >= MaxSparseSize) && !(storeMask & (1u << (i & 31u))))\n",
    )]),
    ("scratch: a copy from shared memory that is out of bounds is rejected", "ir/passes/ir_pass_scratch.cpp", [(
        "      for (uint32_t i = 0; i < scalarCount; i++) {\n        ldsLoads.at(",
        "      if (FIX && scalarIndex + scalarCount > ldsLoads.size())\n        return false;\n\n"
        "      for (uint32_t i = 0; i < scalarCount; i++) {\n        ldsLoads.at(",
    )]),
    ("propagate_resource_types: type of a partial vector load with sparse feedback", "ir/passes/ir_pass_propagate_resource_types.cpp", [(
        "  auto loadOp = m_builder.getOp(def);\n  auto loadType = loadOp.getType();\n\n  /* Sparse feedback is being obnoxious *again*",
        "  auto loadOp = m_builder.getOp(def);\n  auto loadType = loadOp.getType();\n  const auto originalType = loadType;\n\n"
        "  /* Sparse feedback is being obnoxious *again*",
    ), (
        "    swizzleOp = Op::CompositeConstruct(loadOp.getType(), feedback, dataDef);\n",
        "    swizzleOp = Op::CompositeConstruct(FIX ? originalType : loadOp.getType(), feedback, dataDef);\n",
    )]),
    ("scalarize: vectors of booleans divided by zero", "ir/passes/ir_pass_scalarize.cpp", [(
        "  return std::max(1u, uint32_t(sizeof(uint32_t) / byteSize(type)));\n",
        "  if (!byteSize(type)) {\n    if (FIX)\n      return 1u;\n    throw UpstreamAssert{\"ScalarizePass: division by zero\"};\n  }\n\n"
        "  return std::max(1u, uint32_t(sizeof(uint32_t) / byteSize(type)));\n",
    )]),
    ("conditions: x < 0 and x > MAX are not ranges with every number", "ir/passes/ir_pass_conditions.cpp", [(
        "      auto value = uint64_t(b.getOperand(0u));\n",
        "      auto value = uint64_t(b.getOperand(0u));\n"
        "      if (FIX && ((op.getOpCode() == OpCode::eULt && !value) || (op.getOpCode() == OpCode::eUGt &&\n"
        "          value == (uint64_t(2u) << (bitWidth(b.getType().getBaseType(0u).getBaseType()) - 1u)) - 1u)))\n"
        "        return result;\n",
    )]),
    ("arithmetic: findmsb(x) == 32 continued at the removed instruction", "ir/passes/ir_pass_arithmetic.cpp", [(
        "        m_builder.rewriteDef(op->getDef(), m_builder.makeConstant(op->getOpCode() == OpCode::eINe));\n"
        "        return std::make_pair(true, op);\n",
        "        auto next = m_builder.rewriteDef(op->getDef(), m_builder.makeConstant(op->getOpCode() == OpCode::eINe));\n"
        "        return std::make_pair(true, FIX ? m_builder.iter(next) : op);\n",
    )]),
    ("arithmetic: a vector constant is not zero if only its last component is", "ir/passes/ir_pass_arithmetic.cpp", [(
        "            isConstantNegative = isConstantNegative || (uint64_t(posOperand) & signBit);\n"
        "            isConstantPositive = isConstantPositive || !(uint64_t(posOperand) & signBit);\n",
        "            const bool wasNegative = isConstantNegative, wasPositive = isConstantPositive;\n"
        "            isConstantNegative = isConstantNegative || (uint64_t(posOperand) & signBit);\n"
        "            isConstantPositive = isConstantPositive || !(uint64_t(posOperand) & signBit);\n",
    ), (
        "              isConstantPositive = false;\n              isConstantNegative = false;\n",
        "              isConstantPositive = FIX && wasPositive;\n              isConstantNegative = FIX && wasNegative;\n",
    )]),
    ("arithmetic: constant clamp with swapped bounds gives the upper one", "ir/passes/ir_pass_arithmetic.cpp", [(
        "std::clamp(v, lo, hi)", "FIX ? std::min(std::max(v, lo), hi) : std::clamp(v, lo, hi)",
    )]),
    ("descriptor_indexing: type of the select for a fallback value", "ir/passes/ir_pass_descriptor_indexing.cpp", [(
        "Op::Select(\n          componentType, cond,", "Op::Select(\n          FIX ? dstType : componentType, cond,",
    )]),
    ("buffer_indexing: a load with an address that is not understood is dropped", "ir/passes/ir_pass_buffer_indexing.cpp", [(
        "                  isIndexedSelect = false;\n                  break;",
        "                  if (FIX)\n                    result.resize(resultCount);\n                  else\n"
        "                    isIndexedSelect = false;\n                  break;",
    )]),
    ("derivative: an instruction that was just added is not available everywhere", "ir/passes/ir_pass_derivative.cpp", [(
        "      auto argBlock = m_dominance->getBlockForDef(arg.getDef());\n\n"
        "      if (m_dominance->dominates(argBlock, dstBlock))",
        "      auto argBlock = m_dominance->getBlockForDef(arg.getDef());\n"
        "      if (FIX && !argBlock)\n        argBlock = findContainingBlock(m_builder, arg.getDef());\n\n"
        "      if (m_dominance->dominates(argBlock, dstBlock))",
    )]),
    ("derivative: a load from an input attachment does not end the check", "ir/passes/ir_pass_derivative.cpp", [(
        "      case OpCode::eInputTargetLoad:\n        return true;\n",
        "      case OpCode::eInputTargetLoad: {\n        if (!FIX)\n          return true;\n\n"
        "        for (uint32_t i = 1u; i < arg.getFirstLiteralOperandIndex(); i++)\n"
        "          queue.push_back(SsaDef(arg.getOperand(i)));\n      } break;\n",
    )]),
    ("sm3: 'if' applies the '!' of its operand", "sm3/sm3_converter.cpp", [(
        "    cond = loadSrc(builder, op, op.getSrc(0u), ComponentBit::eX, op.getSrc(0u).getSwizzle(getShaderInfo()), ir::ScalarType::eBool);\n"
        "  } else if (op.getOpCode() == OpCode::eIfC) {\n",
        "    cond = loadSrc(builder, op, op.getSrc(0u), ComponentBit::eX, op.getSrc(0u).getSwizzle(getShaderInfo()), ir::ScalarType::eBool);\n"
        "    if (FIX && op.getSrc(0u).getModifier() == OperandModifier::eNot)\n"
        "      cond = builder.add(ir::Op::BNot(ir::ScalarType::eBool, cond));\n"
        "  } else if (op.getOpCode() == OpCode::eIfC) {\n",
    )]),
    ("sm3: 'breakp' without a '!' has a boolean condition", "sm3/sm3_converter.cpp", [(
        "    cond = loadSrcModified(builder, op, op.getSrc(0u), ComponentBit::eX, ir::ScalarType::eBool);\n",
        "    cond = FIX && op.getSrc(0u).getModifier() == OperandModifier::eNone\n"
        "      ? loadSrc(builder, op, op.getSrc(0u), ComponentBit::eX, op.getSrc(0u).getSwizzle(getShaderInfo()), ir::ScalarType::eBool)\n"
        "      : loadSrcModified(builder, op, op.getSrc(0u), ComponentBit::eX, ir::ScalarType::eBool);\n",
    )]),
]

# Patches that match more than once on purpose: signed and unsigned clamp
MATCHES = {"std::clamp(v, lo, hi)": 2}

# Not a fix: random code can keep the pass busy forever. The driver skips those modules.
GUARD = ("ir/passes/ir_pass_arithmetic.cpp",
         "    bool status = false;\n    auto next = iter;\n",
         "    if (++g_steps > 200000) throw 1;\n    bool status = false;\n    auto next = iter;\n")

# Parts of the other drivers: first line, and the last line, counted from the first
HERE = pathlib.Path(__file__).parent
PARTS = {
    "synthetic.inc": ("driver_passes_a.cxx", r"^struct Synthetic \{$", r"^\};$"),
    "random.inc": ("driver_passes_b.cxx", r"^static const uint64_t kEdges\[\]", r"^/// Random structured code"),
    "generator.inc": ("driver_passes_b.cxx", r"^struct Generator \{$", r"^\};$"),
    "mapping.inc": ("driver_spirv.cxx", r"^static uint32_t pushOffset", r"^/// @returns Whether upstream accepts"),
    "builtins.inc": ("driver_spirv.cxx", r"^static void lowerBuiltIns", r"^\}$"),
    "manual.inc": ("driver_spirv.cxx", r"^struct Manual ", r"^/// usage: diff_spirv"),
}

# What ScopedGenerator overrides
VIRTUAL = ["ui::SsaDef label() {", "void branch(int depth) {", "void loop(int depth) {"]


def replace(text, old, new, what):
    if text.count(old) != MATCHES.get(old, 1):
        sys.exit(f"{what}: matches {text.count(old)} times: {old!r}")
    return text.replace(old, new)


def write(path, text):
    # Keep the time of files that have not changed, for the objects that depend on them
    if not path.exists() or path.read_text(encoding="utf-8") != text:
        path.parent.mkdir(parents=True, exist_ok=True)
        path.write_text(text, encoding="utf-8")


def main():
    source, target = map(pathlib.Path, sys.argv[1:3])
    patched = "--unpatched" not in sys.argv
    texts = {}

    for index, (name, file, changes) in enumerate(FIXES if patched else []):
        text = texts.get(file) or (source / file).read_text(encoding="utf-8")
        for old, new in changes:
            text = replace(text, old, new.replace("FIX", f"SWVK_FIX({index}u)"), name)
        texts[file] = text

    if patched:
        text = replace(texts[GUARD[0]], GUARD[1], GUARD[2], "guard")
        texts[GUARD[0]] = "extern int g_steps;\n" + text

    for path in source.rglob("*"):
        name = path.relative_to(source).as_posix()
        if path.suffix in (".h", ".hpp", ".cpp") and not name.startswith("tools/"):
            copy = target / "dxbc-spirv" / name
            if name in texts:
                write(copy, texts[name])
            elif not copy.exists():
                copy.parent.mkdir(parents=True, exist_ok=True)
                shutil.copyfile(path, copy)

    for part, (file, first, last) in PARTS.items():
        lines = (HERE / file).read_text(encoding="utf-8").splitlines()
        starts = [i for i, line in enumerate(lines) if re.search(first, line)]
        if len(starts) != 1:
            sys.exit(f"{file}: {first} matches {len(starts)} times")
        end = next(i for i in range(starts[0] + 1, len(lines)) if re.search(last, lines[i]))
        body = lines[starts[0]:end + 1]
        text = "\n".join(body if last.endswith("$") else body[:-1]) + "\n"
        if part == "generator.inc":
            for method in VIRTUAL:
                pattern = re.compile(r"\s+".join(map(re.escape, method.split(" "))))
                if len(pattern.findall(text)) != 1:
                    sys.exit(f"{file}: no {method}")
                text = pattern.sub("virtual " + method, text)
        write(target / "generators" / part, text)

    write(target / "generators" / "fixes.inc", "".join(f'"{name}",\n' for name, _, _ in FIXES))
    mask = sum(1 << i for i, (name, _, _) in enumerate(FIXES) if name.startswith("sm3: "))
    write(target / "generators" / "front_end_fixes.inc", f"{mask:#x}u\n")


main()
