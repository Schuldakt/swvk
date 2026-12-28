#!/usr/bin/env python3
"""Generates the expected-value tables of the Direct3D 9 tests from the upstream sources.

The port itself is written by hand; the tables come straight from upstream's d3d9_format.{h,cpp}
and d3d9_names.cpp, so the tests compare the port with upstream entry by entry.

usage: gen_d3d9_tables.py [upstream clone]

Writes tests/d3d9/format_table.hxx and tests/d3d9/names_table.hxx. Run clang-format on both
afterwards; that reproduces the checked-in files.
"""

import pathlib
import re
import sys

ROOT = pathlib.Path(__file__).resolve().parents[3]
UPSTREAM = pathlib.Path(sys.argv[1]) if len(sys.argv) > 1 else ROOT.parent / "dxvk"
D3D9 = UPSTREAM / "src" / "d3d9"

# Enumerators whose upstream name is not already CamelCase
RENAMES = {
    "R8G8_B8G8": "R8G8B8G8",
    "G8R8_G8B8": "G8R8G8B8",
    "D16_LOCKABLE": "D16Lockable",
    "D32F_LOCKABLE": "D32FLockable",
    "D32_LOCKABLE": "D32Lockable",
    "S8_LOCKABLE": "S8Lockable",
    "VERTEXDATA": "VertexData",
    "INDEX16": "Index16",
    "INDEX32": "Index32",
    "MULTI2_ARGB8": "Multi2Argb8",
    "A2B10G10R10_XR_BIAS": "A2B10G10R10XrBias",
    "BINARYBUFFER": "BinaryBuffer",
    "NULL_FORMAT": "NullFormat",
    "OPAQUE_420": "Opaque420",
    "L16_FOURCC": "L16FourCc",
}
CONVERSIONS = {
    "None": "None",
    "YUY2": "Yuy2",
    "UYVY": "Uyvy",
    "L6V5U5": "L6V5U5",
    "X8L8V8U8": "X8L8V8U8",
    "A2W10V10U10": "A2W10V10U10",
    "W11V11U10": "W11V11U10",
    "NV12": "Nv12",
    "YV12": "Yv12",
}


def strip_comments(text):
    return re.sub(r"//[^\n]*", "", re.sub(r"/\*.*?\*/", "", text, flags=re.S))


def port_name(name):
    return "k" + RENAMES.get(name, name)


def read_formats():
    """Returns [(upstream name, value)] in declaration order."""
    text = strip_comments((D3D9 / "d3d9_format.h").read_text())
    body = re.search(r"enum class D3D9Format[^{]*\{(.*?)\};", text, re.S).group(1)
    formats = []
    for name, value in re.findall(r"(\w+)\s*=\s*(MAKEFOURCC\([^)]*\)|\d+)", body):
        if value.startswith("MAKEFOURCC"):
            chars = re.findall(r"'(.)'", value)
            assert len(chars) == 4, name
            number = sum(ord(c) << (8 * i) for i, c in enumerate(chars))
        else:
            number = int(value)
        formats.append((name, number))
    return formats


def read_mappings():
    """Returns {upstream name: list of initializer tokens} from ConvertFormatUnfixed."""
    text = strip_comments((D3D9 / "d3d9_format.cpp").read_text())
    start = text.index("ConvertFormatUnfixed(D3D9Format Format) {")
    body = text[start:text.index("default:", start)]
    mappings = {}
    for name, init in re.findall(r"case D3D9Format::(\w+):\s*return\s*\{(.*?)\};", body + "\n", re.S):
        mappings[name] = init
    return mappings


def parse_mapping(init):
    tokens = [t for t in re.split(r"[\s,{}]+", init) if t]
    tokens = " ".join(tokens).replace(" | ", "|").split(" ") if tokens else []
    result = {
        "format": "VK_FORMAT_UNDEFINED",
        "srgb": "VK_FORMAT_UNDEFINED",
        "aspect": "0",
        "swizzle": ["VK_COMPONENT_SWIZZLE_IDENTITY"] * 4,
        "conversion": "None",
        "target": "VK_FORMAT_UNDEFINED",
    }
    if not tokens:
        return result
    result["format"], result["srgb"], result["aspect"] = tokens[:3]
    rest = tokens[3:]
    if rest:
        result["swizzle"], rest = rest[:4], rest[4:]
        assert all(t.startswith("VK_COMPONENT_SWIZZLE_") for t in result["swizzle"])
    if rest:
        assert len(rest) == 2, rest
        result["conversion"] = rest[0].removeprefix("D3D9ConversionFormat_")
        result["target"] = rest[1]
    return result


def header(name, brief, guard, includes):
    lines = [
        f"/// @file {name}",
        "/// @author Schuldakt (https://github.com/Schuldakt)",
        f"/// @brief {brief}",
        "///",
        "/// Generated from the upstream sources by tools/port/d3d9/gen_d3d9_tables.py. Do not edit.",
        "/// @version 0.1",
        "/// @date 2026-12-25",
        "",
        f"#ifndef {guard}",
        f"#define {guard}",
        "",
        "#include <core/config>",
        "",
        *includes,
        "",
        "DAKTLIB_BEGIN_NAMESPACE_SWVK",
        "",
        "namespace test {",
        "",
    ]
    return "\n".join(lines) + "\n"


def footer(guard):
    return f"\n}} // namespace test\n\nDAKTLIB_END_NAMESPACE_SWVK\n\n#endif // {guard}\n"


def write_format_table(formats, mappings):
    guard = "SWVK_TESTS_D3D9_FORMAT_TABLE_HXX"
    out = header(
        "format_table.hxx",
        "Every Direct3D 9 format, its value and its upstream Vulkan mapping",
        guard,
        ["#include <array>", "", "#include <d3d9/format.hxx>", "#include <vulkan/loader.hxx>"],
    )
    out += """/// @brief One format and what upstream maps it to
struct FormatRow {
    D3D9Format           format           = D3D9Format::kUnknown;
    /// Value of the enumerator
    uint32t              value            = 0U;
    VkFormat             linear           = VK_FORMAT_UNDEFINED;
    VkFormat             srgb             = VK_FORMAT_UNDEFINED;
    VkImageAspectFlags   aspect           = 0U;
    VkComponentMapping   swizzle          = {};
    D3D9ConversionFormat conversion       = D3D9ConversionFormat::kNone;
    VkFormat             conversionTarget = VK_FORMAT_UNDEFINED;
};

// clang-format off
inline constexpr auto kFormatRows = dakt::to_array<FormatRow>({
"""
    for name, value in formats:
        m = parse_mapping(mappings.get(name, ""))
        aspect = m["aspect"].replace("|", " | ")
        aspect = "0U" if aspect == "0" else aspect
        out += (
            f"  {{\n    .format = D3D9Format::{port_name(name)},\n    .value = {value}U,\n"
            f"    .linear = {m['format']},\n    .srgb = {m['srgb']},\n    .aspect = {aspect},\n"
            f"    .swizzle = {{\n      .r = {m['swizzle'][0]},\n      .g = {m['swizzle'][1]},\n"
            f"      .b = {m['swizzle'][2]},\n      .a = {m['swizzle'][3]},\n    }},\n"
            f"    .conversion = D3D9ConversionFormat::k{CONVERSIONS[m['conversion']]},\n"
            f"    .conversionTarget = {m['target']},\n  }},\n"
        )
    out += "});\n// clang-format on\n" + footer(guard)
    (ROOT / "tests/d3d9/format_table.hxx").write_text(out, newline="\n")


def write_names_table(formats):
    text = strip_comments((D3D9 / "d3d9_names.cpp").read_text())
    names = re.findall(r"ENUM_NAME\(([\w:]+)\)", text)
    format_names = [n.removeprefix("D3D9Format::") for n in names if n.startswith("D3D9Format::")]
    states = [n for n in names if n.startswith("D3DRS_")]
    assert sorted(format_names) == sorted(n for n, _ in formats)
    assert len(format_names) + len(states) == len(names)

    guard = "SWVK_TESTS_D3D9_NAMES_TABLE_HXX"
    out = header(
        "names_table.hxx",
        "Every name upstream prints for Direct3D 9 enumerations",
        guard,
        [
            "#include <array>",
            "#include <string_view>",
            "",
            "#include <d3d9/format.hxx>",
            "#include <d3d9/include.hxx>",
        ],
    )
    out += """/// @brief An enumerator and the text it is written as
template <typename Enum> struct NameRow {
    Enum              value = {};
    dakt::string_view name;
};

// clang-format off
inline constexpr auto kFormatNames = dakt::to_array<NameRow<D3D9Format>>({
"""
    for name in format_names:
        out += f'  {{.value = D3D9Format::{port_name(name)}, .name = "D3D9Format::{name}"}},\n'
    out += "});\n\ninline constexpr auto kRenderStateNames = dakt::to_array<NameRow<D3DRENDERSTATETYPE>>({\n"
    for name in states:
        out += f'  {{.value = {name}, .name = "{name}"}},\n'
    out += "});\n// clang-format on\n" + footer(guard)
    (ROOT / "tests/d3d9/names_table.hxx").write_text(out, newline="\n")
    return len(format_names), len(states)


def main():
    formats = read_formats()
    mappings = read_mappings()
    unknown = set(mappings) - {n for n, _ in formats}
    assert not unknown, unknown
    write_format_table(formats, mappings)
    counts = write_names_table(formats)
    print(f"{len(formats)} formats, {len(mappings)} mapped or known, names: {counts}")


if __name__ == "__main__":
    main()
