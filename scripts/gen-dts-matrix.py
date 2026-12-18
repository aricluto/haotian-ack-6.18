#!/usr/bin/env python3
"""Generate haotian DTS <-> ACK (6.18/7.3) driver readiness matrix.

Parses every compatible string from the stock runtime FDT dump, cross-references:
  * 6.6 sun_perf kernel source tree  (/home/aric/h17/neoteric/kernel/xiaomi/sm8750)
  * 6.6 OOT module repo             (/home/aric/h17/neoteric/kernel/xiaomi/sm8750-modules)
  * prebuilt 6.6.163 golden modules (haotian-kernel vendor_ramdisk/vendor_dlkm/system_dlkm)
  * current ACK bring-up build      (.ko + modules.builtin.modinfo)
and classifies every compatible into Phase 1 / Phase 3A / 3B / 3C / Phase 4 /
Ignore-Other-SoC.

Select kernel line with --kernel {7.3,6.18} or KVER= (default: 7.3).

Outputs:
  /home/aric/haotian-notes/mainline/docs/ACK-73-DTS-MATRIX.md
  /home/aric/haotian-notes/mainline/docs/ACK-73-GOLDEN-6.6.163.md
"""
import argparse
import os
import re
import sys
import time

ROOT = "/home/aric/h17/gki-7.3"
DTS = "/home/aric/haotian-notes/mainline/private/evidence-20261206-152206/sys/runtime-fdt.dts"
TREE_66 = "/home/aric/h17/neoteric/kernel/xiaomi/sm8750"
OOT_66 = "/home/aric/h17/neoteric/kernel/xiaomi/sm8750-modules"
PREBUILT = "/home/aric/h17/neoteric/device/xiaomi/haotian-kernel"
KERNELS = {
    "7.3": os.path.join(ROOT, "out-gki-bringup"),
    "6.18": os.path.join(ROOT, "out-gki-bringup-618"),
}
OUT_DOCS = {
    "7.3": "/home/aric/haotian-notes/mainline/docs/ACK-73-DTS-MATRIX.md",
    "6.18": "/home/aric/haotian-notes/mainline/docs/ACK-73-DTS-MATRIX.md",
}
GOLDEN_DOC = "/home/aric/haotian-notes/mainline/docs/ACK-73-GOLDEN-6.6.163.md"

CATEGORIES = [
    "Phase 1A",
    "Phase 1B",
    "Phase 3A",
    "Phase 3B",
    "Phase 3C",
    "Phase 4",
    "Unclassified",
    "Ignore / Other-SoC",
]


# ---------------------------------------------------------------------------
# Classification rules (ordered, first match wins).
# There is intentionally NO blind "qcom,* => Phase 1" fallback: anything not
# explicitly recognised ends up in "Unclassified" for manual review.
# ---------------------------------------------------------------------------
def classify(c):
    # --- exact generic / pseudo / test / debug nodes -----------------------
    generic_ignore = {
        "arm,arch-cache", "arm,armv8", "arm,armv8-pmuv3", "arm,armv8-timer",
        "arm,armv7-timer-mem", "arm,gic-v3", "arm,gic-v3-its",
        "arm,idle-state", "domain-idle-state", "arm,primecell",
        "arm,psci-1.0", "arm,scmi", "arm,scmi-shmem", "simple-bus", "syscon",
        "fixed-clock", "operating-points-v2", "shared-dma-pool", "mmio-sram",
        "gpio-keys", "ir-spi", "google,debug-kinfo",
    }
    if c in generic_ignore:
        return "Ignore / Other-SoC"
    if c.endswith("-test") or c.startswith("qcom,iommu-debug-test") or \
       c in ("qcom,gh-large-dmabuf-test", "qcom,gh-msgq-test",
             "qcom,msm-mmrm-test", "qcom,sun-mmrm-test", "qcom,tlmm-vm-test"):
        return "Ignore / Other-SoC"
    if "coresight" in c or c in ("qcom,dcc-v2",):
        return "Ignore / Other-SoC"
    if c in ("qcom,dmesg-dump", "qcom,logbuf-vendor-hooks", "qcom,show-resume-irqs",
             "qcom,mem-dump", "qcom,minidump", "qcom,va-minidump", "qcom,tz-log",
             "qcom,pdp-log", "qcom,rpmh-stats-v4"):
        return "Ignore / Other-SoC"

    # --- Phase 4: Xiaomi / HyperOS optional value-added modules -----------
    if c in ("xiaomi,bootmonitor_pmsg", "xiaomi,connector_antiburn",
             "xiaomi,dump_display", "xiaomi,mi_trace", "xiaomi,mtdoops_pmsg",
             "xiaomi,mitee", "xiaomi,mitee-hlos-ipc", "qcom,gclk"):
        return "Phase 4"

    # --- Phase 3C: audio / video / camera / fingerprint / NFC / satellite --
    if c in ("qcom,qbt-handler",):  # fingerprint
        return "Phase 3C"
    if c in ("qcom,lpi-pinctrl",):  # audio LPASS LPI pinctrl
        return "Phase 3C"
    if c in ("xiaomi_rsmc",):  # peripherals / satellite comms
        return "Phase 3C"
    if c.startswith(("qcom,cam-", "qcom,cam_", "qcom,csiphy", "qcom,csid",
                     "qcom,mc_tfe", "qcom,vfe-lite", "qcom,cci")):
        return "Phase 3C"
    if c in ("qcom,actuator", "qcom,eeprom", "qcom,ois", "qcom,camera-flash",
             "qcom,qti-pm8350c-flash-led", "willsemi,wl2868c-msc06a"):
        return "Phase 3C"
    if c.startswith(("qcom,vidc", "qcom,sm8750-vidc", "qcom,msm-cvp", "qcom,sun-cvp")):
        return "Phase 3C"
    if c.startswith(("qcom,lpass-cdc", "qcom,wcd939x", "qcom,wsa88",
                     "qcom,swr-mstr", "qcom,audio", "qcom,spf", "qcom,gpr",
                     "qcom,msm-audio-ion", "qcom,msm-cdc-pinctrl",
                     "qcom,msm-stub-codec", "qcom,usb-audio-qmi",
                     "qcom,msm-ext-disp-audio-codec-rx", "qcom,sun-asoc-snd",
                     "qcom,slim-ngd")):
        return "Phase 3C"
    if c in ("qcom,fsa4480-i2c", "qcom,hv-haptics", "qcom,pmih010x-swr-haptics",
             "cirrus,cs35l43", "cirrus,cs40l26a"):
        return "Phase 3C"
    if c in ("st,st21nfc", "st,st54spi_gpio", "xiaomi,xiaomi-fp"):
        return "Phase 3C"
    if c in ("qcom,msm-cam-smmu", "qcom,msm-cam-smmu-cb"):
        return "Phase 3C"
    if c.startswith(("qcom,msm-cam-", "qcom,cam")):
        return "Phase 3C"

    # --- Phase 3A: display / touch / GPU / mmrm ----------------------------
    if c.startswith(("qcom,dsi-", "qcom,sde-", "qcom,dp-display",
                     "qcom,dp-pll-", "qcom,wb-display")):
        return "Phase 3A"
    if c in ("qcom,amoled-ecm", "qcom,amoled-regulator", "qcom,msm-ext-disp",
             "qcom,hdcp", "qcom,msm-hdcp", "qcom,smmu_sde_sec",
             "qcom,smmu_sde_unsec", "qcom,dp-pll-3nm-v1"):
        return "Phase 3A"
    if c.startswith(("qcom,adreno-gpu", "qcom,kgsl", "qcom,gpu-",
                     "qcom,gen8-gmu", "qcom,adreno-smmu", "qcom,smmu-kgsl")):
        return "Phase 3A"
    if c.startswith(("qcom,msm-mmrm", "qcom,sun-mmrm")):
        return "Phase 3A"
    if c in ("xiaomi-touch", "synaptics,tcm-spi"):
        return "Phase 3A"

    # --- Phase 3B: DSP / TEE / IPA / RMNET / WLAN / BT / Gunyah ------------
    if c in ("smmu-proxy-sender",):  # securemsm-kernel
        return "Phase 3B"
    if c.startswith(("qcom,gunyah", "qcom,gh-", "gunyah-resource-manager",
                     "qcom,resource-manager", "qcom,mem-buf",
                     "qcom,qrtr-gunyah")):
        return "Phase 3B"
    if c in ("qcom,smcinvoke", "qcom,qsee-ipc-irq-bridge",
             "qcom,tee-shared-memory-bridge", "qcom,mem-object",
             "qcom,mem-buf", "qcom,mem-buf-msgq", "qcom,secure-buffer",
             "qcom,qcedev", "qcom,qcedev,context-bank"):
        return "Phase 3B"
    if c.startswith(("qcom,fastrpc", "qcom,adsp-loader", "qcom,adsp-notify",
                     "qcom,adsp-sleepmon", "qcom,sun-adsp-pas",
                     "qcom,sun-cdsp-pas", "qcom,sun-modem-pas",
                     "qcom,sun-spss-pas", "qcom,sun-soccp-pas")):
        return "Phase 3B"
    if c in ("qcom,pil-tz-generic", "qcom,pil-reloc-info",
             "qcom,msm-adsprpc-mem-region", "qcom,spss-utils",
             "qcom,tmecom-qmp-client", "qcom,msm-cdsp-rm",
             "qcom,msm-cdsprm-rpmsg", "qcom,qrtr-mhi", "qcom,spcom"):
        return "Phase 3B"
    if c.startswith(("qcom,ipa", "qcom,rmnet-ipa", "qcom,msm_gsi",
                     "qcom,msm-sps", "qcom,smp2p-map-ipa")):
        return "Phase 3B"
    if c in ("qcom,cnss-peach", "qcom,cnss-direct-link",
             "xiaomi,xiaomi-wifi", "qcom,peach-bt", "qcom,lpass-bt-swr",
             "qcom,btfmswr_slave"):
        return "Phase 3B"
    if c in ("qcom,pci-msm", "qcom,pci-msi") or c.startswith("mdm,"):
        return "Phase 3B"

    # =======================================================================
    # Phase 1A: minimal boot-to-ADB / UFS / ramoops essential chain
    # =======================================================================
    if c in ("qcom,sun", "qcom,sun-mtp", "qcom,sunp", "qcom,sunp-mtp",
             "qcom,mtp"):
        return "Phase 1A"
    # GCC / TCSRCC / rpmh-clk
    if c in ("qcom,sun-gcc", "qcom,sun-tcsrcc", "qcom,sun-rpmh-clk"):
        return "Phase 1A"
    # TLMM + SPMI PMIC GPIO pin controllers
    if c == "qcom,sun-tlmm":
        return "Phase 1A"
    if c.startswith("qcom,pm") and c.endswith("-gpio"):
        return "Phase 1A"
    # qnoc-sun + icc-bcm-voter + LLCC
    if "noc" in c:
        return "Phase 1A"
    if c in ("qcom,bcm-voter", "qcom,sun-mc_virt", "qcom,sun-gem_noc",
             "qcom,sun-llcc"):
        return "Phase 1A"
    # rpmh / cmd-db / pdc / ipcc / smem / smp2p / glink / aoss
    if c in ("qcom,rpmh-rsc", "qcom,cmd-db", "qcom,aoss-qmp", "qcom,qmp-mbox",
             "qcom,pdc", "qcom,sun-pdc", "qcom,ipcc", "qcom,smem",
             "qcom,smem_mailbox", "qcom,smp2p", "qcom,smp2p-sleepstate",
             "qcom,glink", "qcom,glinkpkt", "qcom,tcsr-mutex",
             "qcom,qfprom", "qcom,sun-qfprom", "qcom,msm-imem"):
        return "Phase 1A"
    if c.startswith("qcom,msm-imem-"):
        return "Phase 1A"
    # regulators
    if c in ("qcom,rpmh-vrm-regulator", "qcom,rpmh-arc-regulator",
             "qcom,rpmh-pbs-regulator", "qcom,rpmh-xob-regulator",
             "qcom,gdsc", "qti-regulator-fixed", "regulator-fixed",
             "qcom,sys-pm-sun"):
        return "Phase 1A"
    # qcom-scm
    if c in ("qcom,scm", "qcom,scm-v1.1"):
        return "Phase 1A"
    # SPMI arbiter + PMIC core
    if c in ("qcom,spmi-pmic-arb", "qcom,spmi-pmic"):
        return "Phase 1A"
    # SMMU / IOMMU
    if c in ("qcom,qsmmu-v500", "qcom,qsmmuv500-tbu", "qcom,qtb500",
             "qcom,iommu-dma"):
        return "Phase 1A"
    # UFS + UFS PHY
    if c in ("qcom,ufshc", "qcom,ufs-phy-qmp-v4-sun"):
        return "Phase 1A"
    # USB DWC3 + PHYs
    if c in ("qcom,dwc-usb3-msm", "snps,dwc3", "qcom,msm-eud",
             "qcom,pmic-eusb2-repeater", "qcom,usb-m31-eusb2-phy",
             "qcom,usb-ssphy-qmp-dp-combo", "usb-nop-xceiv"):
        return "Phase 1A"
    # GENI serial / debug UART
    if c in ("qcom,msm-geni-serial-hs", "qcom,geni-debug-uart",
             "qcom,geni-se-qup"):
        return "Phase 1A"
    # ramoops
    if c == "ramoops":
        return "Phase 1A"
    # power/reset/input/rtc
    if c in ("qcom,pm8998-pon", "qcom,pmk8350-pon",
             "qcom,pmk8350-pwrkey", "qcom,pmk8350-pwrkey-bark",
             "qcom,pmk8350-pwrkey-resin-bark", "qcom,pmk8350-resin",
             "qcom,pm8941-pwrkey", "qcom,pm8941-resin",
             "qcom,pmk8350-rtc", "qcom,pm8941-rtc",
             "qcom,reboot-reason"):
        return "Phase 1A"
    # QTI PMIC glink + core charging subsystem (wireless excluded)
    if c in ("qcom,qti-pmic-glink", "qcom,pmic-glink-debug",
             "qcom,charger-ulog-glink"):
        return "Phase 1A"
    if c.startswith("mca,") or c.startswith("mca_"):
        if any(k in c for k in ("wireless", "fod")):
            return "Phase 1B"
        return "Phase 1A"

    # =======================================================================
    # Phase 1B: secondary platform drivers not blocking Phase 2 ADB boot
    # =======================================================================
    # secondary clock controllers
    if c.startswith(("qcom,sun-dispcc", "qcom,sun-gpucc", "qcom,sun-camcc",
                     "qcom,sun-videocc", "qcom,sun-evacc",
                     "qcom,sun-cambistmclkcc", "qcom,sun-debugcc",
                     "qcom,sun-clk_virt", "qcom,sun-gx_clkctl")):
        return "Phase 1B"
    # MPAM
    if c in ("qcom,mpam", "qcom,mpam-msc", "qcom,mpam-slc",
             "qcom,platform-mpam", "qcom,slc-mpam", "qcom,cpu-mpam"):
        return "Phase 1B"
    # DCVS / memlat / bwmon / cpufreq / thermal / CPU stats
    if c.startswith(("qcom,dcvs", "qcom,memlat", "qcom,bwmon",
                     "qcom,llcc-", "qcom,cpucp", "qcom,cpufreq",
                     "qcom,cpuss-", "qcom,cpu-", "qcom,qmi-",
                     "qcom,devfreq-", "qcom,ddr-cooling", "qcom,lpm-",
                     "qcom,mpm2-", "qcom,gic-intr-routing", "qcom,pmu",
                     "qcom,trng")):
        return "Phase 1B"
    if c.startswith("qcom,sys-pm-") and c != "qcom,sys-pm-sun":
        return "Phase 1B"
    if c in ("qcom,limits-stat", "qcom,userspace-cooling-devices",
             "qcom,thermal-pause", "qcom,tsens-v2", "qcom,scid-heuristics",
             "qcom,sdhci-msm-v5"):
        return "Phase 1B"
    # CRM v2
    if c.startswith(("qcom,cam-crm", "qcom,disp-crm", "qcom,pcie-crm")):
        return "Phase 1B"
    # UCSI / altmode
    if c in ("qcom,ucsi-glink", "qcom,altmode-glink"):
        return "Phase 1B"
    # I2C/SPI/I3C/Q2SPI/GPI/BAM
    if c.startswith(("qcom,geni-i3c", "qcom,q2spi-", "qcom,i2c-",
                     "qcom,spi-", "qcom,gpi-dma", "qcom,bam-",
                     "qcom,dma-heaps")):
        return "Phase 1B"
    # PMIC secondary (ADC/SDAM/temp alarm/pwm/ecid/pon-log/ocp notifier)
    if c in ("qcom,spmi-pmic-arb-debug", "qcom,spmi-adc5-gen3",
             "qcom,spmi-sdam", "qcom,spmi-temp-alarm", "qcom,i2c-pmic",
             "qcom,pm8350c-pwm", "qcom,pmk8550-pwm", "qcom,pmic-ecid",
             "qcom,pmic-pon-log", "qcom,regulator-ocp-notifier"):
        return "Phase 1B"
    # misc secondary platform / debug
    if c in ("qcom,pcie-pdc", "qcom,sun-pcie-pdc", "qcom,ipclite",
             "qcom,ipcc-self-ping", "qcom,mem-offline", "qcom,memshare",
             "qcom,memshare-peripheral", "qcom,glink-adc",
             "qcom,sharedmem-uio", "qcom,dmof", "qcom,iommu-debug-usecase",
             "qcom,tlmm-vm-mem-access"):
        return "Phase 1B"
    if c.startswith("qcom,smp2p-interrupt-"):
        return "Phase 1B"
    # battery / charger extras / vendor fuel gauges / wireless charging
    if c in ("qcom,battery-charger", "qcom,battery-debug", "qcom,bcl-v5",
             "qcom,pm8550-bcl-v5", "qcom,msm-bcl-soc", "fuda,nu1652",
             "hl7603", "sc8585_master", "sc8585_slave",
             "ti,bq27z561_master", "xiaomi,charger_partition",
             "xiaomi,smart_charge", "xiaomi,soc_limit",
             "xiaomi,strategy_fg"):
        return "Phase 1B"

    # --- Unclassified: never silently fold into a boot phase ---------------
    return "Unclassified"


# ---------------------------------------------------------------------------
# Parsing helpers
# ---------------------------------------------------------------------------
def parse_dts_compatibles(path):
    """Return (unique_normalized_list, raw_unique_count, occurrence_count)."""
    text = open(path, errors="ignore").read()
    raw_tokens = []
    norm = []
    for m in re.finditer(r'compatible\s*=\s*((?:"[^"]*"\s*,?\s*)+);', text):
        for chunk in re.findall(r'"([^"]*)"', m.group(1)):
            raw_tokens.append(chunk)
            for c in chunk.split("\\0"):
                c = c.strip()
                if c:
                    norm.append(c)
    raw_unique = sorted(set(raw_tokens))
    uniq = sorted(set(norm))
    return uniq, len(raw_unique), len(norm)


def index_source_tree(root, compat_set, label, progress=False):
    """Map compatible -> list of relative source paths in a kernel/module tree."""
    index = {c: [] for c in compat_set}
    t0 = time.time()
    scanned = 0
    hits = 0
    quote_re = re.compile(rb'"([^"\\\n]{3,120})"')
    for dp, dns, fns in os.walk(root):
        dns[:] = [d for d in dns if d not in (".git", ".repo", "out", "obj")]
        for fn in fns:
            if not fn.endswith((".c", ".h")):
                continue
            p = os.path.join(dp, fn)
            try:
                data = open(p, "rb").read()
            except OSError:
                continue
            if (b"compatible" not in data and b"of_device_id" not in data and
                    b"of_match_table" not in data):
                continue
            scanned += 1
            rel = os.path.relpath(p, root)
            for s in quote_re.findall(data):
                try:
                    cs = s.decode("utf-8", "ignore")
                except Exception:
                    continue
                if cs in compat_set:
                    lst = index[cs]
                    if rel not in lst:
                        lst.append(rel)
                        hits += 1
    print("  [%s] scanned %d match-candidate files, %d compatible hits in %.1fs" %
          (label, scanned, hits, time.time() - t0), file=sys.stderr)
    return index


def parse_of_alias(token):
    """Parse one NUL-separated .modinfo token; return (module, compatible) or None."""
    # .ko: alias=of:N*T*Cqcom,sun-gcc[C*]
    # builtin: modname.alias=of:N*T*Cqcom,sun-gcc[C*]
    if b"alias=of:" not in token:
        return None
    key, val = token.split(b"=", 1)
    mod = key[:-len(b".alias")].decode("utf-8", "ignore") if key.endswith(b".alias") else None
    m = re.match(rb"of:N[^T]*T[^C]*C(.+)$", val)
    if not m:
        return None
    compat = m.group(1)
    if compat.endswith(b"C*"):
        compat = compat[:-2]
    return mod, compat.decode("utf-8", "ignore")


def index_ko_tree(root, layer, index):
    count = 0
    for dp, dns, fns in os.walk(root):
        for fn in fns:
            if not fn.endswith(".ko"):
                continue
            p = os.path.join(dp, fn)
            count += 1
            mod = fn[:-3]
            try:
                data = open(p, "rb").read()
            except OSError:
                continue
            seen = set()
            for tok in data.split(b"\x00"):
                parsed = parse_of_alias(tok)
                if not parsed:
                    continue
                _mod, compat = parsed
                if compat not in index or compat in seen:
                    continue
                seen.add(compat)
                index[compat].append("%s:%s" % (layer, mod))
    return count


def index_builtin_modinfo(path, index):
    entries = []
    if not os.path.isfile(path):
        return entries
    data = open(path, "rb").read()
    for tok in data.split(b"\x00"):
        parsed = parse_of_alias(tok)
        if not parsed:
            continue
        mod, compat = parsed
        if compat in index and compat not in entries:
            pass
        if mod is None:
            key = tok.split(b"=", 1)[0]
            mod = key[:-len(b".alias")].decode("utf-8", "ignore") if key.endswith(b".alias") else "?"
        if compat in index:
            entry = "builtin:%s" % mod
            if entry not in index[compat]:
                index[compat].append(entry)
    return entries


# ---------------------------------------------------------------------------
# Main
# ---------------------------------------------------------------------------
def main():
    ap = argparse.ArgumentParser(description=__doc__,
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--kernel", choices=sorted(KERNELS),
                    default=os.environ.get("KVER", "7.3"),
                    help="kernel line (default: $KVER or 7.3)")
    args = ap.parse_args()
    kver = args.kernel
    out_dir = KERNELS[kver]
    out_doc = OUT_DOCS[kver]

    print("Parsing %s ..." % DTS, file=sys.stderr)
    compat, raw_unique, norm_count = parse_dts_compatibles(DTS)
    compat_set = set(compat)
    print("  normalized unique compatibles: %d (raw unique tokens: %d)" %
          (len(compat), raw_unique), file=sys.stderr)

    print("Indexing 6.6 sun_perf source tree ...", file=sys.stderr)
    tree66_idx = index_source_tree(TREE_66, compat_set, "6.6 sun_perf")
    print("Indexing 6.6 OOT sm8750-modules repo ...", file=sys.stderr)
    oot66_idx = index_source_tree(OOT_66, compat_set, "6.6 OOT")

    print("Indexing prebuilt haotian-kernel modules ...", file=sys.stderr)
    pre_idx = {c: [] for c in compat}
    pre_counts = {}
    for layer in ("vendor_ramdisk", "vendor_dlkm", "system_dlkm"):
        d = os.path.join(PREBUILT, layer)
        if os.path.isdir(d):
            pre_counts[layer] = index_ko_tree(d, layer, pre_idx)
        else:
            pre_counts[layer] = 0

    print("Indexing current %s build %s ..." % (kver, out_dir), file=sys.stderr)
    cur_idx = {c: [] for c in compat}
    cur_label = "out-gki-bringup-%s" % kver.replace(".", "")
    if kver == "7.3":
        cur_label = "out-gki-bringup"
    ko_count_cur = 0
    if os.path.isdir(out_dir):
        ko_count_cur = index_ko_tree(out_dir, cur_label, cur_idx)
    index_builtin_modinfo(os.path.join(out_dir, "modules.builtin.modinfo"), cur_idx)

    # classify
    cat_map = {c: classify(c) for c in compat}
    counts = {k: 0 for k in CATEGORIES}
    for c in compat:
        counts[cat_map[c]] += 1

    # module-level stats: prebuilt modules whose alias matched any DTS compatible
    # collect module -> compatibles from pre_idx and cur_idx
    pre_modules_matched = set()
    for c, lst in pre_idx.items():
        for e in lst:
            pre_modules_matched.add(e)
    cur_modules_matched = set()
    for c, lst in cur_idx.items():
        for e in lst:
            cur_modules_matched.add(e)

    # missing = no 6.6 source, no OOT source, no prebuilt module
    missing_all = [c for c in compat
                   if not tree66_idx[c] and not oot66_idx[c] and not pre_idx[c]]

    # write markdown
    L = []
    L.append("# haotian DTS ↔ ACK %s 驱动齐备性矩阵" % kver)
    L.append("")
    L.append("> 由 `h17/gki-7.3/scripts/gen-dts-matrix.py` 自动生成（只读审计，不改内核代码）。")
    L.append("> 输入真机设备树：`%s`" % DTS)
    L.append("> 目标内核版本：`%s`（主线 android17-6.18 / 后续 7.3）" % kver)
    L.append(">")
    L.append("> 交叉参照：")
    L.append("> - 6.6 `sun_perf` 源码树：`%s`" % TREE_66)
    L.append("> - 6.6 树外模块仓库：`%s`" % OOT_66)
    L.append("> - 6.6.163 金标准预编译模块：`%s/{vendor_ramdisk,vendor_dlkm,system_dlkm}`" % PREBUILT)
    L.append("> - 当前 ACK %s bring-up 构建：`%s`（%d 个 `.ko`）" %
             (kver, out_dir, ko_count_cur))
    L.append("")
    L.append("## 统计汇总")
    L.append("")
    L.append("| 类别 | 数量 | 说明 |")
    L.append("|---|---:|---|")
    total_norm = len(compat)
    L.append("| **Total** | **%d** | 规范化 compatible 字符串（原 DTS 含 `\\0` 复合串共 %d 个 raw token） |" %
             (total_norm, raw_unique))
    desc = {
        "Phase 1A": "最小化开机进 ADB / UFS / ramoops 必需（GCC/TCSRCC/rpmh-clk/TLMM/NoC/RPMh/SCM/SMMU/UFS/USB/串口/PMIC/充电核心）",
        "Phase 1B": "次级平台（dispcc/gpucc/camcc/videocc/evacc/cambistmclkcc、mpam、dcvs/memlat/bwmon、crm-v2、ucsi/altmode、无线充电、i3c/q2spi 等不阻塞 Phase 2 ADB 首启）",
        "Phase 3A": "显示/触控/GPU（含 mmrm）",
        "Phase 3B": "DSP/TEE/IPA/RMNET/WLAN/BT/Gunyah/Modem/securemsm-kernel",
        "Phase 3C": "音频/视频/指纹/NFC/相机/卫星通信",
        "Phase 4": "HyperOS / 小米可选增值模块（含 WALT gclk）",
        "Unclassified": "未能精确归类的 compatible，需人工复核（禁止盲目并入 Phase 1）",
        "Ignore / Other-SoC": "可忽略（通用伪节点、Coresight/测试/调试）或外接无关项",
    }
    for k in CATEGORIES:
        L.append("| %s | %d | %s |" % (k, counts[k], desc[k]))
    L.append("")
    L.append("交叉参照覆盖统计：")
    L.append("")
    L.append("- 6.6 `sun_perf` 源码树命中 compatible：%d / %d" %
             (sum(1 for c in compat if tree66_idx[c]), total_norm))
    L.append("- 6.6 OOT `sm8750-modules` 源码命中 compatible：%d / %d" %
             (sum(1 for c in compat if oot66_idx[c]), total_norm))
    L.append("- 6.6.163 金标准命中 compatible：%d / %d（vendor_ramdisk %d `.ko`、vendor_dlkm %d `.ko`、system_dlkm %d `.ko`）" %
             (sum(1 for c in compat if pre_idx[c]), total_norm,
              pre_counts.get("vendor_ramdisk", 0), pre_counts.get("vendor_dlkm", 0),
              pre_counts.get("system_dlkm", 0)))
    L.append("- 当前 %s bring-up 命中 compatible：%d / %d（%d 个 `.ko` 被 alias 命中）" %
             (kver, sum(1 for c in compat if cur_idx[c]), total_norm, len(cur_modules_matched)))
    L.append("- 6.6 源码/预编译三方均无命中（需重点确认或忽略）：%d" % len(missing_all))
    L.append("")
    L.append("## 分类定义")
    L.append("")
    for k in CATEGORIES:
        L.append("- **%s**：%s" % (k, desc[k]))
    L.append("")
    L.append("## 图例")
    L.append("")
    L.append("- `6.6 src`：6.6 `sun_perf` 源码树中包含该 compatible 的 `.c/.h` 相对路径。")
    L.append("- `6.6 OOT`：6.6 `sm8750-modules` 树外仓库中包含该 compatible 的 `.c/.h` 相对路径。")
    L.append("- `6.6.163 金标准`：6.6.163 `haotian-kernel` 预编译 `.ko`（格式 `layer:module`，按 modinfo `alias=of:` 匹配）。")
    L.append("- `%s bringup`：当前 `%s` 的 `.ko` 或 `modules.builtin.modinfo` 匹配；`-` 表示尚未移植（纯基线正常状态）。" % (kver, out_dir))
    L.append("")
    L.append("## 明细矩阵（按类别分组）")
    L.append("")

    def fmt_list(items, limit=4):
        if not items:
            return "-"
        shown = items[:limit]
        out = "<br>".join("`%s`" % x for x in shown)
        if len(items) > limit:
            out += "<br>*(+%d more)*" % (len(items) - limit)
        return out

    for cat in CATEGORIES:
        L.append("### %s（%d）" % (cat, counts[cat]))
        L.append("")
        L.append("| Compatible | Category | 6.6 src | 6.6 OOT | 6.6.163 金标准 | %s bringup |" % kver)
        L.append("|---|---|---|---|---|---|")
        for c in compat:
            if cat_map[c] != cat:
                continue
            L.append("| `%s` | %s | %s | %s | %s | %s |" % (
                c, cat, fmt_list(tree66_idx[c]), fmt_list(oot66_idx[c]),
                fmt_list(pre_idx[c]), fmt_list(cur_idx[c])))
        L.append("")

    if missing_all:
        L.append("## 附：6.6 源码与预编译均未命中清单（%d）" % len(missing_all))
        L.append("")
        for c in missing_all:
            L.append("- `%s` — %s" % (c, cat_map[c]))
        L.append("")

    os.makedirs(os.path.dirname(out_doc), exist_ok=True)
    with open(out_doc, "w") as f:
        f.write("\n".join(L) + "\n")

    print("Wrote %s" % out_doc, file=sys.stderr)
    print("Summary: total=%d (raw=%d) " % (total_norm, raw_unique) +
          " ".join("%s=%d" % (k, counts[k]) for k in CATEGORIES))
    print("missing_all=%d prebuilt_matched=%d cur_matched=%d" %
          (len(missing_all), len(pre_modules_matched), len(cur_modules_matched)))

    write_golden_doc(kver, out_dir, cat_map, compat)
    return 0


def ko_aliases(path):
    """Return list of compatible strings declared by a .ko (modinfo alias=of:)."""
    out = []
    try:
        data = open(path, "rb").read()
    except OSError:
        return out
    for tok in data.split(b"\x00"):
        if b"alias=of:" not in tok:
            continue
        # strip optional .modinfo key prefix (always alias=of:...)
        val = tok.split(b"=", 1)[1]
        m = re.match(rb"of:N[^T]*T[^C]*C(.+)$", val)
        if not m:
            continue
        c = m.group(1)
        if c.endswith(b"C*"):
            c = c[:-2]
        s = c.decode("utf-8", "ignore")
        if s and s not in out:
            out.append(s)
    return out


PHASE_ORDER = ["Phase 1A", "Phase 1B", "Phase 3A", "Phase 3B", "Phase 3C",
               "Phase 4", "Unclassified", "Ignore / Other-SoC"]


def module_phase(aliases, cat_map):
    cats = []
    for c in aliases:
        cat = cat_map.get(c)
        if cat and cat not in cats:
            cats.append(cat)
    for p in PHASE_ORDER:
        if p in cats:
            return p, cats
    return ("无DT匹配" if not aliases else "Unclassified"), cats


def write_golden_doc(kver, out_dir, cat_map, compat):
    """Write ACK-73-GOLDEN-6.6.163.md: vendor_ramdisk 355 modules in load order."""
    vrd = os.path.join(PREBUILT, "vendor_ramdisk")
    load_path = os.path.join(vrd, "modules.load")
    load_lines = []
    for line in open(load_path, errors="ignore"):
        line = line.strip()
        if not line or line.startswith("#"):
            continue
        load_lines.append(line)

    # Current-out module names (basename, .ko) for same-name coverage.
    cur_names = set()
    if os.path.isdir(out_dir):
        for dp, _dns, fns in os.walk(out_dir):
            for fn in fns:
                if fn.endswith(".ko"):
                    cur_names.add(fn)

    rows = []
    phase_counts = {}
    covered = 0
    covered_by_phase = {}
    for idx, name in enumerate(load_lines, 1):
        fn = name if name.endswith(".ko") else name + ".ko"
        path = os.path.join(vrd, fn)
        aliases = ko_aliases(path) if os.path.isfile(path) else []
        phase, cats = module_phase(aliases, cat_map)
        has = fn in cur_names
        if has:
            covered += 1
            covered_by_phase[phase] = covered_by_phase.get(phase, 0) + 1
        phase_counts[phase] = phase_counts.get(phase, 0) + 1
        rows.append((idx, fn, "是" if has else "否", phase,
                     ", ".join(aliases)))

    L = []
    L.append("# haotian 6.6.163 金标准一阶段模块清单 vs ACK %s" % kver)
    L.append("")
    L.append("> 由 `h17/gki-7.3/scripts/gen-dts-matrix.py --kernel %s` 自动生成。" % kver)
    L.append("> 输入：`%s/{vendor_ramdisk,vendor_dlkm,system_dlkm}` 的 `.ko`（按 modinfo `of:` 别名匹配真机 DT），" % PREBUILT)
    L.append("> 一阶段加载顺序来自 `%s/modules.load`。" % vrd)
    L.append("> 当前目标构建目录：`%s`（同名 `.ko` 覆盖判定）。" % out_dir)
    L.append("")
    L.append("## 汇总")
    L.append("")
    L.append("- `modules.load` 一阶段模块总数：**%d**" % len(load_lines))
    L.append("- 当前 `%s` 已有同名 `.ko`：**%d / %d**" %
             (os.path.basename(out_dir), covered, len(load_lines)))
    L.append("")
    L.append("| 阶段（按模块 of: 别名归类） | 6.6.163 一阶段模块数 | 当前已有同名 .ko |")
    L.append("|---|---:|---:|")
    order = PHASE_ORDER + ["无DT匹配"]
    for p in order:
        if p in phase_counts:
            L.append("| %s | %d | %d |" %
                     (p, phase_counts[p], covered_by_phase.get(p, 0)))
    L.append("")
    L.append("## 按 modules.load 顺序的完整清单（%d）" % len(load_lines))
    L.append("")
    L.append("| # | 模块 | 当前构建已有同名 .ko | 阶段 | of: 别名 compatible |")
    L.append("|---:|---|---|---|---|")
    for idx, fn, has, phase, aliases in rows:
        al = "<br>".join("`%s`" % a for a in aliases) if aliases else "-"
        L.append("| %d | `%s` | %s | %s | %s |" % (idx, fn, has, phase, al))
    L.append("")
    os.makedirs(os.path.dirname(GOLDEN_DOC), exist_ok=True)
    with open(GOLDEN_DOC, "w") as f:
        f.write("\n".join(L) + "\n")
    print("Wrote %s (golden %d modules, covered %d)" %
          (GOLDEN_DOC, len(load_lines), covered), file=sys.stderr)


if __name__ == "__main__":
    sys.exit(main())
