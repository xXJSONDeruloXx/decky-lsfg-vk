"""Bundle Hexagon into a Decky CLI release or build a local test ZIP with Zig 0.13.0."""
import argparse
from pathlib import Path
import hashlib
import json
import os
import subprocess
import sys
from tempfile import TemporaryDirectory
import urllib.request
import zipfile
from build_dsp import build, targets

HERE = Path(__file__).resolve().parent
ROOT = HERE.parents[1]
parser = argparse.ArgumentParser(description=__doc__)
parser.add_argument("cache", type=Path)
parser.add_argument("--bundle", type=Path, help="Add the runtime to an existing Decky CLI ZIP")
args = parser.parse_args()
CACHE = args.cache.resolve()
CACHE.mkdir(parents=True, exist_ok=True)
ZIG = os.getenv("ZIG", "zig")
OUT = args.bundle or ROOT / "out" / "Decky.LSFG-VK.Hexagon.zip"
if args.bundle:
    with zipfile.ZipFile(OUT) as archive:
        if archive.read("Decky LSFG-VK/package.json") != (ROOT / "package.json").read_bytes():
            raise ValueError("Decky archive does not match this checkout")
        if any(name.startswith("Decky LSFG-VK/bin/hexagon/") for name in archive.namelist()):
            raise ValueError("Archive already includes Hexagon")
OUT.parent.mkdir(exist_ok=True)


def checkout(repo, tag, commit):
    path = CACHE / repo.split("/")[-1]
    if not path.exists():
        subprocess.run(["git", "clone", "--depth", "1", "--branch", tag,
                        f"https://github.com/{repo}", path], check=True)
    if subprocess.check_output(["git", "rev-parse", "HEAD"], cwd=path, text=True).strip() != commit:
        raise RuntimeError(f"Unexpected revision of {repo}")
    subprocess.run(["git", "diff", "--exit-code", "HEAD"], cwd=path, check=True)
    return path


def download(url, name, digest):
    path = CACHE / name
    if not path.exists():
        with urllib.request.urlopen(url, timeout=60) as response:
            path.write_bytes(response.read())
    if hashlib.sha256(path.read_bytes()).hexdigest() != digest:
        raise RuntimeError(f"Checksum mismatch for {name}")
    return path


vulkan = checkout("KhronosGroup/Vulkan-Headers", "v1.3.290", "b379292b2ab6df5771ba9870d53cf8b2c9295daf")
from hybrid.build import REV
# Both tiers must compile and ship the same pinned upstream sources.
repo = CACHE / "lsfg-hexagon"
if not repo.exists():
    subprocess.run(["git", "init", repo], check=True)
live = CACHE / "hybrid"
if subprocess.run(["git", "cat-file", "-e", REV], cwd=repo, stderr=subprocess.DEVNULL).returncode:
    subprocess.run(["git", "fetch", "--depth=1", "https://github.com/daniel-h-0/lsfg-hexagon.git", REV], cwd=repo, check=True)
subprocess.run([sys.executable, HERE / "hybrid/build.py", repo, vulkan, live, "--zig", ZIG], check=True)
manifest = json.loads((HERE / "layer.json").read_text())
manifest["layer"]["description"] = "Decky Hexagon Tier 1"
(live / "layer.json").write_text(json.dumps(manifest))
subprocess.run(["git", "archive", "--format=zip", "-o", live / "upstream.zip", REV],
               cwd=repo, check=True)
workspace = TemporaryDirectory(dir=CACHE)
engine = Path(workspace.name)
with zipfile.ZipFile(live / "upstream.zip") as upstream:
    upstream.extractall(engine)
skeletons = {}
for arch, compiler in targets(ZIG):
    name = ("" if arch == 73 else f"v{arch}/") + "libthorflow_skel.so"
    skeletons[name] = build(compiler, engine, CACHE, arch=arch)
    skeletons["hybrid/" + name] = live / name
host = engine / "host"
# The host passes a stable per-connection budget through the existing callback context.
changes = {
    # Once the next timestamp is in flight, its predecessor is immutable.
    # Copy it into the layer's output bank while the DSP generates the next.
    "lsfg_npu_pipe.c": (
        """ok = lsfg_npu_t2_send(p->n, LSFG_NPU_PLAN_AGAIN, (uint32_t)count, ts, t2, 0, 0)
                     && lsfg_npu_recv(p->n, deadline_ms, &d2);""",
        """ok = lsfg_npu_t2_send(p->n, LSFG_NPU_PLAN_AGAIN, (uint32_t)count, ts, t2, 0, 0);
#ifndef PROBE
                extern void decky_t2_copy(const lsfg_npu_t2_buf *, int);
                if (ok) decky_t2_copy(&out_bufs[g-1], g-1);
#endif
                if (ok) ok = lsfg_npu_recv(p->n, deadline_ms, &d2);"""),
    # On Armada's FastRPC, NOMAP can report success but leave the DSP without
    # a usable virtual address. Use the host's mmap + MAP_FD path for DMA-BUFs.
    "lsfg_npu_engine.c": (
        "} else {\n        rc = f->rpc->fastrpc_mmap(LSFG_NPU_RPC_CDSP, fd, NULL, 0, map_len, LSFG_NPU_FASTRPC_MAP_FD_NOMAP);",
        "} else {\n        rc = -1; /* use the mapped path below */"),
    "lsfg_npu_local.c": ("fo.corner = s->cur_corner;",
                         "fo.vtcm_bytes = s->log_ctx ? *(const unsigned *)s->log_ctx : LSFG_NPU_ENGINE_VTCM_NEED; fo.corner = s->cur_corner;"),
    "lsfg_npu_rpc.c": ('void *lib = dlopen("libcdsprpc.so", RTLD_NOW);',
                       'void *lib = dlopen("libcdsprpc.so", RTLD_NOW);\n'
                       '    if (!lib) lib = dlopen("/usr/lib64/vela-npu/libcdsprpc.so", RTLD_NOW);\n'
                       '    if (!lib) {\n'
                       '        /* Steam Runtime 4 exposes Armada libraries under /run/host. */\n'
                       '        dlopen("/run/host/usr/lib64/libyaml-0.so.2", RTLD_NOW | RTLD_LOCAL);\n'
                       '        lib = dlopen("/run/host/usr/lib64/libcdsprpc.so", RTLD_NOW | RTLD_LOCAL);\n'
                       '        if (!lib) lib = dlopen("/run/host/usr/lib64/vela-npu/libcdsprpc.so", RTLD_NOW | RTLD_LOCAL);\n'
                       '    }'),
}
sources = []
for src in sorted(host.glob("*.c")):
    if src.name in changes:
        old, new = changes[src.name]
        text = src.read_text(encoding="utf8")
        if text.count(old) != 1:
            raise RuntimeError(f"Cannot patch {src.name}")
        text = text.replace(old, new)
        if src.name == "lsfg_npu_local.c":
            text += "\nint decky_serving(void) { return atomic_load(&serving); }\n"
        src = CACHE / src.name
        src.write_text(text, encoding="utf8")
    sources.append(src)

flags = [ZIG, "cc", "-target", "aarch64-linux-gnu.2.31", "-O2", "-std=gnu11",
         "-I", host, "-I", vulkan / "include", "-fvisibility=hidden", "-s",
         "-lm", "-ldl", "-lpthread", HERE / "engine.c", HERE / "host.c", *sources]
probe = CACHE / "probe"
layer = CACHE / "libdecky_hexagon.so"
subprocess.run([*flags, "-DPROBE", "-o", probe], check=True)
# The upstream worker is process-lifetime, so the loader must never unload its code.
subprocess.run([*flags, HERE / "layer.c", "-shared", "-fPIC", "-Wl,-z,nodelete", "-Wl,-z,defs",
                "-o", layer], check=True)
# Little-endian ELF e_machine values for EM_AARCH64 and EM_HEXAGON.
for binary, machine in ((probe, 183), (layer, 183),
                        (live / "probe", 183), (live / "libdecky_hexagon.so", 183),
                        *((path, 164) for path in skeletons.values())):
    with binary.open("rb") as f:
        header = f.read(20)
    if header[:4] != b"\x7fELF" or int.from_bytes(header[18:20], "little") != machine:
        raise RuntimeError(f"Unexpected architecture for {binary.name}")

with zipfile.ZipFile(OUT, "a" if args.bundle else "w", compression=zipfile.ZIP_DEFLATED) as z:
    def add(path, name, mode=0o644):
        item = zipfile.ZipInfo("Decky LSFG-VK/" + str(name).replace("\\", "/"))
        item.create_system = 3
        item.external_attr = (0o100000 | mode) << 16
        data = path.read_bytes()
        if path == ROOT / "package.json":
            # Give Decky a distinct version for the experimental frontend bundle.
            metadata = json.loads(data)
            metadata["version"] += "-hexagon"
            data = (json.dumps(metadata, indent=2) + "\n").encode()
        if path.name == "launch":
            data = data.replace(b"\r\n", b"\n")
        z.writestr(item, data, compress_type=zipfile.ZIP_DEFLATED)

    if not args.bundle:
        for name in ("main.py", "package.json", "plugin.json", "LICENSE", "dist/index.js"):
            add(ROOT / name, name)
        for folder in ("py_modules", "defaults", "dist/assets"):
            for path in sorted((ROOT / folder).rglob("*")):
                if path.is_file() and "__pycache__" not in path.parts:
                    add(path, path.relative_to(ROOT))
        for entry in json.loads((ROOT / "package.json").read_text(encoding="utf8"))["remote_binary"]:
            archive = download(entry["url"], entry["name"], entry["sha256hash"])
            add(archive, "bin/" + archive.name)
    for path in (probe, layer, HERE / "layer.json", HERE / "launch"):
        add(path, "bin/hexagon/" + path.name, 0o755 if path == probe else 0o644)
    for name, path in skeletons.items():
        add(path, "bin/hexagon/" + name)
    for name in ("probe", "libdecky_hexagon.so", "layer.json"):
        add(live / name, "bin/hexagon/hybrid/" + name, 0o755 if name == "probe" else 0o644)
    for path in (HERE / "hybrid").iterdir():
        if path.is_file():
            add(path, "source/hexagon/hybrid/" + path.name)
    for path in HERE.iterdir():
        if path.is_file():
            add(path, "source/hexagon/" + path.name)
    for path in sorted(engine.rglob("*")):
        if path.is_file():
            add(path, "source/lsfg-hexagon/" + path.relative_to(engine).as_posix())
workspace.cleanup()
print(OUT)
