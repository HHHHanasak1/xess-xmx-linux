#!/usr/bin/env python3
# release-sandbox.py - runs tools/make-release.py on a made-up tree and checks that neither archive can get the other
# one's builds: stand-ins for the five binaries that exist as a regular and as a debug build (the shim, the D3D11
# bridge, the two FSR DLLs, the layer), each with or without the text the script takes for a developer switch.
#   1. the regular builds make a regular archive, the debug builds a debug archive (tools/xell-probe.sh only there,
#      scripts executable)
#   2. one binary of the other kind, any of the five, in either archive: refused, the file named, no archive written
#   3. a version that only looks like a debug one (-debug2, -DEBUG, debug) is a regular archive
#   4. a binary that is absent is refused as missing, not passed because there was nothing to look at
#   5. a file that is not this project's build under one of the borrowed names: refused
#   6. the drivers: the XMX patches' mark (ANV_CM_KERNEL_DIR) in the patched drivers only, no driver that reads the
#      system's driconf files, the unpatched driver there, lib/active on a patched driver, and nothing of the retired
#      perf mode (lib/mesa-perf-<version>/, the performance series' mark xess-xmx-perf)
# The other files of the archive are empty stand-ins; their names come from the script's own "missing:" answer, so
# the list is not repeated here. The sandbox is a temporary folder: nothing outside it is touched.
# Run: python3 tools/tests/release-sandbox.py     (KEEP=1 keeps the sandbox and prints its path)
import os, shutil, subprocess, sys, tempfile, zipfile

TREE = os.path.dirname(os.path.dirname(os.path.dirname(os.path.abspath(__file__))))
# binary -> (what every build of it has, what only its debug build has)
BINARIES = {
    "igdext64.dll": (b"MZ C:\\igdext_trace.log", b"IGDEXT_XELL_PROBE"),
    "dx11bridge/libxess_dx11.dll": (b"MZ [xess-dx11]", b"XESS_DX11_DUMP"),
    "ffxfg/amd_fidelityfx_framegeneration_dx12.dll": (b"MZ ffx_xefg start", b"FFX_XEFG_TRACE"),
    "ffxfg/amd_fidelityfx_upscaler_dx12.dll": (b"MZ ffx_xess start", b"FFX_XESS_JITTER"),
    "layer/libVkLayer_xess_xmx.so": (b"\x7fELF xmx_NegotiateLoaderLayerInterfaceVersion", b"drawprof: recording"),
}
# the other files whose content the script looks at
OWN = {"ffxfg/dxgi.dll": b"MZ dxgi_xefg.log", "vkwrap/vulkan-1.dll": b"MZ xess-xmx vkwrap",
       "lib/libvulkan_intel.so": b"\x7fELF xess-xmx: using the Mesa",
       "lib/mesa-26.3.3/libvulkan_intel.so": b"\x7fELF vkd3d|DXVK ANV_CM_KERNEL_DIR",
       "lib/mesa-stock-26.3.3/libvulkan_intel.so": b"\x7fELF vkd3d|DXVK", "lib/active": b"26.3.3\n"}
checks = fails = 0


def check(ok, what):
    global checks, fails
    checks += 1
    if not ok:
        fails += 1
        print("FAIL: " + what)


def put(sb, rel, data):
    p = os.path.join(sb, rel)
    os.makedirs(os.path.dirname(p), exist_ok=True)
    with open(p, "wb") as f:
        f.write(data)


def builds(sb, debug, other=()):
    """every binary as its regular or its debug build; the ones in `other` as the opposite"""
    for rel, (base, mark) in BINARIES.items():
        put(sb, rel, base + (b" " + mark if debug != (rel in other) else b"") + b"\n")


def release(sb, version):
    """-> (exit status, output, path of the archive or None)"""
    out = os.path.join(sb, "out")
    shutil.rmtree(out, ignore_errors=True)
    r = subprocess.run([sys.executable, os.path.join(sb, "tools", "make-release.py"), version, out],
                       stdout=subprocess.PIPE, stderr=subprocess.STDOUT, universal_newlines=True)
    z = os.path.join(out, "xess-xmx-linux-%s.zip" % version)
    return r.returncode, r.stdout.strip(), z if os.path.isfile(z) else None


def main():
    sb = tempfile.mkdtemp(prefix="xmx-release-sandbox-")
    os.makedirs(os.path.join(sb, "tools"))
    shutil.copy(os.path.join(TREE, "tools", "make-release.py"), os.path.join(sb, "tools", "make-release.py"))
    for rel, data in OWN.items():
        put(sb, rel, data)
    # the rest of the archive: what the script itself calls missing (both kinds of archive)
    for debug, version in ((False, "1"), (True, "1-debug")):
        builds(sb, debug)
        rc, out, z = release(sb, version)
        if out.startswith("missing: "):
            for rel in out[len("missing: "):].split(", "):
                put(sb, rel, b"")
    put(sb, "docs/a.md", b"")
    put(sb, "patches/mesa-0.0/0001-a.patch", b"")

    # 1. each kind of archive from its own builds
    for debug, version in ((False, "20270101"), (True, "20270101-debug")):
        builds(sb, debug)
        rc, out, z = release(sb, version)
        check(rc == 0 and z, "%s builds, version %s: no archive (%s)" % ("debug" if debug else "regular", version, out))
        if not z:
            continue
        with zipfile.ZipFile(z) as zf:
            names = {i.filename: i for i in zf.infolist()}
            top = "xess-xmx-linux-%s/" % version
            check(all(top + rel in names for rel in list(BINARIES) + list(OWN)), version + ": a binary is not in the archive")
            check((top + "tools/xell-probe.sh" in names) == debug, version + ": tools/xell-probe.sh is %s the archive"
                  % ("not in" if debug else "in"))
            check(top + "docs/a.md" in names and top + "patches/mesa-0.0/0001-a.patch" in names,
                  version + ": documents or patches are not in the archive")
            modes = {n: i.external_attr >> 16 for n, i in names.items()}
            check(all(((m & 0o111) != 0) == n.endswith((".sh", ".py")) for n, m in modes.items()),
                  version + ": the executable bit is not exactly on the scripts")
            for rel, (base, mark) in BINARIES.items():
                check((mark in zf.read(top + rel)) == debug, "%s: %s is the wrong build" % (version, rel))

    # 2. one binary of the other kind
    for debug, version in ((False, "20270101"), (True, "20270101-debug")):
        for rel in BINARIES:
            builds(sb, debug, other=(rel,))
            rc, out, z = release(sb, version)
            check(rc != 0 and not z and out.startswith(rel + ":"),
                  "version %s with the %s build of %s: %s" % (version, "regular" if debug else "debug", rel,
                                                             "archive written" if z else out))
        builds(sb, not debug)
        rc, out, z = release(sb, version)
        check(rc != 0 and not z, "version %s with every binary of the other kind: archive written" % version)

    # 3. only a version that ends in -debug is a debug archive
    for version in ("20270101-debug2", "20270101-DEBUG", "20270101debug", "debug-20270101"):
        builds(sb, True)
        rc, out, z = release(sb, version)
        check(rc != 0 and not z, "version %s took the debug builds" % version)
        builds(sb, False)
        rc, out, z = release(sb, version)
        check(rc == 0 and z, "version %s did not take the regular builds (%s)" % (version, out))

    # 4. a binary that is not there
    for debug, version in ((False, "20270101"), (True, "20270101-debug")):
        for rel in BINARIES:
            builds(sb, debug)
            os.remove(os.path.join(sb, rel))
            rc, out, z = release(sb, version)
            check(rc != 0 and not z and out.startswith("missing: ") and rel in out,
                  "version %s without %s: %s" % (version, rel, "archive written" if z else out))

    # 5. another file under a borrowed name
    builds(sb, False)
    foreign = dict(OWN)
    foreign.update({rel: base for rel, (base, mark) in BINARIES.items()})
    del foreign["lib/active"]   # the name of a driver, not a binary (part 6)
    for rel, data in foreign.items():
        put(sb, rel, b"MZ somebody else's file\n")
        rc, out, z = release(sb, "20270101")
        check(rc != 0 and not z and rel in out, "a foreign %s: %s" % (rel, "archive written" if z else out))
        put(sb, rel, data + b"\n")
    rc, out, z = release(sb, "20270101")
    check(rc == 0 and z, "the tree no longer makes an archive after part 5 (%s)" % out)

    # 6. the drivers
    stock_so, patched_so = "lib/mesa-stock-26.3.3/libvulkan_intel.so", "lib/mesa-26.3.3/libvulkan_intel.so"
    for rel, data, what in ((stock_so, b"\x7fELF vkd3d|DXVK xess-xmx-perf",
                             "a build with the performance series (retired) as the unpatched driver"),
                            (patched_so, b"\x7fELF vkd3d|DXVK ANV_CM_KERNEL_DIR xess-xmx-perf",
                             "the performance series' mark in a patched driver"),
                            (stock_so, b"\x7fELF vkd3d|DXVK ANV_CM_KERNEL_DIR",
                             "a patched driver as the unpatched one"),
                            (patched_so, b"\x7fELF vkd3d|DXVK", "an unpatched driver as the patched one"),
                            (stock_so, b"\x7fELF /usr/share/drirc.d", "a system's driver as the unpatched one"),
                            (patched_so, b"\x7fELF vkd3d|DXVK ANV_CM_KERNEL_DIR /usr/share/drirc.d",
                             "a patched driver that reads the system's driconf files")):
        put(sb, rel, data)
        rc, out, z = release(sb, "20270101")
        check(rc != 0 and not z and rel in out, "%s: %s" % (what, "archive written" if z else out))
        put(sb, rel, OWN[rel])
    # the driver of the retired perf mode in its folder of the releases that had that mode
    perf_so = "lib/mesa-perf-26.3.3/libvulkan_intel.so"
    put(sb, perf_so, b"\x7fELF vkd3d|DXVK xess-xmx-perf")
    rc, out, z = release(sb, "20270101")
    check(rc != 0 and not z and perf_so in out, "lib/mesa-perf-26.3.3/: %s" % ("archive written" if z else out))
    shutil.rmtree(os.path.join(sb, "lib", "mesa-perf-26.3.3"))
    os.remove(os.path.join(sb, stock_so))
    rc, out, z = release(sb, "20270101")
    check(rc != 0 and not z and "lib/mesa-stock-" in out,
          "no unpatched driver: %s" % ("archive written" if z else out))
    put(sb, stock_so, OWN[stock_so])
    put(sb, "lib/active", b"stock-26.3.3\n")
    rc, out, z = release(sb, "20270101")
    check(rc != 0 and not z and "lib/active" in out,
          "lib/active on the unpatched driver: %s" % ("archive written" if z else out))
    put(sb, "lib/active", OWN["lib/active"])
    rc, out, z = release(sb, "20270101")
    check(rc == 0 and z, "the tree no longer makes an archive after part 6 (%s)" % out)

    if os.environ.get("KEEP"):
        print("sandbox kept: " + sb)
    else:
        shutil.rmtree(sb, ignore_errors=True)
    print("release-sandbox: all %d checks passed" % checks if not fails else
          "release-sandbox: %d of %d checks FAILED (KEEP=1 keeps the sandbox)" % (fails, checks))
    return 1 if fails else 0


if __name__ == "__main__":
    sys.exit(main())
