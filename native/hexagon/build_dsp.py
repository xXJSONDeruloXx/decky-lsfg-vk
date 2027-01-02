# SPDX-License-Identifier: GPL-3.0-or-later
"""Build the cooperative Hexagon library from the pinned lsfg-hexagon revision."""
import os
import subprocess
from pathlib import Path


def targets(zig):
    yield 73, zig
    if compiler := os.getenv("DSP_ZIG"):
        for arch in (75, 79):
            yield arch, compiler


def patch_flow(text):
    # Only the 4 MiB layout keeps authoritative frame history in DDR.
    # Reconstruct all VTCM addresses and masks on each invocation.
    scope = """
struct FrameLease {
  tf_flow *f;
  explicit FrameLease(tf_flow *flow) : f(flow) {}
  bool acquire() {
    if (!f->vtcm_4m) return f->vt != nullptr;  // 8 MiB keeps frame history resident
    if (f->vtcm_need != (4u << 20)) return false;
    int rc = tf_vtcm_acquire(&f->fv, f->vtcm_need, 5000);
#ifdef DECKY_RETRY_LEASE
    // Retry only a failed lease, never a partially executed frame.
    if (rc == TF_ERR_VTCM && !f->fv.ctx) rc = tf_vtcm_acquire(&f->fv, f->vtcm_need, 2000);
#endif
    if (rc) return false;
    f->vt = (uint8_t*)f->fv.ptr;
    f->vtcm_valid = 0;
    return true;
  }
  ~FrameLease() {
    if (!f->vtcm_4m) return;
    f->vtcm_valid = 0;
    f->vt = nullptr;
    tf_vtcm_release(&f->fv);
  }
};
"""
    edits = [
        ("    vneed = f->vtcm_need;", """    vneed = f->vtcm_need;
    if (f->vtcm_4m) {
      if (tf_vtcm_release(&f->fv)) { tf_flow_close(f); return TF_ERR_VTCM; }
      f->vt = nullptr;
      f->vtcm_valid = 0;
    }"""),
        ('extern "C" int tf_flow_run_frame(', scope + '\nextern "C" int tf_flow_run_frame('),
    ]
    for check in ("noffs < TFR_OFFS_N || ", ""):
        line = "  if (!f->frame_mode || " + check + "nst < TFF_ST_N) return TF_ERR_ARGS;"
        edits.append((line, line + "\n  FrameLease lease(f);\n  if (!lease.acquire()) return TF_ERR_VTCM;"))
    for old, new in edits:
        if text.count(old) != 1:
            raise ValueError(old)
        text = text.replace(old, new)
    return text


def patch_info(text, dsp):
    # TFB_INFO has two spare slots in the pinned revision. Report the
    # firmware version separately from the ISA of the library actually loaded.
    if "qurt_sysenv_get_arch_version" not in (dsp / "sys/qurt.h").read_text():
        text = """typedef struct { unsigned int arch_version; } qurt_arch_version_t;
extern "C" __attribute__((weak)) int qurt_sysenv_get_arch_version(qurt_arch_version_t *);
""" + text
    key = "  r[0] = qurt_hvx_get_units();"
    if text.count(key) != 1:
        raise ValueError("Unexpected TFB_INFO layout")
    return text.replace(key, key + """
#if __HEXAGON_ARCH__ != __HVX_ARCH__ || __HEXAGON_ARCH__ != DECKY_DSP_TARGET
#error Wrong Hexagon or HVX compiler target
#endif
  if (nres >= 16) {
    qurt_arch_version_t ver = {0};
    if (qurt_sysenv_get_arch_version && !qurt_sysenv_get_arch_version(&ver))
      r[14] = ver.arch_version & 255;
    r[15] = __HEXAGON_ARCH__;
  }""")


def build(zig, engine, cache, vector_only=False, arch=73, retry=False):
    dsp = engine / "dsp"
    if arch not in (73, 75, 79):
        raise ValueError("Unsupported Hexagon target")
    work = cache / f"cooperative-v{arch}"
    work.mkdir(exist_ok=True)
    flags = [zig, "cc", "-target", "hexagon-freestanding-none",
             f"-mcpu=hexagonv{arch}+hvx+hvx_length128b+hvxv{arch}", f"-DDECKY_DSP_TARGET={arch}", "-fPIC", "-O2", "-g0",
             "-fdata-sections", "-fvisibility=hidden", "-fno-stack-protector",
             "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fno-builtin-memmove",
             "-nostdlibinc", "-I", dsp / "sys", "-I", dsp, "-I", dsp / "kernels"]
    if retry:
        flags.append("-DDECKY_RETRY_LEASE")
    if vector_only:
        flags.append("-DTF_NO_MATRIX_UNIT")
    objects = []
    for src in [*sorted(dsp.glob("tf_*.cpp")), dsp / "thorflow_dsp.cpp", dsp / "thorflow_skel.c", dsp / "runtime.c"]:
        if src.name == "tf_bench.cpp":
            modified = patch_info(src.read_text(encoding="utf8"), dsp)
            src = work / src.name
            src.write_text(modified, encoding="utf8")
        if src.name == "tf_flow.cpp":
            modified = patch_flow(src.read_text(encoding="utf8"))
            src = work / src.name
            src.write_text(modified, encoding="utf8")
        opts = ["-x", "c", "-std=c11"] if src.suffix == ".c" else [
            "-x", "c++", "-std=c++17", "-nostdinc++", "-fno-exceptions", "-fno-rtti", "-fno-threadsafe-statics"]
        obj = work / (src.stem + ".o")
        subprocess.run([*flags, *opts, "-c", src, "-o", obj], check=True)
        objects.append(obj)
    out = work / "libthorflow_skel.so"
    subprocess.run([zig, "ld.lld", "-shared", "-soname", out.name, "-Bsymbolic", "--strip-all",
                    "--threads=1", "--hash-style=sysv", "-z", "max-page-size=4096", "-z", "norelro",
                    "--no-rosegment", "-z", "separate-loadable-segments", "-o", out, *objects], check=True)
    return out
