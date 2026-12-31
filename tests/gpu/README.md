# Tests on the GPU

They run the game's own shaders and the mod's on one device and compare. No Steam, no OpenXR, so they are safe while the game is running.

| | |
|---|---|
| `low_fog.cpp` | the low fog in whole pictures: a scene over a height map of the game, both eyes, small moves of the head; against the same sum in 256 steps and against the game's own walk. `low_fog.exe 0` by day, `1` with headlights; writes `ft5_*.txt` and pictures |
| `frustum_passes.cpp` | fog and water reflections, with the direction worked out by the mod |
| `frustum_decals.cpp` | the same for ground decals |
| `frustum_scan.cpp` | which of the game's shaders `frustum_patch` rewrites |
| `disassemble.cpp` | a shader as text |

1. `python3 unpack.py <SnowRunner folder> <work folder>`
2. Build a test with the mod's `src` on the include path, linked with d3d11, dxgi, d3dcompiler, dxguid and the sources it names:
   `low_fog.cpp`: `hooks/ground_shader.cpp hooks/ground_volume.cpp`; `frustum_*.cpp`: those, `hooks/frustum_dirs.cpp` and `common/log.cpp`.
3. `sh run.sh <work folder> ./low_fog.exe 0`
