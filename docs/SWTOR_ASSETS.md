# SWTOR asset dump

What the owner's dump of the game's asset files holds, what was removed from it, and what its
textures say about the renderer. Counted on 2026-12-25.

`swtor_assets_dump/` is copyrighted game data. It is ignored by git and absent on other machines
and on CI. Rules for using it are those of `swtor_shader_dump/`: file names, counts, sizes, header
fields and statistics may go into tracked files, pixel data and other file contents may not, and
anything that reads the folder skips when it is missing. The dump is from game version 3133.1.1
(`resources/version.txt`).

## Inventory

| | Files | Bytes | Folders |
| --- | --- | --- | --- |
| Before | 828,281 | 116,124,770,217 | 17,291 |
| Deleted | 316,493 | 33,382,731,940 | 11,592 |
| After | 511,788 | 82,742,038,277 | 5,699 |

| Folder in `resources/` | Files before | Bytes before | Files after | Bytes after |
| --- | --- | --- | --- | --- |
| `art/` | 488,955 | 74,698,240,713 | 350,474 | 66,339,723,680 |
| `world/` | 63,250 | 14,087,551,362 | 62,976 | 14,065,079,182 |
| `en-us/` | 14,937 | 11,539,396,835 | 196 | 9,915,576 |
| `anim/` | 124,981 | 6,371,549,841 | 77 | 2,417,276 |
| `bnk2/` | 3,357 | 5,816,942,905 | 0 | 0 |
| `gfx/` | 98,469 | 2,331,071,775 | 98,001 | 2,316,468,961 |
| `systemgenerated/` | 13,005 | 1,008,885,422 | 0 | 0 |
| `gamedata/` | 21,092 | 184,643,694 | 0 | 0 |
| `alien/` | 100 | 76,079,539 | 0 | 0 |
| files directly in it | 3 | 8,053,745 | 2 | 8,044,053 |
| `server/` | 24 | 1,434,986 | 0 | 0 |
| `engine/` | 53 | 615,670 | 10 | 91,912 |
| `guixml/` | 54 | 298,992 | 52 | 297,637 |
| `input/` | 1 | 4,738 | 0 | 0 |

By files, `.dds` and `.tex` are 79 % of what is left; by bytes, `.dds` alone is 93 %.

## What was kept and what was deleted

A Direct3D 9 layer sees textures, buffers, shaders and states, never the game's files. Kept: the
textures, and every file type that ties textures to shaders, blend modes, alpha test or sampler
states. Deletion went by an explicit list of extensions, only for regular files whose resolved
folder is inside the dump. A second inventory afterwards has the same files with the same sizes
for every kept extension. The deleted files can only come back by extracting them from the game
again.

### Kept (counts are identical before and after)

| Extension | Files | Bytes | What it is |
| --- | --- | --- | --- |
| `.dds` | 317,513 | 76,896,961,226 | Textures |
| `.tex` | 87,161 | 35,048,987 | XML next to a texture: min/mag/mip filter, address modes, LOD bias, compression |
| `.prt` | 37,841 | 53,118,312 | Particle specification, text: blend factors, texture, depth bias |
| `.mat` | 27,480 | 85,486,171 | Material, XML: shader name, alpha mode, alpha test value, two-sided, textures and shader parameters |
| `.fxspec` | 23,158 | 1,863,032,322 | Effect specification, UTF-16 XML: projected textures, blend modes, sorting, the particles it starts |
| `.dat` | 17,387 | 3,774,385,543 | Ambiguous: binary area and room files of the world (17,278) and text character specifications (109). They place meshes and effects; some name textures (water, sky, projected textures) |
| `.xml` | 894 | 25,741,648 | Ambiguous: mixed. Garment palettes that feed shader constants, editor window layouts with `textureFilter` and `skipTextureAlphaTest`, but also animation metadata, interface profiles and credits |
| `.mag` | 300 | 162,601 | Character specification, text: names the mesh and its materials |
| `.emt` | 52 | 57,414 | Environment blend material, XML: textures and blend parameters |
| `.dep` | 1 | 8,043,814 | Ambiguous: one binary file of number pairs and lists, probably the asset dependency table (hashes) |
| `.txt` | 1 | 239 | `version.txt`: the game build the dump comes from |
| **Total** | **511,788** | **82,742,038,277** | |

### Deleted

| Extension | Files | Bytes | What it is |
| --- | --- | --- | --- |
| `.gr2` | 135,771 | 8,342,443,382 | Meshes: BioWare's own `GAWB` container, two files are real Granny. The game turns them into vertex and index buffers before Direct3D sees them |
| `.jba` | 91,124 | 5,693,793,581 | Animation clips (`JAWB`) that the Morpheme networks play |
| `.epp` | 21,032 | 183,129,404 | Gameplay appearance triggers, XML: start an effect or animation by name; no textures or render states |
| `.mph` | 18,671 | 603,515,384 | Morpheme animation networks (`MAWB`) |
| `.amx` | 15,209 | 72,012,068 | Metadata of the Morpheme networks (`AMX`) |
| `.node` | 10,801 | 581,010,487 | Game object prototypes (`PROT`) |
| `.stb` | 6,019 | 82,014,151 | Localized text |
| `.fxe` | 4,485 | 2,529,204,707 | Facial animation for speech (FaceFX) |
| `.acb` | 4,436 | 9,359,678,612 | Speech audio archives (Wwise sounds) |
| `.wem` | 2,409 | 2,782,044,712 | Streamed audio (Wwise) |
| `.clo` | 2,277 | 16,299,708 | Cloth simulation set-up (`OLCB`) |
| none | 1,203 | 18,027,074 | Compiled scripts (`SCPT`), only in `systemgenerated/compilednative` |
| `.bkt` | 997 | 401,287,800 | Game object database (`PBUK`) |
| `.bnk` | 849 | 2,669,561,521 | Sound banks (Wwise) |
| `.gfx` | 462 | 13,359,629 | Interface layouts (Scaleform); the textures they use are separate `.dds` files |
| `.dyc` | 375 | 102,797 | Character part lists: skeleton and part macros, no materials |
| `.not` | 274 | 22,472,180 | Map notes |
| `.svy` | 59 | 1,500,248 | Player survey questions |
| `.fxa` | 22 | 1,191,868 | FaceFX actors |
| `.swf` | 6 | 1,243,185 | Flash interface movies and fonts |
| `.info` | 2 | 7,591,361 | Indexes of the prototypes and buckets |
| `.tbl` | 2 | 243,118 | Data tables: character specifications and effect hue colors |
| `.lst` | 2 | 1,355 | Lists of the editor windows |
| `.gom` | 1 | 930,204 | Game object model definitions |
| `.list` | 1 | 38,496 | Script index |
| `.manifest` | 1 | 14,042 | List of the text tables |
| `.rul` | 1 | 13,578 | Rules for which outfit part hides which |
| `.lod` | 1 | 2,550 | Screen size thresholds for mesh levels of detail |
| `.ini` | 1 | 4,738 | Developer key bindings |
| **Total** | **316,493** | **33,382,731,940** | |

The first four bytes of every deleted file were compared per extension before deleting; no file
was a texture under another name. None of the types other than `.gr2` that could be searched as text
names a texture, a material or a `D3D` constant (`.jba`, `.mph`, `.stb`, `.fxe`, `.node`, `.bkt`
and the audio types were checked by header and by samples only).

### Questions for the owner

These were kept because it was not clear that they are useless:

- `.dat` (17,387 files, 3.8 GB): placement of objects in the world. Useful only to work out which
  textures one area loads, and the meshes that would link the two are deleted.
- `.fxspec` (23,158 files, 1.9 GB): in a sample of 1,200, about a third project a texture and carry
  a blend mode. The rest only start particles, sounds and lights.
- `.xml` (894) and `global.dep` (1): small. The palettes and the editor window layouts have some
  use, the animation metadata, credits and interface profiles have none.

## Textures

All 317,513 `.dds` files, from their headers. "Full" means a mip chain down to 1x1, "partial" more
than one level but fewer, "none" a single level.

### Formats

"Memory" is what all levels take in the stored format, which is also their size in video memory
apart from alignment.

| Format | Files | Share | File MiB | Memory MiB | Full mips | Partial | None |
| --- | --- | --- | --- | --- | --- | --- | --- |
| DXT5 | 196,332 | 61.83 % | 58,511.2 | 58,487.2 | 132,065 | 18 | 64,249 |
| DXT1 | 98,927 | 31.16 % | 8,998.0 | 8,985.9 | 40,275 | 0 | 58,652 |
| X8R8G8B8 | 21,407 | 6.74 % | 5,707.6 | 5,705.0 | 309 | 0 | 21,098 |
| A8R8G8B8 | 784 | 0.25 % | 94.4 | 94.3 | 54 | 0 | 730 |
| BC7 | 39 | 0.01 % | 22.8 | 22.8 | 39 | 0 | 0 |
| DXT3 | 21 | 0.01 % | 0.5 | 0.5 | 20 | 0 | 1 |

How they map to Vulkan (`convertFormatUnfixed` in `src/d3d9/format.cxx`):

| Format | Vulkan format | sRGB view | Notes |
| --- | --- | --- | --- |
| DXT5 | `VK_FORMAT_BC3_UNORM_BLOCK` | yes | needs `textureCompressionBC` |
| DXT1 | `VK_FORMAT_BC1_RGBA_UNORM_BLOCK` | yes | needs `textureCompressionBC` |
| DXT3 | `VK_FORMAT_BC2_UNORM_BLOCK` | yes | needs `textureCompressionBC` |
| X8R8G8B8 | `VK_FORMAT_B8G8R8A8_UNORM` | yes | alpha reads as one through the swizzle |
| A8R8G8B8 | `VK_FORMAT_B8G8R8A8_UNORM` | yes | |
| BC7 | none | | not a Direct3D 9 format, see "Anomalies" |

The table covers every Direct3D 9 format in the dump. `textureCompressionBC` is optional in Vulkan
and already marked as required in `src/swtor-vk/device_info.cxx`. No texture needs a conversion
shader. There are no ATI1, ATI2, 16-bit, luminance, bump or floating-point textures; formats like
that can still reach the layer for render targets and textures the game creates itself.

### Dimensions

| Pixels | Files | File MiB | Full mips | Partial | None |
| --- | --- | --- | --- | --- | --- |
| 1 | 72 | 0.0 | 72 | 0 | 0 |
| 2 | 38 | 0.0 | 36 | 0 | 2 |
| 4 | 518 | 0.1 | 511 | 0 | 7 |
| 8 | 360 | 0.1 | 356 | 0 | 4 |
| 9-15 | 2 | 0.0 | 0 | 0 | 2 |
| 16 | 4,375 | 2.0 | 4,321 | 0 | 54 |
| 17-31 | 83 | 0.1 | 6 | 0 | 77 |
| 32 | 26,799 | 84.7 | 25,893 | 0 | 906 |
| 33-63 | 68,433 | 155.0 | 14 | 0 | 68,419 |
| 64 | 29,814 | 140.3 | 29,472 | 0 | 342 |
| 65-127 | 5,590 | 57.2 | 23 | 0 | 5,567 |
| 128 | 24,127 | 429.3 | 24,005 | 0 | 122 |
| 129-255 | 1,406 | 36.7 | 8 | 0 | 1,398 |
| 256 | 74,366 | 8,189.7 | 31,854 | 0 | 42,512 |
| 257-511 | 21,316 | 1,502.7 | 102 | 0 | 21,214 |
| 512 | 29,922 | 8,766.1 | 29,862 | 1 | 59 |
| 513-1023 | 155 | 45.8 | 16 | 17 | 122 |
| 1024 | 24,145 | 26,603.7 | 20,440 | 0 | 3,705 |
| 1025-2047 | 192 | 158.4 | 10 | 0 | 182 |
| 2048 | 5,713 | 26,171.2 | 5,677 | 0 | 36 |
| 2049-4095 | 1 | 10.1 | 1 | 0 | 0 |
| 4096 | 83 | 981.3 | 83 | 0 | 0 |

| Kind | Files | File MiB | Formats |
| --- | --- | --- | --- |
| both sides a power of two | 220,326 | 71,367.8 | DXT5 136,812, DXT1 61,274, X8R8G8B8 21,407, A8R8G8B8 780, BC7 33, 1 more |
| not a power of two | 97,184 | 1,966.7 | DXT5 59,520, DXT1 37,653, BC7 6, A8R8G8B8 4, DXT3 1 |
| not a power of two, with mips | 198 | 47.0 | DXT5 113, DXT1 79, BC7 6 |
| not square | 25,776 | 4,387.3 | DXT5 14,980, DXT1 10,014, X8R8G8B8 481, A8R8G8B8 289, BC7 10, 1 more |
| block-compressed, side not a multiple of 4 | 253 | 9.0 | DXT5 152, DXT1 101 |

- Of the 253 block-compressed textures with a side that is not a multiple of 4, 121 are at most
  4 pixels large. Of the other 132, 18 are 400x583 codex pictures and about half are narrow ramps
  such as 16x1.
- The largest files are 21.3 MiB: 4096x4096 DXT5 with 13 levels. 83 textures have a side of 4096.

### Mip chains

"Scene" is `resources/art`, "maps" is `resources/world` (minimaps and area maps), "interface" is
everything else.

| Use | Format | Largest side | Files | Full mips | Partial | None |
| --- | --- | --- | --- | --- | --- | --- |
| interface | A8R8G8B8 | 257 to 1024 | 4 | 0 | 0 | 4 |
| interface | DXT1 | up to 64 | 23,154 | 0 | 0 | 23,154 |
| interface | DXT1 | 65 to 256 | 3,098 | 2 | 0 | 3,096 |
| interface | DXT1 | 257 to 1024 | 11,276 | 53 | 0 | 11,223 |
| interface | DXT1 | over 1024 | 108 | 2 | 0 | 106 |
| interface | DXT3 | up to 64 | 1 | 0 | 0 | 1 |
| interface | DXT5 | up to 64 | 45,643 | 16 | 0 | 45,627 |
| interface | DXT5 | 65 to 256 | 4,423 | 169 | 0 | 4,254 |
| interface | DXT5 | 257 to 1024 | 10,347 | 124 | 17 | 10,206 |
| interface | DXT5 | over 1024 | 109 | 3 | 0 | 106 |
| interface | X8R8G8B8 | 257 to 1024 | 1 | 0 | 0 | 1 |
| maps | BC7 | 65 to 256 | 16 | 16 | 0 | 0 |
| maps | BC7 | 257 to 1024 | 22 | 22 | 0 | 0 |
| maps | BC7 | over 1024 | 1 | 1 | 0 | 0 |
| maps | DXT1 | up to 64 | 2 | 0 | 0 | 2 |
| maps | DXT1 | 65 to 256 | 20,932 | 0 | 0 | 20,932 |
| maps | DXT1 | 257 to 1024 | 63 | 0 | 0 | 63 |
| maps | DXT5 | 65 to 256 | 480 | 0 | 0 | 480 |
| maps | DXT5 | 257 to 1024 | 3,378 | 0 | 0 | 3,378 |
| maps | X8R8G8B8 | 65 to 256 | 20,673 | 0 | 0 | 20,673 |
| maps | X8R8G8B8 | 257 to 1024 | 131 | 0 | 0 | 131 |
| scene | A8R8G8B8 | up to 64 | 710 | 32 | 0 | 678 |
| scene | A8R8G8B8 | 65 to 256 | 57 | 11 | 0 | 46 |
| scene | A8R8G8B8 | 257 to 1024 | 12 | 11 | 0 | 1 |
| scene | A8R8G8B8 | over 1024 | 1 | 0 | 0 | 1 |
| scene | DXT1 | up to 64 | 14,512 | 14,490 | 0 | 22 |
| scene | DXT1 | 65 to 256 | 12,358 | 12,330 | 0 | 28 |
| scene | DXT1 | 257 to 1024 | 12,370 | 12,345 | 0 | 25 |
| scene | DXT1 | over 1024 | 1,054 | 1,053 | 0 | 1 |
| scene | DXT3 | up to 64 | 11 | 11 | 0 | 0 |
| scene | DXT3 | 65 to 256 | 8 | 8 | 0 | 0 |
| scene | DXT3 | 257 to 1024 | 1 | 1 | 0 | 0 |
| scene | DXT5 | up to 64 | 45,884 | 45,825 | 0 | 59 |
| scene | DXT5 | 65 to 256 | 43,420 | 43,353 | 0 | 67 |
| scene | DXT5 | 257 to 1024 | 37,932 | 37,863 | 1 | 68 |
| scene | DXT5 | over 1024 | 4,716 | 4,712 | 0 | 4 |
| scene | X8R8G8B8 | up to 64 | 577 | 307 | 0 | 270 |
| scene | X8R8G8B8 | 65 to 256 | 24 | 1 | 0 | 23 |
| scene | X8R8G8B8 | 257 to 1024 | 1 | 1 | 0 | 0 |

- Scene textures have full chains almost without exception. Of the 56,087 with a side over 256,
  100 have a single level; among them are 2048x2048 color and normal maps of one character
  (`bms_malgus_a03`) and the galaxy map's sky.
- Interface textures and maps have no mips, apart from a few hundred.
- 18 chains are partial and stop at a largest side of 2.

### Cube maps and volume textures

| Shape | Format | Size | Mips | Files |
| --- | --- | --- | --- | --- |
| cube | DXT1 | 512x512 | 10 | 490 |
| volume | A8R8G8B8 | 32x32x32 | 1 | 412 |
| cube | DXT1 | 64x64 | 7 | 410 |
| cube | DXT1 | 16x16 | 5 | 79 |
| volume | DXT5 | 512x512x2 | 10 | 3 |
| cube | A8R8G8B8 | 16x16 | 5 | 1 |
| cube | DXT1 | 128x128 | 8 | 1 |
| cube | DXT1 | 256x256 | 9 | 1 |

The cube maps are environment maps (`art/environmentmaps`), all with six faces and full chains. The
412 volumes are color grading tables (`art/colorcubes`), 32x32x32 without mips. The three DXT5
volumes are water surfaces (`art/water/surface_map_*`): 512x512 with two slices and ten levels.

### Small copies

86,476 textures (1.0 GB) are named `<name>.tiny.dds` and sit next to `<name>.dds`. Nearly all have
an eighth of its side length, that is, they equal its chain from the fourth level on in size.

| Side of the texture / side of its copy | Pairs | Formats of the copy |
| --- | --- | --- |
| 8 | 84,741 | DXT5 64,610, DXT1 19,776, X8R8G8B8 307, A8R8G8B8 38, DXT3 10 |
| 16 | 1,328 | DXT5 1,148, DXT1 180 |
| 32 | 156 | DXT1 88, DXT5 67, A8R8G8B8 1 |
| 4 | 119 | DXT5 73, DXT1 46 |
| 2 | 62 | DXT5 45, DXT1 16, X8R8G8B8 1 |
| 1 | 47 | DXT1 32, DXT5 15 |

All but 51 of the 85,790 scene textures of 128 pixels and up have one. It looks like the game shows the
small copy first and replaces it when the full texture is loaded. That has not been checked at
run time.

### Kinds of textures by name

The last part of a name tells the use. The meanings come from the parameters that materials
(`.mat`) assign them to: `_d` `DiffuseMap`, `_n` `RotationMap1` (normal map), `_s` `GlossMap`,
`_m` `PaletteMaskMap`, `_h` `PaletteMap`. `_r` are map images in `world/areas`.

| Suffix | Files | File MiB | Full mips | Partial | None | Formats |
| --- | --- | --- | --- | --- | --- | --- |
| (none) | 106,781 | 4,256.2 | 7,930 | 17 | 98,834 | DXT5 64,500, DXT1 40,928, A8R8G8B8 726, X8R8G8B8 598, DXT3 21, 1 more |
| _d | 46,718 | 19,647.5 | 46,657 | 0 | 61 | DXT5 25,790, DXT1 20,905, A8R8G8B8 21, X8R8G8B8 2 |
| _r | 45,691 | 9,808.1 | 31 | 0 | 45,660 | DXT1 20,995, X8R8G8B8 20,804, DXT5 3,860, BC7 31, A8R8G8B8 1 |
| _n | 41,955 | 21,923.5 | 41,936 | 0 | 19 | DXT5 41,832, DXT1 118, A8R8G8B8 5 |
| _s | 40,094 | 6,076.7 | 40,089 | 1 | 4 | DXT5 39,123, DXT1 966, A8R8G8B8 5 |
| _m | 16,702 | 3,404.1 | 16,700 | 0 | 2 | DXT1 14,647, DXT5 2,055 |
| _h | 16,262 | 7,465.3 | 16,259 | 0 | 3 | DXT5 16,261, DXT1 1 |
| _u | 932 | 157.3 | 930 | 0 | 2 | DXT5 932 |
| _f | 878 | 153.3 | 874 | 0 | 4 | DXT5 876, DXT1 2 |
| _p | 386 | 188.5 | 384 | 0 | 2 | DXT5 298, DXT1 88 |
| _k | 382 | 81.4 | 376 | 0 | 6 | DXT5 376, DXT1 4, A8R8G8B8 2 |
| _bw | 214 | 31.7 | 201 | 0 | 13 | DXT5 138, DXT1 76 |
| _a | 102 | 13.4 | 100 | 0 | 2 | DXT1 68, DXT5 32, A8R8G8B8 2 |
| _w | 69 | 64.3 | 67 | 0 | 2 | DXT5 69 |

Normal maps are DXT5, not ATI2. "(none)" is mostly interface icons.

| Directory | Files | File MiB | Full mips | Partial | None | Formats |
| --- | --- | --- | --- | --- | --- | --- |
| resources/art/dynamic | 101,387 | 38,038.6 | 101,378 | 0 | 9 | DXT5 79,349, DXT1 22,029, A8R8G8B8 9 |
| resources/gfx/icons | 70,564 | 212.5 | 28 | 0 | 70,536 | DXT5 46,809, DXT1 23,754, DXT3 1 |
| resources/art/static | 59,740 | 20,539.8 | 59,717 | 1 | 22 | DXT5 46,296, DXT1 13,423, A8R8G8B8 21 |
| resources/world/areas | 45,698 | 9,814.0 | 39 | 0 | 45,659 | DXT1 20,997, X8R8G8B8 20,804, DXT5 3,858, BC7 39 |
| resources/gfx/mtxstore | 23,380 | 1,348.0 | 37 | 0 | 23,343 | DXT5 11,969, DXT1 11,411 |
| resources/art/fx | 8,788 | 1,917.6 | 8,560 | 0 | 228 | DXT5 5,791, DXT1 2,952, A8R8G8B8 24, DXT3 20, 1 more |
| resources/gfx/codex | 2,149 | 186.1 | 21 | 17 | 2,111 | DXT1 1,998, DXT5 151 |
| resources/art/environmentmaps | 983 | 497.0 | 983 | 0 | 0 | DXT1 982, A8R8G8B8 1 |
| resources/art/lights | 920 | 9.6 | 344 | 0 | 576 | X8R8G8B8 596, A8R8G8B8 300, DXT1 21, DXT5 3 |
| resources/art/decoration | 830 | 82.7 | 830 | 0 | 0 | DXT1 684, DXT5 146 |
| resources/art/colorcubes | 412 | 51.6 | 0 | 0 | 412 | A8R8G8B8 412 |
| resources/gfx/heraldry | 410 | 3.7 | 0 | 0 | 410 | DXT5 410 |

### Anomalies

| Result | Files | Formats | Example |
| --- | --- | --- | --- |
| exact | 317,509 | DXT5 196,331, DXT1 98,927, X8R8G8B8 21,407, A8R8G8B8 784, BC7 39, 1 more |  |
| invalid header | 2 | none 2 | `resources/art/defaultassets/default_v.dds` (128 bytes, header implies 0) |
| not a DDS file | 1 | none 1 | `resources/gfx/tutorials/tutorial.starfighter_hangar_cosmetics_pane3.dds` (105,061 bytes, header implies 0) |
| truncated | 1 | DXT5 1 | `resources/art/static/area/kor_korriban/terrain_map/ter_kor_alpha_excavated_n.dds` (349,678 bytes, header implies 349,680) |

- `default_v.dds` is only a header with a size of 0x0.
- `fx/texture/dontship/none.dds` has a damaged header (a line break converted somewhere, by the
  look of the extra byte).
- `ter_kor_alpha_excavated_n.dds` is two bytes short, in its last mip level.
- `tutorial.starfighter_hangar_cosmetics_pane3.dds` is a PNG file.
- 39 map images in `world/areas` are BC7 with a DX10 header (22.8 MiB). Direct3D 9 has no format code
  for BC7. How the game loads them, or whether it does, is not known; if it converts them itself,
  the layer sees an ordinary format.

## Materials, samplers and particles

From all 27,480 `.mat`, 87,161 `.tex` and 37,841 `.prt` files.

| `AlphaMode` | Materials | Share |
| --- | --- | --- |
| None | 22,328 | 81.3 % |
| Add | 2,227 | 8.1 % |
| Test | 2,019 | 7.3 % |
| Full | 802 | 2.9 % |
| MultipassFull | 58 | 0.2 % |
| Multiply | 40 | 0.1 % |
| not given | 6 | 0.0 % |

- The alpha test value is 0.5 in 1,876 of the 2,019 alpha-tested materials. They use the shaders
  `Uber` (686), `Garment` (536), `Vegetation` (203), `Grass` (201), `VegetationHighQuality` (140),
  `HairC` (113), `Creature` (91) and seven others, and 1,894 different diffuse textures: 1,167 DXT5
  and 727 DXT1. 1,650 materials are two-sided.
- Counted over the meshes before they were deleted: 4,269 of the 122,930 meshes that contain the
  name of a known material (3.5 %) name an alpha-tested one. This compares names found in the
  files; the mesh format was not decoded. How much of the screen that is depends on the area:
  vegetation is few meshes drawn many times.
- `Derived` names the shader. All 35 names occur in `swtor_shader_dump/manifest.json`, so a material
  leads to its textures, its shader and its alpha mode.
- `.tex` files ask for linear filtering: 86,716 of 87,161 for minification, 422 ask for
  anisotropic, 10 for point. The LOD bias is 0 in all but 17. Addressing is `Wrap` in 99 %. This is
  what the files say; the game may override it with its own setting.
- Particles with a texture blend `SRCALPHA, ONE` (10,730), `SRCALPHA, INVSRCALPHA` (4,504) or
  `ONE, ONE` (1,700). Seven use something else.

## What this means for the project

- **Format paths.** DXT5 and DXT1 are 93 % of the files and 92 % of the memory, and X8R8G8B8 almost all
  of the rest. Uploads of BC1 and BC3 with full chains are the path to make fast; the conversion
  shaders are not used by any file.
- **Anisotropic filtering.** Scene textures have the mips it needs, and nearly all of them ask for plain
  linear filtering, so forcing it has something to gain. Upstream's `d3d9.samplerAnisotropy`
  applies to samplers with a linear or anisotropic minification filter and a mip filter, on
  textures with more than one level. That leaves out point sampling, the interface and the maps.
- **Color grading and lookup tables.** The color cubes have one level, so the override does not
  touch them. The ramps in `art/lights` and `art/lookuptables` with mips would be affected.
- **LOD bias.** Upstream adds `d3d9.samplerLodBias` under the same condition (more than one level), so
  a bias does not touch the interface. A negative bias on full chains sharpens and makes
  alpha-tested edges and normal maps shimmer more; use it only together with supersampling or a
  temporal filter.
- **Anti-aliasing.** 7 % of the materials are alpha-tested, and they are the ones with many thin edges
  (grass, leaves, hair, parts of clothing). MSAA does not smooth those edges. Alpha to coverage or
  shading per sample for alpha-tested draws would, and the constant value of 0.5 keeps that
  simple. Whether the game uses the `D3DRS_ALPHATESTENABLE` state or `texkill` in the shader has to
  be read from the shaders or a capture.
- **Stutter.** If the small copies work as they look, each texture is created and uploaded
  twice, the second time during play. Creating images, allocating memory and uploading then
  matter for frame times, not only for loading screens.
- **Memory budget.** All scene textures together are 61.2 GiB, so the game must stream and the total
  says nothing about one scene. Useful sizes: a full DXT5 chain takes 0.33 MiB at 512x512,
  1.33 MiB at 1024x1024, 5.33 MiB at 2048x2048 and 21.33 MiB at 4096x4096; DXT1 takes half. A real budget
  needs a capture of the textures alive in a busy area.
- **Volume textures in DXT5.** Three water textures need `VK_FORMAT_BC3_UNORM_BLOCK` as a 3D image. Worth
  one case in the image tests.

## Using it for tests

Nothing here is written yet. Each of these would skip when the folder is missing.

- Upload real textures of each format, shape and odd size (cube, 32x32x32 volume, DXT5 volume, 400x583
  with nine levels, 1x1 and 16x1 compressed, 4096x4096) and compare what is read back with the
  file.
- Time the upload of a few thousand scene textures, small copy first, as a stand-in for entering
  an area.
- Draw alpha-tested textures at a distance with and without alpha to coverage, and tiled
  floor textures at a flat angle with and without anisotropic filtering.
- Join materials to `swtor_shader_dump/manifest.json` to run a game shader with the textures it is
  used with.

## Regenerating the survey

From the repository root, after a new dump has been put in place:

```sh
python -I tools/swtor/survey_textures.py swtor_assets_dump --csv <textures.csv>
python -I tools/swtor/survey_textures.py --from-csv <textures.csv>
```

The script reads at most 148 bytes per file, needs only Python's standard library and prints the
tables of the "Textures" section, some of them longer than here. The first form took just under
three minutes for 317,513 files; the second prints the tables again from the CSV. Write the CSV
outside the repository. The inventory, the material, sampler and particle counts and the mesh
count came from one-off scripts that are not kept.
