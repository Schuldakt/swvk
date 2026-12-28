/// @file corpus_stats.cxx
/// @author Schuldakt (https://github.com/Schuldakt)
/// @brief Counts what the shaders of a folder use, with the parser of the shader translator
/// @version 0.1
/// @date 2026-12-25
///
/// usage: corpus_stats <folder with .vso and .pso files>
///
/// Not part of the CMake build. tests/dxbc-spirv/diff/run_corpus.sh builds and runs it, and
/// docs/SWTOR_SHADER_CORPUS.md has the results for the shaders of SWTOR. The output has names of
/// files and registers, and no code of the shaders.

#include <core/config>

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <fstream>
#include <functional>
#include <iomanip>
#include <iostream>
#include <iterator>
#include <map>
#include <set>
#include <span>
#include <sstream>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include <dxbc-spirv/sm3/parser.hxx>
#include <dxbc-spirv/sm3/types.hxx>
#include <dxbc-spirv/util/byte_reader.hxx>
#include <dxbc-spirv/util/swizzle.hxx>
#include <log/log.hxx>

DAKTLIB_BEGIN_NAMESPACE_SWVK

Logger Logger::instance(dakt::string_view{});

namespace {

using namespace dxbc_spv::sm3;
using dxbc_spv::util::ByteReader;
using dxbc_spv::util::FourCC;

constexpr uint32t kComponents = 4U;
constexpr uint32t kFullMask   = 0xFU;

/// Width of the numbers in the output
constexpr int kColumnWidth    = 8;

/// @brief How often something occurs, and in how many shaders
struct Count {
    uint64t      total   = 0U;
    uint64t      shaders = 0U;
    dakt::string last;    ///< The shader that was counted last
    dakt::string example; ///< The first shader
};

/// @brief A value of each shader, for the median and the largest one
using Distribution = dakt::vector<dakt::pair<uint64t, dakt::string>>;

/// @brief Results for one shader type
struct Statistics {
    uint64t                                                 shaders = 0U;
    dakt::map<dakt::string, dakt::map<dakt::string, Count>> counts;
    dakt::map<dakt::string, Distribution>                   distributions;
};

template <typename T> auto text(const T& value) -> dakt::string {
  dakt::ostringstream stream;
  stream << value;
  return stream.str();
}

auto maskText(uint32t mask) -> dakt::string {
  dakt::string result = ".";

  for (uint32t i = 0U; i < kComponents; i++) {
    if ((mask >> i & 1U) != 0U) {
      result += dakt::string_view("xyzw")[i];
    }
  }

  return result;
}

auto modifierText(OperandModifier modifier) -> dakt::string {
  switch (modifier) {
    case OperandModifier::kNone  : return "none";
    case OperandModifier::kNeg   : return "-r";
    case OperandModifier::kAbs   : return "abs(r)";
    case OperandModifier::kAbsNeg: return "-abs(r)";
    case OperandModifier::kNot   : return "!r";
    default                      : return "other " + dakt::to_string(dakt::to_underlying(modifier));
  }
}

auto comparisonText(ComparisonMode mode) -> dakt::string {
  switch (mode) {
    case ComparisonMode::kGreaterThan : return "gt";
    case ComparisonMode::kEqual       : return "eq";
    case ComparisonMode::kGreaterEqual: return "ge";
    case ComparisonMode::kLessThan    : return "lt";
    case ComparisonMode::kNotEqual    : return "ne";
    case ComparisonMode::kLessEqual   : return "le";
    default                           : return "constant";
  }
}

/// @brief Goes through the instructions of one shader
class Shader {
  public:
    Shader(Statistics& statistics, dakt::string name, dakt::span<const uint8t> code)
        : m_statistics(&statistics)
        , m_name(dakt::move(name))
        , m_code(code) {}

    /// @returns Whether all instructions are valid
    auto run() -> bool {
      Parser parser{ByteReader(m_code)};
      m_info                = parser.getShaderInfo();
      uint64t arithmetic    = 0U;
      uint64t textureSample = 0U;

      m_statistics->shaders++;
      count("version", text(m_info));

      while (parser) {
        const Instruction Op = parser.parseInstruction();

        if (!Op) {
          return false;
        }

        if (Op.getOpCode() == OpCode::kEnd) {
          continue;
        }

        if (Op.getOpCode() == OpCode::kComment) {
          comment(Op);
          continue;
        }

        count("opcode", text(Op.getOpCode()));
        instruction(Op);

        switch (Op.getOpCode()) {
          case OpCode::kDcl:
          case OpCode::kDef:
          case OpCode::kDefI:
          case OpCode::kDefB  : break;
          case OpCode::kTexLd :
          case OpCode::kTexLdl:
          case OpCode::kTexLdd: textureSample++; break;
          default             : arithmetic++;
        }
      }

      if (parser.getByteOffset() != m_code.size()) {
        return false;
      }

      value("size in bytes", m_code.size());
      value("size in bytes without comments", m_code.size() - m_comment_bytes);
      value("instructions, without declarations and texture samples", arithmetic);
      value("texture samples", textureSample);
      finish();
      return true;
    }

  private:
    Statistics*              m_statistics;
    dakt::string             m_name;
    dakt::span<const uint8t> m_code;
    ShaderInfo               m_info;

    ConstantTable            m_table;
    usize                    m_comment_bytes = 0U;
    /// Constants that are read, and the ones that the shader defines, by register type
    dakt::map<RegisterType, dakt::set<uint32t>> m_read;
    dakt::map<RegisterType, dakt::set<uint32t>> m_defined;
    dakt::set<uint32t>                          m_temps;
    dakt::map<uint32t, TextureType>             m_samplers;
    /// Samplers that a texture instruction reads
    dakt::set<uint32t> m_sampled;
    dakt::vector<bool> m_dynamic_blocks;
    uint64t            m_depth   = 0U;
    uint64t            m_inputs  = 0U;
    uint64t            m_outputs = 0U;

    void               count(const dakt::string& group, const dakt::string& what) {
      Count& entry = m_statistics->counts[group][what];
      entry.total++;

      if (entry.last != m_name) {
        entry.shaders++;
        entry.last = m_name;
      }

      if (entry.example.empty()) {
        entry.example = m_name;
      }
    }

    void value(const dakt::string& what, uint64t number) {
      m_statistics->distributions[what].emplace_back(number, m_name);
    }

    [[nodiscard]] auto registerText(RegisterType type) const -> dakt::string {
      return text(UnambiguousRegisterType{.registerType       = type,
                                          .shaderType         = m_info.getType(),
                                          .shaderVersionMajor = m_info.getVersion().major});
    }

    void comment(const Instruction& op) {
      ByteReader reader(op.getCommentData());
      FourCC     tag;
      m_comment_bytes += op.getCommentData().size() + sizeof(uint32t);

      if (reader.read(tag)) {
        const dakt::string Name(tag.chars.begin(), tag.chars.end());
        count("comment", Name);
        value("size of comment " + Name, op.getCommentData().size());
      } else {
        count("comment", "empty");
      }

      if (!m_table) {
        m_table = ConstantTable(ByteReader(op.getCommentData()));
      }
    }

    void instruction(const Instruction& op) {
      if (op.isPredicated()) {
        count("instruction", "predicated");
      }

      if (op.isCoissued()) {
        count("instruction", "coissued");
      }

      controlFlow(op);

      if (op.hasDcl()) {
        declaration(op);
        return;
      }

      if (op.hasDst()) {
        destination(op);
      }

      const auto Matrix = getMatrixSize(op.getOpCode());

      for (uint32t i = 0U; i < op.getSrcCount(); i++) {
        source(op, i, i != 0U && Matrix ? Matrix->rows : 1U);
      }

      if (op.getOpCode() == OpCode::kTexLd) {
        dakt::string mode = "texld";

        if (op.getTexLdMode() != TexLdMode::kRegular) {
          mode += op.getTexLdMode() == TexLdMode::kProject ? "p" : "b";
        }

        count("texture instruction", mode);
      } else if (op.getOpCode() == OpCode::kTexLdl || op.getOpCode() == OpCode::kTexLdd) {
        count("texture instruction", text(op.getOpCode()));
      }

      patterns(op, Matrix ? Matrix->rows : 0U);
    }

    /// @brief The cases that docs/DXBC_SPIRV_HANDOFF.md asks about
    /// @param matrixRows Number of rows if it is a matrix instruction, or 0
    void patterns(const Instruction& op, uint32t matrixRows) {
      // Listed even if there are none
      for (const char* szName : {"if with !",
                                 "matrix with a partial write mask",
                                 "matrix with a write mask that does not start at X",
                                 "texkill with a partial write mask",
                                 "indexed input",
                                 "indexed output",
                                 "if with a predicate"}) {
        m_statistics->counts["pattern"][szName];
      }

      if (op.getOpCode() == OpCode::kIf) {
        if (op.getSrc(0U).getModifier() == OperandModifier::kNot) {
          count("pattern", "if with !");
        }

        if (op.getSrc(0U).getRegisterType() == RegisterType::kPredicate) {
          count("pattern", "if with a predicate");
        }
      }

      if (op.hasDst()) {
        const uint32t Mask = op.getDst().getWriteMask(m_info).raw();

        if (matrixRows != 0U) {
          const uint32t Rows = (1U << matrixRows) - 1U;

          if (Mask != Rows) {
            count("pattern", "matrix with a partial write mask");
          }

          if ((Mask & 1U) == 0U) {
            count("pattern", "matrix with a write mask that does not start at X");
          }
        }

        if (op.getOpCode() == OpCode::kTexKill) {
          count("texkill mask", maskText(Mask));

          if (Mask != kFullMask) {
            count("pattern", "texkill with a partial write mask");
          }
        }
      }
    }

    void controlFlow(const Instruction& op) {
      switch (op.getOpCode()) {
        case OpCode::kIf:
          count("control flow",
                "if, static, "
                  + registerText(op.getSrc(0U).getRegisterType())
                  + (op.getSrc(0U).getModifier() == OperandModifier::kNot ? " with !" : ""));
          open(false);
          break;
        case OpCode::kIfC:
          count("control flow", "if, dynamic, " + comparisonText(op.getComparisonMode()));
          open(true);
          break;
        case OpCode::kRep:
          count("control flow", "rep, " + registerText(op.getSrc(0U).getRegisterType()));
          open(false);
          break;
        case OpCode::kLoop:
          count("control flow", "loop");
          open(false);
          break;
        case OpCode::kBreakC:
          count("control flow", "break, " + comparisonText(op.getComparisonMode()));
          break;
        case OpCode::kElse:
        case OpCode::kCall:
        case OpCode::kCallNz:
        case OpCode::kRet:
        case OpCode::kBreak:
        case OpCode::kBreakP:
        case OpCode::kLabel  : count("control flow", text(op.getOpCode())); break;
        case OpCode::kEndIf  :
        case OpCode::kEndRep :
        case OpCode::kEndLoop: m_dynamic_blocks.pop_back(); break;
        default              : break;
      }

      const bool bDynamic = dakt::ranges::contains(m_dynamic_blocks, true);

      if (bDynamic
          && (op.getOpCode()
              == OpCode::kTexLd
              || op.getOpCode()
              == OpCode::kDsX
              || op.getOpCode()
              == OpCode::kDsY)) {
        count("control flow", text(op.getOpCode()) + " inside of a dynamic branch");
      }
    }

    void open(bool isDynamic) {
      m_dynamic_blocks.push_back(isDynamic);
      m_depth = dakt::max<uint64t>(m_depth, m_dynamic_blocks.size());
    }

    void declaration(const Instruction& op) {
      const Operand&     dst  = op.getDst();
      const RegisterType Type = dst.getRegisterType();

      if (Type == RegisterType::kSampler) {
        m_samplers[dst.getIndex()] = op.getDcl().getTextureType();
        return;
      }

      const Semantic     Semantic = op.getDcl().getSemantic();
      const dakt::string Mask     = maskText(dst.getWriteMask(m_info).raw());

      if (Type == RegisterType::kMiscType) {
        count("declaration", dst.getIndex() == 0U ? "vPos " + Mask : "vFace");
        return;
      }

      const bool bInput = Type == RegisterType::kInput;
      (bInput ? m_inputs : m_outputs)++;
      count(bInput ? "input semantic" : "output semantic",
            text(Semantic.usage) + dakt::to_string(Semantic.index));
      count(bInput ? "input mask" : "output mask", Mask);

      if (dst.isCentroid()) {
        count("declaration", "centroid, " + text(Semantic.usage) + dakt::to_string(Semantic.index));
      }

      if (dst.isPartialPrecision()) {
        count("declaration", "partial precision");
      }
    }

    void destination(const Instruction& op) {
      const Operand&     dst  = op.getDst();
      const RegisterType Type = dst.getRegisterType();

      if (op.hasImm()) {
        m_defined[Type].insert(dst.getIndex());
        return;
      }

      if (op.getOpCode() == OpCode::kTexKill) {
        return;
      }

      if (Type == RegisterType::kTemp) {
        m_temps.insert(dst.getIndex());
      } else {
        count("written register",
              registerText(Type)
                + (Type == RegisterType::kColorOut ? dakt::to_string(dst.getIndex()) : ""));
      }

      count("write mask", maskText(dst.getWriteMask(m_info).raw()));

      if (dst.isSaturated()) {
        count("instruction", "saturate");
      }

      if (dst.isPartialPrecision()) {
        count("instruction", "partial precision");
      }

      if (dst.isCentroid()) {
        count("instruction", "centroid");
      }

      if (dst.getShift() != 0) {
        count("instruction", "result shift");
      }

      if (dst.hasRelativeAddressing()) {
        count("pattern", "indexed output");
      }
    }

    void source(const Instruction& op, uint32t index, uint32t registers) {
      const Operand&     src  = op.getSrc(index);
      const RegisterType Type = src.getRegisterType();
      count("read register", registerText(Type));
      count("source modifier", modifierText(src.getModifier()));

      if (Type == RegisterType::kSampler) {
        m_sampled.insert(src.getIndex());

        if (src.getSwizzle(m_info) != dxbc_spv::util::Swizzle::identity()) {
          count("instruction", "swizzle of a sampler");
        }
      }

      if (Type == RegisterType::kMiscType) {
        count("read register", src.getIndex() == 0U ? "vPos" : "vFace");
      }

      if (!src.hasRelativeAddressing()) {
        for (uint32t i = 0U; i < registers; i++) {
          m_read[Type].insert(src.getIndex() + i);
        }

        return;
      }

      if (Type == RegisterType::kInput) {
        count("pattern", "indexed input");
      }

      const ConstantInfo* pInfo = m_table.findConstantInfo(Type, src.getIndex());
      dakt::string        what  = registerText(Type)
                                  + "["
                                  + dakt::to_string(src.getIndex())
                                  + " + "
                                  + registerText(src.getRelativeAddressingRegisterType())
                                  + "]";

      if (pInfo != nullptr) {
        what += ", "
                + pInfo->name
                + ": first "
                + dakt::to_string(pInfo->index)
                + ", count "
                + dakt::to_string(pInfo->count);
      }

      count("relative addressing", what);
    }

    void finish() {
      for (const RegisterType Type :
           {RegisterType::kConst, RegisterType::kConstInt, RegisterType::kConstBool}) {
        const dakt::string Name = registerText(Type);
        uint64t            set  = 0U;
        uint64t            end  = 0U;

        for (const uint32t Index : m_read[Type]) {
          if (!m_defined[Type].contains(Index)) {
            set++;
            end = Index + 1U;
          }
        }

        value(Name + " registers read that the application sets", set);
        value(Name + " registers, end of the range that the application sets", end);
        value(Name + " registers that the shader defines", m_defined[Type].size());
      }

      value("temporary registers", m_temps.size());
      value("declared samplers", m_samplers.size());
      value("depth of control flow", m_depth);
      value("declared inputs", m_inputs);
      value("declared outputs", m_outputs);

      for (const auto& [Index, Type] : m_samplers) {
        count("sampler type", text(Type));
        count("sampler register", "s" + dakt::to_string(Index) + " " + text(Type));

        if (!m_sampled.contains(Index)) {
          count("sampler type", "declared, not read");
        }
      }

      for (const uint32t Index : m_sampled) {
        if (!m_samplers.contains(Index)) {
          count("sampler type", "read, not declared");
        }
      }
    }
};

void print(const dakt::string& type, Statistics& statistics) {
  dakt::cout << "\n==== " << type << ": " << statistics.shaders << " shaders\n";

  for (const auto& [group, entries] : statistics.counts) {
    dakt::cout << "\n-- " << group << " (occurrences, shaders, first shader)\n";

    dakt::vector<dakt::pair<dakt::string, Count>> sorted(entries.begin(), entries.end());
    dakt::ranges::stable_sort(sorted, dakt::ranges::greater{}, [](const auto& entry) -> uint64t {
      return entry.second.total;
    });

    for (const auto& [what, entry] : sorted) {
      dakt::cout
        << dakt::setw(kColumnWidth)
        << entry.total
        << dakt::setw(kColumnWidth)
        << entry.shaders
        << "  "
        << what
        << "  ("
        << entry.example
        << ")\n";
    }
  }

  dakt::cout
    << "\n-- per shader (shaders with one, smallest, median, largest, shader with the largest)\n";

  for (auto& [what, values] : statistics.distributions) {
    dakt::ranges::sort(values);
    const auto Present =
      dakt::ranges::count_if(values, [](const auto& entry) -> bool { return entry.first != 0U; });
    dakt::cout
      << dakt::setw(kColumnWidth)
      << Present
      << dakt::setw(kColumnWidth)
      << values.front().first
      << dakt::setw(kColumnWidth)
      << values[values.size() / 2U].first
      << dakt::setw(kColumnWidth)
      << values.back().first
      << "  "
      << what
      << "  ("
      << values.back().second
      << ")\n";
  }
}

auto run(const dakt::filesystem::path& folder) -> int {
  dakt::vector<dakt::filesystem::path> files;

  for (const auto& entry : dakt::filesystem::directory_iterator(folder)) {
    if (entry.path().extension() == ".vso" || entry.path().extension() == ".pso") {
      files.push_back(entry.path());
    }
  }

  dakt::ranges::sort(files);

  Statistics vertex;
  Statistics pixel;
  int        invalid = 0;

  for (const auto& path : files) {
    dakt::ifstream             file(path, dakt::ios::binary);
    const dakt::vector<uint8t> Code(dakt::istreambuf_iterator<char>(file), {});
    const bool                 bPixel = path.extension() == ".pso";

    if (!Shader(bPixel ? pixel : vertex, path.stem().string(), Code).run()) {
      dakt::cerr << "invalid: " << path.filename().string() << '\n';
      invalid++;
    }
  }

  dakt::cout << files.size() << " shaders, " << invalid << " invalid\n";
  print("vertex shaders", vertex);
  print("pixel shaders", pixel);
  return invalid == 0 && !files.empty() ? EXIT_SUCCESS : EXIT_FAILURE;
}

auto toStrings(int argc, char** argv) -> dakt::vector<dakt::string> {
  const dakt::span<char*> Pointers(argv, static_cast<usize>(argc));
  return {Pointers.begin(), Pointers.end()};
}

} // namespace

DAKTLIB_END_NAMESPACE_SWVK

auto main(int argc, char** argv) -> int {
  try {
    const dakt::vector<dakt::string> Arguments = dakt::swvk::toStrings(argc, argv);

    if (Arguments.size() == 2U) {
      return dakt::swvk::run(Arguments.back());
    }

    dakt::cerr << "usage: corpus_stats <folder>\n";
  } catch (...) {
    return EXIT_FAILURE;
  }

  return EXIT_FAILURE;
}
