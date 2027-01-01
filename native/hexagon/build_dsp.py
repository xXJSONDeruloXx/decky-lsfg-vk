# SPDX-License-Identifier: GPL-3.0-or-later
"""Build the cooperative Hexagon library from pinned lsfg-hexagon v0.2.2."""
import subprocess
from pathlib import Path


def patch_flow(text):
    # Only the 4 MiB layout keeps authoritative frame history in DDR.
    # Reconstruct all VTCM addresses and masks on each invocation.
    scope = """
struct FrameLease {
  tf_flow *f;
  explicit FrameLease(tf_flow *flow) : f(flow) {}
  bool acquire() {
    if (!f->vtcm_4m || f->vtcm_need != (4u << 20)) return false;
    if (tf_vtcm_acquire(&f->fv, f->vtcm_need, 5000)) return false;
    f->vt = (uint8_t*)f->fv.ptr;
    f->vtcm_valid = 0;
    return true;
  }
  ~FrameLease() {
    f->vtcm_valid = 0;
    f->vt = nullptr;
    tf_vtcm_release(&f->fv);
  }
};
"""
    edits = [
        ("    vneed = f->vtcm_need;", """    vneed = f->vtcm_need;
    if (!f->vtcm_4m || tf_vtcm_release(&f->fv)) { tf_flow_close(f); return TF_ERR_VTCM; }
    f->vt = nullptr;
    f->vtcm_valid = 0;"""),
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


def build(zig, engine, cache, vector_only=False):
    dsp = engine / "dsp"
    work = cache / "cooperative"
    work.mkdir(exist_ok=True)
    flags = [zig, "cc", "-target", "hexagon-freestanding-none",
             "-mcpu=hexagonv73+hvx+hvx_length128b+hvxv73", "-fPIC", "-O2", "-g0",
             "-fdata-sections", "-fvisibility=hidden", "-fno-stack-protector",
             "-fno-unwind-tables", "-fno-asynchronous-unwind-tables", "-fno-builtin-memmove",
             "-nostdlibinc", "-I", dsp / "sys", "-I", dsp, "-I", dsp / "kernels"]
    if vector_only:
        flags.append("-DTF_NO_MATRIX_UNIT")
    objects = []
    for src in [*sorted(dsp.glob("tf_*.cpp")), dsp / "thorflow_dsp.cpp", dsp / "thorflow_skel.c", dsp / "runtime.c"]:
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
