#!/usr/bin/env python3
"""Generate haotian ACK 6.18 module staging and modules.{load,dep,alias,softdep}.

Inputs
  * /home/aric/h17/gki-7.3/out-gki-bringup-618   (6.18 build output, all .ko)
  * /home/aric/h17/gki-7.3/out-gki-bringup-618/.config.gki-defconfig-base
  * /home/aric/h17/neoteric/device/xiaomi/haotian-kernel (6.6.163 golden
    vendor_ramdisk / vendor_dlkm / system_dlkm modules.load)

Outputs
  * /home/aric/h17/gki-7.3/out-images-618/staging/
      vendor_ramdisk/lib/modules/{*.ko,modules.load,modules.dep,
                                  modules.alias,modules.softdep}
      vendor_dlkm/lib/modules/{*.ko,modules.load,modules.dep,
                               modules.alias,modules.softdep,
                               modules.blocklist}
      system_dlkm/lib/modules/modules.load
      system_dlkm/lib/modules/<utsrelease>/{*.ko,modules.load,
                                            modules.dep,modules.alias,
                                            modules.softdep}

Partition policy (load order vendor_ramdisk -> system_dlkm -> vendor_dlkm)
  * vendor_ramdisk : every built .ko whose name is in the 6.6.163 golden
    vendor_ramdisk/modules.load, plus the complete transitive closure over
    hard `depends` and `pre:` softdeps.
  * system_dlkm    : GKI system_dlkm modules: names in golden
    system_dlkm/modules.load OR modules controlled by a pristine
    gki_defconfig `=m` symbol (via source Makefiles/control config), minus
    modules already placed in vendor_ramdisk, plus transitive dependencies.
  * vendor_dlkm    : all remaining built vendor .ko plus transitive
    dependencies.

Every partition's modules.load is a deterministic Kahn topological sort
(tie-break: 6.6.163 golden order, then filename). Hard assertions:
  * 0 dependency cycles
  * 0 missing .ko references
  * 0 duplicate module assignments / load entries
  * every dependency of a module in modules.load is earlier in the same
    modules.load or lives in an earlier partition
  * all modules share the build's vermagic/utsrelease
  * every modinfo dependency has a Module.symvers provider

modules.{dep,alias,softdep} are produced with depmod and Android runtime
path normalized for Toybox `modprobe -d DIR`:
  vendor_ramdisk -> /lib/modules/<name>.ko (first-stage ramdisk path)
  system_dlkm    -> relative <name>.ko under /system_dlkm/lib/modules/<release>
                    (matching stock 6.6.118 runtime layout)
  vendor_dlkm    -> /vendor/lib/modules/<name>.ko\n                    (stock runtime symlink -> /vendor_dlkm/lib/modules)
Cross-partition dependencies are omitted from modules.dep because they are
already loaded by an earlier partition; Toybox modprobe resolves every
modules.dep token literally and does not skip already-loaded modules.
"""
import argparse
import glob
import heapq
import os
import re
import shutil
import subprocess
import sys
import tempfile

ROOT = "/home/aric/h17/gki-7.3"
DEFAULT_OUT = os.path.join(ROOT, "out-gki-bringup-618")
DEFAULT_STAGING = os.path.join(ROOT, "out-images-618", "staging")
DEFAULT_GOLDEN = "/home/aric/h17/neoteric/device/xiaomi/haotian-kernel"
DEFAULT_SRC = os.path.join(ROOT, "kernel-6.18")
DEFAULT_OOT = os.path.join(ROOT, "out-oot-618")
LLVM_STRIP = "/home/aric/h17/neoteric/prebuilts/clang/host/linux-x86/clang-r596125/bin/llvm-strip"
EXCLUDE_MODULES = {
    "coresight.ko",
    "coresight-funnel.ko",
    "coresight-replicator.ko",
    "coresight-etm4x.ko",
    "coresight-trbe.ko",
}

PARTITIONS = ("vendor_ramdisk", "system_dlkm", "vendor_dlkm")
LOAD_NAMES = ("vendor_ramdisk", "system_dlkm", "vendor_dlkm")
PREFIX = {
    "vendor_ramdisk": "/lib/modules",
    "system_dlkm": "/system_dlkm/lib/modules",
    "vendor_dlkm": "/vendor/lib/modules",
}
GOLDEN_SUBDIR = {
    "vendor_ramdisk": "",
    "vendor_dlkm": "",
    "system_dlkm": "system_dlkm",
}


def norm(name):
    """Module names in modinfo use '_' while filenames may use '-'."""
    return name.replace("-", "_")


def die(msg):
    print("ERROR: " + msg, file=sys.stderr)
    sys.exit(1)


def read_lines(path):
    with open(path, errors="replace") as f:
        return [l.rstrip("\n") for l in f]


def load_module_list(path):
    if not os.path.isfile(path):
        die("missing module list: " + path)
    items = []
    for line in read_lines(path):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        if not line.endswith(".ko"):
            line += ".ko"
        items.append(line)
    return items


def parse_config_m(path):
    """Return set of CONFIG_FOO symbols whose value is 'm'."""
    if not os.path.isfile(path):
        die("missing config file: " + path)
    syms = set()
    for line in read_lines(path):
        m = re.match(r"^CONFIG_([A-Za-z0-9_]+)=m$", line)
        if m:
            syms.add(m.group(1))
    return syms


def parse_symvers(path):
    """Parse Module.symvers; return (symbol_count, provider_basenames)."""
    if not os.path.isfile(path):
        die("missing Module.symvers: " + path)
    syms = 0
    providers = set()
    with open(path, errors="replace") as f:
        for line in f:
            parts = line.rstrip("\n").split("\t")
            if len(parts) < 3:
                continue
            syms += 1
            mod = parts[2]
            providers.add(norm(os.path.basename(mod)))
    return syms, providers


def modinfo_field(path, field):
    try:
        return subprocess.check_output(
            ["modinfo", "-F", field, path],
            stderr=subprocess.DEVNULL, text=True).strip()
    except subprocess.CalledProcessError:
        return ""


def parse_softdep_pre(value):
    """Parse `modinfo -F softdep` output (possibly multiple lines).

    Values look like `pre: a b post: c` or multiple `pre:` values.
    Only pre: dependencies are returned (normalized).
    """
    deps = []
    for line in value.splitlines():
        line = line.strip()
        if not line:
            continue
        # split on pre:/post: markers, keep pre sections
        parts = re.split(r"\b(pre|post):", line)
        # parts = [prefix, marker, values, marker, values...]
        for i in range(1, len(parts) - 1, 2):
            if parts[i] != "pre":
                continue
            for tok in parts[i + 1].split():
                tok = tok.strip()
                if tok:
                    deps.append(tok)
    return deps


def join_continues(text):
    lines = []
    cur = ""
    for raw in text.splitlines():
        s = raw.rstrip()
        if s.endswith("\\"):
            cur += s[:-1] + " "
            continue
        cur += s
        lines.append(cur)
        cur = ""
    if cur:
        lines.append(cur)
    return lines


class SourceConfigMapper:
    """Map a built .ko object path to the CONFIG_* symbols in its Makefile."""

    def __init__(self, src_root):
        self.src_root = src_root
        self._mf_cache = {}

    def _makefile(self, reldir):
        if reldir in self._mf_cache:
            return self._mf_cache[reldir]
        path = os.path.join(self.src_root, reldir, "Makefile")
        if os.path.isfile(path):
            with open(path, errors="replace") as f:
                lines = join_continues(f.read())
        else:
            lines = []
        self._mf_cache[reldir] = lines
        return lines

    def configs_for_ko(self, out_root, ko_path):
        rel = os.path.relpath(ko_path, out_root)
        reldir = os.path.dirname(rel)
        base = os.path.basename(rel)[:-3]  # strip .ko
        syms = set()
        pattern = re.compile(r"(?<![\w.-])" + re.escape(base) + r"\.o\b")
        for line in self._makefile(reldir):
            if pattern.search(line):
                syms.update(re.findall(r"CONFIG_([A-Za-z0-9_]+)", line))
        if syms:
            return syms

        # Composite/directory module: walk ancestors looking for
        # obj-$(CONFIG_X) += <subdir>/.
        cur = reldir
        while cur and cur != ".":
            parent = os.path.dirname(cur)
            sub = os.path.basename(cur)
            subpat = re.compile(r"(?<![\w.-])" + re.escape(sub) + r"/")
            for line in self._makefile(parent):
                if subpat.search(line):
                    syms.update(re.findall(r"CONFIG_([A-Za-z0-9_]+)", line))
            if syms:
                return syms
            cur = parent
        return syms


def kahn_topo(modules, edges, priority):
    """Deterministic Kahn topological sort (dependencies emitted first).

    modules : iterable of module filenames
    edges   : dict module -> set(deps inside same partition)
    priority: callable(module) -> sortable key
    Returns (ordered_list, cycle_nodes).
    """
    modset = set(modules)
    indeg = {m: 0 for m in modset}
    dependents = {m: set() for m in modset}
    for m in modset:
        for d in edges.get(m, ()):
            if d in modset:
                indeg[m] += 1
                dependents[d].add(m)
    heap = []
    for m in modset:
        if indeg[m] == 0:
            heapq.heappush(heap, (priority(m), m))
    out = []
    while heap:
        _, m = heapq.heappop(heap)
        out.append(m)
        for dep in dependents[m]:
            indeg[dep] -= 1
            if indeg[dep] == 0:
                heapq.heappush(heap, (priority(dep), dep))
    if len(out) != len(modset):
        cycle_nodes = sorted(m for m in modset if indeg[m] > 0)
        return out, cycle_nodes
    return out, []


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default=DEFAULT_OUT)
    ap.add_argument("--staging", default=DEFAULT_STAGING)
    ap.add_argument("--golden", default=DEFAULT_GOLDEN)
    ap.add_argument("--src", default=DEFAULT_SRC)
    ap.add_argument("--oot-dir", default=DEFAULT_OOT)
    ap.add_argument("--no-strip", action="store_true")
    ags = ap.parse_args()

    out = os.path.abspath(ags.out)
    staging = os.path.abspath(ags.staging)
    golden = os.path.abspath(ags.golden)
    src = os.path.abspath(ags.src)

    for p in (out, golden, src):
        if not os.path.isdir(p):
            die("directory not found: " + p)
    if not os.path.isfile(os.path.join(out, "Module.symvers")):
        die("Module.symvers not found under " + out)

    release = read_lines(os.path.join(out, "include/config/kernel.release"))[0].strip()
    if not release:
        die("empty kernel release")
    base_cfg = os.path.join(out, ".config.gki-defconfig-base")
    if not os.path.isfile(base_cfg):
        die("missing pristine gki_defconfig snapshot: " + base_cfg)
    base_m = parse_config_m(base_cfg)
    if not base_m:
        die("no =m symbols found in " + base_cfg)

    golden_vr = load_module_list(os.path.join(golden, "vendor_ramdisk/modules.load"))
    golden_vd = load_module_list(os.path.join(golden, "vendor_dlkm/modules.load"))
    golden_sd = load_module_list(os.path.join(golden, "system_dlkm/modules.load"))
    golden_orders = {
        "vendor_ramdisk": {m: i for i, m in enumerate(golden_vr)},
        "system_dlkm": {m: i for i, m in enumerate(golden_sd)},
        "vendor_dlkm": {m: i for i, m in enumerate(golden_vd)},
    }
    golden_sets = {
        "vendor_ramdisk": set(golden_vr),
        "system_dlkm": set(golden_sd),
        "vendor_dlkm": set(golden_vd),
    }

    # ---- discover all built modules ----
    ko_paths = sorted(glob.glob(os.path.join(out, "**", "*.ko"), recursive=True))
    if not ko_paths:
        die("no .ko files found under " + out)
    built = {}
    excluded_seen = []
    for p in ko_paths:
        f = os.path.basename(p)
        if f in EXCLUDE_MODULES:
            excluded_seen.append(f)
            continue
        if f in built:
            die("duplicate .ko basename: %s (%s and %s)" % (f, built[f], p))
        built[f] = p

    oot_set = set()
    oot_dir = os.path.abspath(ags.oot_dir) if ags.oot_dir else ""
    if oot_dir and os.path.isdir(oot_dir):
        for p in sorted(glob.glob(os.path.join(oot_dir, "**", "*.ko"), recursive=True)):
            f = os.path.basename(p)
            if f in EXCLUDE_MODULES:
                excluded_seen.append(f)
                continue
            if f in built:
                die("duplicate .ko basename between in-tree and OOT: %s (%s and %s)" % (f, built[f], p))
            built[f] = p
            oot_set.add(f)

    built_set = set(built)

    symvers_count, symvers_providers = parse_symvers(os.path.join(out, "Module.symvers"))
    if oot_dir and os.path.isdir(oot_dir):
        for sv in sorted(glob.glob(os.path.join(oot_dir, "**", "Module.symvers"), recursive=True)):
            c, provs = parse_symvers(sv)
            symvers_count += c
            symvers_providers |= provs

    # ---- parse modinfo for every module ----
    hard_deps = {}
    pre_deps = {}
    all_deps = {}
    aliases = {}
    missing_ko = []
    softdep_missing = []
    vermagic_bad = []
    symver_bad = []
    total_hard_edges = 0
    total_pre_edges = 0
    target_vermagic_prefix = release + " "
    for f in sorted(built):
        p = built[f]
        vmagic = modinfo_field(p, "vermagic")
        if not vmagic.startswith(target_vermagic_prefix):
            vermagic_bad.append((f, vmagic))
        dep_raw = modinfo_field(p, "depends")
        hdeps = []
        for d in dep_raw.split(","):
            d = d.strip()
            if not d:
                continue
            dnorm = norm(d)
            matches = [bf for bf in built_set if norm(bf[:-3]) == dnorm]
            if not matches:
                missing_ko.append((f, d))
                continue
            if norm(d) not in symvers_providers:
                symver_bad.append((f, d))
            hdeps.append(matches[0])
        hdeps = sorted(set(hdeps))
        pdeps = []
        for d in parse_softdep_pre(modinfo_field(p, "softdep")):
            if d.endswith(".ko"):
                d = d[:-3]
            dnorm = norm(d)
            matches = [bf for bf in built_set if norm(bf[:-3]) == dnorm]
            if not matches:
                # Optional `pre:` softdeps may name modules that this
                # bring-up build has not ported yet; they are not hard
                # dependencies and must not be fabricated.
                softdep_missing.append((f, d))
                continue
            pdeps.append(matches[0])
        pdeps = sorted(set(pdeps))
        hard_deps[f] = hdeps
        pre_deps[f] = pdeps
        all_deps[f] = sorted(set(hdeps) | set(pdeps))
        total_hard_edges += len(hdeps)
        total_pre_edges += len(pdeps)
        aliases[f] = [a for a in modinfo_field(p, "alias").splitlines() if a]

    if missing_ko:
        die("missing .ko references: %s" % missing_ko[:20])
    if symver_bad:
        die("deps without Module.symvers provider: %s" % symver_bad[:20])

    # ---- partition 1: vendor_ramdisk (golden basis + transitive closure) ----
    vr_seed = sorted(f for f in built_set if f in golden_sets["vendor_ramdisk"])
    vr_set = set(vr_seed)
    vr_fill = []
    changed = True
    while changed:
        changed = False
        for f in sorted(vr_set):
            for d in all_deps[f]:
                if d not in vr_set:
                    vr_set.add(d)
                    vr_fill.append((f, d))
                    changed = True
    vr_fill.sort()

    # ---- GKI core =m detection via pristine gki_defconfig snapshot ----
    mapper = SourceConfigMapper(src)
    gki_core = set()
    unmapped_cfg = []
    for f in sorted(built_set):
        if f in oot_set:
            continue
        syms = mapper.configs_for_ko(out, built[f])
        if not syms:
            unmapped_cfg.append(f)
        if syms & base_m:
            gki_core.add(f)
    if unmapped_cfg:
        die("could not map controlling CONFIG for: %s" % unmapped_cfg[:20])

    # ---- partition 2: system_dlkm (golden sd + GKI =m, minus vr) ----
    sd_basis = (golden_sets["system_dlkm"] & built_set) | gki_core
    sd_seed = sorted(sd_basis - vr_set)
    sd_set = set(sd_seed)
    sd_fill = []
    changed = True
    while changed:
        changed = False
        for f in sorted(sd_set):
            for d in all_deps[f]:
                if d in vr_set or d in sd_set:
                    continue
                if d not in built_set:
                    die("system_dlkm missing dependency .ko: %s -> %s" % (f, d))
                sd_set.add(d)
                sd_fill.append((f, d))
                changed = True
    sd_fill.sort()

    # ---- partition 3: vendor_dlkm (remaining + transitive deps) ----
    vd_set = built_set - vr_set - sd_set
    vd_seed = set(vd_set)
    vd_fill = []
    changed = True
    while changed:
        changed = False
        for f in sorted(vd_set):
            for d in all_deps[f]:
                if d in vr_set or d in sd_set or d in vd_set:
                    continue
                if d not in built_set:
                    die("vendor_dlkm missing dependency .ko: %s -> %s" % (f, d))
                vd_set.add(d)
                vd_fill.append((f, d))
                changed = True
    vd_fill.sort()

    sets = {
        "vendor_ramdisk": vr_set,
        "system_dlkm": sd_set,
        "vendor_dlkm": vd_set,
    }
    fills = {
        "vendor_ramdisk": vr_fill,
        "system_dlkm": sd_fill,
        "vendor_dlkm": vd_fill,
    }

    # ---- partition sanity assertions ----
    all_assigned = set()
    dup_assign = []
    for p in PARTITIONS:
        for m in sets[p]:
            if m in all_assigned:
                dup_assign.append(m)
            all_assigned.add(m)
    if dup_assign:
        die("duplicate module assignments across partitions: %s" % dup_assign)
    if all_assigned != built_set:
        die("partition union mismatch: unassigned=%s extra=%s" %
            (sorted(built_set - all_assigned), sorted(all_assigned - built_set)))

    # ---- deterministic Kahn topo sort per partition ----
    part_of = {}
    for p in PARTITIONS:
        for m in sets[p]:
            part_of[m] = p

    orders = {}
    cycles = []
    for p in PARTITIONS:
        gorder = golden_orders[p]
        fallback = len(gorder) + 1

        def priority(m, gorder=gorder, fallback=fallback):
            return (gorder.get(m, fallback), m)

        edges = {m: set(all_deps[m]) & sets[p] for m in sets[p]}
        ordered, cyc = kahn_topo(sets[p], edges, priority)
        if cyc:
            cycles.append((p, cyc))
        orders[p] = ordered
    if cycles:
        die("dependency cycles detected: %s" % [(p, c[:10]) for p, c in cycles])

    # ---- hard ordering assertion across the three loads ----
    load_pos = {}
    for p in PARTITIONS:
        if len(orders[p]) != len(set(orders[p])):
            die("duplicate entries in %s modules.load" % p)
        for idx, m in enumerate(orders[p]):
            load_pos[m] = (PARTITIONS.index(p), idx)

    order_violations = []
    for p in PARTITIONS:
        pidx = PARTITIONS.index(p)
        for idx, m in enumerate(orders[p]):
            for d in all_deps[m]:
                if d not in load_pos:
                    order_violations.append((m, d, "not loaded"))
                    continue
                dpidx, didx = load_pos[d]
                if dpidx < pidx:
                    continue
                if dpidx == pidx and didx < idx:
                    continue
                order_violations.append((m, d, "dep in %s@%d not before %s@%d"
                                         % (PARTITIONS[dpidx], didx, p, idx)))
    if order_violations:
        die("modules.load dependency order violations: %s" % order_violations[:20])

    # ---- generate staging tree ----
    if staging in ("/", "") or not os.path.basename(staging):
        die("refusing unsafe staging path: " + staging)
    if os.path.isdir(staging):
        shutil.rmtree(staging)
    os.makedirs(staging)

    vrdir = os.path.join(staging, "vendor_ramdisk", "lib", "modules")
    vddir = os.path.join(staging, "vendor_dlkm", "lib", "modules")
    sddir = os.path.join(staging, "system_dlkm", "lib", "modules")
    sdver = os.path.join(sddir, release)
    for d in (vrdir, vddir, sddir, sdver):
        os.makedirs(d, exist_ok=True)

    # Preserve stock /etc metadata (build.prop, NOTICE, fs_config*) in the
    # dlkm images; they are otherwise absent because staging only carries
    # generated modules/metadata.
    skeleton = os.path.join(os.path.dirname(os.path.abspath(__file__)),
                            "dlkm-skeleton")
    for part in ("vendor_dlkm", "system_dlkm"):
        src_etc = os.path.join(skeleton, part, "etc")
        if not os.path.isdir(src_etc):
            die("missing stock dlkm etc skeleton: " + src_etc)
        shutil.copytree(src_etc, os.path.join(staging, part, "etc"),
                        dirs_exist_ok=True)

    # Android init reads system_dlkm properties before zygote starts.
    # Haotian's vendor API predates automatic memfd selection in libcutils.
    # This GKI has CONFIG_MEMFD_CREATE=y and no /dev/ashmem device.
    prop_path = os.path.join(staging, "system_dlkm", "etc", "build.prop")
    with open(prop_path, "a", encoding="utf-8") as prop:
        prop.write("\nsys.use_memfd=true\n")

    dir_for = {
        "vendor_ramdisk": vrdir,
        "vendor_dlkm": vddir,
        "system_dlkm": sdver,
    }
    for p in PARTITIONS:
        for m in orders[p]:
            shutil.copy2(built[m], os.path.join(dir_for[p], m))
        if not ags.no_strip and os.path.isfile(LLVM_STRIP) and orders[p]:
            staged_kos = [os.path.join(dir_for[p], m) for m in orders[p]]
            r = subprocess.run([LLVM_STRIP, "--strip-debug"] + staged_kos,
                               stdout=subprocess.PIPE, stderr=subprocess.PIPE, text=True)
            if r.returncode != 0:
                die("llvm-strip failed in %s (%d): %s" % (p, r.returncode, r.stderr.strip()))

    # modules.load files (Android init format: .ko suffix)
    with open(os.path.join(vrdir, "modules.load"), "w") as f:
        for m in orders["vendor_ramdisk"]:
            f.write(m + "\n")
    with open(os.path.join(vddir, "modules.load"), "w") as f:
        for m in orders["vendor_dlkm"]:
            f.write(m + "\n")
    # system_dlkm: flat /system_dlkm/lib/modules/modules.load (kept for the
    # image/pack verifier) plus versioned modules.load with .ko suffix,
    # matching the flat .ko files and stock 6.6.118 runtime layout.
    with open(os.path.join(sddir, "modules.load"), "w") as f:
        for m in orders["system_dlkm"]:
            f.write(m + "\n")
    with open(os.path.join(sdver, "modules.load"), "w") as f:
        for m in orders["system_dlkm"]:
            f.write(m + "\n")

    # vendor_dlkm blocklist from golden (if available)
    golden_blocklist = os.path.join(golden, "vendor_dlkm/modules.blocklist")
    if os.path.isfile(golden_blocklist):
        shutil.copy2(golden_blocklist,
                     os.path.join(vddir, "modules.blocklist"))

    # ---- depmod metadata (run on the complete flat staged union) ----
    tmp_root = tempfile.mkdtemp(prefix=".depmod-618-",
                                dir=os.path.dirname(os.path.abspath(staging)))
    try:
        tmp_mods = os.path.join(tmp_root, "lib", "modules", release)
        os.makedirs(tmp_mods)
        for m in sorted(built_set):
            shutil.copy2(built[m], os.path.join(tmp_mods, m))
        for f in ("modules.order", "modules.builtin",
                  "modules.builtin.modinfo"):
            open(os.path.join(tmp_mods, f), "w").close()
        r = subprocess.run(["depmod", "-b", tmp_root, "-a", release],
                           stdout=subprocess.PIPE, stderr=subprocess.PIPE,
                           text=True)
        if r.returncode != 0:
            die("depmod failed (%d): %s" % (r.returncode, r.stderr.strip()))
        depmod_dir = tmp_mods
        dep_lines = read_lines(os.path.join(depmod_dir, "modules.dep"))
        alias_lines = read_lines(os.path.join(depmod_dir, "modules.alias"))
        softdep_lines = read_lines(os.path.join(depmod_dir, "modules.softdep"))
    finally:
        shutil.rmtree(tmp_root, ignore_errors=True)

    # Parse depmod modules.dep: `mod.ko: dep1.ko dep2.ko`
    depmap = {}
    for line in dep_lines:
        if not line.strip():
            continue
        target, sep, rest = line.partition(":")
        target = target.strip()
        if not target.endswith(".ko"):
            continue
        deps = [t.strip() for t in rest.split() if t.strip()]
        depmap[target] = deps
    missing_dep_tokens = []
    for target, deps in depmap.items():
        if target not in built_set:
            missing_dep_tokens.append(target)
        for d in deps:
            if d not in built_set:
                missing_dep_tokens.append(d)
    if missing_dep_tokens:
        die("depmod emitted unknown module names: %s" %
            sorted(set(missing_dep_tokens))[:20])
    if set(depmap) != built_set:
        die("depmod modules.dep coverage mismatch: missing=%s extra=%s" %
            (sorted(built_set - set(depmap))[:10],
             sorted(set(depmap) - built_set)[:10]))

    # Cross-partition dependency direction check (module deps must be in
    # same or earlier partition).
    cross_bad = []
    for target, deps in depmap.items():
        tp = PARTITIONS.index(part_of[target])
        for d in deps:
            dp = PARTITIONS.index(part_of[d])
            if dp > tp:
                cross_bad.append((target, d))
    if cross_bad:
        die("depmod dependency crosses to later partition: %s" % cross_bad[:20])

    def prefixed_parts_allowed(part):
        """Partitions whose modules may appear as deps of this partition."""
        return set(PARTITIONS[:PARTITIONS.index(part) + 1])
    md_header = "# Aliases extracted from modules themselves."
    sd_header = "# Soft dependencies extracted from modules themselves."
    if alias_lines and alias_lines[0].startswith("#"):
        md_header = alias_lines[0]
    if softdep_lines and softdep_lines[0].startswith("#"):
        sd_header = softdep_lines[0]

    metadata_stats = {}
    for p in PARTITIONS:
        pdir = dir_for[p]
        # modules.dep: own-partition entries only. Dependencies from earlier
        # partitions are already loaded and must not be referenced via paths
        # absent at runtime (e.g. /lib/modules after switch_root). Toybox
        # modprobe -d DIR resolves relative entries against DIR; stock
        # system_dlkm uses relative paths inside the versioned directory.
        out_dep = []
        relative_paths = (p == "system_dlkm")
        for target in sorted(sets[p], key=lambda m: m):
            toks = []
            for d in depmap[target]:
                allowed = prefixed_parts_allowed(p)
                if part_of[d] not in allowed:
                    die("internal: dep %s of %s outside allowed partitions" %
                        (d, target))
                if part_of[d] != p:
                    # Earlier-partition dependency: already loaded.
                    continue
                toks.append(d if relative_paths else PREFIX[p] + "/" + d)
            target_tok = target if relative_paths else PREFIX[p] + "/" + target
            out_dep.append("%s:%s" % (target_tok,
                                       (" " + " ".join(toks)) if toks else ""))
        with open(os.path.join(pdir, "modules.dep"), "w") as f:
            f.write("\n".join(out_dep) + ("\n" if out_dep else ""))

        # modules.alias: filter combined depmod aliases by module partition
        out_alias = []
        for line in alias_lines:
            if line.startswith("#") or not line.strip():
                continue
            m = re.match(r"^alias\s+(\S+)\s+(\S+)\s*$", line)
            if not m:
                continue
            modname = norm(m.group(2))
            mf = None
            for bf in sets[p]:
                if norm(bf[:-3]) == modname:
                    mf = bf
                    break
            if mf is not None:
                out_alias.append(line)
        with open(os.path.join(pdir, "modules.alias"), "w") as f:
            f.write(md_header + "\n")
            for line in out_alias:
                f.write(line + "\n")

        # modules.softdep: filter combined depmod softdeps by module partition
        out_soft = []
        for line in softdep_lines:
            if line.startswith("#") or not line.strip():
                continue
            m = re.match(r"^softdep\s+(\S+)\s+", line)
            if not m:
                continue
            modname = norm(m.group(1))
            mf = None
            for bf in sets[p]:
                if norm(bf[:-3]) == modname:
                    mf = bf
                    break
            if mf is not None:
                out_soft.append(line)
        with open(os.path.join(pdir, "modules.softdep"), "w") as f:
            f.write(sd_header + "\n")
            for line in out_soft:
                f.write(line + "\n")

        metadata_stats[p] = (len(out_dep), len(out_alias), len(out_soft))

    # ---- final report ----
    print("=== haotian ACK 6.18 module staging / modules.load generation ===")
    print("out             : %s" % out)
    print("staging         : %s" % staging)
    print("utsrelease      : %s" % release)
    print("golden          : %s" % golden)
    print("built .ko       : %d (oot=%d, excluded=%d, stripped=%s)" %
          (len(built_set), len(oot_set), len(excluded_seen),
           "yes" if (not ags.no_strip and os.path.isfile(LLVM_STRIP)) else "no"))
    print("Module.symvers  : %d symbols, %d module providers" %
          (symvers_count, len(symvers_providers)))
    print("dependency edges: hard=%d pre-softdep=%d" %
          (total_hard_edges, total_pre_edges))
    if softdep_missing:
        print("softdep pre refs not built (ignored, optional): %s" %
              sorted(set("%s->%s" % x for x in softdep_missing)))
    print("")
    print("partition        total  golden  fill  dep/alias/softdep")
    for p in PARTITIONS:
        total = len(sets[p])
        gold = len(sets[p] & golden_sets[p])
        fill = len(fills[p])
        dep_n, alias_n, soft_n = metadata_stats[p]
        print("%-16s %5d  %6d  %4d  %d/%d/%d" %
              (p, total, gold, fill, dep_n, alias_n, soft_n))
    print("")
    print("vendor_ramdisk golden_order_matched=%d transitive_fill=%d" %
          (len(vr_set & golden_sets["vendor_ramdisk"]), len(vr_fill)))
    for f, d in vr_fill:
        print("  vr fill: %s -> %s" % (f, d))
    print("system_dlkm golden_match=%d gki_core_m=%d transitive_fill=%d" %
          (len(sd_set & golden_sets["system_dlkm"]), len(gki_core - vr_set),
           len(sd_fill)))
    for f, d in sd_fill:
        print("  sd fill: %s -> %s" % (f, d))
    print("vendor_dlkm golden_match=%d transitive_fill=%d" %
          (len(vd_set & golden_sets["vendor_dlkm"]), len(vd_fill)))
    for f, d in vd_fill:
        print("  vd fill: %s -> %s" % (f, d))
    print("")
    print("-- hard assertions --")
    print("[%s] dependency cycles: %d" % ("PASS" if not cycles else "FAIL",
                                          len(cycles)))
    print("[%s] missing .ko references: %d" %
          ("PASS" if not missing_ko and not missing_dep_tokens else "FAIL",
           len(missing_ko) + len(missing_dep_tokens)))
    print("[%s] duplicate assignments/load entries: %d" %
          ("PASS" if not dup_assign else "FAIL", len(dup_assign)))
    print("[%s] modules.load dependency order violations: %d" %
          ("PASS" if not order_violations else "FAIL",
           len(order_violations)))
    print("[%s] cross-partition dependency violations: %d" %
          ("PASS" if not cross_bad else "FAIL", len(cross_bad)))
    print("[%s] vermagic mismatches: %d" %
          ("PASS" if not vermagic_bad else "FAIL", len(vermagic_bad)))
    print("[%s] Module.symvers dependency providers missing: %d" %
          ("PASS" if not symver_bad else "FAIL", len(symver_bad)))
    print("[%s] depmod metadata coverage: vendor_ramdisk=%d system_dlkm=%d "
          "vendor_dlkm=%d" %
          ("PASS" if all(metadata_stats[p][0] == len(sets[p])
                         for p in PARTITIONS) else "FAIL",
           metadata_stats["vendor_ramdisk"][0],
           metadata_stats["system_dlkm"][0],
           metadata_stats["vendor_dlkm"][0]))
    ok = (not cycles and not missing_ko and not missing_dep_tokens and
          not dup_assign and not order_violations and not cross_bad and
          not vermagic_bad and not symver_bad and
          all(metadata_stats[p][0] == len(sets[p]) for p in PARTITIONS))
    print("RESULT: %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
