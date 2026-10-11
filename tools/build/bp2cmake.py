#!/usr/bin/env python3
"""Translate the Soong (Android.bp) modules we need into CMake.

Parses every Android.bp under the given roots, resolves defaults and
arch/target variants for one build variant, takes the dependency closure of the
requested root modules, and writes one CMake file.

  bp2cmake.py --root third_party/berberis --root third_party/native_bridge_support \
      --variant host --arch x86_64 --out cmake/generated/host_x86_64.cmake \
      --module berberis_program_runner_riscv64 --module berberis_host_tests

Scope: the subset of Soong that Berberis uses (cc_* modules, genrule,
cc_genrule, filegroup, python_binary_host, defaults). Anything else is reported,
not silently dropped. Modules that map to dependencies we provide ourselves
(libbase, liblog, gtest, ...) are listed in EXTERNAL.

Generated targets are named "bp_<module>" so they never clash with our own.
"""
import argparse
import glob
import os
import re
import shlex
import sys

# --------------------------------------------------------------------------
# Blueprint parser (module definitions only; Berberis uses no variables).


class BpError(Exception):
    pass


_TOKEN = re.compile(r'''
    (?P<ws>\s+|//[^\n]*|/\*.*?\*/)
  | (?P<str>"(?:\\.|[^"\\])*")
  | (?P<int>-?\d+)
  | (?P<ident>[A-Za-z_][A-Za-z0-9_]*)
  | (?P<punct>[{}\[\]:,=+()])
''', re.S | re.X)



_GUEST_ARCH_DEFINE = "NATIVE_BRIDGE_GUEST_ARCH_"


def _exports_define(module_name, define):
    """Whether a module's -D cflag is propagated to its dependents."""
    if not define.startswith(_GUEST_ARCH_DEFINE):
        return True
    arch = define[len(_GUEST_ARCH_DEFINE):].split("=")[0].lower()
    tokens = module_name.replace("-", "_").split("_")
    return arch in tokens

def tokenize(text, path):
    pos = 0
    out = []
    while pos < len(text):
        m = _TOKEN.match(text, pos)
        if not m:
            raise BpError(f"{path}: bad char {text[pos]!r} at {pos}")
        pos = m.end()
        kind = m.lastgroup
        if kind == "ws":
            continue
        out.append((kind, m.group()))
    return out


class Parser:
    def __init__(self, toks, path):
        self.t, self.i, self.path = toks, 0, path

    def peek(self):
        return self.t[self.i] if self.i < len(self.t) else (None, None)

    def take(self, val=None):
        tok = self.peek()
        if val is not None and tok[1] != val:
            raise BpError(f"{self.path}: expected {val!r}, got {tok[1]!r}")
        self.i += 1
        return tok

    def value(self):
        kind, v = self.peek()
        if kind == "str":
            self.take()
            val = bytes(v[1:-1], "utf-8").decode("unicode_escape")
        elif kind == "int":
            self.take()
            val = int(v)
        elif kind == "ident" and v in ("true", "false"):
            self.take()
            val = v == "true"
        elif v == "[":
            self.take()
            val = []
            while self.peek()[1] != "]":
                val.append(self.value())
                if self.peek()[1] == ",":
                    self.take()
            self.take("]")
        elif v == "{":
            val = self.map()
        elif kind == "ident" and self.t[self.i + 1][1] == "(":
            # select()/soong config expressions: keep opaque.
            depth = 0
            start = self.i
            while True:
                _, tv = self.take()
                depth += tv == "("
                depth -= tv == ")"
                if depth == 0 and tv == ")":
                    break
            val = ("expr", " ".join(t[1] for t in self.t[start:self.i]))
        else:
            raise BpError(f"{self.path}: unexpected {v!r}")
        if self.peek()[1] == "+":
            self.take()
            rhs = self.value()
            val = val + rhs
        return val

    def map(self):
        self.take("{")
        d = {}
        while self.peek()[1] != "}":
            _, key = self.take()
            self.take(":")
            d[key] = self.value()
            if self.peek()[1] == ",":
                self.take()
        self.take("}")
        return d

    def modules(self):
        mods = []
        while self.i < len(self.t):
            _, typ = self.take()
            if self.peek()[1] == "=":
                raise BpError(f"{self.path}: variable assignments not supported")
            props = self.map()
            mods.append((typ, props))
        return mods


# --------------------------------------------------------------------------
# Module model and variant resolution.

LIST_KEYS_APPEND = True  # Soong: defaults lists come first, module lists appended


def merge(base, over):
    """Soong-style property merge: lists append, maps merge recursively, scalars override."""
    out = dict(base)
    for k, v in over.items():
        if k in out and isinstance(out[k], list) and isinstance(v, list):
            out[k] = out[k] + v
        elif k in out and isinstance(out[k], dict) and isinstance(v, dict):
            out[k] = merge(out[k], v)
        else:
            out[k] = v
    return out


class Module:
    def __init__(self, typ, props, bpdir):
        self.type, self.props, self.dir = typ, props, bpdir
        self.name = props.get("name")


HOST_TYPES = {"cc_binary_host", "cc_test_host", "python_binary_host", "python_library_host",
              "python_test_host"}

# Modules provided by our own CMake (cmake/deps.cmake). value None = drop silently.
EXTERNAL = {
    "libbase": "bb_libbase", "libbase_headers": "bb_libbase",
    "liblog": "bb_liblog", "liblog_headers": "bb_liblog",
    "libgtest": "GTest::gtest", "libgmock": "GTest::gmock",
    "libgtest_main": "GTest::gtest_main", "libgtest_ndk_c++": "GTest::gtest",
    "libz": "ZLIB::ZLIB", "jni_headers": "bb_jni_headers",
    "libc++_static": None, "libc++": None, "libc": None, "libm": None, "libdl": None,
}


class Resolver:
    def __init__(self, variant, arch):
        self.variant, self.arch = variant, arch
        self.mods = {}
        self.warnings = []

    def load(self, root):
        for path in sorted(glob.glob(os.path.join(root, "**", "Android.bp"), recursive=True)):
            text = open(path, encoding="utf-8").read()
            for typ, props in Parser(tokenize(text, path), path).modules():
                m = Module(typ, props, os.path.dirname(os.path.abspath(path)))
                if m.name:
                    if m.name in self.mods:
                        self.warnings.append(f"duplicate module {m.name}")
                    self.mods[m.name] = m

    def with_defaults(self, m, seen=()):
        props = {}
        for d in m.props.get("defaults", []):
            if d in seen:
                continue
            dm = self.mods.get(d)
            if not dm:
                self.warnings.append(f"{m.name}: unknown defaults {d}")
                continue
            props = merge(props, self.with_defaults(dm, seen + (d,)))
        own = {k: v for k, v in m.props.items() if k != "defaults"}
        return merge(props, own)

    def variant_props(self, m):
        p = self.with_defaults(m)
        arch = p.pop("arch", {}) or {}
        target = p.pop("target", {}) or {}
        multilib = p.pop("multilib", {}) or {}
        if self.arch in arch:
            p = merge(p, arch[self.arch])
        if self.variant == "host":
            for t in ("host", "linux", "linux_glibc", "glibc", "not_windows", "host_linux",
                      f"linux_glibc_{self.arch}", f"linux_{self.arch}"):
                if t in target:
                    p = merge(p, target[t])
        else:
            for t in ("android", "bionic", "linux", "not_windows", f"android_{self.arch}",
                      f"linux_{self.arch}", f"linux_bionic_{self.arch}"):
                if t in target:
                    p = merge(p, target[t])
        lib = "lib64" if self.arch in ("x86_64", "arm64", "riscv64") else "lib32"
        if lib in multilib:
            p = merge(p, multilib[lib])
        if m.type in ("cc_library",) and "static" in p:
            p = merge(p, p["static"])
        p.pop("static", None)
        p.pop("shared", None)
        return p

    def available(self, m, p):
        if p.get("enabled") is False:
            return False
        ml = p.get("compile_multilib")
        is64 = self.arch in ("x86_64",)
        if ml == "32" and is64 or ml == "64" and not is64:
            return False
        if self.variant == "host":
            return m.type in HOST_TYPES or p.get("host_supported") is True or \
                m.type in ("genrule", "filegroup", "cc_defaults", "genrule_defaults")
        return m.type not in HOST_TYPES


# --------------------------------------------------------------------------
# CMake emission.

CC_TYPES = {
    "cc_library_headers": "INTERFACE",
    "cc_library_static": "STATIC",
    "cc_test_library": "STATIC",
    "cc_library": "STATIC",
    "cc_library_shared": "SHARED",
    "cc_object": "OBJECT",
    "cc_binary": "EXE",
    "cc_binary_host": "EXE",
    "cc_test": "EXE",
    "cc_test_host": "EXE",
}


def tname(name):
    return "bp_" + re.sub(r"[^A-Za-z0-9_]", "_", name)


# The repository root (this file lives in tools/build/). Generated paths under it
# are written as ${CMAKE_SOURCE_DIR}/..., so the generated files work in any clone.
REPO_ROOT = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))


def cm(s):
    """Quote for CMake. '$' is left alone: paths use ${BB_GEN} and genexes."""
    s = s.replace(REPO_ROOT + "/", "${CMAKE_SOURCE_DIR}/")
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"') + '"'


class Emitter:
    def __init__(self, res, out_path, gen_root_var="BB_GEN"):
        self.r = res
        self.out = []
        self.done = set()
        self.unknown = set()
        self.gen = gen_root_var
        self.exclude = set()
        self.kinds = {}  # target -> INTERFACE/STATIC/...
        self.aosp_map = {}  # AOSP-root-relative dir -> local abs dir

    def gen_dir(self, name):
        return f"${{{self.gen}}}/{name}"

    def resolve_srcs(self, m, srcs, excludes=()):
        """Expand srcs: plain files, globs, ':module' references. Returns (files, deps)."""
        files, deps = [], []
        exclude_abs = set()
        for e in excludes:
            exclude_abs.update(glob.glob(os.path.join(m.dir, e), recursive=True))
        for s in srcs:
            if s.startswith(":"):
                ref = s[1:].split("{")[0]
                rm = self.r.mods.get(ref)
                if not rm:
                    self.unknown.add(ref)
                    continue
                if rm.type == "filegroup":
                    fp = self.r.variant_props(rm)
                    f2, d2 = self.resolve_srcs(rm, fp.get("srcs", []), fp.get("exclude_srcs", []))
                    files += f2
                    deps += d2
                elif rm.type in ("genrule", "cc_genrule"):
                    self.emit(ref)
                    files += [f"{self.gen_dir(ref)}/{o}" for o in self.r.variant_props(rm).get("out", [])]
                    deps.append(tname(ref))
                else:
                    self.unknown.add(ref)
            elif any(c in s for c in "*?["):
                for g in sorted(glob.glob(os.path.join(m.dir, s), recursive=True)):
                    if g not in exclude_abs:
                        files.append(g)
            else:
                path = os.path.normpath(os.path.join(m.dir, s))
                if path not in exclude_abs:
                    files.append(path)
        return files, deps

    def dep_target(self, name):
        name = name.split(":")[-1] if name.startswith("//") else name
        if name in self.exclude:
            return None
        if name in EXTERNAL:
            return EXTERNAL[name]
        m = self.r.mods.get(name)
        if not m:
            self.unknown.add(name)
            return None
        if not self.emit(name):
            return None
        return tname(name)

    def emit(self, name):
        name = name.split(":")[-1] if name.startswith("//") else name
        if name in self.done:
            return True
        m = self.r.mods.get(name)
        if not m:
            self.unknown.add(name)
            return False
        p = self.r.variant_props(m)
        if not self.r.available(m, p):
            self.r.warnings.append(f"{name}: not available for {self.r.variant}/{self.r.arch}")
            return False
        self.done.add(name)
        if m.type in CC_TYPES:
            self.emit_cc(m, p)
        elif m.type in ("genrule", "cc_genrule"):
            self.emit_genrule(m, p)
        elif m.type in ("filegroup", "python_binary_host", "python_library_host"):
            pass  # used by reference
        else:
            self.r.warnings.append(f"{name}: unsupported module type {m.type}")
        return True

    def emit_cc(self, m, p):
        kind = CC_TYPES[m.type]
        t = tname(m.name)
        o = self.out
        o.append(f"# {m.type} {m.name}  ({os.path.relpath(m.dir)})")
        srcs, gdeps = self.resolve_srcs(m, p.get("srcs", []), p.get("exclude_srcs", []))
        for g in p.get("generated_sources", []):
            gm = self.r.mods.get(g)
            if gm and self.emit(g):
                srcs += [f"{self.gen_dir(g)}/{x}" for x in self.r.variant_props(gm).get("out", [])
                         if not x.endswith(".h")]
                gdeps.append(tname(g))
        if kind == "INTERFACE" or (kind in ("STATIC", "SHARED", "OBJECT") and not srcs):
            kind = "INTERFACE" if kind != "SHARED" or not srcs else kind
        vis = "INTERFACE" if kind == "INTERFACE" else "PUBLIC"
        self.kinds[t] = kind
        if kind == "EXE":
            o.append(f"add_executable({t}")
        else:
            o.append(f"add_library({t} {kind}")
        o += [f"  {cm(s)}" for s in srcs]
        o.append(")")
        if kind == "EXE" and p.get("stem"):
            o.append(f"set_target_properties({t} PROPERTIES OUTPUT_NAME {cm(p['stem'])})")
        incs = [os.path.normpath(os.path.join(m.dir, d))
                for d in p.get("export_include_dirs", []) + p.get("local_include_dirs", [])]
        for d in p.get("include_dirs", []):
            if d in self.aosp_map:
                incs.append(self.aosp_map[d])
            else:
                self.r.warnings.append(f"{m.name}: unmapped AOSP include_dir {d}")
        if kind != "INTERFACE":
            incs.append(m.dir)  # Soong adds the module dir implicitly
        for g in p.get("generated_headers", []):
            if self.emit(g):
                incs.append(self.gen_dir(g))
                gdeps.append(tname(g))
        if incs:
            o.append(f"target_include_directories({t} {vis}")
            o += [f"  {cm(i)}" for i in incs]
            o.append(")")
        if gdeps:
            o.append(f"add_dependencies({t} {' '.join(sorted(set(gdeps)))})")
        if kind != "INTERFACE":
            flags = []
            flags += [f"$<$<COMPILE_LANGUAGE:C,CXX>:{f}>" for f in p.get("cflags", [])]
            flags += [f"$<$<COMPILE_LANGUAGE:CXX>:{f}>" for f in p.get("cppflags", [])]
            flags += [f"$<$<COMPILE_LANGUAGE:C>:{f}>" for f in p.get("conlyflags", [])]
            flags += [f"$<$<COMPILE_LANGUAGE:ASM>:{f}>" for f in p.get("asflags", [])]
            if p.get("cpp_std"):
                flags.append(f"$<$<COMPILE_LANGUAGE:CXX>:-std={p['cpp_std']}>")
            if flags:
                o.append(f"target_compile_options({t} PRIVATE")
                o += [f"  {cm(f)}" for f in flags]
                o.append(")")
            # Soong's -D cflags are needed by dependents' headers too (guest arch
            # selection), so mirror them as compile definitions on dependents.
            # Exception: a guest-arch define (NATIVE_BRIDGE_GUEST_ARCH_<ARCH>) is
            # exported only by modules specific to that guest. Guest-agnostic
            # modules such as libberberis_base get it from the build-wide
            # defaults; exporting it would leak riscv64 into ARM64 targets.
            defs = [f[2:] for f in p.get("cflags", []) if f.startswith("-D")]
            defs = [d for d in defs if _exports_define(m.name, d)]
            if defs:
                o.append(f"target_compile_definitions({t} PUBLIC {' '.join(cm(d) for d in defs)})")
            if p.get("ldflags"):
                o.append(f"target_link_options({t} PRIVATE {' '.join(cm(f) for f in p['ldflags'])})")
        links = []
        for key in ("header_libs", "static_libs", "shared_libs", "libs"):
            for d in p.get(key, []):
                dt = self.dep_target(d)
                if dt:
                    links.append(dt)
        whole = [self.dep_target(d) for d in p.get("whole_static_libs", [])]
        whole = [w for w in whole if w]
        if links or whole:
            # Soong link order: whole_static_libs first, then static/shared libs.
            # Order matters: an archive member duplicated in a whole archive must
            # not be extracted earlier from a plain archive.
            o.append(f"target_link_libraries({t} {vis}")
            for w in whole:
                if kind == "INTERFACE" or self.kinds.get(w) != "STATIC":
                    o.append(f"  {w}")
                else:
                    o.append(f"  \"$<LINK_LIBRARY:WHOLE_ARCHIVE,{w}>\"")
            o += [f"  {l}" for l in dict.fromkeys(links)]
            o.append(")")
        # Soong "data": files installed next to the test binary, keeping their
        # path relative to the module directory.
        for d in p.get("data", []):
            for f in sorted(glob.glob(os.path.join(m.dir, d), recursive=True)):
                if os.path.isfile(f):
                    rel = os.path.dirname(os.path.relpath(f, m.dir))
                    o.append(f"file(COPY {cm(f)} DESTINATION {cm('${CMAKE_BINARY_DIR}/' + rel)})")
        if m.type in ("cc_test", "cc_test_host"):
            o.append(f"add_test(NAME {m.name} COMMAND {t})")
        o.append("")

    def tool_cmd(self, tool):
        tm = self.r.mods.get(tool)
        if not tm:
            self.unknown.add(tool)
            return [tool], []
        if tm.type == "python_binary_host":
            tp = self.r.with_defaults(tm)
            main = tp.get("main") or tp["srcs"][0]
            files, _ = self.resolve_srcs(tm, tp.get("srcs", []))
            todo, seen = list(tp.get("libs", [])), set()
            while todo:
                lib = todo.pop()
                lm = self.r.mods.get(lib)
                if not lm or lib in seen:
                    continue
                seen.add(lib)
                lp = self.r.with_defaults(lm)
                f2, _ = self.resolve_srcs(lm, lp.get("srcs", []))
                files += f2
                todo += lp.get("libs", [])
            pydirs = sorted({os.path.dirname(f) for f in files})
            env = ["${CMAKE_COMMAND}", "-E", "env", "PYTHONPATH=" + ":".join(pydirs)]
            return env + ["${Python3_EXECUTABLE}", "-B", os.path.join(tm.dir, main)], files
        if tm.type in ("cc_binary_host", "cc_binary"):
            self.emit(tool)
            return [f"$<TARGET_FILE:{tname(tool)}>"], [tname(tool)]
        self.r.warnings.append(f"tool {tool}: unsupported type {tm.type}")
        return [tool], []

    def emit_genrule(self, m, p):
        t = tname(m.name)
        outs = [f"{self.gen_dir(m.name)}/{x}" for x in p.get("out", [])]
        ins, deps = self.resolve_srcs(m, p.get("srcs", []), p.get("exclude_srcs", []))
        tools = {tool: self.tool_cmd(tool) for tool in p.get("tools", []) + p.get("tool_files", [])}
        # Protect "$(location tool)" from shlex splitting on the space.
        cmd = re.sub(r"\$\(locations? ([^)]+)\)", r"$(location:\1)", p.get("cmd", ""))
        args = []
        for tok in shlex.split(cmd):
            if tok == "$(out)":
                args += outs
            elif tok == "$(in)":
                args += ins
            elif tok == "$(genDir)":
                args.append(self.gen_dir(m.name))
            else:
                mt = re.fullmatch(r"\$\(locations?(?::([^)]+))?\)", tok)
                if mt:
                    tool = mt.group(1) or next(iter(tools))
                    args += tools[tool][0]
                elif "$(" in tok:
                    self.r.warnings.append(f"{m.name}: unsupported genrule token {tok}")
                    args.append(tok)
                else:
                    args.append(tok)
        tool_deps = [d for v in tools.values() for d in v[1]]
        o = self.out
        o.append(f"# {m.type} {m.name}  ({os.path.relpath(m.dir)})")
        dirs = sorted({os.path.dirname(x) for x in outs})
        o.append(f"file(MAKE_DIRECTORY {' '.join(cm(d) for d in dirs)})")
        o.append("add_custom_command(")
        o.append("  OUTPUT " + " ".join(cm(x) for x in outs))
        o.append("  COMMAND " + " ".join(cm(a) if not a.startswith("$<") else a for a in args))
        o.append("  DEPENDS " + " ".join(cm(x) for x in ins + tool_deps + deps))
        o.append(f"  COMMENT {cm('genrule ' + m.name)}")
        o.append("  VERBATIM)")
        o.append(f"add_custom_target({t} DEPENDS {' '.join(cm(x) for x in outs)})")
        o.append("")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--root", action="append", required=True)
    ap.add_argument("--variant", choices=["host", "android"], default="host")
    ap.add_argument("--arch", default="x86_64")
    ap.add_argument("--module", action="append", required=True)
    ap.add_argument("--out", required=True)
    ap.add_argument("--aosp-map", action="append", default=[], metavar="AOSP_DIR=LOCAL_DIR",
                    help="where an AOSP-root include_dir (e.g. bionic/libc) lives locally")
    ap.add_argument("--exclude", action="append", default=[],
                    help="module to drop from the closure (e.g. needs unavailable tools)")
    a = ap.parse_args()

    res = Resolver(a.variant, a.arch)
    for root in a.root:
        res.load(root)
    em = Emitter(res, a.out)
    em.exclude = set(a.exclude)
    for kv in a.aosp_map:
        k, v = kv.split("=", 1)
        em.aosp_map[k] = os.path.abspath(v)
    for name in a.module:
        if not em.emit(name):
            print(f"error: root module {name} not emitted", file=sys.stderr)
    header = [
        "# GENERATED by tools/build/bp2cmake.py — do not edit.",
        f"# variant={a.variant} arch={a.arch} roots={' '.join(a.module)}",
        f"# excluded: {' '.join(a.exclude) or '-'}",
        "",
    ]
    os.makedirs(os.path.dirname(os.path.abspath(a.out)), exist_ok=True)
    with open(a.out, "w") as f:
        f.write("\n".join(header + em.out) + "\n")
    for w in sorted(set(res.warnings)):
        print("warning:", w, file=sys.stderr)
    for u in sorted(em.unknown):
        print("unresolved:", u, file=sys.stderr)
    print(f"emitted {len(em.done)} modules -> {a.out}", file=sys.stderr)


if __name__ == "__main__":
    main()
