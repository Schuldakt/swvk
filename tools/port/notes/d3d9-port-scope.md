---
name: d3d9-port-scope
description: "Decisions (2026-12-24) on what to port from upstream DXVK for the D3D9-only SWVK rebuild, what to drop, and commit policy"
metadata:
  node_type: memory
  type: project
  originSessionId: 8e9b86cc-0672-46f2-a8ff-79aeabfcb623
  modified: 2026-12-25T07:26:21.399Z
---

The user asked for a full port of the DXVK D3D9 path into swtor-vk. Upstream clone is at
~/Desktop/Repos/dxvk (master 104cf5c7, submodules initialized). Order: util → vulkan →
spirv → wsi → dxvk → d3d9, leaves first, one file at a time with a green build.

Decided on 2026-12-24:
- **Drop:** OpenVR/OpenXR (dxvk_openvr, dxvk_openxr, include/openvr); d3d9_bridge (D3D8 only),
  d3d9_on_12, d3d9_interop; d3d9_swvp_emu (software vertex processing emulation).
- **Keep:** HUD (dxvk/hud + d3d9_hud). Useful for checking stutter.
- **dxbc-spirv** (upstream subproject with the sm3 parser that replaced dxso): **port it** like the
  rest of DXVK, file by file, modernized. It is not vendored.
- **No commits.** Leave all work uncommitted for the user to review.

**Why:** SWTOR is D3D9-only with hardware vertex processing and no VR; the user wants the whole
stack under the project's own style rules.

**How to apply:** don't create placeholder files for the dropped pieces, and remove existing
placeholders (e.g. src/swtor-vk/openvr.cxx) only after telling the user. Never `git commit`
during the port unless the user changes this.
