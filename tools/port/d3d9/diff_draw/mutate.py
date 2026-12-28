"""Plants errors in the draws of the port, one at a time, and reports which of them the comparison finds.

usage: python -I tools/port/d3d9/diff_draw/mutate.py [sessions [part of a name]]
Needs Git Bash as bash.exe (or BASH_EXE), and the objects of an earlier run.sh (BUILD as there).
"""
import concurrent.futures, os, re, shutil, subprocess, sys

HERE = os.path.dirname(os.path.abspath(__file__))
W, B, F = 'device_draw.cxx', 'device_bind.cxx', 'device_fixed_function.cxx'
MUTATIONS = [
    ('clear: count without rectangles', W, 'if (count == 0U && pRects != nullptr)', 'if (count == 0U)'),
    ('clear: framebuffer first', W, 'const auto Lock = lockDevice();\n  bindFramebuffer();', 'const auto Lock = lockDevice();'),
    ('clear: depth without a surface', W, 'if (m_state.depthStencil == nullptr && (flags & kDepthStencil) != 0U)', 'if (false)'),
    ('clear: scissor', W, 'area = intersect(area, m_state.scissorRect);', ''),
    ('clear: aspects of the format', W, 'aspects &=\n      lookupFormatInfo(', 'aspects |= 0U & lookupFormatInfo('),
    ('clear: stencil value', W, 'dakt::bit_cast<uint32t>(z), stencil,', 'dakt::bit_cast<uint32t>(z), stencil & 0xFFU,'),
    ('clear: first rectangle covers all', W, 'Rects.empty() || contains(toRect(Rects.front()), area)', 'Rects.empty()'),
    ('clear: sRGB', W, 'surface.getRenderTargetView(bSrgb)', 'surface.getRenderTargetView(false)'),
    ('clear: mip maps', W, 'if (surface.getCommonTexture()->isAutomaticMip())', 'if (false)'),
    ('clear: lenient size', W, 'm_options.lenientClear ? kLenientAlignment', 'm_options.lenientClear ? 1U'),
    ('clear: read-only view', W, 'pDepth->getDepthStencilView(true)', 'pDepth->getDepthStencilView(false)'),
    ('draw: no primitives', W, 'if (primitiveCount == 0U) [[unlikely]] {\n    return D3D_OK;', 'if (primitiveCount == 0U) [[unlikely]] {\n    return D3DERR_INVALIDCALL;'),
    ('draw: first vertex', W, '.firstVertex   = range.firstVertex,', '.firstVertex = 0U,'),
    ('draw: no vertices', W, 'primCount == 0U || numVertices == 0U', 'primCount == 0U'),
    ('draw: instances', W, '.instanceCount = getInstanceCount(),', '.instanceCount = 1U,'),
    ('draw: unused instances', W, '(m_ia_state.streamsInstanced & m_ia_state.streamsUsed)\n              == 0U', 'false'),
    ('draw: base vertex', W, '.vertexOffset  = range.baseVertex,', '.vertexOffset = 0,'),
    ('UP: stride', W, 'cStride      = vertexStreamZeroStride', 'cStride = m_state.vertexDecl->getSize(0U)'),
    ('UP: size of the last vertex', W, 'dakt::max(declSize, stride)', 'stride'),
    ('UP: unbind the stream', W, 'context->draw(dakt::span(&Draw, 1U));\n    context->bindVertexBuffer(0U, SwvkBufferSlice(), 0U);', 'context->draw(dakt::span(&Draw, 1U));'),
    ('UP: state of the stream', W, 'binding.vertexBuffer             = nullptr;', ''),
    ('UP indexed: first vertex', W, 'minVertexIndex + numVertices,', 'numVertices,'),
    ('UP indexed: instances', W, '.instanceCount = bInstanced ? cInstanceCount : 1U,', '.instanceCount = cInstanceCount,'),
    ('UP indexed: state of the indices', W, 'm_state.indices = nullptr;\n  return', 'return'),
    ('UP indexed: format', W, 'cIndexType     = decodeIndexType(IndexFormat)', 'cIndexType = VK_INDEX_TYPE_UINT16'),
    ('UP buffer: large data', W, 'if (size > kUpBufferSize) {', 'if (false) {'),
    ('UP buffer: start again', W, 'm_up_buffer_offset + AlignedSize > kUpBufferSize', 'm_up_buffer_offset + AlignedSize >= kUpBufferSize'),
    ('UP buffer: new memory', W, 'm_up_buffer_map_ptr = slice->mapPtr();', ''),
    ('UP buffer: alignment', W, 'm_up_buffer_offset += AlignedSize;', 'm_up_buffer_offset += size;'),
    ('per draw: all streams', W, 'UsedStreams == m_vb_slot_tracking.uploadPerDraw', '(UsedStreams & m_vb_slot_tracking.uploadPerDraw) != 0U'),
    ('per draw: indices', W, 'pIndices->doPerDrawUpload()', 'false'),
    ('per draw: base vertex', W, 'range.baseVertex = static_cast<int32t>(0U - range.firstVertex);', 'range.baseVertex = 0;'),
    ('per draw: first vertex', W, '} else {\n      range.firstVertex = 0U;', '} else {'),
    ('per draw: first index', W, 'indices     = Memory.subspan(Offset);', 'indices = Memory;'),
    ('per draw: dirty streams', W, 'm_dirty.set(kVertexBuffers);', ''),
    ('per draw: dirty indices', W, 'm_dirty.set(kIndexBuffer);', ''),
    ('per draw: stride of the copy', W, 'cStride = copy.elementSize', 'cStride = copy.stride'),
    ('per draw: last vertex', W, 'dakt::min(uint64t{result.elementSize}, Remainder)', '0U'),
    ('order: textures of the fixed function', W, 'if (!useProgrammablePs() && m_dirty.test(kFfPixelShader))', 'if (m_dirty.test(kFfPixelShader))'),
    ('barrier: depth', W, '(m_texture_slot_tracking.unresolvableHazardRt | m_texture_slot_tracking.unresolvableHazardDs)', '(m_texture_slot_tracking.unresolvableHazardRt)'),
    ('upload: used streams', W, 'm_vb_slot_tracking.needsUpload & m_state.vertexDecl->getStreamMask()', 'uint32t{m_vb_slot_tracking.needsUpload}'),
    ('upload: indices', W, 'm_state.indices->getCommonBuffer().needsUpload()) [[unlikely]] {', 'false) {'),
    ('upload: mip maps', W, 'm_texture_slot_tracking.needsMipGen & usedTextures', 'm_texture_slot_tracking.needsMipGen & 0U'),
    ('samplers: without a texture', W, 'm_texture_slot_tracking.samplerStateDirty & m_texture_slot_tracking.bound & usedSamplers', 'm_texture_slot_tracking.samplerStateDirty & usedSamplers'),
    ('textures: only used ones', W, 'm_texture_slot_tracking.textureDirty & usedSamplers', 'uint32t{m_texture_slot_tracking.textureDirty}'),
    ('booleans: mask of the vertex shader', W, 'getConstantSet(D3D9ShaderType::kVertexShader).shaderConstantsInfo.boolMask', '0xFFFFU'),
    ('booleans: mask of the pixel shader', W, 'getConstantSet(D3D9ShaderType::kPixelShader).shaderConstantsInfo.boolMask', '0xFFFFU'),
    ('specialization: projection', W, 'tracking.projected & usedTextures', 'tracking.projected'),
    ('specialization: missing textures', W, 'Unused                    = ~usedTextures', 'Unused = 0U'),
    ('specialization: Fetch4 of the fixed function', W, 'useProgrammablePs() ? tracking.fetch4 : 0U', 'tracking.fetch4'),
    ('specialization: vertex textures', W, 'm_spec_data.setVsSamplers(Unused,', 'm_spec_data.setVsSamplers(0U,'),
    ('points', W, 'updatePointMode(primitiveType == D3DPT_POINTLIST);', 'updatePointMode(false);'),
    ('barrier: stages', B, 'VK_PIPELINE_STAGE_EARLY_FRAGMENT_TESTS_BIT | VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;', 'VK_PIPELINE_STAGE_LATE_FRAGMENT_TESTS_BIT;'),
    ('barrier: layout', B, 'usage.layout = cLayout;', ''),
    ('barrier: usage', B, 'if (cLayout == VK_IMAGE_LAYOUT_ATTACHMENT_FEEDBACK_LOOP_OPTIMAL_EXT)', 'if (true)'),
    ('barrier: once for each image', B, 'if (texture.markTransitionedToHazardLayout())', 'if (texture.hasBeenTransitionedToHazardLayout())'),
    ('barrier: bind the targets again', B, 'm_dirty.set(kFramebuffer);\n  }', '}'),
    ('targets: aspects of the feedback loop', B, 'result |= VK_IMAGE_ASPECT_DEPTH_BIT;', 'result |= VK_IMAGE_ASPECT_STENCIL_BIT;'),
    ('targets: 1x1 target', B, '!bHasTarget || canIgnoreRenderTarget(renderArea)', '!bHasTarget'),
    ('targets: number for the 1x1 target', B, '== 1\n         && ((psShaderMasks()', '>= 1 && ((psShaderMasks()'),
    ('targets: larger depth buffer', B, 'Extent.width >= renderArea.width && Extent.height >= renderArea.height', 'Extent.width == renderArea.width && Extent.height == renderArea.height'),
    ('targets: samples of the depth buffer', B, '&& Samples == samples)', ')'),
    ('targets: read-only depth', B, 'pDepth->getDepthStencilView(!bReadOnly)', 'pDepth->getDepthStencilView(true)'),
    ('targets: read-only after a loop', B, '&& !texture.hasBeenTransitionedToHazardLayout();', ';'),
    ('targets: read-only without a test', B, '(!isEnabled(m_state.renderStates[D3DRS_ZENABLE])\n                                 ||', '(false ||'),
    ('targets: other sizes', B, 'if (Extent.width\n        != renderArea.width', 'if (false'),
    ('targets: skip those only read', B, 'if (!canSkipRenderTarget(i))', 'if (true)'),
    ('targets: sRGB', B, 'surface.getRenderTargetView(bSrgb)', 'surface.getRenderTargetView(false)'),
    ('viewport: pixel center', B, 'kPixelCenter     = 0.5F', 'kPixelCenter = 0.0F'),
    ('viewport: flipped', B, '-static_cast<float>(viewport.Height)', 'static_cast<float>(viewport.Height)'),
    ('viewport: depth bias', B, 'viewport.MinZ >= kUnbiasedDepth', 'viewport.MinZ > kUnbiasedDepth + 0.2F'),
    ('viewport: scissor', B, 'if (isEnabled(m_state.renderStates[D3DRS_SCISSORTESTENABLE])) {', 'if (false) {'),
    ('viewport: scissor inside', B, 'dakt::min(Last.x, int32t{scissor.right})', 'int32t{scissor.right}'),
    ('samples: mask', B, 'm_valid_sample_mask\n                        ?', 'true ?'),
    ('samples: coverage', B, 'state.setAlphaToCoverage(m_atoc_enabled);', ''),
    ('blend: separate alpha', B, 'isEnabled(states[D3DRS_SEPARATEALPHABLENDENABLE])', 'true'),
    ('blend: alpha factors', B, 'decodeBlendFactor(Alpha.dst, true)', 'decodeBlendFactor(Alpha.dst, false)'),
    ('blend: both factors', B, 'fixupBlendState(result);', ''),
    ('blend: write masks', B, 'states[colorWriteIndex(i)] & kAllComponents', 'states[D3DRS_COLORWRITEENABLE] & kAllComponents'),
    ('blend: missing alpha', B, 'if ((cAlphaMasks & (1U << i)) != 0U)', 'if (false)'),
    ('depth: test', B, 'state.setDepthTest(isEnabled(states[D3DRS_ZENABLE]));', 'state.setDepthTest(true);'),
    ('depth: compare', B, 'states[D3DRS_ZFUNC]', 'states[D3DRS_STENCILFUNC]'),
    ('stencil: two sides', B, 'isEnabled(states[D3DRS_TWOSIDEDSTENCILMODE])', 'false'),
    ('stencil: back pass', B, '.pass      = D3DRS_CCW_STENCILPASS', '.pass = D3DRS_STENCILPASS'),
    ('stencil: mask', B, 'result.setCompareMask(static_cast<uint8t>(states[D3DRS_STENCILMASK]));', 'result.setCompareMask(0xFFU);'),
    ('rasterizer: flat', B, 'states[D3DRS_SHADEMODE] == D3DSHADE_FLAT', 'false'),
    ('rasterizer: samples', B, '? 0U : VK_SAMPLE_COUNT_1_BIT', '? 0U : 0U'),
    ('rasterizer: cull', B, 'states[D3DRS_CULLMODE]', 'states[D3DRS_FILLMODE]'),
    ('bias: scale', B, '* m_depth_bias_scale', ''),
    ('bias: slope', B, 'states[D3DRS_SLOPESCALEDEPTHBIAS]', 'states[D3DRS_DEPTHBIAS]'),
    ('alpha test: off', B, 'm_alpha_test_enabled\n      ?', 'true ?'),
    ('alpha test: dirty', B, 'if (m_spec_data.setAlphaCompareOp(Compare)) {\n    m_dirty.set(kSpecializationEntries);', 'if (m_spec_data.setAlphaCompareOp(Compare)) {'),
    ('depth bounds: off', B, 'if (m_nvdb_enabled) {', 'if (false) {'),
    ('depth bounds: order', B, 'if (bounds.maxDepthBounds < bounds.minDepthBounds) {', 'if (false) {'),
    ('layout: transformed vertices', B, 'Usage == SemanticUsage::kPositionT ? SemanticUsage::kPosition : Usage', 'Usage'),
    ('layout: last element wins', B, 'if (Index.has_value()) {', 'if (Index.has_value() && result[*Index] == nullptr) {'),
    ('layout: missing input', B, '.format   = VK_FORMAT_R32G32B32A32_SFLOAT,', '.format = VK_FORMAT_R32G32B32_SFLOAT,'),
    ('layout: extent', B, 'dakt::max(extent, Attribute.offset + Size)', 'Attribute.offset + Size'),
    ('layout: divisor', B, 'uiFrequency & kDivisorMask', '1U'),
    ('layout: rate of missing data', B, '.inputRate = VK_VERTEX_INPUT_RATE_INSTANCE,\n     .divisor   = 0U,', '.inputRate = VK_VERTEX_INPUT_RATE_VERTEX, .divisor = 0U,'),
    ('layout: feedback of used streams', B, 'm_ia_state.streamsUsed      = Layout.streamMask;', ''),
    ('layout: signature', B, 'useProgrammableVs() ? m_state.vertexShader->getCommonShader().getInputSignature()', 'm_state.vertexShader != nullptr ? m_state.vertexShader->getCommonShader().getInputSignature()'),
    ('push data: fixed vertex shader', B, 'Push(kPushDataFfvs, m_push_data.ffvs);', ''),
    ('push data: flags', B, 'm_dirty.clr(kPushDataShared, kPushDataVs, kPushDataFfvs, kPushDataFfps);', 'm_dirty.clr(kPushDataShared, kPushDataVs, kPushDataFfvs);'),
    ('stages: bump matrix', B, 'Get(kBumpEnvMat00), Get(kBumpEnvMat10)', 'Get(kBumpEnvMat00), Get(kBumpEnvMat01)'),
    ('stages: constant', B, 'dakt::to_underlying(kConstant)', 'dakt::to_underlying(kResultArg)'),
    ('sampler: cube', B, 'texture.isCube      = pTexture->isCube();', ''),
    ('sampler: seams', B, '!options.seamlessCubes', 'options.seamlessCubes'),
    ('sampler: compare', B, 'texture.isDepth = (m_texture_slot_tracking.depth & (1U << sampler)) != 0U;', ''),
    ('sampler: one level', B, 'key.setLodRange(0.0F, 1.0F, 0.0F);', 'key.setLodRange(0.0F, 0.0F, 0.0F);'),
    ('sampler: anisotropy', B, 'state.minFilter == D3DTEXF_ANISOTROPIC ? state.maxAnisotropy', 'true ? state.maxAnisotropy'),
    ('sampler: forced anisotropy', B, '!texture.isVolume && state.minFilter > D3DTEXF_POINT && state.mipLodBias >= 0.0F', '!texture.isVolume && state.mipLodBias >= 0.0F'),
    ('sampler: bias option', B, 'state.mipLodBias + options.samplerLodBias', 'state.mipLodBias'),
    ('sampler: negative bias', B, 'if (options.clampNegativeLodBias) {', 'if (false) {'),
    ('sampler: anisotropy without mips', B, 'key.setAniso(texture.isCube ? 0U : anisotropy);', ''),
    ('sampler: anisotropy without mips for cubes', B, 'texture.isCube ? 0U : anisotropy', 'anisotropy'),
    ('sampler: forced anisotropy without mips', B, 'texture.isCube ? 0U : anisotropy', 'texture.isCube ? 0U : dakt::max(anisotropy, texture.minAnisotropy)'),
    ('sampler: bias from another anisotropy', B, 'kLeastBiasedAnisotropy = 8U', 'kLeastBiasedAnisotropy = 9U'),
    ('sampler: bias replaces the others', B, 'lodBias += options.anisotropyLodBias', 'lodBias = options.anisotropyLodBias'),
    ('sampler: volume textures', B, 'texture.isVolume    = pTexture->isVolume();', ''),
    ('sampler: flag for volume textures', 'device_state.cxx', '|| isVolume(pOld) != isVolume(pNew)', ''),
    ('sampler: anisotropy of volume textures', B, 'if (!texture.isVolume && state.minFilter', 'if (state.minFilter'),
    ('sampler: border color', B, 'key.setBorderColor(dakt::bit_cast<VkClearColorValue>(unpackColor(state.borderColor)));', ''),
    ('sampler: view of the border color', B, 'if (texture.view != nullptr) {', 'if (false) {'),
    ('sampler: sRGB view', B, 'pTexture->getSampleView((state[D3DSAMP_SRGBTEXTURE] & 1U) != 0U)', 'pTexture->getSampleView(false)'),
    ('texture: sRGB', B, 'm_bound_textures[Sampler]->getSampleView(bSrgb)', 'm_bound_textures[Sampler]->getSampleView(false)'),
    ('texture: unbind', B, 'if (Inactive != 0U) {', 'if (false) {'),
    ('texture: flags', B, 'textureDirty &= ~usedMask;', 'textureDirty = 0U;'),
    ('sampler: flags', B, 'samplerStateDirty &= ~mask;', 'samplerStateDirty = 0U;'),
    ('fixed vertices: blending without weights', F, 'dwBlend == D3DVBF_0WEIGHTS\n                                           ? bIndexed', 'false ? bIndexed'),
    ('fixed vertices: tweening', F, 'dwBlend == D3DVBF_TWEENING', 'false'),
    ('fixed vertices: viewport', F, 'm_dirty.test(kFfViewport) || m_ff_z_test != isZTestEnabled()', 'm_dirty.test(kFfViewport)'),
    ('fixed vertices: depth test', F, 'm_ff_z_test ? 1.0F : 0.0F', '1.0F'),
    ('fixed vertices: blend matrices', F, 'worldMatrixState(i)', 'worldMatrixState(0U)'),
    ('fixed vertices: flag of the matrices', F, 'm_dirty.test(kFfVertexBlend) &&', ''),
    ('fixed vertices: offset', F, '-static_cast<float>(viewport.X)', 'static_cast<float>(viewport.X)'),
    ('fixed vertices: normal matrix', F, 'tryInverse(WorldView)', 'tryInverse(view)'),
    ('fixed vertices: texture matrices', F, 'getTransformIndex(D3DTS_TEXTURE0) + i', 'getTransformIndex(D3DTS_TEXTURE0)'),
    ('fixed vertices: type of lights', F, '&& Type\n        <= D3DLIGHT_DIRECTIONAL', ''),
    ('fixed vertices: lights without lighting', F, 'bLighting ? lightCount : uint8t{0U}', 'lightCount'),
    ('fixed vertices: lighting', F, 'isEnabled(states[D3DRS_LIGHTING]) && !data.vertexHasPositionT', 'isEnabled(states[D3DRS_LIGHTING])'),
    ('fixed vertices: color sources', F, 'data.vertexHasColor1 ? D3DMCS_COLOR2', 'data.vertexHasColor0 ? D3DMCS_COLOR2'),
    ('fixed vertices: emissive source', F, 'states[D3DRS_EMISSIVEMATERIALSOURCE] & sources', 'states[D3DRS_AMBIENTMATERIALSOURCE] & sources'),
    ('fixed vertices: coordinate flags', F, '(dwIndex & kTciMask) >> kTciOffset', '0U'),
    ('fixed vertices: transform flags', F, '& ~D3DTTFF_PROJECTED', ''),
    ('fixed vertices: clipping', F, 'data.vertexClipping = isEnabled(states[D3DRS_CLIPPLANEENABLE]);', ''),
    ('stages: missing texture', F, 'm_bound_textures[count] == nullptr && readsTexture(ColorOp, getColorArgs(stage))', 'false'),
    ('stages: discarded color', F, 'if (hasRenderTargetBound(0U)) [[likely]] {', 'if (true) {'),
    ('stages: dot product keeps color', F, '== D3DTOP_DOTPRODUCT3) {\n      return false;', '== D3DTOP_DOTPRODUCT3) {'),
    ('stages: bump maps keep color', F, 'if (isBumpMap(getOp(m_state.textureStages[stage], kColorOp))) {', 'if (false) {'),
    ('stages: first alpha', F, 'ops.alphaArgs = {0U, D3DTA_DIFFUSE, 0U};', ''),
    ('stages: result of the last', F, 'if (stage + 1U == stageCount) {', 'if (false) {'),
    ('stages: textures of bump maps', F, 'textures |= target;\n', ''),
    ('stages: premodulate', F, 'if (premodulate && result.test(kUsesCurrent)) {', 'if (false) {'),
    ('stages: textures of blend operations', F, 'op == D3DTOP_BLENDTEXTUREALPHAPM ||', ''),
    ('stages: hazards', F, 'updateActiveHazardsRt(Previous | Textures);', ''),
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
    result = subprocess.run([bash, f'{HERE}/run.sh', *(sys.argv[1:2] or ['150'])], env=env, capture_output=True, text=True, errors='replace')
    lines = result.stdout.strip().split('\n')
    if ' mismatches' not in lines[-1]:
        return name, 'DOES NOT COMPILE' if 'error:' in result.stdout + result.stderr else 'found (crash)', result.stderr[-300:]
    return (name, 'not found by the comparison', '') if lines[-1].endswith(' 0 mismatches') else (name, 'found', '')


chosen = [m for m in MUTATIONS if len(sys.argv) < 3 or sys.argv[2] in m[0]]
count = 0
with concurrent.futures.ThreadPoolExecutor(6) as pool:
    for name, result, detail in pool.map(run, chosen):
        count += result.startswith('found')
        print(f'{result:30} {name}   {detail}', flush=True)
print(f'{count} of {len(chosen)} errors found')
