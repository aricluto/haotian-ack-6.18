#!/usr/bin/env python3
"""Option A Pure Overlay config generator for haotian (SM8750) ACK (6.18 / 7.3).

Strictly starts from `make ARCH=arm64 gki_defconfig`, overlays the controlled
fragments via scripts/kconfig/merge_config.sh, runs olddefconfig, and audits
the resulting .config against the pristine native GKI build (/out-gki/.config)
so that no core GKI switch regresses unexpectedly.

Fragments:
  configs/haotian-<ver>.config  -- permanent SM8750/haotian overlay (disables
                                   unrelated SoCs and colliding upstream
                                   *-sm8750 clk/pinctrl/interconnect drivers)
  configs/haotian-bringup.config-- temporary bring-up diagnostics (UBSAN non-trap
                                   + pstore/ramoops)

Select the kernel line with --kernel {7.3,6.18} or the KVER environment
variable (default: 7.3, preserving the original 7.3 behaviour).
"""
import argparse
import os
import re
import shutil
import subprocess
import sys

ROOT = "/home/aric/h17/gki-7.3"
KERNELS = {
    "7.3": {
        "src": os.path.join(ROOT, "kernel-7.3"),
        "out": os.path.join(ROOT, "out-gki-bringup"),
        "native": os.path.join(ROOT, "out-gki", ".config"),
        "frag": os.path.join(ROOT, "configs", "haotian-7.3.config"),
    },
    "6.18": {
        "src": os.path.join(ROOT, "kernel-6.18"),
        "out": os.path.join(ROOT, "out-gki-bringup-618"),
        "native": os.path.join(ROOT, "out-gki-618", ".config"),
        "frag": os.path.join(ROOT, "configs", "haotian-6.18.config"),
    },
}
FRAG_BRINGUP = os.path.join(ROOT, "configs", "haotian-bringup.config")
CLANG_BIN = "/home/aric/h17/neoteric/prebuilts/clang/host/linux-x86/clang-r596125/bin"

# Allowed, documented bring-up diagnostic/build-time deltas. ONLY these
# symbols may differ from a =y value in the pristine gki_defconfig build.
# symbol -> set of allowed new values (and reason)
ALLOWED_DIAGNOSTIC_DELTAS = {
    "CONFIG_UBSAN_TRAP": ({"n"}, "bring-up: UBSAN_BOUNDS reports instead of BRK panic"),
    "CONFIG_UBSAN_LOCAL_BOUNDS": ({"n"}, "derived from CONFIG_UBSAN_TRAP=n"),
    "CONFIG_WERROR": ({"n"}, "build-time switch: allow vendor warnings during bring-up"),
    "CONFIG_SECTION_MISMATCH_WARN_ONLY": ({"y"}, "build-time switch: modpost section mismatch warning only"),
}

# Non-GKI vendor-enabling =y symbols explicitly permitted in the device
# fragment (newly added relative to pristine gki_defconfig, never disabling
# any native GKI =y decision).  Each entry must carry a justification.
ALLOWED_ADDED_Y = {
    "CONFIG_QCOM_TZMEM_MODE_SHMBRIDGE":
        "SM8750 TZ requires SHM Bridge for ICE wrapped-key/SCM buffers",
    "CONFIG_DRM_DISPLAY_DP_HELPER":
        "bool sub-option only composes =m drm_display_helper.ko (DP helpers)",
    "CONFIG_DRM_DISPLAY_HDCP_HELPER":
        "bool sub-option only composes =m drm_display_helper.ko (HDCP helpers)",
    "CONFIG_DRM_DISPLAY_DSC_HELPER":
        "bool sub-option only composes =m drm_display_helper.ko (DSC helpers)",
    "CONFIG_FW_LOADER_USER_HELPER_FALLBACK":
        "firmware sysfs fallback must be active before init writes the sysctl; "
        "q6v5_pas early probes otherwise fail -ENOENT (ADSP/CDSP/SOCCP)",
    "CONFIG_NL80211_TESTMODE":
        "bool sub-option only composes =m cfg80211.ko; keeps struct "
        "cfg80211_ops layout identical to qca_cld3 (testmode_cmd/dump slots)",
    "CONFIG_INPUT_FINGERPRINT":
        "menuconfig only gates FINGERPRINT_MI_FP=m; contributes no built-in code",
    "CONFIG_QCOM_MEM_BUF_GH":
        "bool sub-option only composes =m mem_buf/mem_buf_dev; Gunyah mem-buf support",
}

# Symbols that must be =y after bring-up config generation.
REQUIRED_ON = [
    "CONFIG_ARCH_QCOM",
    "CONFIG_ARCH_SUNXI",
    "CONFIG_ARCH_HISI",
    "CONFIG_ARCH_TEGRA",
    "CONFIG_ARM_GIC_PM",
    "CONFIG_ARCH_HAS_RESET_CONTROLLER",
    "CONFIG_UBSAN", "CONFIG_UBSAN_BOUNDS",
    "CONFIG_PSTORE", "CONFIG_PSTORE_CONSOLE", "CONFIG_PSTORE_PMSG",
    "CONFIG_PSTORE_RAM",
]
REQUIRED_OFF = ["CONFIG_UBSAN_TRAP"]

# Must be explicitly present in haotian-7.3.config. These are ONLY =m
# vendor/upstream driver collisions or unrelated-SoC =m modules; no =y core
# GKI symbol may ever appear here.
REQUIRED_DISABLES = {
    "7.3": [
        "PINCTRL_SM8750", "INTERCONNECT_QCOM_SM8750",
        "SM_CAMCC_8750", "SM_DISPCC_8750", "SM_GCC_8750", "SM_GPUCC_8750",
        "SM_TCSRCC_8750", "SM_VIDEOCC_8750",
    ],
    "6.18": [
        "PINCTRL_SM8750", "INTERCONNECT_QCOM_SM8750",
        "SM_DISPCC_8750", "SM_GCC_8750", "SM_TCSRCC_8750",
    ],
}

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
        if re.match(r"^(SUN\d|IPQ\d|QCS\d|QCM\d|QDU\d|SDM\d|SDX\d|"
                    r"SM\d|SC\d|SA\d|APQ\d|MSM\d|MDM\d|TEGRA\d)", t):
            return True
    return False


def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--kernel", choices=sorted(KERNELS),
                    default=os.environ.get("KVER", "7.3"),
                    help="kernel line (default: $KVER or 7.3)")
    ap.add_argument("--out", default=None, help="output build dir (O=)")
    ap.add_argument("--native", default=None,
                    help="pristine native gki_defconfig .config for audit baseline")
    args = ap.parse_args()

    kcfg = KERNELS[args.kernel]
    src = kcfg["src"]
    frag_device = kcfg["frag"]
    out = os.path.abspath(args.out or kcfg["out"])
    native = args.native or kcfg["native"]
    frag_name = os.path.basename(frag_device)
    os.makedirs(out, exist_ok=True)
    env = os.environ.copy()
    env["PATH"] = CLANG_BIN + ":" + env.get("PATH", "")

    make_base = ["make", "-C", src, "ARCH=arm64", "O=" + out,
                 "LLVM=1", "LLVM_IAS=1"]

    # 0. sanity: fragment policy checks
    dev_text = open(frag_device).read()
    bad_y = [l for l in dev_text.splitlines()
             if CFG_RE.match(l) and l.endswith("=y")
             and ("CONFIG_" + l.split("CONFIG_", 1)[1].split("=", 1)[0])
                 not in ALLOWED_ADDED_Y]
    if bad_y:
        raise SystemExit("%s must not set any symbol =y (except documented "
                         "ALLOWED_ADDED_Y): %r" % (frag_name, bad_y[:5]))
    for sym in REQUIRED_DISABLES[args.kernel]:
        if ("# CONFIG_%s is not set" % sym) not in dev_text:
            raise SystemExit("%s missing explicit disable: %s" %
                             (frag_name, sym))
    for frag in (frag_device, FRAG_BRINGUP):
        if not os.path.isfile(frag):
            raise SystemExit("missing fragment: " + frag)

    # 1. pristine gki_defconfig base (never from a 6.6/overlay .config)
    run(make_base + ["gki_defconfig"], env=env)
    base_cfg = os.path.join(out, ".config")
    shutil.copy2(base_cfg, os.path.join(out, ".config.gki-defconfig-base"))

    # 2. merge fragments (merge_config.sh, no implicit make) then olddefconfig
    merge = os.path.join(src, "scripts", "kconfig", "merge_config.sh")
    merge_env = env.copy()
    merge_env["KCONFIG_CONFIG"] = base_cfg
    run([merge, "-m", "-O", out, base_cfg, frag_device, FRAG_BRINGUP],
        env=merge_env)
    run(make_base + ["olddefconfig"], env=env)

    # 3. parse final config and audit
    new = parse_config(base_cfg)
    if not os.path.isfile(native):
        raise SystemExit("native reference config missing: " + native)
    ref = parse_config(native)

    lines = []
    def emit(s=""):
        print(s, flush=True)
        lines.append(s)

    emit("=== Option A config audit (%s): %s ===" % (args.kernel, base_cfg))
    emit("baseline: %s" % native)
    failures = []

    # 3a. fragment must never disable a native gki =y symbol.
    dev_cfg = parse_config(frag_device)
    frag_bad = []
    for sym, val in dev_cfg.items():
        if val == "n" and ref.get(sym) == "y" and sym not in ALLOWED_DIAGNOSTIC_DELTAS:
            frag_bad.append(sym)
    if frag_bad:
        for sym in sorted(frag_bad):
            failures.append("%s disables native GKI =y symbol: %s" %
                            (frag_name, sym))
            emit("  FRAGMENT-DISABLES-GKI-Y: %s" % sym)

    # 3b. FULL per-key comparison of EVERY native gki_defconfig =y symbol.
    ref_y = sorted(sym for sym, v in ref.items() if v == "y")
    full_same = 0
    full_allowed = 0
    full_diffs = []
    for sym in ref_y:
        nv = new.get(sym, "n")
        if nv == "y":
            full_same += 1
            continue
        allowed = ALLOWED_DIAGNOSTIC_DELTAS.get(sym)
        if allowed and nv in allowed[0]:
            full_allowed += 1
            emit("  allowed delta %-34s base=y new=%s (%s)" %
                 (sym, nv, allowed[1]))
            continue
        full_diffs.append((sym, "y", nv))
        emit("  UNEXPECTED-DIFF %-30s base=y new=%s" % (sym, nv))
    for sym, base, nv in full_diffs:
        failures.append("%s: baseline=%s new=%s" % (sym, base, nv))

    emit("-- full gki_defconfig =y audit: %d symbols checked, %d identical, "
         "%d allowed diagnostic/build delta, %d unexpected --" %
         (len(ref_y), full_same, full_allowed, len(full_diffs)))

    # 3c. report any newly added =y symbols (visibility; must be build-only).
    added_y = sorted(sym for sym, v in new.items()
                     if v == "y" and ref.get(sym) != "y")
    emit("-- newly added =y symbols vs native (must be build-only): %d --" %
         len(added_y))
    for sym in added_y:
        if sym in ALLOWED_ADDED_Y:
            emit("  allowed added =y: %s (base=%s) (%s)" %
                 (sym, ref.get(sym, "<unset>"), ALLOWED_ADDED_Y[sym]))
        else:
            emit("  added =y: %s (base=%s)" % (sym, ref.get(sym, "<unset>")))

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

    # 4. unrelated SoC / colliding upstream driver audit.
    # Native gki_defconfig =y symbols (ARCH_TEGRA/SUNXI/HISI etc.) are protected
    # core decisions and MUST stay y; only forbidden =m modules or newly added
    # (non-baseline) =y symbols are rejected here.
    enabled_bad = []
    for sym, v in new.items():
        if not is_forbidden_soc_symbol(sym):
            continue
        if v == "m" or (v == "y" and ref.get(sym) != "y"):
            enabled_bad.append(sym)
    enabled_bad.sort()
    emit("")
    emit("-- forbidden unrelated SoC / colliding upstream driver =m (or newly "
         "added =y) symbols enabled: %d --" % len(enabled_bad))
    for sym in enabled_bad:
        emit("  BAD ENABLED: %s=%s" % (sym, new[sym]))
        failures.append("unrelated SoC symbol enabled: %s=%s" % (sym, new[sym]))

    emit("")
    if not failures:
        emit("RESULT: PASS — full gki_defconfig =y audit: %d/%d identical, %d "
             "allowed diagnostic/build delta, 0 unexpected; %d forbidden SoC "
             "symbols enabled." % (full_same, len(ref_y), full_allowed,
                                   len(enabled_bad)))
    else:
        emit("RESULT: FAIL — %d failure(s):" % len(failures))
        for f in failures:
            emit("  - " + f)

    report = os.path.join(out, "config-audit-report.txt")
    with open(report, "w") as f:
        f.write("\n".join(lines) + "\n")
    print("audit report written to " + report)
    return 0 if not failures else 1


if __name__ == "__main__":
    sys.exit(main())
