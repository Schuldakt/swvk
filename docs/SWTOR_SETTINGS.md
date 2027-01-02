# SWTOR graphics settings and `client_settings.ini`

How the options of the DX9 client's graphics menu map to the `[Renderer]` keys of
`client_settings.ini`. Recorded by the owner on 2026-12-26 by changing each option in the game
and reading the file. Key names are spelled as they appear in the file.

| In-game option             | Key                    | Values                                        |
| -------------------------- | ---------------------- | --------------------------------------------- |
| Anti Aliasing              | `AntiAliasingLevel`    | Off = 0, Medium = 2, High = 3, Very High = 4  |
| Bloom                      | `EnableBloom`          | Off = false, On = true                        |
| Enhanced Shadows           | `EnableSSAO`           | Off = false, On = true                        |
| Conversation Depth of Field | `AllowDepthOfField`   | Off = false, On = true                        |
| Texture Quality            | `TextureQuality`       | High = 0, Medium = 1, Low = 2                 |
| Shader Complexity          | `AllowColorRemapping`  | Low = false, High = true                      |
| Shader Complexity          | `ShaderSet`            | Low = 0, High = 9                             |
| Character Level of Detail  | `MeshLODQuality`       | Low = 0, High = 1                             |
| Texture Anisotropy         | `TextureAnisotropy`    | Off = 1, Low = 4, Medium = 8, High = 16       |
| Character Texture Atlasing | `AtlasQuality`         | High = 0, Low = 1                             |
| Visible Character Limit    | none                   | no change in the file                         |
| Shadow Quality             | `doShadows`            | Low = false, High = true                      |
| Shadow Map Cascades        | `ShadowMapNumCascades` | Medium = 4, High = 6, Very High = 8           |

## Notes

- "Enhanced Shadows" is screen-space ambient occlusion (`EnableSSAO`), not a shadow map
  setting.
- "Shader Complexity" writes two keys together: `AllowColorRemapping` and `ShaderSet`.
- "Character Texture Atlasing" High (`AtlasQuality = 0`): every capture was taken with it.
  Most characters get the small atlases (body 512x256, head 256x256); in the Fleet capture
  a few also fill large ones (body 2048x1024, head 1024x1024). What earns a character a
  large set is not known. See `docs/TEXTURE_DETAIL_PROBE.md`.
- `TextureQuality = 0` is High, which agrees with the probe: world textures arrive at the
  full size of the files.
- `AntiAliasingLevel`: 3 is a 4x multisampled back buffer, 4 is the same plus FXAA in the last
  full-screen pass. 2 is FXAA alone, without multisampling:
  `apitrace/swtor.AA.Medium.trace` starts at Very High and has one `Reset` to it, in frame 1594. See "Anti-aliasing levels"
  in `docs/SWTOR_API_TRACE.md`.
- Every change of these options makes the DX9 client call `Reset`
  (`docs/SWTOR_API_TRACE.md`, "Second capture").

## The two clients on 2026-12-26

| Key                    | DX9 client      | DX12 client (preview)          |
| ---------------------- | --------------- | ------------------------------ |
| `AtlasQuality`         | 0               | 2 (a value the DX9 menu lacks) |
| `AllowColorRemapping`  | true            | false                          |
| `TextureAnisotropy`    | 16              | 16 (captures show 8x in use)   |
| `AntiAliasingLevel`    | 4               | key absent                     |
| `EnableSSAO`           | true            | key absent                     |
| `ShaderSet`            | 9               | key absent                     |
| `TextureQuality`       | 0               | key absent                     |
| `ShadowMapResolution`  | 2048            | 1024                           |
| `ShadowMapNumCascades` | 8               | key absent                     |
| `DYDDrawDistancePreset` | 3              | 2                              |
| `EnableBloom`          | false           | false                          |
| `GraphicsQuality`      | 6               | 6                              |
| `MeshLODQuality`       | 1               | 1                              |
| Render size            | 3440x1440       | 3440x1440 (set in the file)    |

Most options of the DX12 client cannot be changed, in the menu or in the file. The comparison
of the two renderers is in `docs/DX12_VS_DX9.md`.
