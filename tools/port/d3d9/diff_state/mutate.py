"""Plants errors in the port, one at a time, and reports which of them the comparison of the states finds.

usage: python -I tools/port/d3d9/diff_state/mutate.py [sessions [part of a name]]
Needs Git Bash as bash.exe, and the objects of an earlier run.sh (BUILD as there).
"""
import concurrent.futures, os, re, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
D, S, B, C, Q = 'device_state.cxx', 'state.cxx', 'stateblock.cxx', 'constant_buffer.cxx', 'query.cxx'
MUTATIONS = [
    ('render state: flag of the depth bias', D, 'return kDepthBias;', 'return kFog;'),
    ('render state: flag of the alpha reference', D, 'case D3DRS_ALPHAREF               : return kPushDataShared;', 'case D3DRS_ALPHAREF: return kPushDataVs;'),
    ('render state: flag of the blend state', D, 'return kBlendState;', 'return {kBlendState, kFramebuffer};'),
    ('render state: redundant values', D, 'if (value != dwOldValue) [[likely]] {', 'if (true) {'),
    ('render state: color write toggles', D, 'updateAnyColorWrites(0U);', ';'),
    ('render state: stencil toggles', D, 'case D3DRS_STENCILENABLE:\n      if (bToggled)', 'case D3DRS_STENCILENABLE:\n      if (true)'),
    ('render state: hazards of depth writes', D, 'isEnabled(m_state.renderStates[D3DRS_ZENABLE]))) {', 'false)) {'),
    ('render state: valid states', D, 'State >= D3DRS_ZENABLE', 'State >= 8U'),
    ('render state: readable states', D, 'state <= D3DRS_BLENDOPALPHA', 'state < D3DRS_BLENDOPALPHA'),
    ('hack: RESZ on every vendor', D, 'if (bAmd && value == kResolveZ)', 'if (value == kResolveZ)'),
    ('hack: RESZ sample mode', D, 'VK_RESOLVE_MODE_SAMPLE_ZERO_BIT,', 'VK_RESOLVE_MODE_AVERAGE_BIT,'),
    ('hack: ATOC off', D, 'isValue(value, D3D9Format::kATOC) || isValue(value, D3D9Format::kUnknown)', 'isValue(value, D3D9Format::kATOC)'),
    ('hack: ATOC of AMD', D, 'isValue(states[D3DRS_POINTSIZE], D3D9Format::kA2M1)', 'isValue(states[D3DRS_POINTSIZE], D3D9Format::kA2M0)'),
    ('hack: CENT on Intel', D, '!isVendor(VendorId, SwvkGpuVendor::kIntel) && isValue(value, D3D9Format::kCENT)', 'isValue(value, D3D9Format::kCENT)'),
    ('hack: INST', D, 'if (bAmd && isValue(value, D3D9Format::kINST))', 'if (false)'),
    ('hack: NVDB framebuffer', D, 'if (isZTestEnabled()) {', 'if (!isZTestEnabled()) {'),
    ('hack: NVDB state', D, 'if (state == D3DRS_ADAPTIVETESS_X) {\n    m_nvdb', 'if (true) {\n    m_nvdb'),
    ('blend factor: order of the channels', D, '.r = Component(kRedShift)', '.r = Component(0U)'),
    ('stencil reference: mask', D, 'kReferenceMask = 0xFFU', 'kReferenceMask = 0x7FU'),
    ('point size: scale', D, 'kScale = 8.0F', 'kScale = 16.0F'),
    ('sampler state: sRGB of a bound texture', D, 'type == D3DSAMP_SRGBTEXTURE &&', 'type == D3DSAMP_ELEMENTINDEX &&'),
    ('sampler state: GET1', D, 'fetch4SamplerState &= ~Bit;', 'fetch4SamplerState &= Bit;'),
    ('sampler state: Fetch4 needs point filtering', D, '== D3DTEXF_POINT;', '== D3DTEXF_LINEAR;'),
    ('texture stage: clamped stage', D, 'caps::kTextureStageCount - 1U);', 'caps::kTextureStageCount - 2U);'),
    ('texture stage: flag of the coordinates', D, 'case kTexCoordIndex        : return kFfVertexData;', 'case kTexCoordIndex: return kFfPixelShader;'),
    ('texture stage: projection', D, 'm_texture_slot_tracking.projected &= ~Bit;', ';'),
    ('texture: FF shader for a missing texture', D, 'if (bIsNull && sampler < caps::kMaxTexturesPs)', 'if (sampler < caps::kMaxTexturesPs)'),
    ('texture: cube map sampler', D, 'isCube(pOld) != isCube(pNew) ||', ''),
    ('texture: mip map sampler', D, '|| hasMultipleMips(pOld) != hasMultipleMips(pNew)', ''),
    ('texture: border color', D, 'if (bFormatChanged && samplerUsesBorderColor(sampler))', 'if (false)'),
    ('texture: type mask', D, 'const uint32t     Offset    = sampler * 2U;', 'const uint32t Offset = sampler;'),
    ('texture: depth compare', D, 'tracking.depth             ^= Bit;', 'tracking.depth |= Bit;'),
    ('texture: upload', D, 'pTexture->needsAnyUpload()', 'pTexture->needsMipGen()'),
    ('texture: usage of the old one', D, 'getUsage(pOld) | getUsage(pNew)', 'getUsage(pNew)'),
    ('hazards: mip levels', D, 'if (surface.getMipLevel() != 0U)', 'if (false)'),
    ('hazards: kept without sampling', D, 'if (!bSampled && (bWritten || (OldHazards & Bit) == 0U)) [[unlikely]] {\n        continue;', 'if (!bSampled) {\n        continue;'),
    ('hazards: read-only depth', D, 'if (bSampled && bWritten) [[unlikely]] {\n      tracking.unresolvableHazardDs', 'if (bSampled) {\n      tracking.unresolvableHazardDs'),
    ('render target: viewport', D, 'm_dirty.set(kFfViewport, kPointScale, kViewportScissor);\n    m_state.viewport = Viewport;', 'm_dirty.set(kFfViewport, kViewportScissor);\n    m_state.viewport = Viewport;'),
    ('render target: alpha swizzle', D, 'if (OldAlphaSwizzle != m_rt_slot_tracking.hasAlphaSwizzle)', 'if (false)'),
    ('render target: flush hint', D, 'index == 0U ? GpuFlushType::kImplicitStrongHint', 'index != 0U ? GpuFlushType::kImplicitStrongHint'),
    ('render target: alpha precision', D, 'k16Bit = 0x8U', 'k16Bit = 0x9U'),
    ('render target: other device', D, 'pSurface != nullptr && pSurface->parent() != this', 'false'),
    ('render target: sample mask', D, '> D3DMULTISAMPLE_NONMASKABLE;', '>= D3DMULTISAMPLE_NONMASKABLE;'),
    ('render target: automatic mip maps', D, 'if (pTexture->isAutomaticMip())', 'if (false)'),
    ('depth surface: bias scale', D, 'm_depth_bias_scale = fScale;', ';'),
    ('depth surface: usage', D, 'pSurface != nullptr && !pSurface->getCommonTexture()->isDepthStencil()', 'false'),
    ('transform: fog after a projection', D, 'if (index == getTransformIndex(D3DTS_PROJECTION)) {\n    m_dirty.set(kFog);', 'if (false) {\n    m_dirty.set(kFog);'),
    ('transform: order of a product', D, 'm_state.transforms[Index] * convertMatrix(value)', 'convertMatrix(value) * m_state.transforms[Index]'),
    ('viewport: empty depth range', D, 'kMinDepthRange = 0.001F', 'kMinDepthRange = 0.002F'),
    ('scissor: flag', D, 'm_state.scissorRect = *pRect;\n\n  m_dirty.set(kViewportScissor);', 'm_state.scissorRect = *pRect;'),
    ('clip plane: disabled ones', D, 'if (bChanged && (m_state', 'if (bChanged || (m_state'),
    ('clip plane: capped index', D, 'const uint32t Index = dakt::min(uint32t{index}, caps::kMaxClipPlanes - 1U);', 'const uint32t Index = uint32t{index} % caps::kMaxClipPlanes;'),
    ('clip planes: packing', D, 'plane != D3D9ClipPlane()) {', 'true) {'),
    ('material: flag', D, '*m_state.material = *pMaterial;\n  m_dirty.set(kFfVertexData);', '*m_state.material = *pMaterial;'),
    ('light: disabled ones', D, 'if (light.isEnabled) {\n    m_dirty', 'if (true) {\n    m_dirty'),
    ('light: enable without a value', D, 'light.isValid   = true;\n  light.isEnabled = bEnable;', 'light.isEnabled = bEnable;'),
    ('light: reported value', D, 'kEnabled = 128', 'kEnabled = 1'),
    ('clip status', D, 'm_state.clipStatus = *pClipStatus;', ';'),
    ('palette', D, 'm_state.texturePaletteNumber = paletteNumber;', ';'),
    ('software vertex processing', D, 'return bSoftware != FALSE ? D3DERR_INVALIDCALL : D3D_OK;', 'return D3D_OK;'),
    ('patches', D, 'm_state.nPatchSegments = nSegments;', 'm_state.nPatchSegments = -nSegments;'),
    ('declaration: fixed-function data', D, '|| pNew->getTexcoordMask()\n      != pOld->getTexcoordMask()', ''),
    ('declaration: transformed vertices', D, 'bindFfUbershader(D3D9ShaderType::kVertexShader);\n    }\n  }\n\n  m_dirty.set(kInputLayout, kFog);', '}\n  }\n\n  m_dirty.set(kInputLayout, kFog);'),
    ('FVF: 0', D, 'if (fvf == 0U) {\n    return D3D_OK;', 'if (fvf == 0U) {\n    return D3DERR_INVALIDCALL;'),
    ('stream: range of a bound buffer', D, 'binding.offset != offsetInBytes || binding.stride != stride', 'binding.offset != offsetInBytes'),
    ('stream: offset behind the end', D, 'const UINT uiOffset = dakt::min(binding.offset, binding.length);', 'const UINT uiOffset = binding.offset;'),
    ('stream: upload', D, 'if (buffer.needsUpload())', 'if (!buffer.needsUpload())'),
    ('stream frequency: first stream', D, '(bIndexed || streamNumber == 0U)', 'bIndexed'),
    ('stream frequency: input layout', D, '((uiOldSetting | setting) & D3DSTREAMSOURCE_INSTANCEDATA) != 0U', '(setting & D3DSTREAMSOURCE_INSTANCEDATA) != 0U'),
    ('indices: null', D, 'if (pBuffer != nullptr) {\n    bindIndices();', 'if (true) {\n    bindIndices();'),
    ('indices: type', D, 'decodeIndexType(buffer.desc().format)', 'VK_INDEX_TYPE_UINT16'),
    ('shader: number of defined constants', D, 'constants.floatCount > caps::kMaxFloatConstantsVs', 'constants.floatCount > caps::kMaxFloatConstantsVs + 1U'),
    ('shader: integers in 2.0', D, '(version.major == 2U && version.minor != 0U)', 'version.major == 2U'),
    ('shader: versions', D, 'case 3U: return version.minor == 0U;', 'case 3U: return true;'),
    ('shader: output of a failed vertex shader', D, '// CreateVertexShader does not init the return ptr unlike CreatePixelShader', 'initReturnPtr(ppShader);'),
    ('shader: flat shading', D, 'Analysis.getFlatShadingMask()}', '0U}'),
    ('shader: compile when bound', D, 'if (object->needsCompile()) [[unlikely]] {', 'if (false) {'),
    ('shader: constant layout', D, 'constants.dirty || pOldLayout != pNewLayout;', 'true;'),
    ('shader: input layout of a vertex shader', D, 'bindFfUbershader(D3D9ShaderType::kVertexShader);\n  }\n\n  m_dirty.set(kInputLayout, kFog);', 'bindFfUbershader(D3D9ShaderType::kVertexShader);\n  }\n\n  m_dirty.set(kInputLayout);'),
    ('shader: model of a pixel shader', D, 'm_spec_data.setPsShaderModel(0U);', ';'),
    ('shader: hazards of other targets', D, 'bSamplersChange || OldMasks.rtMask != NewMasks.rtMask', 'bSamplersChange'),
    ('constants: limit', D, 'return caps::kMaxFloatConstantsVs;', 'return caps::kMaxFloatConstantsVs - 1U;'),
    ('constants: errors above the limit', D, 'count <= kCount - startRegister', 'true'),
    ('constants: used floats', D, 'startRegister < constants.shaderConstantsInfo.floatCount', 'startRegister <= constants.shaderConstantsInfo.floatCount'),
    ('constants: used integers', D, 'startRegister < constants.shaderConstantsInfo.intCount', 'true'),
    ('constants: highest float', D, 'dakt::max(constants.changedFloatCount, startRegister + Count)', 'dakt::max(constants.changedFloatCount, startRegister)'),
    ('constants: booleans', D, '((Bits >> i) & 1U) != 0U ? TRUE', '((Bits >> i) & 1U) != 0U ? 2'),
    ('constants: number of indexed ones', D, 'm_push_data.vs.floatCount = static_cast<uint16t>(DynamicFloatCount);', ';'),
    ('constants: NaN', D, 'args.flushNan = m_options', 'args.flushNan = false && m_options'),
    ('constants: integers in the buffer', D, 'memory                 = memory.subspan(Sizes.floatBufferSize);', ';'),
    ('constants: zeroes behind the indexed ones', D, 'alloc(Sizes.floatBufferSize + sizeof(Vector4))', 'alloc(Sizes.floatBufferSize)'),
    ('point mode', D, 'm_dirty.set(kSpecializationEntries, kPointScale);', 'm_dirty.set(kSpecializationEntries);'),
    ('fog: z', D, 'Range.wNear == 1.0F && Range.wFar == 1.0F', 'Range.wNear == 1.0F'),
    ('fog: scale', D, 'End != Start ? 1.0F / (End - Start)', 'End != Start ? 1.0F / (Start - End)'),
    ('initial flags', D, 'kDepthBounds,\n              kPointScale,', 'kDepthBounds,'),
    ('initial depth bias', D, 'm_depth_bias_scale                                  = 1.0F;', ';'),
    ('query: type for the vertex cache', D, 'SwvkGpuVendor::kNvidia);\n}\n\nauto STDMETHODCALLTYPE D3D9DeviceEx::CreateQuery', 'SwvkGpuVendor::kAmd);\n}\n\nauto STDMETHODCALLTYPE D3D9DeviceEx::CreateQuery'),
    ('query: flush of an event', D, 'considerFlush(GpuFlushType::kImplicitStrongHint);\n    }\n  } else if', 'considerFlush(GpuFlushType::kImplicitWeakHint);\n    }\n  } else if'),
    ('query: flush of a stalling event', D, 'if (query.isStalling()) {\n      executeFlush(false);', 'if (false) {\n      executeFlush(false);'),
    ('query: implicit end', Q, 'Issue(D3DISSUE_END);', ';'),
    ('query: begin twice', Q, 'if (m_state == D3D9QueryState::kBegun && isEndable())', 'if (false)'),
    ('query: missing begin', Q, 'if (m_state != D3D9QueryState::kBegun && isBeginnable())', 'if (false)'),
    ('query: pending end', Q, 'if (m_reset_counter.load() != 0U)', 'if (false)'),
    ('query: disjoint', Q, 'queryData[0].value < queryData[1].value', 'queryData[0].value > queryData[1].value'),
    ('query: frequency', Q, 'kNanosecondsPerSecond / limits.timestampPeriod', 'kNanosecondsPerSecond * limits.timestampPeriod'),
    ('query: cached event', Q, '*static_cast<bool*>(data) = true;', '*static_cast<BOOL*>(data) = TRUE;'),
    ('query: lost device', Q, 'bFlush ? D3DERR_DEVICELOST : S_FALSE', 'D3DERR_DEVICELOST'),
    ('query: stall threshold', Q, 'kStallThreshold  = 16U', 'kStallThreshold = 17U'),
    ('query: flush while begun', Q, '&& m_state != D3D9QueryState::kBegun) {', ') {'),
    ('query: failed one', Q, '|| Status == SwvkGpuQueryStatus::kFailed', ''),
    ('constant buffer: alignment', C, 'limits.minUniformBufferOffsetAlignment,', ''),
    ('constant buffer: size', C, 'kMiscSize           = VkDeviceSize{64U}', 'kMiscSize = VkDeviceSize{128U}'),
    ('constant buffer: end', C, 'if (m_offset + Size > m_size)', 'if (m_offset + Size >= m_size)'),
    ('constant buffer: growing upload', C, 'offset + size - m_stream_command->offset;', 'm_stream_command->size;'),
    ('constant buffer: new memory of the copy', C, 'if (cDiscard) {', 'if (false) {'),
    ('constant buffer: cached memory', C, 'case D3D9ConstantBufferIndex::kVsClipPlanes:\n', ''),
    ('constant buffer: reset with the chunk', 'device.cxx', 'buffer.resetStreamCommand();', ';'),
    ('state block, pixel: render states', B, '  D3DRS_FOGSTART,\n', ''),
    ('state block, pixel: sampler states', B, '  D3DSAMP_SRGBTEXTURE,\n', ''),
    ('state block, pixel: constants', B, 'm_captures.psConsts.iConsts.setAll();', ';'),
    ('state block, pixel: stages', B, 'm_captures.textureStages.setAll();', ';'),
    ('state block, vertex: render states', B, '  D3DRS_CULLMODE,\n', ''),
    ('state block, vertex: sampler states', B, 'set(D3DSAMP_DMAPOFFSET, true)', 'set(D3DSAMP_ELEMENTINDEX, true)'),
    ('state block, vertex: lights', B, 'm_captures.addLightEnable(i);', ';'),
    ('state block, vertex: frequencies', B, 'm_captures.streamFreq.setAll();', ';'),
    ('state block, all: transforms', B, 'm_captures.transforms.setAll();', ';'),
    ('state block, all: material', B, 'D3D9CapturedStateFlag::kTransforms,\n                       D3D9CapturedStateFlag::kMaterial', 'D3D9CapturedStateFlag::kTransforms'),
    ('state block, all: textures', B, 'm_captures.textures.setAll();', ';'),
    ('state block, recorded: scissor', B, 'm_captures.flags.set(D3D9CapturedStateFlag::kScissorRect);', ';'),
    ('state block, recorded: light', B, 'if (enable) {\n    state.isValid = true;', 'if (true) {\n    state.isValid = true;'),
    ('state block: capture of a stream offset', B, 'copyStates(*this, *m_device_state, false);', 'copyStates(*this, *m_device_state, true);'),
    ('state block: declaration null', B, ' && m_state.vertexDecl != nullptr', ''),
    ('state block: order', B, 'copyArrays(target, source, withStreamOffset);\n', ''),
    ('state block: while recording', B, 'if (parent()->shouldRecord()) [[unlikely]] {', 'if (false) {'),
    ('state block: booleans', B, 'target.setPixelBoolBitfield(0U, Mask, constants.bConsts[0]);', ';'),
    ('state block: counter', D, '*ppSB = m_recorder.ref();\n  incrementLosableCounter();', '*ppSB = m_recorder.ref();'),
    ('defaults: render states', S, '{.state = D3DRS_LOCALVIEWER, .value = TRUE}', '{.state = D3DRS_LOCALVIEWER, .value = FALSE}'),
    ('defaults: stages', S, 'Set(kTexCoordIndex, i);', 'Set(kTexCoordIndex, 0U);'),
    ('defaults: samplers', S, 'state[D3DSAMP_MAXANISOTROPY] = 1U;', 'state[D3DSAMP_MAXANISOTROPY] = 0U;'),
]


def squeeze(text):
    """A pattern for the code that ignores how it is formatted."""
    return r'\s*'.join(re.escape(t) for t in re.findall(r'\w+|[^\w\s]', text))


def run(mutation):
    name, file, old, new = mutation
    source = open(f'{HERE}/../../../../src/d3d9/{file}', encoding='utf-8').read()
    found = re.search(squeeze(old), source)
    if not found:
        return name, 'NOT FOUND', ''
    env = dict(os.environ, MUTATE=repr((file, found.group(0), new)))
    bash = os.environ.get('BASH_EXE') or shutil.which('bash')
    result = subprocess.run([bash, f'{HERE}/run.sh', *(sys.argv[1:2] or ['300'])], env=env, capture_output=True, text=True, errors='replace')
    lines = result.stdout.strip().split('\n')
    if ' mismatches' not in lines[-1]:
        return name, 'found (crash)' if 'error:' not in result.stdout + result.stderr else 'DOES NOT COMPILE', result.stderr[-300:]
    return (name, 'not found by the comparison', '') if lines[-1].endswith(' 0 mismatches') else (name, 'found', lines[0])


chosen = [m for m in MUTATIONS if len(sys.argv) < 3 or sys.argv[2] in m[0]]
count = 0
with concurrent.futures.ThreadPoolExecutor(6) as pool:
    for name, result, detail in pool.map(run, chosen):
        count += result.startswith('found')
        print(f'{result:30} {name}   {detail}', flush=True)
print(f'{count} of {len(chosen)} errors found')
