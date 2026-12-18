#!/usr/bin/env python3
"""Option A Pure Overlay config generator for haotian (SM8750) ACK 7.3.2.

Strictly starts from `make ARCH=arm64 gki_defconfig`, overlays the controlled
fragments via scripts/kconfig/merge_config.sh, runs olddefconfig, and audits
the resulting .config against the pristine native GKI build (/out-gki/.config)
so that no core GKI switch regresses unexpectedly.

Fragments:
  configs/haotian-7.3.config    -- permanent SM8750/haotian overlay (disables
                                   unrelated SoCs and colliding upstream
                                   *-sm8750 clk/pinctrl/interconnect drivers)
  configs/haotian-bringup.config-- temporary bring-up diagnostics (UBSAN non-trap
                                   + pstore/ramoops)
"""
import argparse
import os
import re
import shutil
import subprocess
import sys

ROOT = "/home/aric/h17/gki-7.3"
SRC = os.path.join(ROOT, "kernel-7.3")
DEFAULT_OUT = os.path.join(ROOT, "out-gki-bringup")
NATIVE_GKI_CONFIG = os.path.join(ROOT, "out-gki", ".config")
FRAG_DEVICE = os.path.join(ROOT, "configs", "haotian-7.3.config")
FRAG_BRINGUP = os.path.join(ROOT, "configs", "haotian-bringup.config")
CLANG_BIN = "/home/aric/h17/neoteric/prebuilts/clang/host/linux-x86/clang-r596125/bin"

# Core GKI switches that MUST NOT silently regress (zero unexpected changes
# versus the pristine gki_defconfig build in out-gki/.config).
CORE_SYMBOLS = [
    # ZRAM / memory
    "CONFIG_ZRAM", "CONFIG_ZRAM_BACKEND_LZ4", "CONFIG_ZRAM_BACKEND_ZSTD",
    "CONFIG_ZRAM_BACKEND_LZO", "CONFIG_ZRAM_WRITEBACK", "CONFIG_ZRAM_MULTI_COMP",
    "CONFIG_ZRAM_ANDROID_IOCTL",
    # cgroup / scheduler / ABI
    "CONFIG_CGROUP_PIDS", "CONFIG_CGROUP_BPF", "CONFIG_CPUSETS",
    "CONFIG_RSEQ", "CONFIG_CFS_BANDWIDTH", "CONFIG_SCHED_PROXY_EXEC",
    # core platform / sync / ABI
    "CONFIG_SW_SYNC", "CONFIG_CMA_SYSFS", "CONFIG_MODULES", "CONFIG_MODVERSIONS",
    "CONFIG_MODULE_SIG", "CONFIG_MODULE_SIG_ALL", "CONFIG_MODULE_SIG_SHA256",
    "CONFIG_GENDWARFKSYMS",
    # security / toolchain hardening
    "CONFIG_INIT_STACK_ALL_ZERO", "CONFIG_CFI", "CONFIG_SHADOW_CALL_STACK",
    "CONFIG_STACKPROTECTOR", "CONFIG_STACKPROTECTOR_STRONG",
    "CONFIG_FORTIFY_SOURCE", "CONFIG_HARDENED_USERCOPY",
    "CONFIG_ARM64_PTR_AUTH", "CONFIG_ARM64_PTR_AUTH_KERNEL", "CONFIG_ARM64_BTI",
    "CONFIG_RANDOMIZE_BASE", "CONFIG_LTO_NONE", "CONFIG_KASAN",
    # UBSAN (explicitly audited; TRAP/LOCAL_BOUNDS allowed diagnostic change)
    "CONFIG_UBSAN", "CONFIG_UBSAN_BOUNDS", "CONFIG_UBSAN_ARRAY_BOUNDS",
    "CONFIG_UBSAN_TRAP", "CONFIG_UBSAN_LOCAL_BOUNDS",
    # pstore / ramoops (required for bring-up crash logs)
    "CONFIG_PSTORE", "CONFIG_PSTORE_CONSOLE", "CONFIG_PSTORE_PMSG",
    "CONFIG_PSTORE_RAM",
]

# Allowed, documented bring-up diagnostic deltas (symbol -> required new value).
EXPECTED_DIAGNOSTIC_CHANGES = {
    "CONFIG_UBSAN_TRAP": ("n", "bring-up: UBSAN_BOUNDS reports instead of BRK panic"),
    "CONFIG_UBSAN_LOCAL_BOUNDS": ("n", "derived from CONFIG_UBSAN_TRAP=n"),
}

REQUIRED_ON = [
    "CONFIG_ARCH_QCOM",
    "CONFIG_UBSAN", "CONFIG_UBSAN_BOUNDS",
    "CONFIG_PSTORE", "CONFIG_PSTORE_CONSOLE", "CONFIG_PSTORE_PMSG",
    "CONFIG_PSTORE_RAM",
]
REQUIRED_OFF = ["CONFIG_UBSAN_TRAP"]

# Must be explicitly present in haotian-7.3.config.
REQUIRED_DISABLES = [
    "ARCH_TEGRA", "ARCH_SUNXI", "ARCH_HISI",
    "PINCTRL_SM8750", "INTERCONNECT_QCOM_SM8750",
    "SM_CAMCC_8750", "SM_DISPCC_8750", "SM_GCC_8750", "SM_GPUCC_8750",
    "SM_TCSRCC_8750", "SM_VIDEOCC_8750",
]

UNRELATED_SOC_TOKENS = {
    "GLYMUR", "KAANAPALI", "MILOS", "NORD", "SHIKRA", "ELIZA", "HAWI",
    "MAILI", "SA8775P", "X1E80100", "X1P42100", "IPQ", "QCS", "SM8150",
    "SM8250", "SM8550", "SM8650", "SM8750", "TEGRA", "SUNXI", "HISI",
}

CFG_RE = re.compile(r"^(CONFIG_[A-Za-z0-9_]+)=(.*)$")
NOTSET_RE = re.compile(r"^# (CONFIG_[A-Za-z0-9_]+) is not set$")


def parse_config(path):
    vals = {}
    with open(path, errors="replace") as f:
        for line in f:
            line = line.rstrip("\n")
            m = CFG_RE.match(line)
            if m:
                vals[m.group(1)] = m.group(2)
                continue
            m = NOTSET_RE.match(line)
            if m:
                vals[m.group(1)] = "n"
    return vals


def run(cmd, env=None, check=True):
    print("+ " + " ".join(cmd), flush=True)
    r = subprocess.run(cmd, env=env)
    if check and r.returncode != 0:
        raise SystemExit("command failed (%d): %s" % (r.returncode, " ".join(cmd)))
    return r.returncode


def is_forbidden_soc_symbol(sym):
    name = sym[len("CONFIG_"):]
    if name.startswith(("SM_CAMCC_8750", "SM_DISPCC_8750", "SM_GCC_8750",
                        "SM_GPUCC_8750", "SM_TCSRCC_8750", "SM_VIDEOCC_8750",
                        "PINCTRL_SM8750", "INTERCONNECT_QCOM_SM8750")):
        return True
    toks = name.split("_")
    if any(t in UNRELATED_SOC_TOKENS for t in toks):
        return True
    for t in toks:
        if re.match(r"^(SUN\d|IPQ\d|QCS\d)", t):
            return True
    return False


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--out", default=DEFAULT_OUT, help="output build dir (O=)")
    ap.add_argument("--native", default=NATIVE_GKI_CONFIG,
                    help="pristine native gki_defconfig .config for audit baseline")
    args = ap.parse_args()

    out = os.path.abspath(args.out)
    os.makedirs(out, exist_ok=True)
    env = os.environ.copy()
    env["PATH"] = CLANG_BIN + ":" + env.get("PATH", "")

    make_base = ["make", "-C", SRC, "ARCH=arm64", "O=" + out,
                 "LLVM=1", "LLVM_IAS=1"]

    # 0. sanity: fragment policy checks
    dev_text = open(FRAG_DEVICE).read()
    bad_y = [l for l in dev_text.splitlines()
             if CFG_RE.match(l) and l.endswith("=y")]
    if bad_y:
        raise SystemExit("haotian-7.3.config must not set any symbol =y: %r" % bad_y[:5])
    for sym in REQUIRED_DISABLES:
        if ("# CONFIG_%s is not set" % sym) not in dev_text:
            raise SystemExit("haotian-7.3.config missing explicit disable: " + sym)
    for frag in (FRAG_DEVICE, FRAG_BRINGUP):
        if not os.path.isfile(frag):
            raise SystemExit("missing fragment: " + frag)

    # 1. pristine gki_defconfig base (never from a 6.6/overlay .config)
    run(make_base + ["gki_defconfig"], env=env)
    base_cfg = os.path.join(out, ".config")
    shutil.copy2(base_cfg, os.path.join(out, ".config.gki-defconfig-base"))

    # 2. merge fragments (merge_config.sh, no implicit make) then olddefconfig
    merge = os.path.join(SRC, "scripts", "kconfig", "merge_config.sh")
    merge_env = env.copy()
    merge_env["KCONFIG_CONFIG"] = base_cfg
    run([merge, "-m", "-O", out, base_cfg, FRAG_DEVICE, FRAG_BRINGUP],
        env=merge_env)
    run(make_base + ["olddefconfig"], env=env)

    # 3. parse final config and audit
    new = parse_config(base_cfg)
    if not os.path.isfile(args.native):
        raise SystemExit("native reference config missing: " + args.native)
    ref = parse_config(args.native)

    lines = []
    def emit(s=""):
        print(s, flush=True)
        lines.append(s)

    emit("=== Option A config audit: %s ===" % base_cfg)
    emit("baseline: %s" % args.native)
    failures = []
    core_reg = 0
    core_same = 0
    core_expected = 0

    emit("-- core GKI symbols (%d) --" % len(CORE_SYMBOLS))
    for sym in CORE_SYMBOLS:
        b = ref.get(sym, "n")
        n = new.get(sym, "n")
        if b == n:
            core_same += 1
            status = "OK"
        elif sym in EXPECTED_DIAGNOSTIC_CHANGES and n == EXPECTED_DIAGNOSTIC_CHANGES[sym][0]:
            core_expected += 1
            status = "OK(expected: %s)" % EXPECTED_DIAGNOSTIC_CHANGES[sym][1]
        else:
            core_reg += 1
            status = "UNEXPECTED-DIFF"
            failures.append("%s: baseline=%s new=%s" % (sym, b, n))
        emit("  %-38s base=%-12s new=%-12s %s" % (sym, b, n, status))

    emit("")
    emit("-- required invariants --")
    for sym in REQUIRED_ON:
        if new.get(sym, "n") != "y":
            failures.append("%s must be =y (got %s)" % (sym, new.get(sym, "n")))
            emit("  %-38s FAIL (got %s)" % (sym, new.get(sym, "n")))
        else:
            emit("  %-38s OK (y)" % sym)
    for sym in REQUIRED_OFF:
        if new.get(sym, "n") != "n":
            failures.append("%s must be off (=n) during bring-up (got %s)" %
                            (sym, new.get(sym, "n")))
            emit("  %-38s FAIL (got %s)" % (sym, new.get(sym, "n")))
        else:
            emit("  %-38s OK (n, UBSAN logs instead of trap)" % sym)

    # 4. unrelated SoC / colliding upstream driver audit
    enabled_bad = sorted(sym for sym, v in new.items()
                         if v in ("y", "m") and is_forbidden_soc_symbol(sym))
    emit("")
    emit("-- unrelated SoC / upstream *-sm8750 driver symbols enabled: %d --" %
         len(enabled_bad))
    for sym in enabled_bad:
        emit("  BAD ENABLED: %s=%s" % (sym, new[sym]))
        failures.append("unrelated SoC symbol enabled: %s=%s" % (sym, new[sym]))

    emit("")
    if core_reg == 0 and not failures:
        emit("RESULT: PASS — core GKI symbols: %d identical, %d expected bring-up "
             "diagnostic delta, 0 unexpected regressions; %d forbidden SoC symbols "
             "enabled." % (core_same, core_expected, len(enabled_bad)))
    else:
        emit("RESULT: FAIL — %d failure(s):" % len(failures))
        for f in failures:
            emit("  - " + f)

    report = os.path.join(out, "config-audit-report.txt")
    with open(report, "w") as f:
        f.write("\n".join(lines) + "\n")
    print("audit report written to " + report)
    return 0 if (core_reg == 0 and not failures) else 1


if __name__ == "__main__":
    sys.exit(main())
