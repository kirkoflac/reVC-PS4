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
