"""Copies upstream's conditions and arithmetic passes and ir_utils with the fixes that the port has.

usage: patch_passes_b.py <upstream ir> <output folder> [--unpatched]

Every patch has to match exactly once, so that a change in upstream does not go unnoticed.
"""

import pathlib
import sys

FIXES = {
    "ir_utils": [
        # castConstant used the size of the whole vector to sign-extend each component
        (
            "    uint64_t sign = uint64_t(1u) << ((8u * scalarType.byteSize()) - 1u);\n",
            "    uint64_t sign = uint64_t(1u) << ((8u * byteSize(scalarType.getBaseType())) - 1u);\n",
        ),
    ],
    "passes/ir_pass_conditions": [
        # x < 0 and x > MAX were taken for ranges that contain every number
        (
            "      auto value = uint64_t(b.getOperand(0u));\n",
            "      auto value = uint64_t(b.getOperand(0u));\n"
            "      if ((op.getOpCode() == OpCode::eULt && !value) || (op.getOpCode() == OpCode::eUGt &&\n"
            "          value == (uint64_t(2u) << (bitWidth(b.getType().getBaseType(0u).getBaseType()) - 1u)) - 1u))\n"
            "        return result;\n",
        ),
    ],
    "passes/ir_pass_arithmetic": [
        # findmsb(x) == 32 returned an iterator to the instruction that it had removed, which ended
        # the pass early
        (
            "        m_builder.rewriteDef(op->getDef(), m_builder.makeConstant(op->getOpCode() == OpCode::eINe));\n"
            "        return std::make_pair(true, op);\n",
            "        auto next = m_builder.rewriteDef(op->getDef(), m_builder.makeConstant(op->getOpCode() == OpCode::eINe));\n"
            "        return std::make_pair(true, m_builder.iter(next));\n",
        ),
        # A vector constant was taken for zero if only its last component is zero
        (
            "            isConstantNegative = isConstantNegative || (uint64_t(posOperand) & signBit);\n"
            "            isConstantPositive = isConstantPositive || !(uint64_t(posOperand) & signBit);\n",
            "",
        ),
        (
            "            if (!zeroCandidate) {\n"
            "              isConstantPositive = false;\n"
            "              isConstantNegative = false;\n"
            "            }\n",
            "            if (zeroCandidate) {\n"
            "              isConstantNegative = isConstantNegative || (uint64_t(posOperand) & signBit);\n"
            "              isConstantPositive = isConstantPositive || !(uint64_t(posOperand) & signBit);\n"
            "            }\n",
        ),
    ],
}

# Not a fix: random code can send the pass into an endless loop. The driver skips those modules.
GUARD = (
    "    bool status = false;\n    auto next = iter;\n",
    "    if (++g_steps > 200000) throw 1;\n    bool status = false;\n    auto next = iter;\n",
)

source, target = map(pathlib.Path, sys.argv[1:3])

for name, fixes in FIXES.items():
    text = (source / f"{name}.cpp").read_text(encoding="utf-8")
    patches = [] if "--unpatched" in sys.argv else list(fixes)

    if name.endswith("arithmetic"):
        patches.append(GUARD)
        text = "extern int g_steps;\n" + text

    for old, new in patches:
        if text.count(old) != 1:
            sys.exit(f"{name}: patch does not apply: {old!r}")
        text = text.replace(old, new)

    (target / f"{pathlib.Path(name).name}.cpp").write_text(text, encoding="utf-8")
