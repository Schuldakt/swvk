"""Plants errors in the port one at a time, and checks that the comparison with upstream finds them.

usage: python -I tools/port/d3d9/diff_swapchain/mutate.py [sessions [seed]]
ONLY=14,15 selects errors by their number.
Run run.sh first: it builds the objects that this reuses. BUILD and DXVK_DIR as for run.sh.
"""
import os, shutil, subprocess, sys

SC, DS = 'swapchain.cxx', 'device_swapchain.cxx'
MUTATIONS = [
    (SC, 'parameters.BackBufferCount = dakt::max(parameters.BackBufferCount, 1U);', ''),
    (SC, 'parameters.BackBufferFormat = D3DFMT_X8R8G8B8;', 'parameters.BackBufferFormat = D3DFMT_A8R8G8B8;'),
    (SC, 'parameters.BackBufferHeight = Size.height;', 'parameters.BackBufferHeight = Size.width;'),
    (SC, 'if (m_present_params.SwapEffect == D3DSWAPEFFECT_COPY) {', 'if (m_present_params.SwapEffect == D3DSWAPEFFECT_FLIP) {'),
    (SC, 'const usize RotatingBufferCount = m_back_buffers.size() - (hasExtraFrontBuffer() ? 1U : 0U);', 'const usize RotatingBufferCount = m_back_buffers.size();'),
    (SC, 'for (usize i = 1U; i < RotatingBufferCount; i++) {', 'for (usize i = 1U; i + 1U < RotatingBufferCount; i++) {'),
    (SC, '  if (hasExtraFrontBuffer()) {\n    // We never', '  if (false) {\n    // We never'),
    (SC, 'if (parent()->isDeviceLost()) [[unlikely]] {\n    return D3DERR_DEVICELOST;\n  }\n\n  // If we have', 'if (false) {\n    return D3DERR_DEVICELOST;\n  }\n\n  // If we have'),
    (SC, 'parent()->setMostRecentlyUsedSwapChain(*this);', ''),
    (SC, 'if (iBackBuffer >= m_present_params.BackBufferCount) [[unlikely]] {', 'if (iBackBuffer > m_present_params.BackBufferCount) [[unlikely]] {'),
    (SC, 'parent()->incrementLosableCounter();\n    }\n  } catch', '}\n  } catch'),
    (SC, 'backBuffer->clearContainer();', ''),
    (SC, '.usage              = D3DUSAGE_RENDERTARGET,', '.usage              = 0U,'),
    (SC, 'if (!bRedValid && !bBlueValid && !bGreenValid) [[unlikely]] {', 'if (!bRedValid || !bBlueValid || !bGreenValid) [[unlikely]] {'),
    (SC, 'if (iStep >= kMaxStep) {', 'if (iStep > kMaxStep) {'),
    (SC, 'if (ramp.front() >= ramp.back()) {', 'if (ramp.front() > ramp.back()) {'),
    (SC, 'if (bWasFullscreen && !bStays) {', 'if (false) {'),
    (SC, 'wsi::updateFullscreenWindow(m_monitor, m_window, true);', ''),
    (SC, 'parent()->notifyFullscreen(Window, false);', ''),
    (SC, 'hookWindowProc(m_window, *this);', ''),
    (SC, 'return !parent()->hasBehaviorFlag(D3DCREATE_NOWINDOWCHANGES);', 'return true;'),
    (SC, 'rect.bottom = rect.top + static_cast<LONG>(m_present_params.BackBufferHeight);', ''),
    (SC, 'dakt::ignore = restoreDisplayMode();', ''),
    (SC, '.RefreshRate      = parameters.FullScreen_RefreshRateInHz,', '.RefreshRate      = 0U,'),
    (SC, 'wsi::restoreWindowState(Window, m_window_state, false);', 'wsi::restoreWindowState(Window, m_window_state, true);'),
    (SC, 'riid == __uuidof(IDirect3DSwapChain9Ex) && parent()->isExtended()', 'riid == __uuidof(IDirect3DSwapChain9Ex)'),
    (SC, '|| srcTexture.getExtent()', '&& srcTexture.getExtent()'),
    (SC, 'm_window                     = parameters.hDeviceWindow;', ''),
    (DS, 'm_implicit_swapchain->destroyBackBuffers();', ''),
    (DS, 'm_auto_depth_stencil = nullptr;', ''),
    (DS, 'm_in_scene = false;', ''),
    (DS, 'm_cursor.resetCursor();', ''),
    (DS, 'if (!isExtended()) {\n      m_device_lost_state = D3D9DeviceLostState::kNotReset;\n    }', ''),
    (DS, 'm_device_lost_state = D3D9DeviceLostState::kOk;', ''),
    (DS, 'Remaining != 0U && !isExtended()', 'Remaining > 1U && !isExtended()'),
    (DS, 'if (isExtended()) {\n    m_state.viewport.MinZ = fMinZ;\n    m_state.viewport.MaxZ = fMaxZ;\n  }', ''),
    (DS, 'states, autoDepthStencil, m_device', 'states, true, m_device'),
    (DS, 'setDefaultTextureStages(*m_state.textureStages);', ''),
    (DS, 'setDefaultSamplerStates(*m_state.samplerStates);', ''),
    (DS, 'm_state.streamFreq.fill(1U);', ''),
    (DS, 'SetClipPlane(i, kNoPlane.data());', ''),
    (DS, 'SetIndices(nullptr);', ''),
    (DS, 'SetStreamSource(i, nullptr, 0U, 0U);', ''),
    (DS, 'setStateTexture(i, nullptr);', ''),
    (DS, 'if (pPresentationParameters->Windowed\n      == FALSE\n      ||', 'if ('),
    (DS, 'incrementLosableCounter();\n\n    *pSwapChain', '*pSwapChain'),
    (DS, 'm_implicit_swapchain->invalidate(pPresentationParameters->hDeviceWindow);', ''),
    (DS, 'm_recent_swapchain = m_implicit_swapchain.ptr();\n  }\n}', 'm_recent_swapchain = nullptr;\n  }\n}'),
    (DS, '|| yHotSpot\n      >= Extent.height', ''),
    (DS, '|| m_implicit_swapchain->getPresentParameters().Windowed\n    != FALSE;', ';'),
    (DS, 'cursor.clearCursor = false;', ''),
    (DS, 'if (maxLatency > kHighestValue) [[unlikely]] {', 'if (maxLatency > kMaxFrameLatency) [[unlikely]] {'),
    (DS, '(parameters.BackBufferWidth == 0U || parameters.BackBufferHeight == 0U)', 'parameters.BackBufferWidth == 0U'),
    (DS, '.discard            = (parameters.Flags & D3DPRESENTFLAG_DISCARD_DEPTHSTENCIL) != 0U,', '.discard            = false,'),
    (DS, 'SetDepthStencilSurface(m_auto_depth_stencil.ptr());', ''),
    (DS, 'SetRenderTarget(0U, m_implicit_swapchain->getBackBuffer(0U));', ''),
]

def main():
    here = os.path.dirname(os.path.abspath(__file__))
    arguments = sys.argv[1:] or ['60', '1']
    missed = []
    for i, (name, old, new) in enumerate(MUTATIONS):
        if os.environ.get('ONLY') and str(i) not in os.environ['ONLY'].split(','):
            continue
        env = dict(os.environ, MUTATE=repr((name, old, new)), CHECK='1', STOP='1', LIMIT='100')
        try:
            r = subprocess.run([os.environ.get('BASH_EXE') or shutil.which('bash'), os.path.join(here, 'run.sh').replace('\\', '/'), *arguments], env=env, capture_output=True, text=True, errors='replace', timeout=300)
        except subprocess.TimeoutExpired:
            print(f'{i:2} {name[:-4]:16} {old.strip().splitlines()[0][:70]:70} found: hangs', flush=True)
            continue
        out = r.stdout.strip().splitlines()
        if 'not found' in r.stderr or 'error:' in r.stderr or 'error:' in r.stdout:
            state = 'BROKEN ' + (r.stderr or r.stdout).strip()[:200]
        elif r.returncode == 0:
            state = 'missed'
        else:
            state = 'found: ' + (out[0][:110] if out else 'crash')
        if not state.startswith('found'):
            missed.append(i)
        print(f'{i:2} {name[:-4]:16} {old.strip().splitlines()[0][:70]:70} {state}', flush=True)
    print(f'{len(MUTATIONS) - len(missed)} of {len(MUTATIONS)} found')

main()
