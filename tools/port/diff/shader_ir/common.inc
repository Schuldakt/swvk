// What both halves see: the shader and options to run, and everything that comes out.
#include <cstdint>
#include <string>
#include <vector>
struct Rng {
  uint64_t s;
  uint64_t next() { uint64_t z = (s += 0x9e3779b97f4a7c15ull); z = (z ^ (z >> 30)) * 0xbf58476d1ce4e5b9ull; z = (z ^ (z >> 27)) * 0x94d049bb133111ebull; return z ^ (z >> 31); }
  uint32_t operator()(uint32_t n) { return uint32_t(next() % n); }
  bool chance(uint32_t percent) { return (*this)(100) < percent; }
};
/// Output of a vertex shader
struct Output { uint32_t builtIn, location, component, count, semanticIndex; std::string semantic; };
struct Case {
  std::vector<uint32_t> code; // Bytecode. Empty for a shader that is built from instructions.
  bool     isPs = false;
  bool     fast = false, dynamic = false, swvp = false; // Options of the front end
  uint32_t compileFlags = 0, spirvFlags = 0, maxCbvSize = 65536, builtInOffset = 0, ssboAlignment = 4;
  int32_t  maxCbvCount = -1;
  uint32_t flatInputs = 0;
  bool     findFlatInputs = false; // Take the inputs for flat shading from d3d9_shader_analysis.cpp instead
  std::vector<std::vector<Output>> previous; // Outputs of vertex shaders that the game uses with a pixel shader
  uint32_t variants = 4;  // Number of pipeline states
  uint64_t seed = 0;      // For the pipeline states and for shaders without bytecode
};
struct Result {
  std::string                        error;   // Assertion of upstream
  std::vector<uint8_t>               sm3;     // Serialized output of the front end
  std::vector<uint8_t>               lowered; // The same after the pass of d3d9_shader.cpp
  std::vector<uint8_t>               ir;      // What the shader object stores
  std::vector<uint64_t>              info;    // Create info, metadata and layout
  std::vector<Output>                outputs; // The outputs again, for the next stage
  uint32_t                           flatInputs = 0;
  std::string                        names;   // Semantic names, debug name
  std::vector<std::vector<uint32_t>> modules; // SPIR-V without state, dumped, and for each state
};
