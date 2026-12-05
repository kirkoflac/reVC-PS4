"""Reconstruct GLES2 glShaderSource inputs from the game's C string initializers."""
import ast
from pathlib import Path
import re

ROOT = Path(__file__).resolve().parents[3]
GL = ROOT / "vendor/librw/src/gl"
EXTRAS = ROOT / "src/extras"
SKEL = ROOT / "src/skel/ps4"
STRING = r'"(?:[^"\\]|\\.)*"'
LITERAL = re.compile(r'\bconst char\s*\*\s*(\w+)\s*=\s*((?:' + STRING + r'\s*)+);')


def literals(path):
    return {name: ''.join(ast.literal_eval(s) for s in re.findall(STRING, parts))
            for name, parts in LITERAL.findall(path.read_text())}


def screen_sources():
    for path in (GL / "gl3device.cpp", SKEL / "ps4_ui.cpp", SKEL / "ps4_intro.cpp"):
        code = path.read_text()
        values = literals(path)
        # Direct one-part submissions, including FXAA and the setup UI.
        stages = dict(re.findall(r'(\w+)\s*=\s*glCreateShader\(GL_(VERTEX|FRAGMENT)_SHADER\)', code))
        for shader, name in re.findall(r'glShaderSource\((\w+),\s*1,\s*&(\w+),', code):
            if name == "src":
                continue  # forwarded by compileBlitShader or Compile below
            yield ("vert" if stages[shader] == "VERTEX" else "frag"), values[name].encode()
        # The intro and the plain present pass use compilation helpers.
        for stage, name in re.findall(r'(?:compileBlitShader|Compile)\(GL_(VERTEX|FRAGMENT)_SHADER,\s*(\w+)\)', code):
            yield ("vert" if stage == "VERTEX" else "frag"), values[name].encode()


def permutations():
    yield from screen_sources()
    device = literals(GL / "gl3device.cpp")
    bones = (GL / "gl3shader.cpp").read_text()
    if not re.search(r'#ifdef LIBRW_PS4_GNM\s+(?://[^\n]*\s+)*maxVecs = 64 \+ 64\*4;', bones):
        raise ValueError("GNM uniform budget changed; review reachable bone counts")
    bone_format = re.search(r'snprintf\(bonesDeclBuf, sizeof\(bonesDeclBuf\), (' + STRING + r'), n\)', bones)
    common = {"shaderDecl": device["shaderDecl100es"],
              # setMaxBonesFromDevice fixes the GNM limit to 64.
              "shaderBonesDecl": ast.literal_eval(bone_format[1]) % 64}
    for inc in ("header_vs.inc", "header_fs.inc"):
        common.update(literals(GL / "shaders" / inc))

    for path in sorted([*GL.glob("*.cpp"), *EXTRAS.glob("*.cpp")]):
        code = path.read_text()
        if not re.search(r"=\s*Shader::create\(", code):
            continue
        symbols = common.copy()
        for inc in re.findall(r'#include "(shaders/[^"]+\.inc)"', code):
            symbols.update(literals(path.parent / inc))
        # Walk in declaration order: several functions in one file reuse vs/fs.
        recipes = {}
        pattern = (r'const char\s*\*\s*(\w+)\[\]\s*=\s*\{([^}]+)\}'
                   r'|=\s*Shader::create\(([^)]+)\)')
        for array, body, call in re.findall(pattern, code):
            if call:
                vertex, fragment = [name.strip() for name in call.split(",")]
                yield "vert", recipes[vertex]
                yield "frag", recipes[fragment]
            else:
                parts = [p.strip() for p in body.split(",")]
                if parts[-1] != "nil":
                    continue
                recipes[array] = ''.join(ast.literal_eval(p) if p.startswith('"') else symbols[p]
                                         for p in parts[:-1]).encode()
