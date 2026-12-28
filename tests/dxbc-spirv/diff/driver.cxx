/// @file driver.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Compares the port with upstream dxbc-spirv. Built by run.sh only, and not linted.
/// @version 0.1
/// @date 2026-12-25

#include <core/config>
#include <dxbc-spirv/ir/builder.hxx>
#include <dxbc-spirv/ir/disasm.hxx>
#include <dxbc-spirv/ir/divergence.hxx>
#include <dxbc-spirv/ir/dominance.hxx>
#include <dxbc-spirv/ir/ir.hxx>
#include <dxbc-spirv/ir/ir_disasm.h>
#include <dxbc-spirv/ir/ir_legalize.h>
#include <dxbc-spirv/ir/ir_serialize.h>
#include <dxbc-spirv/ir/ir_utils.h>
#include <dxbc-spirv/ir/serialize.hxx>
#include <dxbc-spirv/ir/utils.hxx>
#include <dxbc-spirv/tests/api/test_api.h>
#include <dxbc-spirv/util/bit.hxx>
#include <dxbc-spirv/util/float16.hxx>
#include <dxbc-spirv/util/util_float16.h>
#include <dxbc-spirv/util/util_vle.h>
#include <dxbc-spirv/util/vle.hxx>
#include <iostream>
#include <log/log.hxx>
#include <map>
#include <random>
#include <set>
namespace u  = ::dxbc_spv;
namespace ui = ::dxbc_spv::ir;
namespace p  = dakt::swvk::dxbc_spv;
namespace pi = dakt::swvk::dxbc_spv::ir;
namespace dakt::swvk {
Logger Logger::instance(std::string_view{});
}
static std::map<std::string, std::pair<uint64_t, uint64_t>> R;
static bool chk(bool c, const char* w, const std::string& ctx = "") {
  auto& r = R[w];
  r.first++;
  if (!c && r.second++ < 3) {
    std::cerr << "MISMATCH " << w << " " << ctx.substr(0, 600) << "\n";
  }
  return c;
}
static std::mt19937_64         G(12345);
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
template <class UE, class PE> void flags(const char* n) {
  for (uint32_t i = 0; i < 256; i++) {
    auto               a = u::util::Flags<UE>(typename u::util::Flags<UE>::IntType(i));
    auto               b = dakt::Flags<PE>(std::underlying_type_t<PE>(i));
    std::ostringstream x, y;
    u::util::operator<<(x, a);
    y << b;
    chk(x.str() == y.str(), n, x.str() + " vs " + y.str());
  }
}

static std::vector<uint8_t> ser(const ui::Builder& b) {
  ui::Serializer       s(b);
  std::vector<uint8_t> d(s.computeSerializedSize());
  if (!s.serialize(d.data(), d.size())) {
    abort();
  }
  return d;
}
static std::vector<uint8_t> ser(const pi::Builder& b) {
  pi::Serializer       s(b);
  std::vector<uint8_t> d(s.computeSerializedSize());
  chk(s.serialize(d), "serialize ok");
  if (d.size()) {
    auto e = d;
    e.pop_back();
    chk(!s.serialize(e), "short buffer fails");
  }
  return d;
}

static pi::Type conv(const ui::Type& t) {
  pi::Type r;
  for (uint32_t i = 0; i < t.getStructMemberCount(); i++) {
    r.addStructMember(pi::ScalarType(t.getBaseType(i).getBaseType()),
                      t.getBaseType(i).getVectorSize());
  }
  for (uint32_t i = 0; i < t.getArrayDimensions(); i++) {
    r.addArrayDimension(t.getArraySize(i));
  }
  return r;
}
static void types(const ui::Type& a) {
  auto b = conv(a);
  chk(str(a) == str(b), "type print");
  chk(a.byteSize() == b.byteSize(), "type byteSize", str(a));
  chk(a.byteAlignment() == b.byteAlignment(), "type align");
  chk(a.computeFlattenedScalarCount() == b.computeFlattenedScalarCount(), "type flat");
  chk(a.computeTopLevelMemberCount() == b.computeTopLevelMemberCount(), "type top");
  chk(std::hash<ui::Type>()(a) == std::hash<pi::Type>()(b), "type hash");
  chk(a.isVoidType()
        == b.isVoidType()
        && a.isBasicType()
        == b.isBasicType()
        && a.isScalarType()
        == b.isScalarType()
        && a.isVectorType()
        == b.isVectorType()
        && a.isStructType()
        == b.isStructType()
        && a.isArrayType()
        == b.isArrayType()
        && a.isSizedArray()
        == b.isSizedArray()
        && a.isUnboundedArray()
        == b.isUnboundedArray(),
      "type preds",
      str(a));
  if (a.isVoidType()) {
    return;
  }
  for (uint32_t i = 0; i < 9; i++) {
    chk(uint32_t(a.resolveFlattenedType(i)) == uint32_t(b.resolveFlattenedType(i)), "type resolve");
    chk(str(a.getSubType(i)) == str(b.getSubType(i)), "type sub");
  }
  for (uint32_t i = 0; i < std::min(a.computeTopLevelMemberCount(), 40u); i++) {
    chk(a.byteOffset(i) == b.byteOffset(i), "type offset", str(a));
    chk(a.computeScalarIndex(i) == b.computeScalarIndex(i), "type scalar index");
  }
  for (uint32_t i = 0; i < a.getStructMemberCount(); i++) {
    auto x = a.getBaseType(i);
    auto y = b.getBaseType(i);
    chk(x.isBoolType()
          == y.isBoolType()
          && x.isSignedIntType()
          == y.isSignedIntType()
          && x.isUnsignedIntType()
          == y.isUnsignedIntType()
          && x.isIntType()
          == y.isIntType()
          && x.isFloatType()
          == y.isFloatType()
          && x.isNumericType()
          == y.isNumericType()
          && x.isMinPrecisionType()
          == y.isMinPrecisionType()
          && x.isUnknownType()
          == y.isUnknownType(),
        "basic preds",
        str(x));
    chk(std::hash<ui::BasicType>()(x) == std::hash<pi::BasicType>()(y), "basic hash");
    for (int s = 0; s < 28; s++) {
      chk((x == ui::ScalarType(s)) == (y == pi::ScalarType(s)), "basic==scalar");
      chk((a == ui::ScalarType(s)) == (b == pi::ScalarType(s)), "type==scalar");
      chk((a == ui::BasicType(ui::ScalarType(s), 3)) == (b == pi::BasicType(pi::ScalarType(s), 3)),
          "type==basic");
    }
  }
}

static void module(const std::string& name, const ui::Builder& src) {
  auto             B = ser(src);
  ui::Builder      ub;
  ui::Deserializer ud(B.data(), B.size());
  if (!ud.deserialize(ub)) {
    std::cerr << "upstream deserialize fails " << name << "\n";
    abort();
  }
  pi::Builder      pb;
  pi::Deserializer pd(B);
  if (!chk(pd.deserialize(pb), "deserialize", name)) {
    return;
  }
  chk(ser(pb) == B && ser(ub) == B, "serialized bytes", name);
  {
    auto T = B;
    for (int k = 0; k < 20 && T.size() > 1; k++) {
      T.resize(G() % T.size());
      pi::Builder      x;
      pi::Deserializer d(T);
      chk(!d.deserialize(x), "truncated fails", name);
    }
  }
  for (int m = 0; m < 256; m += 1 + int(G() % 23)) {
    ui::Disassembler::Options a;
    pi::Disassembler::Options b;
    a.useDebugNames = b.useDebugNames = m & 1;
    a.useEnumNames = b.useEnumNames = m & 2;
    a.resolveConstants = b.resolveConstants = m & 4;
    a.resolveDescriptorLoads = b.resolveDescriptorLoads = m & 8;
    a.showConstants = b.showConstants = m & 16;
    a.showDebugNames = b.showDebugNames = m & 32;
    a.sortDeclarative = b.sortDeclarative = m & 64;
    a.showDivergence = b.showDivergence = m & 128;
    auto x                              = ui::Disassembler(ub, a).disassemble();
    auto y                              = pi::Disassembler(pb, b).disassemble();
    if (!chk(x == y, "disassembly", name) && R["disassembly"].second < 3) {
      std::istringstream p1(x), q(y);
      std::string        l1, l2;
      while (std::getline(p1, l1) && std::getline(q, l2)) {
        if (l1 != l2) {
          std::cerr << " U " << l1 << "\n P " << l2 << "\n";
          break;
        }
      }
    }
  }
  ui::DominanceGraph     ug(ub);
  pi::DominanceGraph     pg(pb);
  ui::DivergenceAnalysis ua(ub, ug);
  pi::DivergenceAnalysis pa(pb, pg);
  std::vector<uint32_t>  L, C;
  for (const auto& o : ub) {
    types(o.getType());
    uint32_t i = o.getDef().getId();
    auto&    q = pb.getOp(pi::SsaDef(i));
    chk(o.getFirstLiteralOperandIndex() == q.getFirstLiteralOperandIndex(), "first literal");
    chk(ub.getUseCount(o.getDef()) == pb.getUseCount(q.getDef()), "use count");
    {
      std::vector<uint32_t> x, y;
      auto [a, b] = ub.getUses(o.getDef());
      for (auto z = a; z != b; z++) {
        x.push_back(z->getDef().getId());
      }
      for (const auto& z : pb.getUses(q.getDef())) {
        y.push_back(z.getDef().getId());
      }
      chk(x == y, "use order");
    }
    chk(ug.getBlockForDef(o.getDef()).getId() == pg.getBlockForDef(q.getDef()).getId(),
        "block for def");
    chk(int(ua.getUniformScopeForDef(o.getDef())) == int(pa.getUniformScopeForDef(q.getDef())),
        "divergence",
        name);
    chk(ui::findContainingBlock(ub, o.getDef()).getId()
          == pi::findContainingBlock(pb, q.getDef()).getId(),
        "containing block");
    if (o.getOpCode() == ui::OpCode::eLabel) {
      L.push_back(i);
    } else if (!o.isDeclarative()) {
      C.push_back(i);
    }
    if (o.getOpCode() == ui::OpCode::eFunction) {
      chk(ua.functionIsPure(o.getDef()) == pa.functionIsPure(q.getDef()), "pure");
    }
  }
  for (auto a : L) {
    ui::SsaDef x(a);
    pi::SsaDef y(a);
    chk(ug.getImmediateDominator(x).getId() == pg.getImmediateDominator(y).getId(), "imm dom");
    chk(ug.getImmediatePostDominator(x).getId() == pg.getImmediatePostDominator(y).getId(),
        "imm post dom");
    chk(ug.getBlockTerminator(x).getId() == pg.getBlockTerminator(y).getId(), "terminator");
    for (size_t k = 0; k < std::min<size_t>(L.size(), 60); k++) {
      auto       b = L[L.size() <= 60 ? k : G() % L.size()];
      ui::SsaDef z(b);
      pi::SsaDef w(b);
      chk(ug.dominates(x, z) == pg.dominates(y, w), "dominates");
      chk(ug.postDominates(x, z) == pg.postDominates(y, w), "post dominates");
      chk(ug.getClosestCommonDominator(x, z).getId() == pg.getClosestCommonDominator(y, w).getId(),
          "common dom");
    }
  }
  for (int k = 0; k < 200 && C.size(); k++) {
    auto a = C[G() % C.size()], b = C[G() % C.size()];
    chk(ug.defDominates(ui::SsaDef(a), ui::SsaDef(b))
          == pg.defDominates(pi::SsaDef(a), pi::SsaDef(b)),
        "def dominates");
  }
}

// mirrored random edits
struct Mirror {
    ui::Builder           a;
    pi::Builder           b;
    std::vector<uint32_t> c;
    void                  same(const char* w) {
      std::vector<uint32_t> x, y, xd, yd;
      for (auto& o : a) {
        x.push_back(o.getDef().getId());
      }
      for (auto& o : b) {
        y.push_back(o.getDef().getId());
      }
      chk(x == y, w);
      auto [d, e] = a.getDeclarations();
      for (auto i = d; i != e; i++) {
        xd.push_back(i->getDef().getId());
      }
      for (auto& o : b.getDeclarations()) {
        yd.push_back(o.getDef().getId());
      }
      chk(xd == yd, "declarations");
      chk(ser(a) == ser(b), "edit bytes");
      for (auto i : x) {
        chk(a.getPrev(ui::SsaDef(i)).getId() == b.getPrev(pi::SsaDef(i)).getId(), "prev");
        std::vector<uint32_t> m, n;
        a.getUses(ui::SsaDef(i), m2);
        for (auto q : m2) {
          m.push_back(q.getId());
        }
        m2.clear();
        std::vector<pi::SsaDef> n2;
        b.getUses(pi::SsaDef(i), n2);
        for (auto q : n2) {
          n.push_back(q.getId());
        }
        chk(m == n, "edit uses");
      }
    }
    std::vector<ui::SsaDef> m2;
    void                    run(int steps) {
      uint32_t F = a.add(ui::Op::Function(ui::Type())).getId();
      chk(b.add(pi::Op::makeFunction(pi::Type())).getId() == F, "add");
      for (int s = 0; s < steps; s++) {
        auto     val = [&] { return c.empty() || G() % 4 == 0 ? 0u : c[G() % c.size()]; };
        uint32_t r   = G() % 12;
        if (r < 3) {
          int  v = G() % 9;
          auto x = a.makeConstant(v);
          auto y = b.makeConstant(v);
          chk(x.getId() == y.getId(), "constant dedup");
          if (std::find(c.begin(), c.end(), x.getId()) == c.end()) {
            c.push_back(x.getId());
          }
        } else if (r < 6) {
          uint32_t i = val(), j = val(), pos = G() % 3, ref = 0;
          for (auto q : c) {
            if (!a.getOp(ui::SsaDef(q)).isDeclarative() && G() % 3 == 0) {
              ref = q;
            }
          }
          ui::Op o = ui::Op::IAdd(ui::ScalarType::eI32, ui::SsaDef(i), ui::SsaDef(j))
                       .setFlags(ui::OpFlag(1u << (G() % 8)));
          pi::Op q = pi::Op::makeIAdd(pi::Type(pi::ScalarType::kI32), pi::SsaDef(i), pi::SsaDef(j));
          q.setFlags(pi::OpFlags(uint8_t(uint8_t(o.getFlags()))));
          if (!ref && pos == 2) {
            pos = 0;
          }
          uint32_t x, y;
          if (pos == 0) {
            x = a.add(o).getId();
            y = b.add(q).getId();
          } else if (pos == 1) {
            x = a.addBefore(ui::SsaDef(ref), o).getId();
            y = b.addBefore(pi::SsaDef(ref), q).getId();
          } else {
            x = a.addAfter(ui::SsaDef(ref), o).getId();
            y = b.addAfter(pi::SsaDef(ref), q).getId();
          }
          chk(x == y, "add def");
          c.push_back(x);
        } else if (r == 6) {
          auto     x = a.makeUndef(ui::ScalarType::eF32),
                   z = a.makeConstantZero(ui::Type(ui::ScalarType::eF32, 2).addArrayDimension(3));
          auto     y = b.makeUndef(pi::Type(pi::ScalarType::kF32));
          pi::Type t(pi::ScalarType::kF32, 2);
          t.addArrayDimension(3);
          auto w = b.makeConstantZero(t);
          chk(x.getId() == y.getId() && z.getId() == w.getId(), "undef/zero");
          for (auto q : {x.getId(), z.getId()}) {
            if (std::find(c.begin(), c.end(), q) == c.end()) {
              c.push_back(q);
            }
          }
        } else if (r == 7 && c.size()) {
          size_t   k = G() % c.size();
          uint32_t d = c[k];
          if (!a.getUseCount(ui::SsaDef(d))) {
            chk(a.remove(ui::SsaDef(d)).getId() == b.remove(pi::SsaDef(d)).getId(), "remove");
            c.erase(c.begin() + k);
          }
        } else if (r == 8 && c.size() > 1) {
          size_t   k = G() % c.size();
          uint32_t d = c[k], n = c[G() % c.size()];
          if (d != n) {
            chk(a.rewriteDef(ui::SsaDef(d), ui::SsaDef(n)).getId()
                  == b.rewriteDef(pi::SsaDef(d), pi::SsaDef(n)).getId(),
                "rewriteDef");
            c.erase(c.begin() + k);
          }
        } else if (r == 9) {
          uint32_t d = val();
          if (d && !a.getOp(ui::SsaDef(d)).isDeclarative()) {
            uint32_t i = val();
            a.rewriteOp(ui::SsaDef(d), ui::Op::INeg(ui::ScalarType::eI32, ui::SsaDef(i)));
            b.rewriteOp(pi::SsaDef(d),
                        pi::Op::makeINeg(pi::Type(pi::ScalarType::kI32), pi::SsaDef(i)));
          }
        } else if (r == 10) {
          uint32_t d = val();
          if (d && !a.getOp(ui::SsaDef(d)).isDeclarative()) {
            auto x = a.setCursor(ui::SsaDef(d));
            auto y = b.setCursor(pi::SsaDef(d));
            chk(x.getId() == y.getId(), "cursor");
          } else {
            a.setCursor(ui::SsaDef());
            b.setCursor(pi::SsaDef());
          }
        } else if (r == 11) {
          std::vector<uint32_t> o;
          for (auto i = a.getCode().first; i != a.getCode().second; i++) {
            o.push_back(i->getDef().getId());
          }
          if (o.size() > 4) {
            size_t f = 1 + G() % (o.size() - 2), l = std::min(f + G() % 3, o.size() - 1);
            size_t t = G() % (o.size() + 1);
            if (t < f || t > l) {
              uint32_t ref = t == o.size() ? 0 : o[t];
              if (t != 0) {
                a.reorderBefore(ui::SsaDef(ref), ui::SsaDef(o[f]), ui::SsaDef(o[l]));
                b.reorderBefore(pi::SsaDef(ref), pi::SsaDef(o[f]), pi::SsaDef(o[l]));
              }
            }
          }
        }
        if (s % 16 == 0) {
          same("edit order");
        }
      }
      same("edit order");
    }
};

static uint64_t canon(pi::ScalarType t, uint64_t v) {
  uint32_t n = pi::bitWidth(t);
  if (!n || n == 64) {
    return v;
  }
  return v & ((1ull << n) - 1);
}
static void constants() {
  const uint32_t N[] = {2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12, 13, 14, 15, 16, 1};
  const uint64_t S[] = {0,
                        1,
                        2,
                        ~0ull,
                        0x7f,
                        0x80,
                        0xff,
                        0x7fff,
                        0x8000,
                        0x3f800000,
                        0xbf800000,
                        0x7f800000,
                        0x7fc00000,
                        0x4f000000,
                        0xcf000001,
                        0x3c00,
                        0x7c00,
                        0xbc00,
                        0x7bff,
                        0x3ff0000000000000,
                        0xc1e0000000200000,
                        0x43e0000000000000,
                        0x8000000000000000};
  for (int it = 0; it < 60; it++) {
    for (auto s : N) {
      for (uint32_t sz = 1; sz <= 4; sz++) {
        ui::Op a(ui::OpCode::eConstant, ui::Type(ui::ScalarType(s), sz));
        pi::Op b(pi::OpCode::kConstant, pi::Type(pi::ScalarType(s), sz));
        for (uint32_t i = 0; i < sz; i++) {
          uint64_t v = G() % 2 ? S[G() % std::size(S)] : G();
          v          = canon(pi::ScalarType(s), v);
          if (s == 2) {
            v &= 1;
          }
          a.addOperand(v);
          b.addOperand(uint64t(v));
        }
        for (auto d : N) {
          auto cmp = [&](const ui::Op& x, const pi::Op& y, const char* w, bool exact) {
            bool ok =
              str(x.getType()) == str(y.getType()) && x.getOperandCount() == y.getOperandCount();
            for (uint32_t i = 0; ok && i < x.getOperandCount(); i++) {
              auto m = uint64_t(x.getOperand(i)), n = y.getOperand(i).as<uint64t>();
              auto t = pi::ScalarType(d);
              ok     = exact ? m == n : canon(t, m) == canon(t, n);
              if (!ok) {
                std::ostringstream(), chk(true, "");
              }
            }
            std::ostringstream c;
            c << str(a.getType()) << "->" << str(x.getType()) << std::hex;
            for (uint32_t i = 0; i < a.getOperandCount(); i++) {
              c << " " << uint64_t(a.getOperand(i));
            }
            c << " U";
            for (uint32_t i = 0; i < x.getOperandCount(); i++) {
              c << " " << uint64_t(x.getOperand(i));
            }
            c << " P";
            for (uint32_t i = 0; i < y.getOperandCount(); i++) {
              c << " " << y.getOperand(i).as<uint64t>();
            }
            chk(ok, w, c.str());
          };
          ui::BasicType ud(ui::ScalarType(d), sz);
          pi::BasicType pd(pi::ScalarType(d), sz);
          cmp(ui::convertConstant(a, ud), pi::convertConstant(b, pd), "convertConstant", true);
          if (s != 2 && d != 2) {
            auto ns = ui::normalizeTypeForConsume(ui::ScalarType(s)),
                 nd = ui::normalizeTypeForConsume(ui::ScalarType(d));
            if (ui::byteSize(ns) == ui::byteSize(nd)) {
              cmp(ui::consumeConstant(a, ud), pi::consumeConstant(b, pd), "consumeConstant", false);
            }
          }
          for (uint32_t e = 1; e <= 4; e++) {
            ui::BasicType q(ui::ScalarType(d), e);
            if (q.byteSize() && q.byteSize() == a.getType().byteSize() && s != 2 && d != 2) {
              auto x = ui::castConstant(a, q);
              auto y = pi::castConstant(b, pi::BasicType(pi::ScalarType(d), e));
              cmp(x, y, "castConstant", false);
              if (q.byteSize() <= 8 && e == 1) {
                cmp(x, y, "castConstant scalar exact", true);
              }
            }
          }
        }
      }
    }
  }
}

static void vectors() {
  for (int it = 0; it < 3000; it++) {
    ui::Builder a;
    pi::Builder b;
    a.add(ui::Op::Function(ui::Type()));
    b.add(pi::Op::makeFunction(pi::Type()));
    std::vector<ui::SsaDef> x;
    std::vector<pi::SsaDef> y;
    for (int i = 0; i < 4; i++) {
      x.push_back(a.makeConstant(float(i)));
      y.push_back(b.makeConstant(float(i)));
    }
    uint8_t  mask = 1 + G() % 15, sw = G() & 255;
    uint32_t cnt = std::popcount(mask);
    auto id = [&](ui::SsaDef m, pi::SsaDef n, const char* w) { chk(m.getId() == n.getId(), w); };
    auto v  = ui::buildVector(a, ui::ScalarType::eF32, cnt, x.data());
    auto w  = pi::buildVector(b, pi::ScalarType::kF32, std::span(y).first(cnt));
    id(v, w, "buildVector");
    id(ui::broadcastScalar(a, x[0], mask),
       pi::broadcastScalar(b, y[0], p::util::WriteMask(mask)),
       "broadcast");
    auto v4 = a.add(ui::Op::Cast(ui::Type(ui::ScalarType::eF32, 4), x[1]));
    auto w4 = b.add(pi::Op::makeCast(pi::Type(pi::ScalarType::kF32, 4), y[1]));
    id(ui::swizzleVector(a, v4, u::util::Swizzle(sw), mask),
       pi::swizzleVector(b, w4, p::util::Swizzle(sw), p::util::WriteMask(mask)),
       "swizzle");
    id(ui::composite(
         a, ui::makeVectorType(ui::ScalarType::eF32, mask), x.data(), u::util::Swizzle(sw), mask),
       pi::composite(b,
                     pi::makeVectorType(pi::ScalarType::kF32, p::util::WriteMask(mask)),
                     y,
                     p::util::Swizzle(sw),
                     p::util::WriteMask(mask)),
       "composite");
    uint32_t c = G() % 4;
    id(ui::extractFromVector(a, v4, c), pi::extractFromVector(b, w4, c), "extract");
    id(ui::insertIntoVector(a, v4, c, x[2]), pi::insertIntoVector(b, w4, c, y[2]), "insert");
    for (uint32_t t = 2; t < 17; t++) {
      if (t == 14 && 0) {
        continue;
      }
      int  k = int(G() % 200) - 100;
      auto m = ui::makeTypedConstant(a, ui::BasicType(ui::ScalarType(t), cnt), k);
      auto n = pi::makeTypedConstant(b, pi::BasicType(pi::ScalarType(t), cnt), k);
      id(m, n, "typed constant");
      chk(ui::isOnlyUse(a, x[1], v4) == pi::isOnlyUse(b, y[1], w4), "only use");
    }
    chk(ser(a) == ser(b), "vector bytes");
  }
  for (int m = 0; m < 16; m++) {
    for (int t = 2; t < 17; t++) {
      if (m) {
        chk(str(ui::makeVectorType(ui::ScalarType(t), uint8_t(m)))
              == str(pi::makeVectorType(pi::ScalarType(t), p::util::WriteMask(uint8_t(m)))),
            "makeVectorType");
      }
    }
  }
}

// random control flow graphs, structured or not
static void graphs() {
  for (int it = 0; it < 1500; it++) {
    ui::Builder b;
    auto        cond = b.add(ui::Op::DclTmp(ui::ScalarType::eBool, ui::SsaDef()));
    (void)cond;
    auto fn = b.add(ui::Op::Function(ui::Type()));
    auto ep = b.addBefore(fn, ui::Op::EntryPoint(fn, ui::ShaderStage(1u << (G() % 6 ? 0 : 1))));
    auto in =
      b.addBefore(fn,
                  ui::Op::DclInputBuiltIn(
                    ui::ScalarType::eU32, ep, ui::BuiltIn(G() % 20), ui::InterpolationModes()));
    uint32_t                n = 1 + G() % (it % 50 == 0 ? 150 : 14);
    std::vector<ui::SsaDef> l;
    auto                    c0 = b.makeConstant(true);
    for (uint32_t i = 0; i < n; i++) {
      l.push_back(b.add(ui::Op::Label()));
    }
    auto                    pick = [&] { return l[1 % n + (n > 1 ? G() % (n - 1) : 0)]; };
    std::vector<ui::SsaDef> vals{c0};
    for (uint32_t i = 0; i < n; i++) {
      auto at = l[i];
      if (G() % 2) {
        at = b.addAfter(at, ui::Op::InputLoad(ui::ScalarType::eU32, in, ui::SsaDef()));
        vals.push_back(at);
      }
      auto   cv = vals[G() % vals.size()];
      ui::Op t;
      switch (n == 1 ? 9 : G() % 8) {
        case 0: t = ui::Op::Return(); break;
        case 1:
        case 2: t = ui::Op::Branch(pick()); break;
        case 3:
          t = ui::Op::Switch(cv, pick())
                .addCase(b.makeConstant(1u), pick())
                .addCase(b.makeConstant(2u), pick());
          break;
        case 4:
          if (G() % 3 == 0) {
            t = ui::Op::Unreachable();
            break;
          }
          [[fallthrough]];
        case 5:
        case 6:
        case 7 : t = ui::Op::BranchConditional(cv, pick(), pick()); break;
        default: t = ui::Op::Return();
      }
      b.addAfter(at, t);
      if (n > 2 && G() % 4 == 0) {
        b.rewriteOp(l[i],
                    G() % 2 ? ui::Op::LabelSelection(pick()) : ui::Op::LabelLoop(pick(), pick()));
      }
    }
    b.add(ui::Op::FunctionEnd());
    module("graph" + std::to_string(it), b);
    // phi rewriting
    if (n > 3) {
      auto        B = ser(b);
      ui::Builder x;
      pi::Builder y;
      ui::Deserializer(B.data(), B.size()).deserialize(x);
      if (!pi::Deserializer(B).deserialize(y)) {
        abort();
      }
      std::vector<uint32_t> ids;
      for (auto& o : x) {
        if (o.getOpCode() == ui::OpCode::eLabel) {
          ids.push_back(o.getDef().getId());
        }
      }
      auto q = ids[0];
      for (int k = 0; k < 4; k++) {
        ui::Op   po = ui::Op::Phi(ui::ScalarType::eU32);
        pi::Op   pp = pi::Op::makePhi(pi::Type(pi::ScalarType::kU32));
        uint32_t cn = 2 + G() % 3;
        for (uint32_t i = 0; i < cn; i++) {
          auto bl = ids[(k + i) % ids.size()];
          int  v  = G() % 3;
          po.addPhi(ui::SsaDef(bl), x.makeConstant(v));
          pp.addPhi(pi::SsaDef(bl), y.makeConstant(v));
        }
        x.addAfter(ui::SsaDef(q), po);
        y.addAfter(pi::SsaDef(q), pp);
      }
      auto f = ids[G() % ids.size()], t = G() % 2 ? 0u : ids[G() % ids.size()];
      if (f != t) {
        if (G() % 2) {
          ui::rewriteBlockInPhiUses(x, ui::SsaDef(f), ui::SsaDef(t));
          pi::rewriteBlockInPhiUses(y, pi::SsaDef(f), pi::SsaDef(t));
        } else {
          ui::rewriteBlockInPhiUsesInBlock(x, ui::SsaDef(q), ui::SsaDef(f), ui::SsaDef(t));
          pi::rewriteBlockInPhiUsesInBlock(y, pi::SsaDef(q), pi::SsaDef(f), pi::SsaDef(t));
        }
      }
      chk(ser(x) == ser(y), "phi rewrite");
    }
  }
}

static void scalars() {
  for (uint64_t i = 0; i < (1ull << 32); i++) {
    float    f;
    uint32_t x = uint32_t(i);
    memcpy(&f, &x, 4);
    if (u::util::f32tof16(f) != p::util::f32ToF16(f)) {
      chk(false, "f32tof16");
    }
  }
  chk(true, "f32tof16 (all 2^32)");
  for (uint32_t i = 0; i < 65536; i++) {
    chk(std::bit_cast<uint32_t>(u::util::f16tof32(uint16_t(i)))
          == std::bit_cast<uint32_t>(p::util::f16ToF32(uint16_t(i))),
        "f16tof32");
  }
  for (int i = 0; i < 3000000; i++) {
    uint64_t v = G() >> (G() % 64);
    if (G() % 2) {
      v = 0 - v;
    }
    uint8_t a[9]{}, b[9]{};
    auto    m = u::util::vle::encode(v, a, 9);
    auto    n = p::util::vle::encode(v, b);
    chk(m == n && !memcmp(a, b, 9), "vle encode");
    for (auto& z : a) {
      if (G() % 3 == 0) {
        z = uint8_t(G());
      }
    }
    size_t   len = G() % 10;
    uint64_t s = 0, t = 0;
    m = u::util::vle::decode(s, a, len);
    n = p::util::vle::decode(t, std::span<const uint8_t>(a, len));
    chk(m == n && (!m || s == t), "vle decode");
    chk(v
          < 2
          || u::util::convertUintToFloatRtz<uint32_t, 8, 23>(v)
          == p::util::convertUintToFloatRtz<uint32_t, 8, 23>(v),
        "uint->f32");
    chk(v
          + 1
          < 3
          || u::util::convertSintToFloatRtz<uint64_t, 11, 52>(int64_t(v))
          == p::util::convertSintToFloatRtz<uint64_t, 11, 52>(int64_t(v)),
        "sint->f64");
    uint32_t w = uint32_t(v), fi = G() % 32, co = G() % (33 - fi);
    chk(u::util::bextract(w, fi, co)
          == p::util::bextract(w, fi, co)
          && u::util::binsert(w, ~w * 3, fi, co)
          == p::util::binsert(w, ~w * 3, fi, co),
        "bit fields");
    if (co <= 8) {
      chk(u::util::bextractSigned<int8_t, uint32_t>(w, fi, co)
            == p::util::bextractSigned<int8_t>(w, fi, co),
          "bextractSigned");
    }
  }
}

int main(int argc, char** argv) {
  enums<ui::ScalarType, pi::ScalarType>("ScalarType", 31);
  enums<ui::Construct, pi::Construct>("Construct", 9);
  enums<ui::ResourceKind, pi::ResourceKind>("ResourceKind", 20);
  enums<ui::PrimitiveType, pi::PrimitiveType>("PrimitiveType", 60);
  enums<ui::TessWindingOrder, pi::TessWindingOrder>("Winding", 5);
  enums<ui::TessPartitioning, pi::TessPartitioning>("Partitioning", 5);
  enums<ui::BuiltIn, pi::BuiltIn>("BuiltIn", 60);
  enums<ui::AtomicOp, pi::AtomicOp>("AtomicOp", 30);
  enums<ui::UavFlag, pi::UavFlag>("UavFlag", 64);
  enums<ui::InterpolationMode, pi::InterpolationMode>("Interp", 64);
  enums<ui::ShaderStage, pi::ShaderStage>("Stage", 64);
  enums<ui::Scope, pi::Scope>("Scope", 9);
  enums<ui::MemoryType, pi::MemoryType>("MemoryType", 9);
  enums<ui::DerivativeMode, pi::DerivativeMode>("DerivMode", 9);
  enums<ui::RovScope, pi::RovScope>("RovScope", 9);
  enums<ui::RoundMode, pi::RoundMode>("RoundMode", 20);
  enums<ui::DenormMode, pi::DenormMode>("Denorm", 9);
  enums<ui::OpFlag, pi::OpFlag>("OpFlag", 255);
  enums<ui::OpCode, pi::OpCode>("OpCode", 1023);
  flags<ui::OpFlag, pi::OpFlag>("OpFlags");
  flags<ui::UavFlag, pi::UavFlag>("UavFlags");
  for (uint32_t o = 0; o < 1024; o++) {
    for (uint32_t n = 0; n < 13; n++) {
      chk(ui::Op(ui::OpCode(o), ui::OpFlags(), ui::Type(), n, nullptr).getFirstLiteralOperandIndex()
            == pi::Op(pi::OpCode(o), pi::OpFlags(), pi::Type(), n).getFirstLiteralOperandIndex(),
          "literal index table");
    }
  }
  for (uint32_t k = 0; k < 12; k++) {
    auto a = ui::ResourceKind(k);
    auto b = pi::ResourceKind(k);
    chk(ui::resourceDimensions(a)
          == pi::resourceDimensions(b)
          && ui::resourceCoordComponentCount(a)
          == pi::resourceCoordComponentCount(b)
          && ui::resourceIsLayered(a)
          == pi::resourceIsLayered(b)
          && ui::resourceIsMultisampled(a)
          == pi::resourceIsMultisampled(b)
          && ui::resourceIsBuffer(a)
          == pi::resourceIsBuffer(b)
          && ui::resourceIsTyped(a)
          == pi::resourceIsTyped(b),
        "resource kinds");
  }
  for (uint32_t k = 0; k < 39; k++) {
    if (k != 5 && k != 6) {
      chk(ui::primitiveVertexCount(ui::PrimitiveType(k))
            == pi::primitiveVertexCount(pi::PrimitiveType(k)),
          "vertex count");
    }
  }
  chk(str(ui::makeLegacyAlphaTestType())
        == str(pi::makeLegacyAlphaTestType())
        && str(ui::makeLegacyFogType())
        == str(pi::makeLegacyFogType())
        && str(ui::makeLegacyClipPlaneType())
        == str(pi::makeLegacyClipPlaneType())
        && str(ui::makeLegacyPointArgsType())
        == str(pi::makeLegacyPointArgsType())
        && str(ui::makeLegacySamplerStateType(3))
        == str(pi::makeLegacySamplerStateType(3))
        && str(ui::makeLegacyTextureStageType(0))
        == str(pi::makeLegacyTextureStageType(0)),
      "legacy types");
  for (int l = 0; l < 40; l++) {
    std::string s;
    for (int i = 0; i < l; i++) {
      s += char(33 + G() % 200);
    }
    auto a = ui::Op::DebugName(ui::SsaDef(1), s.c_str());
    auto b = pi::Op::makeDebugName(pi::SsaDef(1), s);
    bool q = a.getOperandCount() == b.getOperandCount();
    for (uint32_t i = 0; q && i < a.getOperandCount(); i++) {
      q = uint64_t(a.getOperand(i)) == b.getOperand(i).as<uint64t>();
    }
    chk(q && a.getLiteralString(1) == b.getLiteralString(1) && b.getLiteralString(1) == s,
        "strings");
  }
  std::cerr << "constants\n";
  constants();
  std::cerr << "vectors\n";
  vectors();
  std::cerr << "edits\n";
  for (int i = 0; i < 300; i++) {
    Mirror m;
    m.run(400);
  }
  std::cerr << "graphs\n";
  graphs();
  std::cerr << "modules\n";
  int n = 0;
  for (auto cat : {"lowering", "spirv", "passes"}) {
    for (auto& t : u::test_api::enumerateTestsInCategory(cat, nullptr)) {
      module(t.category + "/" + t.name, t.builder);
      n++;
      if (std::string(cat) == "lowering") {
        ui::CompileOptions o;
        auto&              b = t.builder;
        ui::RemoveUnusedPass::runPass(b);
        ui::LowerConsumePass::runLowerConsumePass(b);
        ui::ArithmeticPass::runEarlyLoweringPasses(b, o.arithmeticOptions);
        ui::ArithmeticPass::runPass(b, o.arithmeticOptions);
        ui::CsePass::runPass(b, o.cseOptions);
        ui::RemoveUnusedPass::runPass(b);
        module(t.category + "/" + t.name + " legalized", t.builder);
        n++;
      }
    }
  }
  std::cerr << n << " modules\nscalars\n";
  if (argc < 2) {
    scalars();
  }
  uint64_t T = 0, F = 0;
  for (auto& [k, v] : R) {
    T += v.first;
    F += v.second;
    if (v.second || argc > 2) {
      std::cout << k << ": " << v.first << " checks, " << v.second << " mismatches\n";
    }
  }
  std::cout << "TOTAL " << T << " checks, " << F << " mismatches\n";
  return F != 0;
}
