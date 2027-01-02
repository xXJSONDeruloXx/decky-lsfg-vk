# SPDX-License-Identifier: GPL-3.0-or-later
"""Build the Tier 1 runtime."""
import argparse
from pathlib import Path
import subprocess
from tempfile import TemporaryDirectory

HERE = Path(__file__).resolve().parent
REV = "0191905bcd98a758ea073d731960850eda4ab1d1"


def main():
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("engine", type=Path, help="lsfg-hexagon clone containing " + REV)
    parser.add_argument("headers", type=Path, help="Vulkan-Headers clone")
    parser.add_argument("output", type=Path)
    parser.add_argument("--zig", default="zig")
    args = parser.parse_args()
    out = args.output.resolve()
    out.mkdir(parents=True, exist_ok=True)
    with TemporaryDirectory() as tmp:
        root = Path(tmp)
        archive = root / "engine.zip"
        subprocess.run(["git", "-C", args.engine, "archive", "--format=zip", "-o", archive,
                        REV, "dsp", "host"], check=True)
        from zipfile import ZipFile
        with ZipFile(archive) as z:
            z.extractall(root)
        # The Vulkan array decoder changes binding and sampler semantics.
        # Keep the original decoder intact for the 3.1 motion network.
        host = root / "host"
        spv = host / "lsfg_npu_params_spv.c"
        original = spv.read_bytes()
        subprocess.run(["git", "apply", "--whitespace=error", "-"], cwd=root, check=True,
                       input=(HERE / "armada.patch").read_bytes().replace(b"\r\n", b"\n"))
        names = ("fail grow f32 half poly_of cone str image_index by_binding spv_free "
                 "spv_analyse spv_analyse_dxbc dxbc_cbuf").split()
        prefix = "".join(f"#define lnp_{n} l4_{n}\n" for n in names).encode()
        (host / "lsfg_npu_spv4.c").write_bytes(prefix + spv.read_bytes())
        spv.write_bytes(original)
        l4 = host / "lsfg_npu_params_l4.c"
        l4.write_bytes(prefix + l4.read_bytes())
        cc = [args.zig, "cc", "-target", "aarch64-linux-gnu.2.31", "-O2", "-ffp-contract=off"]
        runtime = [*cc, "-std=gnu11", "-D_GNU_SOURCE", "-DDECKY_HYBRID",
                   "-I", host, "-I", args.headers / "include", "-s", "-ffunction-sections",
                   "-fvisibility=hidden", "-Wl,--gc-sections", HERE.parent / "engine.c",
                   HERE.parent / "host.c", "-lm", "-ldl", "-lpthread"]
        subprocess.run([*runtime, "-DPROBE", HERE / "generate.c", *sorted(host.glob("lsfg_npu_*.c")),
                        "-o", out / "probe"], check=True)
        # Tier 2 compiles the same planner as part of its host sources.
        planner = out / "flow_capacity.o"
        subprocess.run([*cc, "-fPIC", "-fvisibility=hidden", "-c", host / "lsfg_npu_vtcm.c",
                        "-o", planner], check=True)
        subprocess.run([*runtime, planner, HERE.parent / "layer.c", "-shared", "-fPIC",
                        "-Wl,-z,nodelete", "-Wl,-z,defs", "-o", out / "libdecky_hexagon.so"], check=True)
        import sys
        sys.path.insert(0, str(HERE.parent))
        from build_dsp import build, targets
        for arch, compiler in targets(args.zig):
            dest = out if arch == 73 else out / f"v{arch}"
            dest.mkdir(exist_ok=True)
            build(compiler, root, root, arch=arch, retry=True).replace(dest / "libthorflow_skel.so")


if __name__ == "__main__":
    main()
