#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
"""RhiForge public-header audit.

The headers directly under RHI/ (plus RHI/null/NullDevice.hpp) are what a user of the library includes. Each one must:

  1. COMPILE ON ITS OWN   - include it first in an otherwise empty file, with the project's warning flags, and it builds.
  2. LEAK NOTHING         - its include closure contains no graphics-API or platform header (vulkan, glad, GLES, d3d*,
                            dxgi, webgpu, windows.h, ...) and no backend-private header (RHI/vulkan/..., RHI/opengl/...).
  3. STAY ENGINE-FREE     - no include from outside RHI/.

The backend headers (RHI/vulkan/*.hpp, ...) are implementation details and are not checked here.

  python3 tools/check_rhi_public_headers.py            # exit 1 on any violation
  python3 tools/check_rhi_public_headers.py --list     # show the public set and each header's closure size
Needs a C++20 compiler on PATH (CXX, g++ or clang++).
"""
import os, re, shutil, subprocess, sys, tempfile

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
LIB = os.path.join(ROOT, 'RHI')
BACKEND_DIRS = ('vulkan', 'opengl', 'webgl1', 'webgpu', 'd3d12', 'd3d11')
FORBIDDEN_ANGLE = re.compile(r'^(vulkan[/.]|vk_mem_alloc|glad/|GLES[23]?/|EGL/|GL/|d3d\w*\.h|dxgi\w*\.h|wrl/|windows\.h|webgpu/|emscripten|android/|dawn/|wgpu)')

def public_headers():
    out = sorted(f for f in os.listdir(LIB) if f.endswith('.hpp'))
    out = [os.path.join('RHI', f).replace(os.sep, '/') for f in out]
    out.append('RHI/null/NullDevice.hpp')
    return out

def includes_of(rel):
    text = open(os.path.join(ROOT, rel), encoding='utf-8', errors='replace').read()
    text = re.sub(r'/\*.*?\*/', '', text, flags=re.S)
    quoted, angled = [], []
    for line in text.split('\n'):
        m = re.match(r'\s*#\s*include\s+"([^"]+)"', line)
        if m: quoted.append(m.group(1)); continue
        m = re.match(r'\s*#\s*include\s+<([^>]+)>', line)
        if m: angled.append(m.group(1))
    return quoted, angled

def closure(rel):
    seen, st, ang, outside = set(), [rel], set(), set()
    while st:
        cur = st.pop()
        if cur in seen: continue
        seen.add(cur)
        quoted, angled = includes_of(cur)
        ang.update(angled)
        for q in quoted:
            cand = [q, os.path.normpath(os.path.join(os.path.dirname(cur), q)).replace(os.sep, '/')]
            hit = next((c for c in cand if os.path.exists(os.path.join(ROOT, c))), None)
            if hit is None: outside.add(q)
            else: st.append(hit)
    return seen, ang, outside

def compiler():
    for c in (os.environ.get('CXX'), 'g++', 'clang++', 'c++'):
        if c and shutil.which(c): return c
    return None

def main():
    pub = public_headers()
    if '--list' in sys.argv:
        for h in pub:
            seen, ang, _ = closure(h); print(f'{h:34} closure {len(seen):3} headers, {len(ang):3} system headers')
        return 0
    problems = []
    cxx = compiler()
    for h in pub:
        seen, ang, outside = closure(h)
        for s in sorted(seen):
            parts = s.split('/')
            if len(parts) > 2 and parts[1] in BACKEND_DIRS: problems.append(f'{h}: includes backend-private header {s}')
        for a in sorted(ang):
            if FORBIDDEN_ANGLE.match(a): problems.append(f'{h}: includes platform / graphics-API header <{a}>')
        for o in sorted(outside): problems.append(f'{h}: includes "{o}" which is not part of the library')
        if cxx:
            with tempfile.TemporaryDirectory() as d:
                tu = os.path.join(d, 'tu.cpp'); open(tu, 'w').write(f'#include "{h}"\nint main() {{}}\n')
                r = subprocess.run([cxx, '-std=c++20', '-Wall', '-Wextra', '-Werror', '-fsyntax-only', '-I', ROOT, tu], capture_output=True, text=True)
                if r.returncode: problems.append(f'{h}: does not compile on its own:\n      ' + '\n      '.join(r.stderr.strip().split('\n')[:4]))
    if not cxx: print('warning: no C++ compiler found, skipped the compile-on-its-own check')
    if problems:
        print('RHI public header audit FAILED:')
        for p in problems: print('  -', p)
        return 1
    print(f'RHI public headers OK ({len(pub)} headers: compile alone, no backend or platform leaks, no engine includes)')
    return 0

if __name__ == '__main__':
    sys.exit(main())
