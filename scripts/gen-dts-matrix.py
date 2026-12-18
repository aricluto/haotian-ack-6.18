#!/usr/bin/env python3
"""Generate haotian DTS <-> ACK 7.3 driver readiness matrix.

Parses every compatible string from the stock runtime FDT dump, cross-references:
  * 6.6 sun_perf kernel source tree  (/home/aric/h17/neoteric/kernel/xiaomi/sm8750)
  * 6.6 OOT module repo             (/home/aric/h17/neoteric/kernel/xiaomi/sm8750-modules)
  * prebuilt haotian-kernel modules (vendor_ramdisk / vendor_dlkm / system_dlkm)
  * current ACK 7.3 bring-up build  (.ko + modules.builtin.modinfo in out-gki-bringup)
and classifies every compatible into Phase 1 / Phase 3A / 3B / 3C / Phase 4 /
Ignore-Other-SoC.

Output: /home/aric/haotian-notes/mainline/docs/ACK-73-DTS-MATRIX.md
"""
import os
import re
import sys
import time

ROOT = "/home/aric/h17/gki-7.3"
DTS = "/home/aric/haotian-notes/mainline/private/evidence-20261206-152206/sys/runtime-fdt.dts"
TREE_66 = "/home/aric/h17/neoteric/kernel/xiaomi/sm8750"
OOT_66 = "/home/aric/h17/neoteric/kernel/xiaomi/sm8750-modules"
PREBUILT = "/home/aric/h17/neoteric/device/xiaomi/haotian-kernel"
OUT_73 = os.path.join(ROOT, "out-gki-bringup")
OUT_DOC = "/home/aric/haotian-notes/mainline/docs/ACK-73-DTS-MATRIX.md"

CATEGORIES = [
    "Phase 1",
    "Phase 3A",
    "Phase 3B",
    "Phase 3C",
    "Phase 4",
    "Ignore / Other-SoC",
]


# ---------------------------------------------------------------------------
# Classification rules (ordered, first match wins)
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
             "xiaomi,mitee", "xiaomi,mitee-hlos-ipc"):
        return "Phase 4"

    # --- Phase 1: crm-v2 resource driver (loaded in vendor_ramdisk) --------
    if c.startswith(("qcom,cam-crm", "qcom,disp-crm", "qcom,pcie-crm")):
        return "Phase 1"

    # --- Phase 3C: audio / video / camera / fingerprint / NFC --------------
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

    # --- Phase 1: clocks / TLMM / NoC / RPMh / SMMU / UFS / USB / PMIC / IPC ---
    if c in ("qcom,sun", "qcom,sun-mtp", "qcom,sunp", "qcom,sunp-mtp", "qcom,mtp"):
        return "Phase 1"
    if "noc" in c or c in ("qcom,sun-mc_virt", "qcom,sun-gem_noc",
                           "qcom,sun-llcc") or c.startswith("qcom,llcc-"):
        return "Phase 1"
    if c.startswith(("qcom,sun-gcc", "qcom,sun-dispcc", "qcom,sun-camcc",
                     "qcom,sun-gpucc", "qcom,sun-videocc", "qcom,sun-evacc",
                     "qcom,sun-tcsrcc", "qcom,sun-cambistmclkcc",
                     "qcom,sun-debugcc", "qcom,sun-rpmh-clk",
                     "qcom,sun-clk_virt", "qcom,sun-gx_clkctl")):
        return "Phase 1"
    if c in ("qcom,bcm-voter", "qcom,sun-tlmm", "qcom,lpi-pinctrl"):
        return "Phase 1"
    if c.startswith(("qcom,rpmh-", "qcom,gdsc", "qcom,sys-pm-",
                     "qcom,spmi-", "qcom,pm")):
        return "Phase 1"
    if c.startswith(("qcom,scm", "qcom,smem", "qcom,ipcc", "qcom,ipclite",
                     "qcom,cmd-db", "qcom,glink", "qcom,aoss-qmp",
                     "qcom,qmp-mbox", "qcom,smp2p", "qcom,tcsr-mutex",
                     "qcom,qfprom", "qcom,sun-qfprom", "qcom,imem",
                     "qcom,msm-imem", "qcom,mem-offline", "qcom,memshare",
                     "qcom,sharedmem-uio", "qcom,reboot-reason",
                     "qcom,resource-manager")):
        return "Phase 1"
    if c.startswith(("qcom,qsmmu", "qcom,qtb500", "qcom,iommu-dma",
                     "qcom,iommu-debug-usecase", "smmu-proxy-sender")):
        return "Phase 1"
    if c in ("qcom,msm-cam-smmu", "qcom,msm-cam-smmu-cb"):
        return "Phase 3C"
    if c in ("qcom,ufshc", "qcom,ufs-phy-qmp-v4-sun", "qcom,sdhci-msm-v5"):
        return "Phase 1"
    if c in ("qcom,dwc-usb3-msm", "snps,dwc3", "qcom,msm-eud",
             "qcom,pmic-eusb2-repeater", "qcom,usb-m31-eusb2-phy",
             "qcom,usb-ssphy-qmp-dp-combo", "usb-nop-xceiv",
             "qcom,altmode-glink", "qcom,ucsi-glink"):
        return "Phase 1"
    if c.startswith(("qcom,geni-", "qcom,i2c-", "qcom,spi-", "qcom,q2spi-",
                     "qcom,msm-geni-", "qcom,gpi-dma", "qcom,bam-")):
        return "Phase 1"
    if c.startswith("qcom,cpucp") or c in ("qcom,pdc", "qcom,sun-pdc",
                                           "qcom,pcie-pdc", "qcom,sun-pcie-pdc"):
        return "Phase 1"
    if c.startswith(("qcom,cpufreq", "qcom,dcvs", "qcom,memlat",
                     "qcom,cpu-", "qcom,cpuss-", "qcom,devfreq-cdev",
                     "qcom,mpam", "qcom,platform-mpam", "qcom,slc-mpam",
                     "qcom,qmi-", "qcom,ddr-cooling", "qcom,limits-stat",
                     "qcom,userspace-cooling", "qcom,thermal-pause",
                     "qcom,tsens", "qcom,scid-heuristics", "qcom,lpm-",
                     "qcom,mpm2-", "qcom,gic-intr-routing", "qcom,pmu",
                     "qcom,trng")):
        return "Phase 1"
    # --- Phase 1 charging / battery / PMIC glink chain ---------------------
    if c.startswith("mca,") or c.startswith("mca_"):
        return "Phase 1"
    if c in ("qcom,battery-charger", "qcom,battery-debug", "qcom,bcl-v5",
             "qcom,pm8550-bcl-v5", "qcom,msm-bcl-soc", "qcom,qti-pmic-glink",
             "qcom,pmic-glink-debug", "qcom,charger-ulog-glink",
             "qcom,pmic-pon-log", "qcom,pmic-ecid", "qcom,pmic-pon-log",
             "ti,bq27z561_master", "hl7603", "sc8585_master", "sc8585_slave",
             "fuda,nu1652", "xiaomi,smart_charge", "xiaomi,soc_limit",
             "xiaomi,strategy_fg", "xiaomi,charger_partition", "xiaomi_rsmc",
             "qcom,qti-pmic-glink"):
        return "Phase 1"
    if c in ("ramoops", "qcom,mem-object"):
        return "Phase 1"

    # --- Phase 3B/3C leftovers that are easy to misclassify ----------------
    if c.startswith(("qcom,msm-cam-", "qcom,cam")):
        return "Phase 3C"
    if c in ("qcom,sun-cvp",):
        return "Phase 3C"
    if c.startswith("qcom,noc"):
        return "Phase 1"

    # fallback: qcom core platform / IPC -> Phase 1, everything else ignore
    if c.startswith("qcom,"):
        return "Phase 1"
    return "Ignore / Other-SoC"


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

    print("Indexing current 7.3 out-gki-bringup ...", file=sys.stderr)
    cur_idx = {c: [] for c in compat}
    ko_count_73 = 0
    if os.path.isdir(OUT_73):
        ko_count_73 = index_ko_tree(OUT_73, "out-gki-bringup", cur_idx)
    index_builtin_modinfo(os.path.join(OUT_73, "modules.builtin.modinfo"), cur_idx)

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
    L.append("# haotian DTS ↔ ACK 7.3 驱动齐备性矩阵")
    L.append("")
    L.append("> 由 `h17/gki-7.3/scripts/gen-dts-matrix.py` 自动生成（只读审计，不改内核代码）。")
    L.append("> 输入真机设备树：`%s`" % DTS)
    L.append(">")
    L.append("> 交叉参照：")
    L.append("> - 6.6 `sun_perf` 源码树：`%s`" % TREE_66)
    L.append("> - 6.6 树外模块仓库：`%s`" % OOT_66)
    L.append("> - 原厂预编译模块：`%s/{vendor_ramdisk,vendor_dlkm,system_dlkm}`" % PREBUILT)
    L.append("> - 当前 `haotian/ack-7.3-bringup` 构建：`%s`（%d 个 `.ko`）" %
             (OUT_73, ko_count_73))
    L.append("")
    L.append("## 统计汇总")
    L.append("")
    L.append("| 类别 | 数量 | 说明 |")
    L.append("|---|---:|---|")
    total_norm = len(compat)
    L.append("| **Total** | **%d** | 规范化 compatible 字符串（原 DTS 含 `\\0` 复合串共 %d 个 raw token） |" %
             (total_norm, raw_unique))
    desc = {
        "Phase 1": "一阶段启动必需：时钟/TLMM/NoC/RPMh/SMMU/UFS/ICE/USB/PMIC/SCM/IPC/串口/充电",
        "Phase 3A": "显示/触控/GPU（含 mmrm）",
        "Phase 3B": "DSP/TEE/IPA/RMNET/WLAN/BT/Gunyah/Modem",
        "Phase 3C": "音频/视频/指纹/NFC/相机",
        "Phase 4": "HyperOS / 小米可选增值模块",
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
    L.append("- 原厂预编译命中 compatible：%d / %d（vendor_ramdisk %d `.ko`、vendor_dlkm %d `.ko`、system_dlkm %d `.ko`）" %
             (sum(1 for c in compat if pre_idx[c]), total_norm,
              pre_counts.get("vendor_ramdisk", 0), pre_counts.get("vendor_dlkm", 0),
              pre_counts.get("system_dlkm", 0)))
    L.append("- 当前 7.3 bring-up 命中 compatible：%d / %d（%d 个 `.ko` 被 alias 命中）" %
             (sum(1 for c in compat if cur_idx[c]), total_norm, len(cur_modules_matched)))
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
    L.append("- `Prebuilt`：原厂 `haotian-kernel` 预编译 `.ko`（格式 `layer:module`，按 modinfo `alias=of:` 匹配）。")
    L.append("- `7.3 bringup`：当前 `out-gki-bringup` 的 `.ko` 或 `modules.builtin.modinfo` 匹配；`-` 表示尚未移植（纯基线正常状态）。")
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
        L.append("| Compatible | Category | 6.6 src | 6.6 OOT | Prebuilt (6.6) | 7.3 bringup |")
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

    os.makedirs(os.path.dirname(OUT_DOC), exist_ok=True)
    with open(OUT_DOC, "w") as f:
        f.write("\n".join(L) + "\n")

    print("Wrote %s" % OUT_DOC, file=sys.stderr)
    print("Summary: total=%d (raw=%d) " % (total_norm, raw_unique) +
          " ".join("%s=%d" % (k, counts[k]) for k in CATEGORIES))
    print("missing_all=%d prebuilt_matched=%d cur73_matched=%d" %
          (len(missing_all), len(pre_modules_matched), len(cur_modules_matched)))
    return 0


if __name__ == "__main__":
    sys.exit(main())
