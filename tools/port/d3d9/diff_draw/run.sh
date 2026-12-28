#!/usr/bin/env bash
# Compares the draws of the Direct3D 9 device with the unmodified upstream sources: DrawPrimitive, DrawIndexedPrimitive,
# their UP forms, Clear and ProcessVertices. The programs are those of diff_state, built with DIFF_DRAW: random calls
# change every state, and in between both devices draw. Compared are, besides what diff_state compares, each command
# with its arguments, and at every draw everything that the backend would use: render targets, buffers with
# their contents, constant buffers, push data, specialization constants, views, samplers and shaders. Windows only.
#
# Left out, because upstream is wrong there; the program counts them:
#   - scissor rectangles that do not touch the viewport, and clears that would leave the viewport or a target
#   - levels of a texture as a target together with other targets
#   - a last texture stage that writes to the temporary register, and modifiers on the result
#   - targets with the format R32F, where the port leaves the anisotropy to the application (see d3d9_device_draw_test)
#   - copies of dynamic buffers in system memory for instances, or that end behind the buffer and do not start at its first vertex
#
# Expected differences in samplers, on purpose: the option for anisotropic filtering is the least value in the port and the only
# one in upstream; the port filters textures without mips if the application asks, but not cube maps; it has one more bias for strong anisotropy.
# up_context.inl changes upstream's samplers to what the port has to create, and the program counts them.
#
# usage: as diff_state/run.sh, with the same variables
HERE="$(cd "$(dirname "$0")" && pwd -W)"
R="$(cd "$HERE/../../../.." && pwd -W)"
export EXTRA="-DDIFF_DRAW $EXTRA" OUT="${OUT:-$R/${BUILD:-build-d3d9}/diff_draw}"
exec "$HERE/../diff_state/run.sh" "$@"
