#!/usr/bin/env python3
"""Offline ELF / modinfo gate for haotian ACK 6.18 bring-up modules.

Scans every .ko under the bring-up output directory (and, with
--include-oot / --extra-dir, the Phase 3 out-of-tree staging directory)
and enforces:
  * 0 unresolved symbols (against Module.symvers)
  * 0 CRC mismatches (__versions imports and __kcrctab exports)
  * 0 duplicate exported symbols (across modules and vmlinux)
  * 0 license / symbol-namespace errors (GPL-only imports, MODULE_IMPORT_NS)
  * acyclic module dependency graph (modinfo depends)
and reports coverage against the 6.6.163 golden one-stage module list
(ACK-73-GOLDEN-6.6.163.md), including Phase 1A and all 355 modules.

Optionally validates imported vmlinux symbols against the GKI
gki/aarch64/symbols/qcom allowlist (informational KMI report).

Usage:
  audit-modules-618.py [--out DIR] [--symvers FILE] [--qcom-symbols FILE]
                       [--golden FILE] [--extra-dir DIR] [--include-oot]
                       [--verbose]
"""
import argparse
import glob
import os
import re
import sys
from collections import Counter, defaultdict

try:
    from elftools.elf.elffile import ELFFile
except ImportError:
    sys.exit("error: pyelftools is required (python3-elftools)")

ROOT = "/home/aric/h17/gki-7.3"
DEFAULT_OUT = os.path.join(ROOT, "out-gki-bringup-618")
DEFAULT_EXTRA_OOT = os.path.join(ROOT, "out-oot-618")
DEFAULT_SYMVERS = os.path.join(DEFAULT_OUT, "Module.symvers")
DEFAULT_QCOM_SYMS = os.path.join(ROOT, "kernel-6.18/gki/aarch64/symbols/qcom")
DEFAULT_GOLDEN = ("/home/aric/haotian-notes/mainline/docs/"
                  "ACK-73-GOLDEN-6.6.163.md")

GPL_COMPATIBLE_LICENSES = {
    "GPL",
    "GPL v2",
    "GPL and additional rights",
    "Dual BSD/GPL",
    "Dual MIT/GPL",
    "Dual MPL/GPL",
}

IGNORED_UNDEF = {"_GLOBAL_OFFSET_TABLE_", "__this_module"}


def norm_mod(name):
    """Normalize module name (modinfo depends uses '-' vs name '_')."""
    return name.replace("-", "_")


def parse_symvers(path):
    symvers = {}
    duplicate_lines = []
    with open(path, errors="replace") as f:
        for lineno, line in enumerate(f, 1):
            line = line.rstrip("\n")
            if not line.strip():
                continue
            parts = line.split("\t")
            if len(parts) < 4:
                continue
            try:
                crc = int(parts[0], 16) if parts[0].lower().startswith("0x") \
                    else int(parts[0], 0)
            except ValueError:
                continue
            name = parts[1]
            module = parts[2]
            export = parts[3]
            ns = parts[4] if len(parts) > 4 else ""
            if name in symvers:
                duplicate_lines.append((name, lineno))
            symvers[name] = {
                "crc": crc,
                "module": module,
                "export": export,
                "namespace": ns,
            }
    return symvers, duplicate_lines


def merge_symvers(paths):
    """Merge one or more Module.symvers files; detect duplicate symbols."""
    merged = {}
    dups = []
    for path in paths:
        entries, _local_dups = parse_symvers(path)
        for name, entry in entries.items():
            if name in merged:
                dups.append((name, path))
                if merged[name] == entry:
                    continue
            merged[name] = entry
        for name, lineno in _local_dups:
            dups.append((name, "%s:%d" % (path, lineno)))
    return merged, dups


def parse_modinfo(elf):
    info = {}
    aliases = []
    import_ns = set()
    sec = elf.get_section_by_name(".modinfo")
    if sec is None:
        return info, aliases, import_ns
    for tok in sec.data().split(b"\x00"):
        if not tok or b"=" not in tok:
            continue
        k, v = tok.split(b"=", 1)
        k = k.decode("utf-8", "ignore")
        v = v.decode("utf-8", "ignore")
        if k == "alias":
            aliases.append(v)
        elif k == "import_ns":
            import_ns.add(v)
        else:
            info.setdefault(k, v)
    return info, aliases, import_ns


def audit_module(path, symvers, verbose=False):
    result = {
        "path": path,
        "file": os.path.basename(path),
        "name": os.path.basename(path)[:-3],
        "license": "",
        "depends": [],
        "aliases": [],
        "import_ns": set(),
        "undefined": [],
        "resolved": [],
        "unresolved": [],
        "crc_errors": [],
        "exports": [],
        "license_errors": [],
        "namespace_errors": [],
    }
    try:
        fh = open(path, "rb")
    except OSError as exc:
        result["unresolved"].append(("<open>", str(exc)))
        return result
    with fh:
        elf = ELFFile(fh)
        info, aliases, import_ns = parse_modinfo(elf)
        result["aliases"] = aliases
        result["import_ns"] = import_ns
        result["license"] = info.get("license", "")
        result["name"] = info.get("name") or result["name"]
        result["depends"] = [d for d in info.get("depends", "").split(",") if d]
        result["vermagic"] = info.get("vermagic", "")
        result["description"] = info.get("description", "")

        symtab = elf.get_section_by_name(".symtab")
        if symtab is None:
            result["unresolved"].append((result["name"], ".symtab missing"))
            return result

        # 1. Undefined symbols must resolve in Module.symvers.
        for sym in symtab.iter_symbols():
            if sym["st_shndx"] != "SHN_UNDEF" or not sym.name:
                continue
            name = sym.name
            if name in IGNORED_UNDEF:
                continue
            result["undefined"].append(name)
            if name not in symvers:
                result["unresolved"].append((result["name"], name))
                continue
            entry = symvers[name]
            result["resolved"].append(name)
            if (entry["export"] == "EXPORT_SYMBOL_GPL" and
                    result["license"] not in GPL_COMPATIBLE_LICENSES):
                result["license_errors"].append(
                    "%s imports GPL-only %s with license %r" %
                    (result["name"], name, result["license"]))
            ns = entry["namespace"]
            if ns and ns not in import_ns:
                result["namespace_errors"].append(
                    "%s imports %s from namespace %s without MODULE_IMPORT_NS"
                    % (result["name"], name, ns))

        # 2. CRC check of imported (modversioned) symbols via __versions.
        vsec = elf.get_section_by_name("__versions")
        if vsec is not None and vsec["sh_size"]:
            data = vsec.data()
            entsize = 64  # struct modversion_info { u64 crc; char name[64]; }
            for off in range(0, len(data) - entsize + 1, entsize):
                crc = int.from_bytes(data[off:off + 4], "little")
                sym_name = data[off + 8:off + 64].split(b"\x00")[0]
                if not sym_name:
                    continue
                sym_name = sym_name.decode("utf-8", "ignore")
                if sym_name not in symvers:
                    result["unresolved"].append(
                        (result["name"], "%s (in __versions)" % sym_name))
                    continue
                if crc != symvers[sym_name]["crc"]:
                    result["crc_errors"].append(
                        "%s __versions CRC mismatch for %s: ko=0x%08x symvers=0x%08x"
                        % (result["name"], sym_name, crc,
                           symvers[sym_name]["crc"]))

        # 3. Exported symbols and their CRCs (__ksymtab / __kcrctab).
        kcrc_sec = elf.get_section_by_name("__kcrctab")
        kcrc_data = kcrc_sec.data() if kcrc_sec is not None else b""
        ksym_size = 12  # struct kernel_symbol (CONFIG_64BIT, relative offsets)
        for sym in symtab.iter_symbols():
            if not sym.name.startswith("__ksymtab_"):
                continue
            if sym["st_info"]["type"] not in ("STT_NOTYPE", "STT_OBJECT"):
                continue
            export_name = sym.name[len("__ksymtab_"):]
            off = sym["st_value"]
            crc = None
            if off % ksym_size == 0:
                idx = off // ksym_size
                if idx * 4 + 4 <= len(kcrc_data):
                    crc = int.from_bytes(kcrc_data[idx * 4:idx * 4 + 4],
                                         "little")
            result["exports"].append((export_name, crc))
            if export_name in symvers and crc is not None:
                exp = symvers[export_name]
                mod_norm = result["name"].replace("-", "_")
                if norm_mod(exp["module"]) == mod_norm and crc != exp["crc"]:
                    result["crc_errors"].append(
                        "%s exported %s CRC mismatch: ko=0x%08x symvers=0x%08x"
                        % (result["name"], export_name, crc, exp["crc"]))
        if not result["license"]:
            result["license_errors"].append(
                "%s has no MODULE_LICENSE modinfo" % result["name"])
        elif result["license"] not in GPL_COMPATIBLE_LICENSES:
            # Proprietary modules are legal, but flag anything unknown.
            if verbose:
                print("note: %s license %r" %
                      (result["name"], result["license"]))
    return result


def check_dependency_graph(modules):
    """Return (cycles, missing_deps) using normalized module names."""
    graph = {}
    by_norm = {}
    for m in modules.values():
        n = norm_mod(m["name"])
        by_norm[n] = m
        graph[n] = [norm_mod(d) for d in m["depends"]]
    missing = []
    for src, deps in graph.items():
        for d in deps:
            if d not in graph:
                missing.append(("%s -> %s" % (src, d),))
    cycles = []
    color = {}

    def dfs(node, stack):
        color[node] = 1
        for dep in graph.get(node, ()):
            if dep not in graph:
                continue
            c = color.get(dep, 0)
            if c == 0:
                dfs(dep, stack + [dep])
            elif c == 1:
                start = stack.index(dep) if dep in stack else 0
                cycles.append(" -> ".join(stack[start:] + [dep]))
        color[node] = 2

    for node in sorted(graph):
        if color.get(node, 0) == 0:
            dfs(node, [node])
    return cycles, missing


def parse_golden(path):
    """Parse ACK-73-GOLDEN-6.6.163.md 355-module table."""
    rows = []
    with open(path, errors="replace") as f:
        for line in f:
            m = re.match(r"^\|\s*(\d+)\s*\|\s*`([^`]+\.ko)`\s*\|\s*([^|]+)\|"
                         r"\s*([^|]+)\|\s*([^|]*)\|", line)
            if not m:
                continue
            idx = int(m.group(1))
            mod = m.group(2).strip()
            doc_has = m.group(3).strip()
            stage = m.group(4).strip()
            aliases = m.group(5).strip()
            rows.append({
                "index": idx,
                "module": mod,
                "doc_has": doc_has,
                "stage": stage,
                "aliases": aliases,
            })
    return rows


def parse_qcom_symbols(path):
    syms = set()
    if not path or not os.path.isfile(path):
        return syms
    with open(path, errors="replace") as f:
        for line in f:
            line = line.strip()
            if not line or line.startswith("[") or line.startswith("#"):
                continue
            syms.add(line)
    return syms


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default=DEFAULT_OUT)
    ap.add_argument("--symvers", default=None,
                    help="Module.symvers (default: <out>/Module.symvers)")
    ap.add_argument("--qcom-symbols", default=DEFAULT_QCOM_SYMS,
                    help="GKI qcom symbol allowlist")
    ap.add_argument("--golden", default=DEFAULT_GOLDEN,
                    help="6.6.163 golden module markdown")
    ap.add_argument("--extra-dir", action="append", default=[],
                    help="additional directory to scan for .ko/Module.symvers "
                         "(repeatable)")
    ap.add_argument("--include-oot", action="store_true",
                    help="also audit Phase 3 OOT staging dir out-oot-618")
    ap.add_argument("--verbose", action="store_true")
    args = ap.parse_args()

    out = os.path.abspath(args.out)
    symvers_path = args.symvers or os.path.join(out, "Module.symvers")
    if not os.path.isdir(out):
        sys.exit("output directory not found: %s" % out)
    if not os.path.isfile(symvers_path):
        sys.exit("Module.symvers not found: %s" % symvers_path)

    extra_dirs = [os.path.abspath(d) for d in args.extra_dir]
    if args.include_oot:
        extra_dirs.append(os.path.abspath(DEFAULT_EXTRA_OOT))
    for d in extra_dirs:
        if not os.path.isdir(d):
            sys.exit("extra directory not found: %s" % d)

    symvers_files = [symvers_path]
    for d in extra_dirs:
        symvers_files.extend(sorted(glob.glob(
            os.path.join(d, "**", "Module.symvers"), recursive=True)))
    # De-duplicate symvers paths while keeping order.
    seen_sv = set()
    symvers_files = [p for p in symvers_files
                     if not (p in seen_sv or seen_sv.add(p))]
    symvers, dup_symvers = merge_symvers(symvers_files)
    base_kos = sorted(glob.glob(os.path.join(out, "**", "*.ko"),
                               recursive=True))
    extra_kos = []
    for d in extra_dirs:
        extra_kos.extend(glob.glob(os.path.join(d, "**", "*.ko"),
                                   recursive=True))
    kos = sorted(set(base_kos + extra_kos))
    if not kos:
        sys.exit("no .ko files found under %s" % out)

    print("=== haotian ACK 6.18 offline module audit ===")
    print("out      : %s" % out)
    if extra_dirs:
        print("extra    : %s" % ", ".join(extra_dirs))
    print("symvers  : %s (+%d extra files, %d symbols)" %
          (symvers_path, len(symvers_files) - 1, len(symvers)))
    print("modules  : %d" % len(kos))

    modules = {}
    all_unresolved = []
    all_crc = []
    all_license = []
    all_ns = []
    exports = {}
    dup_exports = []
    dup_module_names = []

    for path in kos:
        res = audit_module(path, symvers, args.verbose)
        key = path
        modules[key] = res
        for prev in modules.values():
            if prev is not res and prev["file"] == res["file"]:
                dup_module_names.append((res["file"], prev["path"],
                                         res["path"]))
        for item in res["unresolved"]:
            all_unresolved.append(item)
        all_crc.extend(res["crc_errors"])
        all_license.extend(res["license_errors"])
        all_ns.extend(res["namespace_errors"])
        for exp_name, crc in res["exports"]:
            if exp_name in exports:
                dup_exports.append((exp_name, exports[exp_name][0],
                                    res["name"]))
            else:
                exports[exp_name] = (res["name"], crc)
    if dup_symvers:
        dup_exports.extend(("Module.symvers:%s" % n, "line %d" % ln, "")
                           for n, ln in dup_symvers)

    cycles, missing_deps = check_dependency_graph(
        {k: v for k, v in modules.items()})

    # stale .ko present in output dir but absent from modules.order
    order_path = os.path.join(out, "modules.order")
    stale = []
    if os.path.isfile(order_path):
        order = set()
        with open(order_path, errors="replace") as f:
            for line in f:
                line = line.strip()
                if line.endswith(".o"):
                    order.add(line[:-2] + ".ko")
        actual = set(os.path.relpath(p, out) for p in base_kos)
        stale = sorted(actual - order)

    # ---- hard gates ----
    ok = True
    print("\n-- ELF / modinfo gates --")
    print("[%s] unresolved symbols: %d" %
          ("PASS" if not all_unresolved else "FAIL", len(all_unresolved)))
    for mod, sym in all_unresolved[:40]:
        print("    UNRESOLVED %s: %s" % (mod, sym))
    if all_unresolved:
        ok = False

    print("[%s] CRC mismatches: %d" %
          ("PASS" if not all_crc else "FAIL", len(all_crc)))
    for e in all_crc[:40]:
        print("    CRC %s" % e)
    if all_crc:
        ok = False

    print("[%s] duplicate exported symbols: %d" %
          ("PASS" if not dup_exports else "FAIL", len(dup_exports)))
    for sym, a, b in dup_exports[:40]:
        print("    DUP %s (%s / %s)" % (sym, a, b))
    if dup_exports:
        ok = False
    if dup_module_names:
        print("    WARN duplicate .ko basenames: %s" % dup_module_names[:10])

    print("[%s] license / namespace errors: %d" %
          ("PASS" if not (all_license or all_ns) else "FAIL",
           len(all_license) + len(all_ns)))
    for e in all_license[:20]:
        print("    LICENSE %s" % e)
    for e in all_ns[:20]:
        print("    NAMESPACE %s" % e)
    if all_license or all_ns:
        ok = False

    print("[%s] module dependency graph cycles: %d" %
          ("PASS" if not cycles else "FAIL", len(cycles)))
    for c in cycles[:20]:
        print("    CYCLE %s" % c)
    if cycles:
        ok = False
    if missing_deps:
        print("    WARN unresolved module deps (name normalization?): %s" %
              missing_deps[:10])
    if stale:
        print("    WARN stale .ko not in modules.order (%d): %s" %
              (len(stale), stale[:10]))

    print("\n-- summary --")
    print("modules scanned         : %d" % len(modules))
    print("exported symbols        : %d" % len(exports))
    print("undefined refs resolved : %d" %
          sum(len(m["resolved"]) for m in modules.values()))
    print("namespaced imports ok   : %d" %
          sum(1 for m in modules.values() for n in m["resolved"]
              if symvers.get(n, {}).get("namespace")))

    # Optional GKI qcom symbol allowlist informational report.
    qcom_syms = parse_qcom_symbols(args.qcom_symbols)
    if qcom_syms:
        imported_vmlinux = set()
        for m in modules.values():
            for n in m["resolved"]:
                e = symvers.get(n)
                if e and e["module"] == "vmlinux":
                    imported_vmlinux.add(n)
        not_in_qcom = sorted(imported_vmlinux - qcom_syms)
        print("GKI qcom symbol list    : %s (%d symbols)" %
              (args.qcom_symbols, len(qcom_syms)))
        print("vmlinux imports in qcom : %d / %d listed" %
              (len(imported_vmlinux) - len(not_in_qcom),
               len(imported_vmlinux)))
        if args.verbose and not_in_qcom:
            print("  not in qcom list: %s" % not_in_qcom[:30])

    # ---- golden 6.6.163 coverage ----
    golden_rows = parse_golden(args.golden) if os.path.isfile(args.golden) \
        else []
    if golden_rows:
        current_names = set(m["file"] for m in modules.values())
        total = len(golden_rows)
        covered = [r for r in golden_rows if r["module"] in current_names]
        stage_total = Counter(r["stage"] for r in golden_rows)
        stage_cov = Counter(r["stage"] for r in covered)
        p1a = [r for r in golden_rows if r["stage"] == "Phase 1A"]
        p1a_cov = [r for r in p1a if r["module"] in current_names]
        print("\n-- 6.6.163 golden one-stage coverage (355 list) --")
        print("golden total            : %d" % total)
        print("same-name .ko covered   : %d / %d" %
              (len(covered), total))
        print("Phase 1A coverage       : %d / %d" %
              (len(p1a_cov), len(p1a)))
        print("%-20s %8s %8s" % ("stage", "golden", "covered"))
        for stage in sorted(stage_total):
            print("%-20s %8d %8d" %
                  (stage, stage_total[stage], stage_cov.get(stage, 0)))
        missing_p1a = [r["module"] for r in p1a
                       if r["module"] not in current_names]
        if missing_p1a:
            print("missing Phase 1A (%d): %s" %
                  (len(missing_p1a), ", ".join(missing_p1a)))
        # alias-level coverage for modules that exist in current build
        alias_hits = 0
        alias_total = 0
        for r in golden_rows:
            if r["module"] not in current_names:
                continue
            alias_total += 1
            want = set(re.findall(r"`([^`]+)`", r["aliases"]))
            mod_aliases = set()
            for m in modules.values():
                if m["file"] == r["module"]:
                    for a in m["aliases"]:
                        am = re.match(r"^of:N[^T]*T[^C]*C(.+?)(?:C\*)?$", a)
                        if am:
                            mod_aliases.add(am.group(1))
            if not want or (want & mod_aliases):
                alias_hits += 1
        print("of: alias check (covered modules): %d / %d" %
              (alias_hits, alias_total))

    print("\nRESULT: %s" % ("PASS" if ok else "FAIL"))
    return 0 if ok else 1


if __name__ == "__main__":
    sys.exit(main())
