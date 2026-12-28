/// @file driver_sm3.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares the port of the Direct3D 9 front end with upstream. Built by run_sm3.sh only,
///        and not linted.
/// @version 0.1
/// @date 2026-12-25

#include <core/config>
#include <windows.h>
//
#include <algorithm>
#include <crtdbg.h>
#include <d3dcompiler.h>
#include <cstdlib>
#include <cstring>
#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/disasm.hxx>
#include <dxbc-spirv/ir/ir_builder.h>
#include <dxbc-spirv/ir/ir_disasm.h>
#include <dxbc-spirv/ir/ir_serialize.h>
#include <dxbc-spirv/ir/serialize.hxx>
#include <dxbc-spirv/sm3/converter.hxx>
#include <dxbc-spirv/sm3/disasm.hxx>
#include <dxbc-spirv/sm3/io_map.hxx>
#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/sm3_converter.h>
#include <dxbc-spirv/sm3/sm3_disasm.h>
#include <dxbc-spirv/sm3/sm3_parser.h>
#include <dxbc-spirv/sm3/sm3_types.h>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/util_log.h>
#include <filesystem>
#include <fstream>
#include <initializer_list>
#include <iostream>
#include <log/log.hxx>
#include <map>
#include <random>
#include <regex>
#include <set>
#include <sstream>
#include <string>
#include <vector>

namespace u  = ::dxbc_spv;
namespace us = ::dxbc_spv::sm3;
namespace p  = dakt::swvk::dxbc_spv;
namespace ps = dakt::swvk::dxbc_spv::sm3;

namespace dakt::swvk {
Logger Logger::instance(std::string_view{});
}

/// Upstream logs to stderr without a logger
struct NullLogger : u::util::Logger {
    static inline int         errors = 0;
    static inline std::string last;
    void                      message(u::util::LogLevel level, const char* text) override {
      errors += level == u::util::LogLevel::eError;
      last = text;
    }
    u::util::LogLevel getMinimumSeverity() override { return u::util::LogLevel::eWarn; }
};

/// Sends failed assertions to stderr. Without this they open a dialog, and the program hangs.
/// Has to be the first call of main.
static void disableDialogs() {
  for (const int type : {_CRT_WARN, _CRT_ERROR, _CRT_ASSERT}) {
    _CrtSetReportMode(type, _CRTDBG_MODE_FILE);
    _CrtSetReportFile(type, _CRTDBG_FILE_STDERR);
  }
  _set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
}

static std::map<std::string, std::pair<uint64_t, uint64_t>> R;
static bool chk(bool c, const char* w, const std::string& ctx = "") {
  auto& r = R[w];
  r.first++;
  if (!c && r.second++ < 3) {
    std::cerr << "MISMATCH " << w << " " << ctx.substr(0, 3000) << "\n";
  }
  return c;
}
static std::mt19937_64 G;
static uint32_t        rnd(uint32_t n) { return uint32_t(G() % n); }
static bool            chance(uint32_t percent) { return rnd(100) < percent; }

template <class T> std::string str(const T& v) {
  std::ostringstream s;
  s << v;
  return s.str();
}

template <class UE, class PE> void enums(const char* n, uint32_t max) {
  for (uint32_t i = 0; i <= max; i++) {
    chk(str(UE(i)) == str(PE(i)), n, str(UE(i)) + " vs " + str(PE(i)));
  }
}

static void types() {
  enums<us::OpCode, ps::OpCode>("OpCode text", 0xffff);
  enums<us::SemanticUsage, ps::SemanticUsage>("SemanticUsage text", 255);
  enums<us::TextureType, ps::TextureType>("TextureType text", 255);
  enums<us::RasterizerOutIndex, ps::RasterizerOutIndex>("RasterizerOutIndex text", 255);
  enums<us::MiscTypeIndex, ps::MiscTypeIndex>("MiscTypeIndex text", 255);
  enums<us::ShaderType, ps::ShaderType>("ShaderType text", 255);
  for (uint32_t t = 0; t < 2; t++) {
    for (uint32_t v = 0; v < 5; v++) {
      for (uint32_t i = 0; i < 256; i++) {
        chk(str(us::UnambiguousRegisterType{us::RegisterType(i), us::ShaderType(t), v})
              == str(ps::UnambiguousRegisterType{ps::RegisterType(i), ps::ShaderType(t), v}),
            "register text");
      }
    }
  }
  for (uint32_t i = 0; i < 65536; i++) {
    auto a = us::getMatrixSize(us::OpCode(i));
    auto b = ps::getMatrixSize(ps::OpCode(i));
    chk(a.has_value() == b.has_value()
          && (!a || (a->first == b->columns && a->second == b->rows)),
        "getMatrixSize");
  }
}

using Words = std::vector<uint32_t>;

static std::string hex(const Words& w) {
  std::ostringstream s;
  s << std::hex;
  for (auto v : w) {
    s << v << " ";
  }
  return s.str();
}

static p::util::ByteReader preader(const Words& w) {
  return p::util::ByteReader(std::span(reinterpret_cast<const uint8_t*>(w.data()), w.size() * 4));
}
static u::util::ByteReader ureader(const Words& w) {
  return u::util::ByteReader(w.data(), w.size() * 4);
}

static void operand(const us::Operand&    a,
                    const ps::Operand&    b,
                    const us::ShaderInfo& ai,
                    const ps::ShaderInfo& bi,
                    const std::string&    ctx) {
  using UK = us::OperandKind;
  chk(bool(a) == bool(b), "operand valid", ctx);
  chk(uint32_t(a.getInfo().kind) == uint32_t(b.getInfo().kind)
        && uint32_t(a.getInfo().type) == uint32_t(b.getInfo().type),
      "operand info",
      ctx);
  auto kind = a.getInfo().kind;
  if (kind == UK::eImm32) {
    for (uint32_t i = 0; i < 4; i++) {
      chk(a.getImmediate<uint32_t>(i) == b.getImmediate<uint32_t>(i), "immediate", ctx);
      auto x = a.getImmediate<float>(i), y = b.getImmediate<float>(i);
      chk(!std::memcmp(&x, &y, 4), "immediate float", ctx);
    }
    return;
  }
  if (kind == UK::eDcl) {
    chk(uint32_t(a.getSemanticUsage()) == uint32_t(b.getSemantic().usage)
          && a.getSemanticIndex() == b.getSemantic().index,
        "semantic",
        ctx);
    chk(uint32_t(a.getTextureType()) == uint32_t(b.getTextureType()), "texture type", ctx);
    return;
  }
  chk(uint32_t(a.getRegisterType()) == uint32_t(b.getRegisterType()), "register type", ctx);
  chk(a.getIndex() == b.getIndex(), "register index", ctx);
  chk(a.isScalar(ai) == b.isScalar(bi), "isScalar", ctx);
  chk(uint32_t(a.getSelectionMode(ai)) == uint32_t(b.getSelectionMode(bi)), "selection", ctx);
  chk(a.isPredicated() == b.isPredicated(), "operand predicated", ctx);
  chk(a.hasRelativeAddressing() == b.hasRelativeAddressing(), "relative", ctx);
  if (a.hasRelativeAddressing()) {
    chk(uint32_t(a.getRelativeAddressingRegisterType())
          == uint32_t(b.getRelativeAddressingRegisterType()),
        "relative type",
        ctx);
    chk(uint8_t(a.getRelativeAddressingSwizzle()) == b.getRelativeAddressingSwizzle().raw(),
        "relative swizzle",
        ctx);
  }
  uint32_t n = rnd(3000), m = rnd(16);
  chk(us::Operand(a).withIndex(n).getIndex() == b.withIndex(n).getIndex(), "withIndex", ctx);
  if (kind == UK::eDstReg) {
    chk(uint8_t(a.getWriteMask(ai)) == b.getWriteMask(bi).raw(), "write mask", ctx);
    chk(uint8_t(a.setWriteMask(u::util::WriteMask(m)).getWriteMask(ai))
          == b.withWriteMask(p::util::WriteMask(uint8_t(m))).getWriteMask(bi).raw(),
        "withWriteMask",
        ctx);
    chk(a.isSaturated() == b.isSaturated(), "saturate", ctx);
    chk(a.isCentroid() == b.isCentroid(), "centroid", ctx);
    chk(a.isPartialPrecision() == b.isPartialPrecision(), "partial precision", ctx);
    chk(a.getShift() == b.getShift(), "shift", ctx);
    if (a.isPredicated()) {
      chk(uint8_t(a.getPredicateSwizzle()) == b.getPredicateSwizzle().raw(), "pred swizzle", ctx);
      chk(uint32_t(a.getPredicateModifier()) == uint32_t(b.getPredicateModifier()),
          "pred modifier",
          ctx);
    }
  } else {
    chk(uint8_t(a.getSwizzle(ai)) == b.getSwizzle(bi).raw(), "swizzle", ctx);
    chk(uint32_t(a.getModifier()) == uint32_t(b.getModifier()), "modifier", ctx);
  }
}

/// Opcodes that upstream gives the layout of another one, see the handoff
static bool isUnknownOpCode(uint32_t op) { return op > 48 && op < 64; }

/// Parses a shader on both sides. Stops at the first instruction that is not valid.
static void parse(const Words& w) {
  const std::string ctx = hex(w);
  us::Parser        a(ureader(w));
  ps::Parser        b(preader(w));
  const auto        ai = a.getShaderInfo();
  const auto        bi = b.getShaderInfo();
  chk(bool(ai) == bool(bi), "ShaderInfo valid", ctx);
  chk(uint32_t(ai.getType()) == uint32_t(bi.getType()), "ShaderInfo type", ctx);
  chk(ai.getVersion().first == bi.getVersion().major
        && ai.getVersion().second == bi.getVersion().minor,
      "ShaderInfo version",
      ctx);
  chk(str(ai) == str(bi), "ShaderInfo text", ctx);
  chk(uint32_t(us::resolveShaderStage(ai.getType()))
        == uint32_t(ps::resolveShaderStage(bi.getType())),
      "stage");

  while (a) {
    auto x = a.parseInstruction();
    auto y = b.parseInstruction();
    chk(uint32_t(x.getOpCode()) == uint32_t(y.getOpCode()), "opcode", ctx);
    if (isUnknownOpCode(uint32_t(x.getOpCode()))) {
      return;
    }
    chk(bool(a) == bool(b), "parser state", ctx);
    chk(a.getByteOffset() == b.getByteOffset(), "byte offset", ctx);
    if (!chk(bool(x) == bool(y), "instruction valid", ctx) || !x) {
      return;
    }
    chk(x.isPredicated() == y.isPredicated(), "predicated", ctx);
    chk(x.isCoissued() == y.isCoissued(), "coissued", ctx);
    chk(x.hasDst() == y.hasDst() && x.hasDcl() == y.hasDcl() && x.hasImm() == y.hasImm(),
        "operand kinds",
        ctx);
    chk(x.getSrcCount() == y.getSrcCount(), "source count", ctx);
    auto lx = x.getLayout(ai);
    auto ly = y.getLayout(bi);
    if (chk(lx.operands.size() == ly.operands().size(), "layout size", ctx)) {
      for (size_t i = 0; i < lx.operands.size(); i++) {
        chk(uint32_t(lx.operands[i].kind) == uint32_t(ly.operands()[i].kind)
              && uint32_t(lx.operands[i].type) == uint32_t(ly.operands()[i].type),
            "layout",
            ctx);
      }
    }
    if (x.hasDst()) {
      operand(x.getDst(), y.getDst(), ai, bi, ctx);
    }
    if (x.hasDcl()) {
      operand(x.getDcl(), y.getDcl(), ai, bi, ctx);
    }
    if (x.hasImm()) {
      operand(x.getImm(), y.getImm(), ai, bi, ctx);
    }
    for (uint32_t i = 0; i < x.getSrcCount(); i++) {
      operand(x.getSrc(i), y.getSrc(i), ai, bi, ctx);
    }
    auto op = x.getOpCode();
    if (op == us::OpCode::eIfC || op == us::OpCode::eBreakC || op == us::OpCode::eSetP) {
      chk(uint32_t(x.getComparisonMode()) == uint32_t(y.getComparisonMode()), "comparison", ctx);
    }
    if (op == us::OpCode::eTexLd) {
      chk(uint32_t(x.getTexLdMode()) == uint32_t(y.getTexLdMode()), "texld mode", ctx);
    }
    if (op == us::OpCode::eComment) {
      auto d = y.getCommentData();
      chk(x.getCommentDataSize() == d.size()
            && (d.empty() || !std::memcmp(x.getCommentData(), d.data(), d.size())),
          "comment",
          ctx);
    }
  }
}

static uint32_t versionToken(bool ps, uint32_t major, uint32_t minor) {
  return (ps ? 0xffff0000u : 0xfffe0000u) | major << 8 | minor;
}

/// Tokens that look like instructions but have random fields
static Words randomTokens() {
  static const uint32_t types[] = {0, 1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 17, 18, 19};
  Words    w{chance(95) ? versionToken(chance(50), 1 + rnd(3), rnd(5)) : uint32_t(G())};
  uint32_t major = w[0] >> 8 & 0xff;
  auto     reg   = [&](uint32_t t) {
    uint32_t r = 0x80000000u | (t & 7) << 28 | (t >> 3) << 11 | uint32_t(G()) & 0x0fff0000u;
    return r | (chance(97) ? rnd(20) : rnd(2048)) | (chance(10) ? 1u << 13 : 0);
  };
  for (uint32_t n = 1 + rnd(12); n; n--) {
    uint32_t op = chance(98) ? (chance(50) ? rnd(49) : 64 + rnd(33)) : rnd(300);
    if (chance(5)) {
      uint32_t len = rnd(6);
      w.push_back(0xfffeu | len << 16);
      for (uint32_t i = 0; i < len; i++) {
        w.push_back(uint32_t(G()));
      }
      continue;
    }
    if (chance(2)) {
      w.push_back(0xfffd);
      continue;
    }
    uint32_t version[1] = {w[0]};
    auto     info       = [&] {
      u::util::ByteReader r(version, 4);
      return us::ShaderInfo(r);
    }();
    bool     pred = major >= 2 && chance(15);
    uint32_t t    = op | rnd(9) << 16 | (pred ? 1u << 28 : 0) | (chance(10) ? 1u << 30 : 0);
    Words    args;
    for (auto& o : us::Instruction(us::OpCode(op)).getLayout(info).operands) {
      if (o.kind == us::OperandKind::eImm32) {
        for (uint32_t i = o.type == u::ir::ScalarType::eBool ? 1 : 4; i; i--) {
          args.push_back(uint32_t(G()));
        }
      } else if (o.kind == us::OperandKind::eDcl) {
        args.push_back(uint32_t(G()));
      } else {
        bool     dst = o.kind == us::OperandKind::eDstReg;
        uint32_t r   = reg(op == 81 ? 2 : op == 48 ? 7 : op == 47 ? 14 : types[rnd(19)]);
        args.push_back(r);
        if ((r >> 13 & 1) && major >= (dst ? 3u : 2u)) {
          args.push_back(chance(95) ? 0x80000000u | (chance(50) ? 3u << 28 : 7u << 28 | 1u << 11)
                                        | rnd(256) << 16
                                    : uint32_t(G()));
        }
        if (dst && pred) {
          args.push_back(chance(95) ? 0x80000000u | 3u << 28 | 2u << 11 | rnd(256) << 16
                                        | (chance(50) ? 13u << 24 : 0)
                                    : uint32_t(G()));
        }
      }
    }
    if (major >= 2) {
      t |= (chance(97) ? uint32_t(args.size()) & 15 : rnd(16)) << 24;
    }
    w.push_back(t);
    w.insert(w.end(), args.begin(), args.end());
  }
  if (chance(90)) {
    w.push_back(0xffff);
  }
  if (chance(5) && w.size() > 1) {
    w.resize(1 + rnd(uint32_t(w.size())));
  }
  return w;
}

struct Entry {
    std::string name;
    uint32_t    set, index, count;
};

static std::string ctab(const std::vector<Entry>& entries, bool microsoft = true) {
  std::string h, names;
  auto        put = [&](auto v) { h.append(reinterpret_cast<const char*>(&v), sizeof(v)); };
  uint32_t    s   = 28 + 20 * uint32_t(entries.size());
  names           = microsoft ? "Microsoft (R) HLSL" : "Other";
  names.push_back(0);
  h = "CTAB";
  for (uint32_t v : {28u, s, 0u, uint32_t(entries.size()), 28u, 0u, s}) {
    put(v);
  }
  for (auto& e : entries) {
    put(uint32_t(s + names.size()));
    put(uint16_t(e.set));
    put(uint16_t(e.index));
    put(uint16_t(e.count));
    put(uint16_t(0));
    put(uint32_t(0));
    put(uint32_t(0));
    names += e.name;
    names.push_back(0);
  }
  h += names;
  h.resize((h.size() + 3) & ~size_t(3));
  return h;
}

/// Entries that do not overlap within their register set
static std::vector<Entry> randomEntries(bool oneSet, bool samplers = false) {
  std::vector<Entry> r;
  uint32_t           next[4] = {}, set = rnd(4);
  for (uint32_t i = rnd(28); i; i--) {
    uint32_t s = samplers ? 3 : oneSet ? set : rnd(4), c = 1 + (chance(50) ? rnd(5) : 0);
    next[s] += chance(50) ? rnd(4) : 0;
    r.push_back({"n" + std::to_string(G() % 100000), s, next[s], c});
    next[s] += c;
  }
  std::shuffle(r.begin(), r.end(), G);
  return r;
}

static void constantTables(int n) {
  for (int k = 0; k < n; k++) {
    bool        one     = chance(50);
    auto        entries = randomEntries(one);
    std::string d       = ctab(entries, chance(95));
    if (chance(20)) {
      // Damage it
      if (chance(50)) {
        d.resize(rnd(uint32_t(d.size() + 1)));
      } else {
        d[4 + rnd(uint32_t(d.size() - 4))] = char(G());
      }
      one = false;
    }
    us::ConstantTable a(u::util::ByteReader(d.data(), d.size()));
    ps::ConstantTable b(
      p::util::ByteReader(std::span(reinterpret_cast<const uint8_t*>(d.data()), d.size())));
    chk(bool(a) == bool(b), "ctab valid");
    bool same = a.entries().size() == b.entries().size();
    for (size_t i = 0; same && i < a.entries().size(); i++) {
      auto& x = a.entries()[i];
      auto& y = b.entries()[i];
      same    = x.name == y.name && x.index == y.index && x.count == y.count
             && std::min<uint32_t>(uint32_t(x.registerSet), 4) == uint32_t(y.registerSet);
    }
    chk(same, "ctab entries");
    for (uint32_t t : {2u, 7u, 14u, 10u}) {
      for (uint32_t i = 0; i < 100; i++) {
        auto* y    = b.findConstantInfo(ps::RegisterType(t), i);
        auto  type = us::constantTypeFromRegisterType(us::RegisterType(t));
        const us::ConstantInfo* x = nullptr;
        for (auto& e : a.entries()) {
          if (!x && e.registerSet == type && i >= e.index && i < e.index + e.count) {
            x = &e;
          }
        }
        chk(!x == !y && (!x || x->name == y->name), "ctab lookup against a plain search");
        // Upstream can return an entry of another register set, see the handoff
        if (one) {
          auto* z = a.findConstantInfo(us::RegisterType(t), i);
          if (z && z->registerSet == type || !z) {
            chk(!z == !y && (!z || z->name == y->name), "ctab lookup against upstream");
          }
        }
      }
    }
  }
}


// ---- Conversion of whole shaders ----

static std::vector<uint8_t> ser(const u::ir::Builder& b) {
  u::ir::Serializer    s(b);
  std::vector<uint8_t> d(s.computeSerializedSize());
  if (!s.serialize(d.data(), d.size())) {
    abort();
  }
  return d;
}
static std::vector<uint8_t> ser(const p::ir::Builder& b) {
  p::ir::Serializer    s(b);
  std::vector<uint8_t> d(s.computeSerializedSize());
  if (!s.serialize(d)) {
    abort();
  }
  return d;
}

/// First line that differs
static std::string firstDifference(const std::string& a, const std::string& b) {
  std::istringstream x(a), y(b);
  std::string        l, m, last;
  while (true) {
    bool c = bool(std::getline(x, l)), d = bool(std::getline(y, m));
    if (!c && !d) {
      return "same text";
    }
    if (l != m || c != d) {
      return "after: " + last + "\n  upstream: " + l + "\n  port:     " + m;
    }
    last = l;
  }
}

static bool argc_verbose = false; // Whether to print the shaders, to find the one that fails an assertion
static std::map<uint32_t, uint64_t> covered; // By opcode, of shaders that were converted

/// Conditions that the port converts differently on purpose, see docs/DXBC_SPIRV_HANDOFF.md:
///   - upstream ignores the "!" of "if !b0" and "if !p0.x";
///   - upstream turns the predicate of "breakp p0.x" into a float, which is not a valid condition;
///   - upstream accepts other modifiers of these operands, which Direct3D does not.
/// Both sides have to agree if upstream gets "if p0.x, break, endif" for "breakp p0.x", and the port
/// gets no "!".
struct Conditions {
    uint32_t negatedIfs = 0, plainBreaks = 0;
    bool     invalid = false;
    Words    port, upstream;
};
static Conditions conditions(const Words& w) {
  Conditions r;
  ps::Parser parser(preader(w));
  size_t     start = std::min<size_t>(1, w.size());
  r.port = r.upstream = Words(w.begin(), w.begin() + start);
  while (parser) {
    const auto op = parser.parseInstruction();
    if (!op) {
      break;
    }
    const size_t end = std::min<size_t>(parser.getByteOffset() / 4, w.size());
    Words        a(w.begin() + start, w.begin() + end), b = a;
    start            = end;
    const bool isIf = op.getOpCode() == ps::OpCode::kIf, isBreak = op.getOpCode() == ps::OpCode::kBreakP;
    if (isIf || isBreak) {
      const auto modifier = op.getSrc(0).getModifier();
      const bool negated  = modifier == ps::OperandModifier::kNot;
      r.invalid |= !negated && modifier != ps::OperandModifier::kNone;
      if (isIf && negated) {
        r.negatedIfs++;
        a[1] &= ~(15u << 24);
      } else if (isBreak && !negated) {
        r.plainBreaks++;
        b[0] = (b[0] & ~0xffffu) | 40;
        b.insert(b.end(), {44u, 43u});
      }
    }
    r.port.insert(r.port.end(), a.begin(), a.end());
    r.upstream.insert(r.upstream.end(), b.begin(), b.end());
  }
  r.port.insert(r.port.end(), w.begin() + start, w.end());
  r.upstream.insert(r.upstream.end(), w.begin() + start, w.end());
  return r;
}

static uint32_t countNegations(const p::ir::Builder& b) {
  uint32_t n = 0;
  for (auto& op : b) {
    n += op.getOpCode() == p::ir::OpCode::kBNot;
  }
  return n;
}

struct Options {
    bool name = true, debug = true, swvp = false, fast = false, dynamic = false;
};

/// Converts a shader on both sides
static bool convert(const Words& w, const Options& o, const std::string& what) {
  us::Converter::Options uo;
  uo.name                    = o.name ? "shader" : nullptr;
  uo.includeDebugNames       = o.debug;
  uo.isSWVP                  = o.swvp;
  uo.fastFloatEmulation      = o.fast;
  uo.forceDynamicTextureType = o.dynamic;
  ps::Converter::Options po;
  po.name                    = o.name ? "shader" : "";
  po.includeDebugNames       = o.debug;
  po.isSwvp                  = o.swvp;
  po.fastFloatEmulation      = o.fast;
  po.forceDynamicTextureType = o.dynamic;

  if (argc_verbose) {
    std::cout << what << " " << hex(w) << std::endl;
  }
  u::ir::Builder ub;
  p::ir::Builder pb;
  const auto     known = conditions(w);
  const bool     a = us::Converter(ureader(known.upstream), uo).convertShader(ub);
  const bool     b = ps::Converter(preader(known.port), po).convertShader(pb);
  const auto     ctx = [&] {
    std::ostringstream s;
    u::ir::Disassembler::Options d1;
    p::ir::Disassembler::Options d2;
    s << what << " " << hex(w) << "\n";
    s << firstDifference(u::ir::Disassembler(ub, d1).disassemble(),
                         p::ir::Disassembler(pb, d2).disassemble());
    return s.str();
  };
  chk(a == b, "convert result", a == b ? "" : ctx());
  if (!a || !b) {
    return a;
  }
  const bool same = ser(ub) == ser(pb);
  chk(same, ("IR bytes " + what).c_str(), same ? "" : ctx());
  // What the sides make of the shader as it is
  if (known.negatedIfs) {
    p::ir::Builder c;
    chk(ps::Converter(preader(w), po).convertShader(c) && countNegations(c) == countNegations(pb) + known.negatedIfs,
        "expected difference: one negation for each \"if\" with a \"!\"",
        hex(w));
  }
  if (known.negatedIfs || known.plainBreaks) {
    p::ir::Builder c;
    u::ir::Builder d;
    chk(ps::Converter(preader(w), po).convertShader(c) && us::Converter(ureader(w), uo).convertShader(d)
          && ser(c) != ser(d),
        "expected difference: conditions of upstream",
        hex(w));
  }
  chk(ub.getMaxValidDef().getId() == pb.getMaxValidDef().getId(), "IR ID count");
  auto x = ub.begin();
  auto y = pb.begin();
  bool ids = true;
  for (; x != ub.end() && y != pb.end(); ++x, ++y) {
    ids &= x->getDef().getId() == y->getDef().getId();
  }
  chk(ids && x == ub.end() && y == pb.end(), "IR IDs in order");
  for (us::Parser parser(ureader(w)); parser;) {
    covered[uint32_t(parser.parseInstruction().getOpCode())]++;
  }
  return true;
}

static std::string withoutNames(const std::string& text) {
  static const std::regex name(R"(\b([cbis]\d+)_\w+(\[\d+\])?)");
  static const std::regex index(R"(\[(\d+ \+ )?(a0|aL))");
  return std::regex_replace(std::regex_replace(text, name, "$1"), index, "[$2");
}

/// Text of every instruction. Only for valid shaders.
static void disassemble(const Words& w, bool withTable) {
  us::Parser        a(ureader(w));
  ps::Parser        b(preader(w));
  us::ConstantTable ta;
  ps::ConstantTable tb;
  us::Disassembler  d({}, a.getShaderInfo());
  while (a) {
    auto x = a.parseInstruction();
    auto y = b.parseInstruction();
    if (withTable && x.getOpCode() == us::OpCode::eComment) {
      ta = us::ConstantTable(u::util::ByteReader(x.getCommentData(), x.getCommentDataSize()));
      tb = ps::ConstantTable(p::util::ByteReader(y.getCommentData()));
    }
    auto t = d.disassembleOp(x, ta);
    auto v = ps::disassembleOp(y, b.getShaderInfo(), tb);
    if (withTable && t != v) {
      // Upstream confuses the constants of different register sets, see the handoff
      chk(withoutNames(t) == withoutNames(v), "disassembly, not counting names", t + " vs " + v);
      continue;
    }
    chk(t == v, withTable ? "disassembly with names" : "disassembly", t + " vs " + v);
  }
}

/// Generates shaders that follow the rules of Direct3D closely enough for upstream's assertions
class Generator {
  public:
    explicit Generator(bool namesOfOneSet)
        : m_one_set(namesOfOneSet) {}

    bool  isPs = false;
    uint32_t major = 0, minor = 0;
    Words w;

    void run() {
      static const uint32_t versions[][3] = {{0, 1, 1}, {0, 2, 0}, {0, 2, 1}, {0, 3, 0},
                                             {1, 1, 1}, {1, 1, 2}, {1, 1, 3}, {1, 1, 4},
                                             {1, 2, 0}, {1, 2, 1}, {1, 3, 0}, {1, 3, 0}, {0, 3, 0}};
      auto& v = versions[rnd(13)];
      isPs    = v[0];
      major   = v[1];
      minor   = v[2];
      w       = {versionToken(isPs, major, minor)};
      oldPs   = isPs && major == 1;
      textureRegs = oldPs && minor < 4;
      if (chance(60)) {
        // Upstream can name a texture register after a constant, see the handoff
        auto d = ctab(randomEntries(m_one_set, textureRegs), chance(97));
        w.push_back(0xfffe | uint32_t(d.size() / 4) << 16);
        for (size_t i = 0; i < d.size(); i += 4) {
          uint32_t t;
          std::memcpy(&t, d.data() + i, 4);
          w.push_back(t);
        }
      }
      defs();
      declarations();
      if (major >= 2 && chance(35)) {
        labels = 1 + rnd(3);
      }
      block(1 + rnd(14), 0);
      finish();
      if (labels) {
        op(28);
        for (uint32_t l = 0; l < labels; l++) {
          op(30, {reg(18, l) | 0xf0000});
          inSub = true;
          block(1 + rnd(5), 0);
          op(28);
        }
      } else if (major >= 2 && chance(10)) {
        op(28);
      }
      w.push_back(0xffff);
    }

  private:
    bool                  m_one_set, oldPs = false, textureRegs = false, inSub = false,
                          isMov = false;
    uint32_t              labels = 0;
    std::vector<uint32_t> inputs, samplers, texcoords, outputs;
    bool                  vPos = false, vFace = false;
    std::vector<bool>     loops; // Whether each one has a counter

    static uint32_t reg(uint32_t type, uint32_t index) {
      return 0x80000000u | (type & 7) << 28 | (type >> 3) << 11 | index;
    }
    static uint32_t swz() { return chance(40) ? 0xe4u << 16 : rnd(256) << 16; }
    static uint32_t rep(uint32_t c) { return c * 0x55u << 16; }

    void op(uint32_t code, Words args = {}, uint32_t control = 0) {
      w.push_back(code | control | (major >= 2 ? uint32_t(args.size()) << 24 : 0));
      w.insert(w.end(), args.begin(), args.end());
    }

    bool hasCounter() const { return std::find(loops.begin(), loops.end(), true) != loops.end(); }

    /// Appends the token of an address register if there is one
    void address(Words& a, bool dst) {
      if (major < 2 || (dst && major < 3)) {
        return;
      }
      if (isPs || (hasCounter() && chance(50))) {
        a.push_back(reg(15, 0) | 0xe4u << 16);
      } else {
        a.push_back(reg(3, 0) | rep(rnd(4)));
      }
    }

    void defs() {
      for (uint32_t i = rnd(4); i; i--) {
        static const float values[] = {0, -0.0f, 1, -1, 0.5f, 2, -3.25f, 1e30f, 0.1f};
        Words a{reg(2, rnd(8)) | 0xf0000};
        for (int k = 0; k < 4; k++) {
          float f = values[rnd(9)];
          a.push_back(chance(5) ? 0x7fc00000u : std::bit_cast<uint32_t>(f));
        }
        op(81, a);
      }
      if (major >= 2) {
        for (uint32_t i = rnd(3); i; i--) {
          op(48, {reg(7, rnd(16)) | 0xf0000, rnd(20), rnd(9) - 4, rnd(5) - 2, 0});
        }
        for (uint32_t i = rnd(3); i; i--) {
          op(47, {reg(14, rnd(16)) | 0xf0000, rnd(3)});
        }
      }
    }

    void dcl(uint32_t usage, uint32_t index, uint32_t dst) {
      op(31, {0x80000000u | usage | index << 16, dst});
    }

    void declarations() {
      std::set<std::pair<uint32_t, uint32_t>> used;
      auto semantic = [&](uint32_t max, bool position) {
        while (true) {
          std::pair<uint32_t, uint32_t> v{rnd(max), chance(60) ? rnd(3) : rnd(16)};
          if ((v.first || position) && used.insert(v).second) {
            return v;
          }
        }
      };
      if (!isPs || major == 3) {
        std::set<uint32_t> regs;
        for (uint32_t i = 1 + rnd(8); i; i--) {
          regs.insert(rnd(isPs ? 10 : 16));
        }
        for (uint32_t r : regs) {
          auto [u, i] = semantic(14, !isPs);
          uint32_t extra = isPs && chance(20) ? 1u << 22 : 0;
          dcl(u, i, reg(1, r) | (chance(80) ? 0xf0000 : (1 + rnd(15)) << 16) | extra);
          inputs.push_back(r);
        }
      }
      if (!isPs && major == 3) {
        used = {{0, 0}};
        std::vector<uint32_t> regs(12);
        for (uint32_t i = 0; i < 12; i++) {
          regs[i] = i;
        }
        std::shuffle(regs.begin(), regs.end(), G);
        regs.resize(1 + rnd(8));
        for (uint32_t r : regs) {
          auto [u, i] = outputs.empty() ? std::pair<uint32_t, uint32_t>{0, 0} : semantic(14, true);
          dcl(u, i, reg(6, r) | 0xf0000);
          outputs.push_back(r);
        }
      }
      if (isPs && major == 3) {
        if ((vPos = chance(30))) {
          dcl(0, 0, reg(17, 0) | 0x30000);
        }
        if ((vFace = chance(30))) {
          dcl(0, 0, reg(17, 1) | 0xf0000);
        }
      }
      if (isPs && major == 2) {
        for (uint32_t i = 0; i < 8; i++) {
          if (chance(50)) {
            dcl(rnd(2) * 5, 0, reg(3, i) | 0xf0000 | (chance(15) ? 1u << 22 : 0));
            texcoords.push_back(i);
          }
        }
        for (uint32_t i = 0; i < 2; i++) {
          if (chance(50)) {
            dcl(0, 0, reg(1, i) | 0xf0000);
          }
        }
        inputs = {0, 1}; // The other ones are declared when they are used
      }
      if (oldPs) {
        inputs = {0, 1};
      }
      if ((isPs && major >= 2) || major == 3) {
        for (uint32_t i = 0; i < (isPs ? 16u : 4u); i++) {
          if (chance(25)) {
            op(31, {0x80000000u | (chance(97) ? 2 + rnd(3) : 0) << 27, reg(10, i) | 0xf0000});
            samplers.push_back(i);
          }
        }
      }
    }

    template <class T> static T pick(const std::vector<T>& v) { return v[rnd(uint32_t(v.size()))]; }

    uint32_t temp() const { return textureRegs ? rnd(2) : oldPs ? rnd(6) : chance(90) ? rnd(12) : rnd(32); }

    /// Appends a source operand
    void src(Words& a, int replicate = -1, bool modifiers = true) {
      uint32_t s = replicate >= 0 ? rep(rnd(4)) : swz();
      uint32_t m = modifiers && chance(35) ? rnd(13) << 24 : 0;
      uint32_t k = rnd(100);
      if (k < 45) {
        a.push_back(reg(0, temp()) | s | m);
      } else if (k < 70 || (!oldPs && inputs.empty())) {
        // Constants
        if (!oldPs && chance(15) && (!isPs || major == 3)) {
          a.push_back(reg(2, rnd(100)) | 1u << 13 | s | m);
          address(a, false);
        } else if (!oldPs && !isPs && major >= 2 && chance(5)) {
          a.push_back(reg(11 + rnd(3), rnd(2048)) | s | m);
        } else {
          a.push_back(reg(2, rnd(oldPs ? 8 : chance(70) ? 10 : 200)) | s | m);
        }
      } else if (textureRegs && chance(60)) {
        a.push_back(reg(3, rnd(4)) | s | m);
      } else if (!texcoords.empty() && chance(60)) {
        a.push_back(reg(3, pick(texcoords)) | s | m);
      } else if ((vPos || vFace) && chance(40)) {
        a.push_back(reg(17, vPos && (!vFace || chance(50)) ? 0 : 1) | s | m);
      } else if (major == 3 && chance(20)) {
        a.push_back(reg(1, rnd(8)) | 1u << 13 | s | m);
        address(a, false);
      } else {
        a.push_back(reg(1, pick(inputs)) | s | m);
      }
    }

    /// Appends a destination operand and maybe a predicate. Returns the bits for the instruction.
    uint32_t dst(Words& a, uint32_t mask, bool modifiers = true, bool tempOnly = false) {
      uint32_t t = 0, i = temp(), k = rnd(100);
      bool     relative = false;
      if (!tempOnly && !inSub && k < 30) {
        if (!isPs && major >= 2 && !isMov && chance(8)) {
          t = 3; // The address register, which other instructions than mova write as well
          i = 0;
        } else if (!isPs && major < 3) {
          uint32_t kind = rnd(4);
          t = kind == 0 ? 4 : kind == 1 ? 5 : kind == 2 ? 6 : 4;
          i = kind == 0 ? 0 : kind == 1 ? rnd(2) : kind == 2 ? rnd(8) : 1 + rnd(2);
        } else if (!isPs) {
          t        = 6;
          i        = pick(outputs);
          relative = chance(20);
        } else if (major >= 2) {
          t = chance(85) ? 8 : 9;
          i = t == 8 ? (chance(60) ? 0 : rnd(4)) : 0;
        } else if (textureRegs) {
          t = 3;
          i = rnd(4);
        }
      }
      uint32_t d = reg(t, i) | mask << 16 | (relative ? 1u << 13 : 0);
      if (modifiers) {
        d |= (chance(15) ? 1u << 20 : 0) | (chance(20) ? 1u << 21 : 0)
             | (chance(oldPs ? 25 : 3) ? rnd(16) << 24 : 0);
      }
      a.push_back(d);
      if (relative) {
        address(a, true);
      }
      return predicate(a);
    }

    uint32_t predicate(Words& a) {
      if ((major == 3 || (major == 2 && minor)) && chance(15)) {
        a.push_back(reg(19, 0) | (chance(50) ? 0xe4u << 16 : rep(rnd(4)))
                    | (chance(40) ? 13u << 24 : 0));
        return 1u << 28;
      }
      return 0;
    }

    static uint32_t mask(uint32_t allowed = 15) {
      while (true) {
        uint32_t m = (chance(40) ? 15 : rnd(16)) & allowed;
        if (m) {
          return m;
        }
      }
    }

    uint32_t coissue() const { return oldPs && chance(20) ? 1u << 30 : 0; }

    void plain(uint32_t code, uint32_t sources, uint32_t allowed = 15, int replicate = -1) {
      Words    a;
      isMov      = code == 1; // Has a path of its own for the address register, see address()
      uint32_t c = dst(a, mask(allowed)) | coissue();
      isMov      = false;
      for (uint32_t i = 0; i < sources; i++) {
        src(a, replicate);
      }
      op(code, a, c);
    }

    void arithmetic() {
      static const std::pair<uint32_t, uint32_t> ops[] = {
        {1, 1}, {1, 1}, {2, 2}, {3, 2}, {4, 3}, {4, 3}, {5, 2}, {5, 2}, {6, 1}, {7, 1}, {8, 2},
        {9, 2}, {10, 2}, {11, 2}, {12, 2}, {13, 2}, {14, 1}, {15, 1}, {16, 1}, {17, 2}, {18, 3},
        {19, 1}, {20, 2}, {21, 2}, {22, 2}, {23, 2}, {24, 2}, {32, 2}, {33, 2}, {34, 3}, {35, 1},
        {36, 1}, {37, 1}, {78, 1}, {79, 1}, {80, 3}, {88, 3}, {90, 3}, {91, 1}, {92, 1}};
      auto [code, n] = ops[rnd(std::size(ops))];
      if (code >= 20 && code <= 24) {
        // The matrix is in several registers, which all have to exist
        Words    a;
        uint32_t c = dst(a, mask(code == 24 ? 3 : code == 21 || code == 23 ? 7 : 15));
        src(a);
        if (chance(15)) {
          a.push_back(reg(0, 0) | swz() | rnd(13) << 24);
        } else {
          a.push_back(reg(2, rnd(90)) | (chance(10) && major >= 2 && !isPs ? 1u << 13 : 0) | swz());
          if (a.back() >> 13 & 1) {
            address(a, false);
          }
        }
        return op(code, a, c);
      }
      if (code == 80 && textureRegs) {
        static const uint32_t masks[] = {15, 7, 8};
        Words                 a;
        uint32_t              c = dst(a, masks[rnd(3)]);
        a.push_back(reg(0, 0) | rep(3) | (chance(20) ? 1u << 24 : 0));
        src(a);
        src(a);
        op(code, a, c);
      } else if (code == 33) {
        plain(code, n, 7);
      } else if (code == 32) {
        plain(code, n, 15, 0);
      } else if (code == 37) {
        Words    a;
        uint32_t c = dst(a, mask(3));
        src(a, 0);
        if (major < 3) {
          a.push_back(reg(2, 5) | 0xe4u << 16);
          a.push_back(reg(2, 6) | 0xe4u << 16);
        }
        op(code, a, c);
      } else {
        plain(code, n);
      }
    }

    void texture() {
      Words a;
      if (major >= 2) {
        if (samplers.empty()) {
          return arithmetic();
        }
        uint32_t s = pick(samplers);
        uint32_t c = dst(a, mask());
        src(a);
        a.push_back(reg(10, s) | (major == 3 ? swz() : 0xe4u << 16));
        uint32_t k = isPs ? rnd(4) : 3;
        if (k < 2) {
          op(66, a, c | rnd(3) << 16);
        } else if (k == 2) {
          src(a);
          src(a);
          op(93, a, c);
        } else {
          op(isPs || chance(70) ? 95 : 66, a, c);
        }
        return;
      }
      if (!oldPs) {
        return arithmetic();
      }
      if (minor == 4) {
        switch (rnd(5)) {
          case 0:
          case 1:
          case 2:
            // texld or texcrd
            a.push_back(reg(0, rnd(6)) | (chance(70) ? 15 : 7) << 16);
            a.push_back(reg(chance(60) ? 3 : 0, rnd(6)) | 0xe4u << 16
                        | (chance(40) ? 9 + rnd(2) : 0) << 24);
            op(chance(60) ? 66 : 64, a);
            break;
          case 3:
            a.push_back(reg(0, rnd(6)) | 3u << 16);
            src(a);
            src(a);
            op(89, a);
            break;
          default: op(87, {reg(0, 5) | 0xf0000}); break;
        }
        return;
      }
      static const uint32_t ops[] = {64, 66, 66, 67, 68, 69, 70, 72, 74, 76, 77, 82, 83, 84, 85, 86};
      uint32_t              code  = ops[rnd(16)];
      bool                  three = code == 74 || code == 76 || code == 77 || code == 86;
      bool                  two   = code == 72 || code == 84;
      uint32_t              d     = three ? 2 + rnd(2) : two ? 1 + rnd(3) : rnd(4);
      uint32_t              s     = reg(3, rnd(4)) | 0xe4u << 16;
      for (uint32_t i = three ? 2 : two ? 1 : 0; i; i--) {
        op(three ? 73 : 71, {reg(3, d - i) | 0xf0000, s});
      }
      a.push_back(reg(3, d) | 0xf0000 | (code != 84 && chance(15) ? 1u << 21 : 0));
      if (code != 64 && code != 66) {
        a.push_back(s | (chance(20) ? 4u << 24 : 0));
      }
      if (code == 76) {
        a.push_back(reg(2, rnd(8)) | 0xe4u << 16);
      }
      op(code, a);
    }

    void address() {
      // a0 has a single component and is written by mov in 1.1
      Words    a{reg(3, 0) | (major == 1 ? 1 : mask()) << 16 | (chance(20) ? 1u << 21 : 0)};
      uint32_t c = predicate(a);
      src(a);
      op(major == 1 || chance(10) && major == 2 ? 1 : 46, a, c);
    }

    void setPredicate() {
      Words    a{reg(19, 0) | mask() << 16 | (chance(20) ? 1u << 21 : 0)};
      uint32_t c = predicate(a);
      src(a);
      src(a);
      op(94, a, c | rnd(8) << 16);
    }

    uint32_t boolean(bool negated) {
      if (chance(60) || !(major == 3 || minor)) {
        return reg(14, rnd(16)) | 0xe4u << 16 | (negated && chance(30) ? 13u << 24 : 0);
      }
      return reg(19, 0) | rep(rnd(4)) | (negated && chance(40) ? 13u << 24 : 0);
    }

    void flow(uint32_t depth) {
      Words    a;
      uint32_t k = rnd(100);
      if (labels && !inSub && k < 25) {
        uint32_t l = reg(18, rnd(labels)) | 0xe4u << 16;
        if (chance(50)) {
          op(25, {l});
        } else {
          op(26, {l, boolean(true)});
        }
      } else if (k < 40) {
        if (chance(50)) {
          op(40, {boolean(true)});
        } else {
          src(a, 0);
          src(a, 0);
          op(41, a, rnd(8) << 16);
        }
        block(1 + rnd(4), depth + 1);
        if (chance(50)) {
          op(42);
          block(rnd(4), depth + 1);
        }
        op(43);
      } else if (k < 75) {
        bool counter = major == 3 || !isPs ? chance(60) : false;
        if (counter) {
          op(27, {reg(15, 0) | 0xf0000, reg(7, rnd(16)) | 0xe4u << 16});
        } else {
          op(38, {reg(7, rnd(16)) | 0xe4u << 16});
        }
        loops.push_back(counter);
        block(1 + rnd(5), depth + 1);
        loops.pop_back();
        op(counter ? 29 : 39);
      } else if (!loops.empty()) {
        switch (rnd(3)) {
          case 0:
            op(40, {boolean(false)});
            op(44);
            op(43);
            break;
          case 1:
            src(a, 0);
            src(a, 0);
            op(45, a, rnd(8) << 16);
            break;
          default:
            if (major == 3 || minor) {
              op(96, {reg(19, 0) | rep(rnd(4)) | (chance(40) ? 13u << 24 : 0)});
            }
            break;
        }
      } else if (chance(15)) {
        op(40, {boolean(false)});
        op(28);
        op(43);
      } else {
        arithmetic();
      }
    }

    void block(uint32_t count, uint32_t depth) {
      for (; count; count--) {
        uint32_t k = rnd(100);
        if (k < 55) {
          arithmetic();
        } else if (k < 75) {
          texture();
        } else if (k < 80 && !isPs) {
          address();
        } else if (k < 84 && (major == 3 || (major == 2 && minor))) {
          setPredicate();
        } else if (k < 93 && major >= 2 && depth < 4) {
          flow(depth);
        } else if (k < 95 && isPs) {
          kill();
        } else if (k < 96) {
          op(minor == 4 && oldPs ? 0xfffd : 0);
          if (minor == 4 && oldPs) {
            w.back() = 0xfffd;
          }
        } else {
          arithmetic();
        }
      }
    }

    void kill() {
      if (textureRegs) {
        op(65, {reg(3, rnd(4)) | 0xf0000});
      } else if (oldPs || texcoords.empty() || chance(50)) {
        op(65, {reg(0, temp()) | (chance(70) ? 15 : 7) << 16});
      } else {
        op(65, {reg(3, pick(texcoords)) | 0xf0000});
      }
    }

    void finish() {
      Words a;
      if (oldPs) {
        a.push_back(reg(0, 0) | 0xf0000);
      } else if (isPs) {
        a.push_back(reg(8, 0) | mask() << 16);
      } else if (major == 3) {
        a.push_back(reg(6, outputs[0]) | 0xf0000);
      } else {
        a.push_back(reg(4, 0) | 0xf0000);
      }
      src(a);
      op(1, a);
    }
};

static Options randomOptions(bool isPs) {
  Options o;
  o.name    = chance(80);
  o.debug   = chance(60);
  o.fast    = chance(50);
  o.swvp    = !isPs && chance(30);
  o.dynamic = isPs && chance(30);
  return o;
}

static void generated(int n) {
  int rejected = 0;
  std::map<std::string, int> reasons;
  for (int i = 0; i < n; i++) {
    const bool one = chance(50);
    Generator  g(one);
    g.run();
    parse(g.w);
    disassemble(g.w, false);
    NullLogger::last.clear();
    const bool ok = convert(g.w,
                         randomOptions(g.isPs),
                         "generated " + std::string(g.isPs ? "ps_" : "vs_")
                           + std::to_string(g.major) + "_" + std::to_string(g.minor));
    if (!ok) {
      rejected++;
      reasons[NullLogger::last]++;
    }
  }
  for (auto& [reason, count] : reasons) {
    std::cout << "rejected " << count << " times: " << reason << "\n";
  }
  std::cout << "generated: " << n << " shaders, " << rejected << " rejected by both sides\n";
}

/// Runs a conversion that may crash. Returns 0 or 1 for the result, 2 for a crash, 3 for an
/// exception.
template <class F> static int guarded(F&& f) {
  __try {
    return [&] {
      try {
        return int(f());
      } catch (...) {
        return 3;
      }
    }();
  } __except (EXCEPTION_EXECUTE_HANDLER) {
    return 2;
  }
}

/// Whether a pixel shader 1.1 to 1.3 uses a texture register past the eight that upstream has room
/// for. It does not check the index.
static bool isOutOfBounds(const Words& w) {
  ps::Parser parser(preader(w));
  if (!parser.getShaderInfo().hasWritableTextureRegisters()) {
    return false;
  }
  const auto isBad = [](const ps::Operand& o) {
    return o.getRegisterType() == ps::RegisterType::kTexture && o.getIndex() > 7;
  };
  while (parser) {
    const auto op = parser.parseInstruction();
    if (!op) {
      return false;
    }
    if (op.hasDst() && isBad(op.getDst())) {
      return true;
    }
    for (uint32_t i = 0; i < op.getSrcCount(); i++) {
      if (isBad(op.getSrc(i))) {
        return true;
      }
    }
  }
  return false;
}

/// Generated shaders with a few random bits changed in their operands. Release only.
static void damaged(int n) {
  std::map<std::string, int> results;
  static const char*         names[] = {"rejects", "converts", "crashes", "throws"};
  for (int i = 0; i < n; i++) {
    Generator g(true);
    g.run();
    // Only change operands, or the rest of the shader has no meaning
    std::vector<size_t> operands;
    for (size_t k = 1; k < g.w.size();) {
      uint32_t t = g.w[k], op = t & 0xffff, len = 0;
      if (op == 0xfffe) {
        len = t >> 16;
      } else if (op < 0xfffd) {
        us::Parser      parser(ureader(g.w));
        us::Instruction x{us::OpCode(op)};
        len = g.major >= 2 ? t >> 24 & 15 : 0;
        if (g.major < 2) {
          for (auto& o : x.getLayout(parser.getShaderInfo()).operands) {
            len += o.kind == us::OperandKind::eImm32 ? 4 : 1;
          }
        }
        for (uint32_t j = 1; j <= len; j++) {
          operands.push_back(k + j);
        }
      }
      k += 1 + len;
    }
    for (uint32_t k = 1 + rnd(3); k; k--) {
      g.w[operands[rnd(uint32_t(operands.size()))]] ^= 1u << rnd(31);
    }
    Options o = randomOptions(g.isPs);
    // Upstream names address registers of vertex shaders 1.1 after samplers, see the handoff
    o.debug &= g.isPs || g.major > 1;
    us::Converter::Options uo;
    uo.includeDebugNames       = o.debug;
    uo.isSWVP                  = o.swvp;
    uo.fastFloatEmulation      = o.fast;
    uo.forceDynamicTextureType = o.dynamic;
    ps::Converter::Options po;
    po.includeDebugNames       = o.debug;
    po.isSwvp                  = o.swvp;
    po.fastFloatEmulation      = o.fast;
    po.forceDynamicTextureType = o.dynamic;
    if (isOutOfBounds(g.w)) {
      // Upstream does not check the index and overwrites other memory, which ends the comparison
      p::ir::Builder b;
      const int      r = guarded([&] { return ps::Converter(preader(g.w), po).convertShader(b); });
      results[std::string("upstream not run because it accesses memory out of bounds, port ")
              + names[r]]++;
      continue;
    }
    // Not destroyed after a crash
    auto* ub           = new u::ir::Builder;
    auto* pb           = new p::ir::Builder;
    NullLogger::errors = 0;
    if (argc_verbose) {
      std::cout << "SHADER " << i << " " << hex(g.w) << std::endl;
    }
    const auto known = conditions(g.w);
    if (known.invalid) {
      const int r = guarded([&] { return ps::Converter(preader(g.w), po).convertShader(*pb); });
      chk(r != 1, "damaged shaders with an invalid modifier of a condition are rejected", hex(g.w));
      results[std::string("invalid modifier of a condition, port ") + names[r]]++;
      delete ub;
      if (r < 2) {
        delete pb;
      }
      continue;
    }
    const int a = guarded([&] { return us::Converter(ureader(known.upstream), uo).convertShader(*ub); });
    const int errors = NullLogger::errors;
    if (argc_verbose) {
      std::cout << "upstream: " << a << std::endl;
    }
    const int b = guarded([&] { return ps::Converter(preader(known.port), po).convertShader(*pb); });
    const int c = guarded([&] {
    if (a == 1 && !errors) {
      const bool        same = b == 1 && ser(*ub) == ser(*pb);
      // Shaders that upstream converts to instructions without some operand
      static const std::regex missing(
        R"((FMin|FMax|FLt|BNot|ConsumeAs|FMul\w*|FDot\w*|TmpStore|CompositeConstruct|CompositeExtract|FAdd|FNeg|FAbs|Select)[^\n]* null)");
      if (!same && std::regex_search(u::ir::Disassembler(*ub, {}).disassemble(), missing)) {
        results["upstream converts to invalid IR, port differs"]++;
        return true;
      }
      chk(same, "IR bytes of damaged shaders", same ? "" : hex(g.w));
      results[std::string("upstream converts, port ") + (same ? "agrees" : "DIFFERS")]++;
      if (!same && argc_verbose) {
        std::cout << "DAMAGED " << b << " " << hex(g.w) << "\n";
        if (b == 1) {
          std::cout << firstDifference(u::ir::Disassembler(*ub, {}).disassemble(),
                                       p::ir::Disassembler(*pb, {}).disassemble())
                    << "\n";
        }
      }
    } else {
      results[std::string("upstream ") + names[a] + (errors ? " with an error" : "") + ", port "
              + names[b]]++;
      if (a == 0 && b == 1 && argc_verbose) {
        std::cout << "PORT ONLY " << NullLogger::last << ": " << hex(g.w) << "\n";
      }
      if (b == 2 && argc_verbose) {
        std::cout << "PORT CRASH " << hex(g.w) << "\n";
      }
    }
    return true;
    });
    if (c > 1) {
      results["serialization crashes"]++;
      continue;
    }
    if (a < 2) {
      delete ub;
    }
    if (b < 2) {
      delete pb;
    }
  }
  for (auto& [name, count] : results) {
    std::cout << "damaged: " << name << ": " << count << "\n";
  }
}

#include "driver_sm3_hlsl.hxx"

/// Shaders from Microsoft's compiler
static void compiled(int n) {
  int count = 0, failed = 0;
  for (const auto& e : kHlsl) {
    for (const char* profile : {"vs_1_1", "vs_2_0", "vs_2_a", "vs_3_0", "ps_2_0", "ps_2_a", "ps_2_b", "ps_3_0"}) {
      if (std::string(profile).substr(0, 2) != std::string(e.stage)) {
        continue;
      }
      for (UINT flags : {0u, UINT(D3DCOMPILE_SKIP_OPTIMIZATION), UINT(D3DCOMPILE_OPTIMIZATION_LEVEL3),
                         UINT(D3DCOMPILE_AVOID_FLOW_CONTROL), UINT(D3DCOMPILE_PREFER_FLOW_CONTROL),
                         UINT(D3DCOMPILE_PARTIAL_PRECISION), UINT(D3DCOMPILE_PACK_MATRIX_ROW_MAJOR),
                         UINT(D3DCOMPILE_DEBUG)}) {
        ID3DBlob* code = nullptr;
        ID3DBlob* log  = nullptr;
        if (FAILED(D3DCompile(e.source, std::strlen(e.source), nullptr, nullptr, nullptr, "main",
                              profile, flags | D3DCOMPILE_ENABLE_BACKWARDS_COMPATIBILITY, 0, &code, &log))) {
          failed++;
          if (argc_verbose && log) {
            std::cerr << e.name << " " << profile << ": " << static_cast<const char*>(log->GetBufferPointer());
          }
          continue;
        }
        Words w(code->GetBufferSize() / 4);
        std::memcpy(w.data(), code->GetBufferPointer(), w.size() * 4);
        count++;
        parse(w);
        disassemble(w, false);
        disassemble(w, true);
        for (int o = 0; o < n; o++) {
          Options opt;
          opt.name    = !(o & 1) || o > 16;
          opt.debug   = !(o & 1);
          opt.fast    = o & 2;
          opt.swvp    = e.stage[0] == 'v' && (o & 4);
          opt.dynamic = e.stage[0] == 'p' && (o & 4);
          convert(w, opt, std::string("compiled ") + e.name + " " + profile);
        }
      }
    }
  }
  std::cout << "compiled: " << count << " shaders, " << failed
            << " combinations of source and profile that do not compile\n";
}

static void locations() {
  for (uint32_t usage = 0; usage < 16; usage++) {
    for (uint32_t index = 0; index < 16; index++) {
      auto a = us::IoMap::findFixedFunctionLocation({us::SemanticUsage(usage), index});
      auto b = ps::IoMap::findFixedFunctionLocation(
        {.usage = ps::SemanticUsage(usage), .index = index});
      chk(a == b, "fixed-function location");
    }
  }
  chk(us::IoMap::getFixedFunctionLocationCount() == ps::IoMap::getFixedFunctionLocationCount(),
      "location count");
}

/// Shaders from files, as SWTOR has them
static void files(const char* folder, int n) {
  uint64_t count = 0, conversions = 0, rejected = 0, different = 0, named = 0, negated = 0;
  for (const auto& e : std::filesystem::directory_iterator(folder)) {
    if (e.path().extension() != ".vso" && e.path().extension() != ".pso") {
      continue;
    }
    const std::string name = e.path().filename().string();
    Words             w(std::filesystem::file_size(e.path()) / 4);
    std::ifstream(e.path(), std::ios::binary).read(reinterpret_cast<char*>(w.data()), std::streamsize(w.size() * 4));
    const bool isPs = w[0] >> 16 & 1;
    count++;
    negated += conditions(w).negatedIfs != 0;
    parse(w);
    disassemble(w, false);
    const uint64_t before = R["disassembly, not counting names"].first;
    disassemble(w, true);
    if (R["disassembly, not counting names"].first != before && !named++) {
      std::cout << "first shader with other names in the text of its instructions: " << name << "\n";
    }
    for (int o = 0; o < 4 + n; o++) {
      // First what DXVK uses: always with names, both float emulations, and the option for each type
      const Options opt = o < 4 ? Options{.swvp = !isPs && (o & 2), .fast = bool(o & 1), .dynamic = isPs && (o & 2)} : randomOptions(isPs);
      conversions++;
      const bool ok = convert(w, opt, "file");
      if (!ok || R["IR bytes file"].second != different) {
        different = R["IR bytes file"].second;
        std::cerr << name << (ok ? " differs" : " is rejected") << " with options " << o << "\n";
      }
      rejected += !ok;
    }
  }
  std::cout << "files: " << count << " shaders, " << conversions << " conversions, " << rejected << " rejected by both sides, "
            << named << " shaders with other names in the text of their instructions, " << negated
            << " shaders with an \"if\" whose \"!\" upstream ignores\n";
}

int main(int argc, char** argv) {
  disableDialogs();
  NullLogger logger;
  const int  n = argc > 1 ? atoi(argv[1]) : 20000;
  G.seed(argc > 2 ? atoll(argv[2]) : 12345);

  const char* folder = argc > 4 && !strcmp(argv[3], "corpus") ? argv[4] : nullptr;
  argc_verbose       = argc > 3 && !folder;

  if (argc > 4 && !folder) {
    // usage: diff_sm3 1 1 v <words of a shader in hexadecimal>
    Words w;
    for (int i = 4; i < argc; i++) {
      w.push_back(uint32_t(std::stoul(argv[i], nullptr, 16)));
    }
    u::ir::Builder b;
    for (us::Parser a(ureader(w)); a;) {
      std::cout << us::Disassembler({}, a.getShaderInfo()).disassembleOp(a.parseInstruction(), {})
                << std::endl;
    }
    for (int k = 0; k < 16; k++) {
      const bool isPs = w[0] >> 16 & 1;
      convert(w, {.name = true, .debug = !(k & 1), .swvp = !isPs && (k & 2), .fast = bool(k & 4),
                  .dynamic = isPs && (k & 8)}, "command line");
    }
    return 0;
  }

#ifdef NDEBUG
  if (argc > 3 && !strcmp(argv[3], "d")) {
    damaged(n);
    return 0;
  }
#endif

  if (folder) {
    files(folder, n);
  } else {
    types();
    locations();
    constantTables(n / 10);
    compiled(8);
    generated(n);
  }
#ifdef NDEBUG
  if (!folder) {
  for (int i = 0; i < n * 10; i++) {
    parse(randomTokens());
  }
  damaged(n * 2);
  }
#endif

  std::cout << "opcodes in converted shaders:";
  for (uint32_t op = 0; op < 97; op++) {
    if ((op <= 48 || op >= 64) && !covered[op]) {
      std::cout << " NOT " << str(us::OpCode(op));
    }
  }
  std::cout << " " << covered.size() << " different\n";

  uint64_t T = 0, F = 0;
  for (auto& [k, v] : R) {
    T += v.first;
    F += v.second;
    std::cout << k << ": " << v.first << " checks, " << v.second << " mismatches\n";
  }
  std::cout << "TOTAL " << T << " checks, " << F << " mismatches\n";
#ifdef QUICK_EXIT
  // The crashes of upstream can leave the heap locked, and a normal exit would wait for it
  std::cout.flush();
  TerminateProcess(GetCurrentProcess(), F != 0);
#endif
  return F != 0;
}
