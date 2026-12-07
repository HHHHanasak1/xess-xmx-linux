#!/usr/bin/env python3
"""cmds.py <drawprof report> [...] - where the GPU time of a drawprof recording went, per frame (= present).

For reports of XMX_LAYER_DRAWPROF=<csv> with XMX_LAYER_DRAWPROF_CMDS=1 (<csv>.r<n>, docs/dev/debugging.md): the whole
command buffers (pseudo pipelines oth c0de00000000qqff, qq = the queue family), the real pipelines (graphics: vs, fs or
oth set, compute: cs set), every command type (oth c0de0000000000tt), and the remainder = command buffers - everything
timed, i.e. the GPU time inside command buffers that no time stamp pair covers (pipeline fill/drain between the pairs,
commands in secondary command buffers inside a render pass, ...). Several files: each one, then all of them summed.
"""
import re
import sys
from collections import defaultdict

PSEUDO = 0xC0DE
CMDBUF = 0xFF
# the type table of layer/src/drawprof.h (XDP_CMD_TYPES); KHR/EXT aliases share the type of their command
TYPES = {
    0x01: "PipelineBarrier", 0x02: "PipelineBarrier2", 0x03: "BeginRendering", 0x04: "EndRendering",
    0x05: "EndRendering2KHR", 0x06: "BeginRenderPass", 0x07: "BeginRenderPass2", 0x08: "NextSubpass",
    0x09: "NextSubpass2", 0x0A: "EndRenderPass", 0x0B: "EndRenderPass2", 0x0C: "ClearAttachments",
    0x0D: "ClearColorImage", 0x0E: "ClearDepthStencilImage", 0x0F: "CopyBuffer", 0x10: "CopyBuffer2",
    0x11: "CopyImage", 0x12: "CopyImage2", 0x13: "CopyBufferToImage", 0x14: "CopyBufferToImage2",
    0x15: "CopyImageToBuffer", 0x16: "CopyImageToBuffer2", 0x17: "BlitImage", 0x18: "BlitImage2",
    0x19: "ResolveImage", 0x1A: "ResolveImage2", 0x1B: "FillBuffer", 0x1C: "UpdateBuffer",
    0x1D: "CopyQueryPoolResults", 0x1E: "ResetQueryPool", 0x1F: "BeginQuery", 0x20: "EndQuery",
    0x21: "WriteTimestamp", 0x22: "WriteTimestamp2", 0x23: "SetEvent", 0x24: "SetEvent2", 0x25: "ResetEvent",
    0x26: "ResetEvent2", 0x27: "WaitEvents", 0x28: "WaitEvents2", 0x29: "ExecuteCommands",
    0x2A: "BeginConditionalRenderingEXT", 0x2B: "EndConditionalRenderingEXT", 0x2C: "BuildAccelerationStructuresKHR",
    0x2D: "CopyAccelerationStructureKHR", 0x2E: "WriteAccelerationStructuresPropertiesKHR", 0x2F: "TraceRaysKHR",
    0x30: "TraceRaysIndirectKHR", 0x31: "TraceRaysIndirect2KHR", 0x32: "PreprocessGeneratedCommandsEXT",
}


def parse(path):
    """-> dict(secs, presents, lost, notes=[the other comment lines], rows=[(vs, fs, oth, cs, calls, us)])"""
    r = dict(path=path, secs=0.0, presents=0, lost=0, notes=[], rows=[])
    with open(path) as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("vs,"):
                continue
            if line.startswith("# seconds"):
                w = line[1:].split()
                for k in ("seconds", "presents", "lost"):
                    if k in w and w.index(k) + 1 < len(w):
                        v = w[w.index(k) + 1]
                        r[{"seconds": "secs"}.get(k, k)] = float(v) if k == "seconds" else int(v)
                continue
            if line.startswith("#"):
                r["notes"].append(line)
                continue
            p = line.split(",")
            if len(p) != 6:
                continue
            r["rows"].append((int(p[0], 16), int(p[1], 16), int(p[2], 16), int(p[3], 16), int(p[4]), float(p[5])))
    return r


def kind(vs, fs, oth, cs):
    """('cmdbuf', family) | ('cmd', type) | ('graphics', None) | ('compute', None) | ('nohash', None)"""
    if not vs and not fs and not cs and oth >> 48 == PSEUDO:
        if oth & 0xFF == CMDBUF:
            return "cmdbuf", (oth >> 8) & 0xFF
        return "cmd", oth & 0xFF
    if cs:
        return "compute", None
    if vs or fs or oth:
        return "graphics", None
    return "nohash", None


def show(r):
    n = r["presents"]
    per = 1.0 / n if n else 1.0
    head = f"== {r['path']}: {r['secs']:.2f} s, {n} presents"
    if n and r["secs"]:
        head += f" ({n / r['secs']:.1f}/s)"
    print(head + f", lost pairs {r['lost']}")
    if not n:
        print("   (no presents: totals instead of per frame)")
    for note in r["notes"]:
        print("   " + note)
    cb = defaultdict(lambda: [0, 0.0])     # family -> calls, us
    cmd = defaultdict(lambda: [0, 0.0])    # type -> calls, us
    pipes = defaultdict(lambda: [0, 0.0])  # graphics / compute / nohash -> calls, us
    for vs, fs, oth, cs, calls, us in r["rows"]:
        k, a = kind(vs, fs, oth, cs)
        e = cb[a] if k == "cmdbuf" else cmd[a] if k == "cmd" else pipes[k]
        e[0] += calls
        e[1] += us
    cbus = sum(e[1] for e in cb.values())
    cbn = sum(e[0] for e in cb.values())
    pct = (lambda us: f"{100.0 * us / cbus:9.1f}") if cbus else (lambda us: f"{'-':>9}")
    unit = "frame" if n else "total"
    print(f"   {'':44}{'calls/' + unit:>14}{'us/' + unit:>14}{'% cmdbuf':>9}")

    def row(name, calls, us, ind=0):
        print(f"   {' ' * ind}{name:{44 - ind}}{calls * per:14.2f}{us * per:14.1f}{pct(us)}")

    if not cb:
        print("   no command buffer rows (c0de...ff): recorded without XMX_LAYER_DRAWPROF_CMDS=1?")
    row("command buffers (whole)", cbn, cbus)
    if len(cb) > 1 or any(f for f in cb if f != 0):
        for f in sorted(cb):
            row("queue family " + ("16 and up" if f == 0xFF else str(f)), cb[f][0], cb[f][1], 3)
    timed = 0.0
    for k, name in (("graphics", "graphics pipelines (draws)"), ("compute", "compute pipelines (dispatches)"),
                    ("nohash", "pipelines without SPIR-V hashes")):
        if k in pipes:
            row(name, pipes[k][0], pipes[k][1])
            timed += pipes[k][1]
    cmdn = sum(e[0] for e in cmd.values())
    cmdus = sum(e[1] for e in cmd.values())
    row("commands", cmdn, cmdus)
    for t in sorted(cmd, key=lambda t: -cmd[t][1]):
        row(TYPES.get(t, f"type 0x{t:02x}"), cmd[t][0], cmd[t][1], 3)
    timed += cmdus
    row("timed in total (pipelines + commands)", sum(e[0] for e in pipes.values()) + cmdn, timed)
    if cb:
        print(f"   {'remainder = command buffers - timed':44}{'':14}{(cbus - timed) * per:14.1f}{pct(cbus - timed)}")
    if len(cb) > 1:
        print("   note: several queue families - work that overlaps across queues counts once per queue")
    if r["lost"]:
        m = re.search(r"command buffers without their end \(in lost\) (\d+)", " ".join(r["notes"]))
        nopen = int(m.group(1)) if m else 0
        if r["lost"] > nopen:
            print(f"   note: {r['lost'] - nopen} call pairs lost (a command buffer's query pool full, or its results "
                  "not readable): their time is in the remainder (too large)")
        if nopen:
            print(f"   note: {nopen} command buffers without their end time stamp: their calls are timed, their "
                  "whole time is missing (remainder too small)")
    print()


def main():
    if len(sys.argv) < 2:
        sys.exit(__doc__)
    reps = [parse(p) for p in sys.argv[1:]]
    for r in reps:
        show(r)
    if len(reps) > 1:
        rows = defaultdict(lambda: [0, 0.0])
        for r in reps:
            for vs, fs, oth, cs, calls, us in r["rows"]:
                rows[(vs, fs, oth, cs)][0] += calls
                rows[(vs, fs, oth, cs)][1] += us
        show(dict(path=f"all {len(reps)} files", secs=sum(r["secs"] for r in reps),
                  presents=sum(r["presents"] for r in reps), lost=sum(r["lost"] for r in reps), notes=[],
                  rows=[k + tuple(v) for k, v in rows.items()]))


if __name__ == "__main__":
    main()
