#!/usr/bin/env python3
"""Make a macOS install directory relocatable (used by package-macos.sh).

    bundle-dylibs.py <stage>

For every Mach-O file in <stage>/bin and <stage>/lib (camera and port drivers
included):
- copy each non-system library it loads (Homebrew paths, not /usr/lib or
  /System) to <stage>/lib, recursively;
- rewrite the load commands to @rpath/<name>, the ids of the copied libraries
  to @rpath/<name>, and add an rpath relative to the file:
    bin/*                              @executable_path/../lib
    lib/*.dylib                        @loader_path
    lib/libgphoto2*/<version>/*.so     @loader_path/../..
- sign the changed files ad hoc (arm64 does not run unsigned code, and
  install_name_tool invalidates the signature).
"""
import os
import shutil
import subprocess
import sys

stage = os.path.abspath(sys.argv[1])
libdir = os.path.join(stage, "lib")


def run(*args):
    return subprocess.run(args, check=True, capture_output=True, text=True).stdout


def is_macho(path):
    with open(path, "rb") as f:
        magic = f.read(4)
    return magic in (b"\xcf\xfa\xed\xfe", b"\xce\xfa\xed\xfe", b"\xca\xfe\xba\xbe")


def is_system(dep):
    return dep.startswith("/usr/lib/") or dep.startswith("/System/")


def deps_of(path):
    """load commands (LC_LOAD_DYLIB ...) of a Mach-O file, without its own id"""
    lines = run("otool", "-L", path).splitlines()[1:]
    deps = [line.strip().split(" (")[0] for line in lines if line.strip()]
    own_id = run("otool", "-D", path).splitlines()[1:]
    if own_id and deps and deps[0] == own_id[0].strip():
        deps = deps[1:]
    return deps


def rpaths_of(path):
    out = run("otool", "-l", path).splitlines()
    result = []
    for i, line in enumerate(out):
        if line.strip() == "cmd LC_RPATH":
            result.append(out[i + 2].strip().split(" ")[1])
    return result


def resolve(dep, origin):
    """file of a dependency that is written relative to the original file"""
    for prefix in ("@loader_path/", "@executable_path/"):
        if dep.startswith(prefix):
            return os.path.realpath(os.path.join(os.path.dirname(origin), dep[len(prefix):]))
    if dep.startswith("@rpath/"):
        for rp in rpaths_of(origin):
            for prefix in ("@loader_path/", "@executable_path/"):
                if rp.startswith(prefix):
                    rp = os.path.join(os.path.dirname(origin), rp[len(prefix):])
            candidate = os.path.join(rp, dep[len("@rpath/"):])
            if os.path.exists(candidate):
                return os.path.realpath(candidate)
        raise SystemExit(f"cannot resolve {dep} of {origin}")
    return os.path.realpath(dep)


def macho_files():
    for top in ("bin", "lib"):
        for root, _, files in os.walk(os.path.join(stage, top)):
            for name in files:
                path = os.path.join(root, name)
                if not os.path.islink(path) and is_macho(path):
                    yield path


# 1. collect: copy every non-system dependency into lib/, until nothing is new
origin_of = {}          # bundled file -> original file (to resolve relative deps)
changed = True
while changed:
    changed = False
    for path in list(macho_files()):
        for dep in deps_of(path):
            if is_system(dep):
                continue
            name = os.path.basename(dep)
            target = os.path.join(libdir, name)
            if os.path.exists(target):
                continue
            source = resolve(dep, origin_of.get(path, path))
            shutil.copy2(source, target)
            os.chmod(target, 0o755)
            origin_of[target] = source
            print("bundled", name)
            changed = True

# 2. rewrite load commands, ids and rpaths
for path in macho_files():
    rel = os.path.relpath(path, stage)
    args = []
    for dep in deps_of(path):
        if not is_system(dep):
            new = "@rpath/" + os.path.basename(dep)
            if dep != new:
                args += ["-change", dep, new]
    if rel.startswith("lib/") and path.endswith(".dylib"):
        args += ["-id", "@rpath/" + os.path.basename(path)]
    if rel.startswith("bin/"):
        rpath = "@executable_path/../lib"
    elif os.path.dirname(rel) == "lib":
        rpath = "@loader_path"
    else:
        rpath = "@loader_path/../.."     # lib/libgphoto2*/<version>/
    for old in rpaths_of(path):
        if old != rpath:
            args += ["-delete_rpath", old]
    if rpath not in rpaths_of(path):
        args += ["-add_rpath", rpath]
    if args:
        run("install_name_tool", *args, path)
    run("codesign", "--force", "--sign", "-", path)

# 3. check: nothing may point outside the package any more
bad = []
for path in macho_files():
    for dep in deps_of(path):
        if not (is_system(dep) or dep.startswith("@rpath/")):
            bad.append(f"{os.path.relpath(path, stage)}: {dep}")
if bad:
    raise SystemExit("still outside the package:\n  " + "\n  ".join(bad))
