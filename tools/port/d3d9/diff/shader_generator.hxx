/// @file shader_generator.hxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Generator of valid Direct3D 9 shaders. A copy of the one in
///        tests/dxbc-spirv/diff/driver_sm3.cxx.
/// @version 0.1
/// @date 2026-12-25

#ifndef SWVK_TOOLS_PORT_D3D9_DIFF_SHADER_GENERATOR_HXX
#define SWVK_TOOLS_PORT_D3D9_DIFF_SHADER_GENERATOR_HXX

#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <random>
#include <set>
#include <string>
#include <vector>

using Words = std::vector<uint32_t>;

static std::mt19937_64 G;
static uint32_t        rnd(uint32_t n) { return uint32_t(G() % n); }
static bool            chance(uint32_t percent) { return rnd(100) < percent; }


static uint32_t versionToken(bool ps, uint32_t major, uint32_t minor) {
  return (ps ? 0xffff0000u : 0xfffe0000u) | major << 8 | minor;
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

#endif // SWVK_TOOLS_PORT_D3D9_DIFF_SHADER_GENERATOR_HXX
