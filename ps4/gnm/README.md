# ps4/gnm -- game mode (CATEGORY gd) groundwork

Piglet refuses to start in a game process (eglGetDisplay = EGL_NO_DISPLAY,
seen on hardware with build d6897a86), so running reVC as a game needs a
renderer without Piglet. This holds the shader tools of PS4GL_GNM
(https://github.com/markabrazuk336-maker/PS4GL_GNM, MIT, commit in
UPSTREAM_COMMIT): GLSL -> OpenCL C -> LLVM AMDGPU (gfx704) -> PS4 shader
binary, compiled on the PC.

Changed for reVC (tools/glsl2cl.py, shaders/lmvlib.h): librw's shader
sources go through the C preprocessor first; helper functions get the
uniforms/inputs/outputs as parameters; main(void); rgba swizzles; mat3(mat4);
indexed matrix arrays (bones). All 22 of reVC's programs compile (44 of 44).

Needs LLVM 19 or 20 (LLVM 23 needs scratch memory for these shaders):

    PATH=<llvm20>/bin:$PATH LD_LIBRARY_PATH=<llvm20>/lib \
        python3 ps4/gnm/tools/shadersbC.py shader.vert -o shader.vert.sb

reVC's shader sources as compiled: the Linux test build with
REVC_SHADERDUMP=<dir> (ps4/hosttest/run.sh <game> REVC_SHADERDUMP=<dir> ...).

## reVC on PS4GL_GNM: `make -C ps4 GNM=1`

Builds `ps4/IV0000-REVC00004_00-REVCPS4GNM000000.pkg`: reVC as a *game*
(CATEGORY gd, title ID REVC00004, signed as PS4GL_GNM's cube sample: PAID
0x3800000000000011, ATTRIBUTE 0x800000, SYSTEM_VER 0), rendering through the
driver in `src/ps4gl.cpp` (unchanged upstream code) instead of Piglet. The
normal build (`make -C ps4`, Piglet, gde) is not affected. The log's first
line says `GNM (PS4GL_GNM, no Piglet) release-gnm`.

- `src/skel/ps4/ps4_gnm.cpp` replaces `ps4_gl.cpp` (same API): `ps4glInit(0)`
  on the main thread (1 GiB video pool), no context hand-off (the driver's
  state is global; the game thread renders), `[perf]` timing wrappers on the
  driver's function addresses, GPU timer only if the driver has
  `GL_EXT_disjoint_timer_query`, and the GL functions reVC uses that the
  driver lacks are listed in the log at start (`functions reVC uses that the
  driver lacks`).
- The heap stays `ps4_mem.c`'s (1 GB of direct memory in this build);
  `src/ps4gl_heap.c` is not linked (it would be a second `malloc`).
- **Shaders.** There's no GLSL compiler on the console. `glShaderSource` is
  `--wrap`ped (ps4/Makefile) to `__wrap_glShaderSource` in `ps4_gnm.cpp`: it
  hashes the source text exactly as given (FNV-1a 64 of the parts
  concatenated), finds the precompiled binary for it and loads it with
  `glShaderBinary`. All callers go through it: librw (glad's pointer), the
  present pass/FXAA, postfx, the set-up/error screen and the intro player. A
  hash miss writes the full source to /data/reVC/missing_<hash>.glsl. The
  first multipart RenderWare program requires an exact match. Other programs
  substitute a position-only vertex stage or a solid magenta fragment stage.
  - `revc/src/<hash>.vert|.frag`: the exact game sources and two diagnostic fallback stages;
  - `revc/sb/<hash>.*.sb`: their binaries (`tools/shadersbC.py`);
  - the Makefile turns them into a table in the eboot
    (`tools/revcshaders.py embed`: no LLVM needed to build).

### Regenerating the shaders (after changing any shader or the code that builds one)

    tools/dump_revc_shaders.sh "<Vice City folder>"   # needs LLVM 19/20, see the script
    git add ps4/gnm/revc && make -C ps4 GNM=1

It runs the Linux test build (`ps4/hosttest`) four times with
`REVC_SHADERDUMP` (gameplay, intro, set-up screen, no FXAA), where
`host_gl.cpp` writes every source reaching `glShaderSource` as
`<hash>.vert/.frag`, then `revcshaders.py import` and `compile`.
`revcshaders.py check` reconstructs the GLES2 recipes directly from the game and checks the source
and stage inside each binary. The compile command materializes missing recipes
even if no host run exercised them.

The skinning shaders are built with `MAX_BONES 64` (librw: forced on GNM,
the host's GLES gives 64 too); anything else in a source that depends on the
device would change its hash and must be dumped the same way.
