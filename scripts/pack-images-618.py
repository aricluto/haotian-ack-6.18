#!/usr/bin/env python3
"""Pack haotian ACK 6.18 boot / vendor_boot / vendor_dlkm / system_dlkm images.

All boot image work is done through the system Android tools; no boot image
or AVB header is assembled by hand:
  /usr/bin/unpack_bootimg, /usr/bin/mkbootimg, /usr/bin/avbtool,
  /usr/bin/mkfs.erofs, /usr/bin/lz4, /usr/bin/cpio

Outputs (under /home/aric/h17/gki-7.3/out-images-618/):
  boot.img         : mkbootimg --header_version 4, 6.18 Image, original
                     boot_a.img header parameters (cmdline/os_version/
                     os_patch_level/base/offsets), AVB hash footer added by
                     avbtool (partition_size 100,663,296, algorithm NONE).
  vendor_boot.img  : original vendor_boot_a.img v4 header/dtb/bootconfig/
                     cmdline/ramdisk table skeleton; only /lib/modules/*.ko
                     and modules.{load,dep,alias,softdep} in the modules
                     ramdisk fragment are replaced (other fragments and all
                     non-module cpio entries are preserved byte/content
                     identical); AVB hash footer added by avbtool.
  vendor_dlkm.img  : erofs image of staging/vendor_dlkm (golden layout
                     /vendor_dlkm/lib/modules).
  system_dlkm.img  : erofs image of staging/system_dlkm (golden layout
                     /system_dlkm/lib/modules/modules.load +
                     /system_dlkm/lib/modules/<utsrelease>/).

--verify performs a full offline round-trip self check (reverse unpack with
unpack_bootimg, SHA256 comparison, AVB footer verification via avbtool,
cpio content preservation + modules.load topological/dependency validation,
erofs fsck/dump and file-level comparison against staging).
"""
import argparse
import glob
import hashlib
import os
import re
import shlex
import shutil
import subprocess
import sys
import tempfile

ROOT = "/home/aric/h17/gki-7.3"
SRC = os.path.join(ROOT, "kernel-6.18")
OUT = os.path.join(ROOT, "out-gki-bringup-618")
OOT_DIR = os.path.join(ROOT, "out-oot-618")
EXCLUDE_MODULES = {
    "coresight.ko",
    "coresight-funnel.ko",
    "coresight-replicator.ko",
    "coresight-etm4x.ko",
    "coresight-trbe.ko",
}
# Workaround for ACK 6.18 proxy_exec deadlock with Xiaomi/WALT scheduler hooks.
EXTRA_VENDOR_CMDLINE = "sched_proxy_exec=0"
KERNEL_IMAGE = os.path.join(OUT, "arch/arm64/boot/Image")
STAGING = os.path.join(ROOT, "out-images-618", "staging")
IMAGES = os.path.join(ROOT, "out-images-618")
EVIDENCE = "/home/aric/haotian-notes/mainline/private/evidence-20261206-152206"
STOCK_BOOT = os.path.join(EVIDENCE, "partitions/boot_a.img")
STOCK_VENDOR_BOOT = os.path.join(EVIDENCE, "partitions/vendor_boot_a.img")
EVIDENCE_MOUNT = os.path.join(EVIDENCE, "sys/mount.txt")

EXPECTED_IMAGE_SIZE = 43645440
PARTITION_LIMIT = 100663296

UNPACK_BOOTIMG = "/usr/bin/unpack_bootimg"
MKBOOTIMG = "/usr/bin/mkbootimg"
AVBTOOL = "/usr/bin/avbtool"
MKFS_EROFS = "/home/aric/h17/neoteric/prebuilts/kernel-build-tools/linux-x86/bin/mkfs.erofs"
# Android's mkfs.erofs supports --file-contexts/--mount-point (host
# /usr/bin/mkfs.erofs does not). These stock AOSP outputs provide the
# exact plat/vendor file_contexts for system_dlkm and vendor_dlkm.
FILE_CONTEXTS_SOURCES = (
    "/home/aric/h17/neoteric/out/soong/.intermediates/system/sepolicy/contexts/plat_file_contexts/android_common/plat_file_contexts",
    "/home/aric/h17/neoteric/out/soong/.intermediates/system/sepolicy/contexts/vendor_file_contexts/android_common/haotian/vendor_file_contexts",
)
MKE2FS = "/usr/bin/mke2fs"
LZ4 = "/usr/bin/lz4"
CPIO = "/usr/bin/cpio"
DUMP_EROFS = "/usr/bin/dump.erofs"
FSCK_EROFS = "/usr/bin/fsck.erofs"
MODINFO = "/usr/bin/modinfo"

LZ4_LEGACY_MAGIC = b"\x02\x21\x4c\x18"
LZ4_FRAME_MAGIC = b"\x04\x22\x4d\x18"
CPIO_MAGICS = (b"070701", b"070702")

REPLACED_METADATA = {
    "modules.load", "modules.dep", "modules.alias", "modules.softdep",
}


def die(msg):
    print("ERROR: " + msg, file=sys.stderr)
    sys.exit(1)


def log(msg):
    print(msg, flush=True)


def run(cmd, cwd=None, input_bytes=None, stdout_file=None, check=True):
    r = subprocess.run(cmd, cwd=cwd, input=input_bytes,
                       stdout=stdout_file if stdout_file is not None
                       else subprocess.PIPE,
                       stderr=subprocess.PIPE)
    if check and r.returncode != 0:
        err = r.stderr.decode("utf-8", "replace") if r.stderr else ""
        die("command failed (%d): %s\n%s" % (r.returncode, " ".join(cmd),
                                             err.strip()))
    return r


def sha256_file(path):
    h = hashlib.sha256()
    with open(path, "rb") as f:
        for chunk in iter(lambda: f.read(1024 * 1024), b""):
            h.update(chunk)
    return h.hexdigest()


def read_text(path):
    with open(path, errors="replace") as f:
        return f.read()


def unpack_bootimg(image, outdir):
    """Return (mkbootimg tokens list, info text)."""
    if os.path.isdir(outdir):
        shutil.rmtree(outdir)
    os.makedirs(outdir)
    r = run([UNPACK_BOOTIMG, "--boot_img", image, "--out", outdir,
             "--format=mkbootimg"])
    tokens = shlex.split(r.stdout.decode("utf-8", "replace"))
    r2 = run([UNPACK_BOOTIMG, "--boot_img", image, "--format=info"])
    return tokens, r2.stdout.decode("utf-8", "replace")


def opt_val(tokens, opt, default=None):
    out = default
    i = 0
    while i < len(tokens):
        if tokens[i] == opt and i + 1 < len(tokens):
            out = tokens[i + 1]
            i += 2
        else:
            i += 1
    return out


def replace_opt(tokens, opt, newval):
    res = list(tokens)
    found = False
    i = 0
    while i < len(res):
        if res[i] == opt:
            if i + 1 >= len(res):
                die("malformed mkbootimg args: %s without value" % opt)
            res[i + 1] = newval
            found = True
            i += 2
        else:
            i += 1
    if not found:
        die("mkbootimg args missing option: " + opt)
    return res


def option_value_pairs(tokens):
    """Parse unpack_bootimg --format=mkbootimg output (all take a value)."""
    pairs = []
    i = 0
    while i < len(tokens):
        t = tokens[i]
        if not t.startswith("--"):
            die("unexpected mkbootimg arg token: %r" % t)
        if i + 1 >= len(tokens):
            die("mkbootimg option without value: " + t)
        pairs.append((t, tokens[i + 1]))
        i += 2
    return pairs


def fragment_groups(tokens):
    """Return list of (group_opts_dict, fragment_path) for vendor_boot."""
    groups = []
    cur = {}
    for opt, val in option_value_pairs(tokens):
        if opt == "--vendor_ramdisk_fragment":
            groups.append((cur, val))
            cur = {}
        elif opt in ("--ramdisk_type", "--ramdisk_name") or \
                opt.startswith("--board_id"):
            cur[opt] = val
    return groups


def parse_ramdisk_table(info_text):
    total_m = re.search(r"vendor ramdisk total size:\s*(\d+)", info_text)
    total = int(total_m.group(1)) if total_m else None
    entries = []
    marker = "vendor ramdisk table: ["
    idx = info_text.find(marker)
    if idx >= 0:
        rest = info_text[idx + len(marker):]
        # split entries on "vendor_ramdisk<id>: {"
        parts = re.split(r"\n\s*vendor_ramdisk\d+:\s*\{", rest)
        for block in parts[1:]:
            size = re.search(r"size:\s*(\d+)", block)
            off = re.search(r"offset:\s*(\d+)", block)
            typ = re.search(r"type:\s*(0x[0-9a-fA-F]+)", block)
            name = re.search(r"name:\s*(.*)", block)
            board_ids = []
            bm = re.search(r"board_id:\s*\[(.*?)\]", block, re.S)
            if bm:
                board_ids = re.findall(r"0x[0-9a-fA-F]+", bm.group(1))
            entries.append({
                "size": int(size.group(1)) if size else None,
                "offset": int(off.group(1)) if off else None,
                "type": typ.group(1) if typ else None,
                "name": name.group(1).strip() if name else None,
                "board_id": board_ids,
            })
    return total, entries


def parse_avb_info(info_text):
    res = {}
    for key, pat in (
        ("footer_version", r"Footer version:\s*(\S+)"),
        ("image_size", r"^Image size:\s*(\d+) bytes"),
        ("original_image_size", r"Original image size:\s*(\d+) bytes"),
        ("vbmeta_offset", r"VBMeta offset:\s*(\d+)"),
        ("vbmeta_size", r"VBMeta size:\s*(\d+) bytes"),
        ("algorithm", r"Algorithm:\s*(\S+)"),
        ("partition_name", r"Partition Name:\s*(\S+)"),
        ("salt", r"Salt:\s*([0-9a-fA-F]+)"),
    ):
        m = re.search(pat, info_text, re.M)
        if m:
            res[key] = m.group(1)
    props = []
    for m in re.finditer(r"Prop:\s*(\S+)\s*->\s*'([^']*)'", info_text):
        props.append((m.group(1), m.group(2)))
    res["props"] = props
    return res


def avb_inspect(image):
    r = run([AVBTOOL, "info_image", "--image", image])
    return parse_avb_info(r.stdout.decode("utf-8", "replace"))


def avb_verify(image, expected_partition):
    info = avb_inspect(image)
    size = os.path.getsize(image)
    if info.get("image_size") != str(size):
        die("AVB image_size %s != file size %d for %s" %
            (info.get("image_size"), size, image))
    if info.get("partition_name") != expected_partition:
        die("AVB partition_name %s != %s" %
            (info.get("partition_name"), expected_partition))
    voff = int(info["vbmeta_offset"])
    vsize = int(info["vbmeta_size"])
    if voff + vsize > size - 64:
        die("AVB vbmeta range exceeds image: %s" % image)
    with open(image, "rb") as f:
        f.seek(voff)
        if f.read(4) != b"AVB0":
            die("AVB0 magic missing at VBMeta offset in " + image)
        f.seek(size - 64)
        if f.read(4) != b"AVBf":
            die("AVBf footer magic missing at end of " + image)
    # verify_image resolves <partition_name>.img in image directory; our
    # output basenames are exactly boot.img / vendor_boot.img.
    exp_path = os.path.join(os.path.dirname(image),
                            expected_partition + ".img")
    if os.path.abspath(exp_path) != os.path.abspath(image):
        die("verify_image path mismatch: %s vs %s" % (exp_path, image))
    r = run([AVBTOOL, "verify_image", "--image", image])
    out = r.stdout.decode("utf-8", "replace")
    if "Successfully verified" not in out:
        die("avbtool verify_image did not report success for " + image)
    return info


def ramdisk_magic(path):
    with open(path, "rb") as f:
        head = f.read(6)
    if head[:4] == LZ4_LEGACY_MAGIC:
        return "lz4-legacy"
    if head[:4] == LZ4_FRAME_MAGIC:
        return "lz4-frame"
    if head[:6] in CPIO_MAGICS:
        return "cpio"
    die("unsupported ramdisk/fragment format in " + path)


def decompress_fragment(fragment, raw_out):
    magic = ramdisk_magic(fragment)
    if magic == "cpio":
        shutil.copy2(fragment, raw_out)
    else:
        with open(raw_out, "wb") as out:
            run([LZ4, "-dc", fragment], stdout_file=out)
    return magic


def compress_fragment(raw_cpio, fragment_out, magic):
    if magic == "cpio":
        shutil.copy2(raw_cpio, fragment_out)
        return
    args = [LZ4]
    if magic == "lz4-legacy":
        args.append("-l")
    args += ["-9", "-c", raw_cpio]
    with open(fragment_out, "wb") as out:
        run(args, stdout_file=out)


def cpio_extract(raw_cpio, dest):
    os.makedirs(dest, exist_ok=True)
    with open(raw_cpio, "rb") as f:
        r = subprocess.run([CPIO, "-idm", "--quiet",
                            "--no-absolute-filenames"],
                           cwd=dest, stdin=f, stdout=subprocess.PIPE,
                           stderr=subprocess.PIPE)
    if r.returncode != 0:
        die("cpio extract failed: %s" % r.stderr.decode("utf-8", "replace"))


def cpio_pack(src_root, raw_out):
    entries = []
    for root, dirs, files in os.walk(src_root):
        rel = os.path.relpath(root, src_root)
        for d in dirs:
            entries.append(d if rel == "." else os.path.join(rel, d))
        for f in files:
            entries.append(f if rel == "." else os.path.join(rel, f))
    entries = sorted(set(entries))
    data = b"".join(e.encode() + b"\0" for e in entries)
    with open(raw_out, "wb") as out:
        r = subprocess.run([CPIO, "--null", "-o", "-H", "newc",
                            "--owner", "0:0", "--reproducible", "--quiet"],
                           cwd=src_root, input=data, stdout=out,
                           stderr=subprocess.PIPE)
    if r.returncode != 0:
        die("cpio pack failed: %s" % r.stderr.decode("utf-8", "replace"))


def is_replaced_cpio_path(rel):
    rel = rel.lstrip("./")
    if not rel.startswith("lib/modules/"):
        return False
    rest = rel[len("lib/modules/"):]
    if "/" in rest:
        return False
    if rest.endswith(".ko"):
        return True
    return rest in REPLACED_METADATA


def tree_files(root):
    out = {}
    for dirpath, dirnames, filenames in os.walk(root):
        relroot = os.path.relpath(dirpath, root)
        for name in filenames + [d for d in dirnames if
                                 os.path.islink(os.path.join(dirpath, d))]:
            p = os.path.join(dirpath, name)
            rel = name if relroot == "." else os.path.join(relroot, name)
            out[rel] = p
    return out


def norm(name):
    if name.endswith(".ko"):
        name = name[:-3]
    return name.replace("-", "_")


def modinfo_field(path, field):
    try:
        return subprocess.check_output(
            [MODINFO, "-F", field, path], stderr=subprocess.DEVNULL,
            text=True).strip()
    except subprocess.CalledProcessError:
        return ""


def parse_softdep_pre(value):
    deps = []
    for line in value.splitlines():
        parts = re.split(r"\b(pre|post):", line)
        for i in range(1, len(parts) - 1, 2):
            if parts[i] == "pre":
                deps.extend(parts[i + 1].split())
    return deps


def ensure_evidence_erofs():
    if not os.path.isfile(EVIDENCE_MOUNT):
        die("missing evidence mount file: " + EVIDENCE_MOUNT)
    text = read_text(EVIDENCE_MOUNT)
    for part in ("/vendor_dlkm", "/system_dlkm"):
        m = re.search(r"^\S+\s+on\s+%s\s+type\s+(\S+)" %
                      re.escape(part), text, re.M)
        if not m:
            die("evidence mount.txt has no %s mount" % part)
        if m.group(1) != "erofs":
            die("unexpected %s filesystem in evidence: %s (expected erofs)" %
                (part, m.group(1)))
    return "erofs"


def build_boot_image(image_file, workdir, boot_out):
    stock_kernel_sha = None
    tokens, orig_info = unpack_bootimg(STOCK_BOOT, os.path.join(workdir, "unp"))
    hv = opt_val(tokens, "--header_version")
    if hv != "4":
        die("stock boot header_version is %r, expected 4" % hv)
    orig_avb = avb_inspect(STOCK_BOOT)
    new_tokens = replace_opt(tokens, "--kernel", image_file)
    payload = os.path.join(workdir, "boot_payload.img")
    run([MKBOOTIMG] + new_tokens + ["-o", payload])
    payload_size = os.path.getsize(payload)
    if payload_size > PARTITION_LIMIT:
        die("boot payload too large: %d > %d" %
            (payload_size, PARTITION_LIMIT))
    shutil.copy2(payload, boot_out)
    cmd = [AVBTOOL, "add_hash_footer", "--image", boot_out,
           "--partition_size", str(PARTITION_LIMIT),
           "--partition_name", "boot", "--algorithm", "NONE",
           "--rollback_index", "0"]
    if orig_avb.get("salt"):
        cmd += ["--salt", orig_avb["salt"]]
    for k, v in orig_avb["props"]:
        cmd += ["--prop", "%s:%s" % (k, v)]
    run(cmd)
    size = os.path.getsize(boot_out)
    if size > PARTITION_LIMIT:
        die("boot.img size %d > limit %d" % (size, PARTITION_LIMIT))
    log("boot.img         : payload=%d B, image=%d B, kernel_sha256=%s" %
        (payload_size, size, sha256_file(image_file)))
    return {
        "payload_size": payload_size,
        "size": size,
        "original_cmdline": opt_val(tokens, "--cmdline", ""),
        "original_os_version": opt_val(tokens, "--os_version"),
        "original_os_patch_level": opt_val(tokens, "--os_patch_level"),
    }


def build_vendor_boot_image(workdir, vendor_boot_out, staging_vrdir):
    tokens, orig_info = unpack_bootimg(STOCK_VENDOR_BOOT,
                                       os.path.join(workdir, "unp"))
    if opt_val(tokens, "--header_version") != "4":
        die("stock vendor_boot header_version is not 4")
    orig_groups = fragment_groups(tokens)
    if not orig_groups:
        die("no vendor ramdisk fragments in stock vendor_boot")

    # Map fragment path token -> new path token
    new_paths = []
    frag_details = []
    for idx, (gopts, frag_path) in enumerate(orig_groups):
        raw_orig = os.path.join(workdir, "frag%d.orig.cpio" % idx)
        magic = decompress_fragment(frag_path, raw_orig)
        orig_root = os.path.join(workdir, "frag%d.orig" % idx)
        cpio_extract(raw_orig, orig_root)
        has_modules = os.path.isdir(os.path.join(orig_root, "lib", "modules"))
        orig_sha = sha256_file(frag_path)
        if not has_modules:
            new_path = frag_path
            kind = "preserved"
            new_sha = orig_sha
            detail = {"kind": kind, "orig_sha": orig_sha,
                      "new_sha": new_sha, "magic": magic,
                      "has_modules": False, "new_fragment": frag_path,
                      "orig_fragment": frag_path}
        else:
            new_root = os.path.join(workdir, "frag%d.newroot" % idx)
            shutil.copytree(orig_root, new_root, symlinks=True)
            mdir = os.path.join(new_root, "lib", "modules")
            # Only replace *.ko and the four modules metadata files.
            for fn in os.listdir(mdir):
                fp = os.path.join(mdir, fn)
                if os.path.isfile(fp) and fn.endswith(".ko"):
                    os.unlink(fp)
                elif os.path.isfile(fp) and fn in REPLACED_METADATA:
                    os.unlink(fp)
            for fn in sorted(os.listdir(staging_vrdir)):
                src = os.path.join(staging_vrdir, fn)
                if os.path.isfile(src):
                    shutil.copy2(src, os.path.join(mdir, fn))
            raw_new = os.path.join(workdir, "frag%d.new.cpio" % idx)
            cpio_pack(new_root, raw_new)
            new_path = os.path.join(workdir, "frag%d.new.fragment" % idx)
            compress_fragment(raw_new, new_path, magic)
            new_sha = sha256_file(new_path)
            detail = {"kind": "modules-replaced", "orig_sha": orig_sha,
                      "new_sha": new_sha, "magic": magic,
                      "has_modules": True, "new_fragment": new_path,
                      "orig_fragment": frag_path}
        new_paths.append(new_path)
        frag_details.append(detail)

    # Rebuild mkbootimg token list, replacing fragment paths only.
    new_tokens = []
    fi = 0
    i = 0
    while i < len(tokens):
        t = tokens[i]
        v = tokens[i + 1] if i + 1 < len(tokens) else None
        if t == "--vendor_ramdisk_fragment":
            new_tokens += [t, new_paths[fi]]
            fi += 1
        elif t == "--vendor_cmdline" and EXTRA_VENDOR_CMDLINE:
            v = ((v or "").strip() + " " + EXTRA_VENDOR_CMDLINE).strip()
            new_tokens += [t, v]
        else:
            new_tokens += [t, v]
        i += 2
    if fi != len(new_paths):
        die("fragment count mismatch while rebuilding vendor_boot args")

    payload = os.path.join(workdir, "vendor_boot_payload.img")
    run([MKBOOTIMG] + new_tokens + ["--vendor_boot", payload])
    payload_size = os.path.getsize(payload)
    if payload_size > PARTITION_LIMIT:
        die("vendor_boot payload too large: %d > %d" %
            (payload_size, PARTITION_LIMIT))
    shutil.copy2(payload, vendor_boot_out)
    orig_avb = avb_inspect(STOCK_VENDOR_BOOT)
    cmd = [AVBTOOL, "add_hash_footer", "--image", vendor_boot_out,
           "--partition_size", str(PARTITION_LIMIT),
           "--partition_name", "vendor_boot", "--algorithm", "NONE",
           "--rollback_index", "0"]
    if orig_avb.get("salt"):
        cmd += ["--salt", orig_avb["salt"]]
    for k, v in orig_avb["props"]:
        cmd += ["--prop", "%s:%s" % (k, v)]
    run(cmd)
    size = os.path.getsize(vendor_boot_out)
    if size > PARTITION_LIMIT:
        die("vendor_boot.img size %d > limit %d" % (size, PARTITION_LIMIT))
    frag_desc = ", ".join("%s(%s)" % (d["kind"],
                                      "modules" if d["has_modules"]
                                      else "verbatim")
                          for d in frag_details)
    log("vendor_boot.img : payload=%d B, image=%d B, fragments=%d [%s]" %
        (payload_size, size, len(frag_details), frag_desc))
    return {"payload_size": payload_size, "size": size,
            "frag_details": frag_details,
            "original_cmdline": opt_val(tokens, "--vendor_cmdline", "")}


def verify_erofs_selinux(image, path, expected_label):
    """Ensure the image inode carries a real SELinux xattr label."""
    r = run([DUMP_EROFS, "--path=" + path, image])
    out = r.stdout.decode("utf-8", "replace")
    m = re.search(r"Xattr size:\s*(\d+)", out)
    if not m or int(m.group(1)) <= 0:
        die("%s: %s has Xattr size=%s (expected SELinux xattr)" %
            (os.path.basename(image), path,
             m.group(1) if m else "missing"))
    with open(image, "rb") as f:
        blob = f.read()
    if expected_label.encode() not in blob:
        die("%s: expected SELinux label %s not found in image" %
            (os.path.basename(image), expected_label))
    log("  selinux %s: %s (Xattr size=%s)" %
        (path, expected_label, m.group(1)))


def make_merged_file_contexts(workdir):
    merged = os.path.join(workdir, "file_contexts")
    chunks = []
    for src in FILE_CONTEXTS_SOURCES:
        if not os.path.isfile(src):
            die("missing SELinux file_contexts source: " + src)
        with open(src, "r", errors="replace") as f:
            data = f.read()
        if data and not data.endswith("\n"):
            data += "\n"
        chunks.append(data)
    if not chunks:
        die("empty SELinux file_contexts sources")
    with open(merged, "w") as f:
        f.write("".join(chunks))
    return merged


def build_erofs_image(src_dir, image_out, label, mount_point, file_contexts):
    if os.path.exists(image_out):
        os.unlink(image_out)
    run([MKFS_EROFS, "-d0", "-T", "0", "--all-root", "-L", label,
         "-zlz4hc", "--mount-point=" + mount_point,
         "--file-contexts=" + file_contexts, image_out, src_dir])
    size = os.path.getsize(image_out)
    if size <= 0:
        die("empty erofs image: " + image_out)
    log("%-16s: size=%d B (erofs label=%s, mount=%s, selinux=%s)" %
        (os.path.basename(image_out), size, label, mount_point,
         os.path.basename(MKFS_EROFS)))
    return size


def pack_all(args):
    if not os.path.isfile(KERNEL_IMAGE):
        die("missing 6.18 Image: " + KERNEL_IMAGE)
    ksize = os.path.getsize(KERNEL_IMAGE)
    if ksize != EXPECTED_IMAGE_SIZE:
        die("Image size %d != expected %d" %
            (ksize, EXPECTED_IMAGE_SIZE))
    for p in (STOCK_BOOT, STOCK_VENDOR_BOOT, EVIDENCE_MOUNT):
        if not os.path.isfile(p):
            die("missing evidence file: " + p)
    vrdir = os.path.join(STAGING, "vendor_ramdisk", "lib", "modules")
    vddir = os.path.join(STAGING, "vendor_dlkm")
    sddir = os.path.join(STAGING, "system_dlkm")
    if not os.path.isdir(vrdir):
        die("missing staging vendor_ramdisk; run gen-modules-load-618.py first")
    if not os.path.isfile(os.path.join(vrdir, "modules.load")):
        die("missing staged vendor_ramdisk modules.load")
    if not os.path.isdir(vddir) or not os.path.isdir(sddir):
        die("missing staging vendor_dlkm/system_dlkm")

    fs = ensure_evidence_erofs()
    if args.fs != "auto" and args.fs != fs:
        die("--fs %s mismatches evidence filesystem %s" % (args.fs, fs))
    os.makedirs(IMAGES, exist_ok=True)

    work = tempfile.mkdtemp(prefix=".pack-work-", dir=IMAGES)
    try:
        boot_out = os.path.join(IMAGES, "boot.img")
        vb_out = os.path.join(IMAGES, "vendor_boot.img")
        vd_out = os.path.join(IMAGES, "vendor_dlkm.img")
        sd_out = os.path.join(IMAGES, "system_dlkm.img")

        boot_ctx = build_boot_image(KERNEL_IMAGE, work, boot_out)
        vb_ctx = build_vendor_boot_image(work, vb_out, vrdir)
        merged_fc = make_merged_file_contexts(work)
        vd_size = build_erofs_image(vddir, vd_out, "vendor_dlkm",
                                    "/vendor_dlkm", merged_fc)
        sd_size = build_erofs_image(sddir, sd_out, "system_dlkm",
                                    "/system_dlkm", merged_fc)
        return {"boot": boot_ctx, "vendor_boot": vb_ctx,
                "vendor_dlkm_size": vd_size, "system_dlkm_size": sd_size,
                "fs": fs}
    finally:
        shutil.rmtree(work, ignore_errors=True)


def compare_trees_non_replaced(orig_root, new_root):
    orig = tree_files(orig_root)
    new = tree_files(new_root)
    orig_keep = {k: v for k, v in orig.items()
                 if not is_replaced_cpio_path(k)}
    new_keep = {k: v for k, v in new.items()
                if not is_replaced_cpio_path(k)}
    if set(orig_keep) != set(new_keep):
        die("non-module cpio entry set changed: missing=%s extra=%s" %
            (sorted(set(orig_keep) - set(new_keep))[:10],
             sorted(set(new_keep) - set(orig_keep))[:10]))
    for rel in sorted(orig_keep):
        op, np_ = orig_keep[rel], new_keep[rel]
        om, nm = os.lstat(op).st_mode & 0o7777, os.lstat(np_).st_mode & 0o7777
        if om != nm:
            die("cpio mode changed for %s: %o -> %o" % (rel, om, nm))
        if os.path.islink(op):
            if os.readlink(op) != os.readlink(np_):
                die("cpio symlink target changed for " + rel)
        else:
            if sha256_file(op) != sha256_file(np_):
                die("cpio content changed for non-module entry " + rel)
    # directory modes preserved
    for root, dirs, _ in os.walk(orig_root):
        relroot = os.path.relpath(root, orig_root)
        for d in dirs:
            if is_replaced_cpio_path(os.path.join(relroot, d)):
                continue
            op = os.path.join(root, d)
            np_ = os.path.join(new_root, relroot, d)
            if not os.path.isdir(np_):
                die("directory missing after repack: " + relroot + "/" + d)
            if (os.lstat(op).st_mode & 0o7777) != \
                    (os.lstat(np_).st_mode & 0o7777):
                die("cpio directory mode changed: " + relroot + "/" + d)
    return len(orig_keep)


def validate_loads(part_dirs):
    """Validate modules.load topology across ordered partitions.

    part_dirs: list of (partition_name, load_path, modules_dir)
    Returns stats dict.
    """
    combined = {}
    load_lines = {}
    stats = {"modules": {}, "violations": [], "missing_hard": [],
             "duplicates": [], "optional_softdep_absent": [],
             "hard_edges": 0, "pre_edges": 0}
    for pidx, (pname, load_path, mdir) in enumerate(part_dirs):
        if not os.path.isfile(load_path):
            die("missing modules.load: " + load_path)
        entries = []
        for line in read_text(load_path).splitlines():
            line = line.strip()
            if not line or line.startswith("#"):
                continue
            entries.append(line)
        if len(entries) != len(set(entries)):
            stats["duplicates"].append((pname, "modules.load"))
        for idx, m in enumerate(entries):
            if not m.endswith(".ko"):
                m += ".ko"
            if m in combined:
                stats["duplicates"].append((pname, m))
            combined[m] = (pidx, idx, pname, mdir)
            if not os.path.isfile(os.path.join(mdir, m)):
                stats["missing_hard"].append((pname, m, "file missing"))
        load_lines[pname] = [m if m.endswith(".ko") else m + ".ko"
                             for m in entries]
        stats["modules"][pname] = len(entries)

    norm_to_mod = {}
    for m in combined:
        norm_to_mod.setdefault(norm(m), []).append(m)

    for m, (pidx, idx, pname, mdir) in combined.items():
        mpath = os.path.join(mdir, m)
        dep_raw = modinfo_field(mpath, "depends")
        for d in dep_raw.split(","):
            d = d.strip()
            if not d:
                continue
            stats["hard_edges"] += 1
            cands = norm_to_mod.get(norm(d))
            if not cands:
                stats["missing_hard"].append((pname, m, d))
                continue
            # choose any candidate; all should satisfy ordering
            ok = False
            for dm in cands:
                dpidx, didx, _, _ = combined[dm]
                if dpidx < pidx or (dpidx == pidx and didx < idx):
                    ok = True
                    break
            if not ok:
                stats["violations"].append((m, d, pname, pidx, idx))
        for sd in parse_softdep_pre(modinfo_field(mpath, "softdep")):
            stats["pre_edges"] += 1
            cands = norm_to_mod.get(norm(sd))
            if not cands:
                stats["optional_softdep_absent"].append((m, sd))
                continue
            ok = False
            for dm in cands:
                dpidx, didx, _, _ = combined[dm]
                if dpidx < pidx or (dpidx == pidx and didx < idx):
                    ok = True
                    break
            if not ok:
                stats["violations"].append((m, sd, pname, pidx, idx))
    return stats


def verify_all(args):
    log("")
    log("=== --verify offline self-check ===")
    for t in (UNPACK_BOOTIMG, MKBOOTIMG, AVBTOOL, MKFS_EROFS, LZ4, CPIO,
              DUMP_EROFS, FSCK_EROFS, MODINFO):
        if not os.access(t, os.X_OK):
            die("required tool missing/not executable: " + t)
    verify_root = tempfile.mkdtemp(prefix=".verify-", dir=IMAGES)
    try:
        boot_img = os.path.join(IMAGES, "boot.img")
        vb_img = os.path.join(IMAGES, "vendor_boot.img")
        vd_img = os.path.join(IMAGES, "vendor_dlkm.img")
        sd_img = os.path.join(IMAGES, "system_dlkm.img")
        for p in (boot_img, vb_img, vd_img, sd_img):
            if not os.path.isfile(p):
                die("missing generated image: " + p)

        # ---------------- boot.img round trip ----------------
        log("\n-- boot.img --")
        boot_size = os.path.getsize(boot_img)
        if boot_size > PARTITION_LIMIT:
            die("boot.img exceeds limit: %d" % boot_size)
        orig_tokens, _ = unpack_bootimg(STOCK_BOOT,
                                        os.path.join(verify_root, "orig_boot"))
        new_tokens, new_boot_info = unpack_bootimg(
            boot_img, os.path.join(verify_root, "new_boot"))
        if opt_val(new_tokens, "--header_version") != "4":
            die("boot.img header_version is not 4")
        if "boot image header version: 4" not in new_boot_info:
            die("boot.img unpack_bootimg info header version != 4")
        new_k = opt_val(new_tokens, "--kernel")
        new_k_sha = sha256_file(new_k)
        exp_k_sha = sha256_file(KERNEL_IMAGE)
        if new_k_sha != exp_k_sha:
            die("boot.img kernel sha256 mismatch: %s != %s" %
                (new_k_sha, exp_k_sha))
        if os.path.getsize(new_k) != EXPECTED_IMAGE_SIZE:
            die("boot.img unpacked kernel size %d != %d" %
                (os.path.getsize(new_k), EXPECTED_IMAGE_SIZE))
        for opt in ("--cmdline", "--os_version", "--os_patch_level",
                    "--base", "--kernel_offset", "--ramdisk_offset",
                    "--tags_offset", "--pagesize", "--board"):
            ov = opt_val(orig_tokens, opt)
            nv = opt_val(new_tokens, opt)
            if ov != nv:
                die("boot header option %s changed: %r -> %r" %
                    (opt, ov, nv))
        # ramdisk remains empty as original
        orig_rd = opt_val(orig_tokens, "--ramdisk")
        new_rd = opt_val(new_tokens, "--ramdisk")
        if (os.path.getsize(orig_rd + "") if orig_rd and
                os.path.isfile(orig_rd) else 0) != \
           (os.path.getsize(new_rd) if new_rd and
                os.path.isfile(new_rd) else 0):
            die("boot ramdisk size changed")
        bavb = avb_verify(boot_img, "boot")
        log("size=%d B (limit %d), header=v4, kernel=%d B sha256=%s" %
            (boot_size, PARTITION_LIMIT, os.path.getsize(new_k),
             new_k_sha))
        log("cmdline=%r os_version=%s os_patch_level=%s AVB alg=%s "
            "partition=%s footer=OK verify_image=PASS" %
            (opt_val(new_tokens, "--cmdline", ""),
             opt_val(new_tokens, "--os_version"),
             opt_val(new_tokens, "--os_patch_level"),
             bavb.get("algorithm"), bavb.get("partition_name")))

        # ---------------- vendor_boot.img round trip ----------------
        log("\n-- vendor_boot.img --")
        vb_size = os.path.getsize(vb_img)
        if vb_size > PARTITION_LIMIT:
            die("vendor_boot.img exceeds limit: %d" % vb_size)
        orig_vt, orig_vinfo = unpack_bootimg(
            STOCK_VENDOR_BOOT, os.path.join(verify_root, "orig_vb"))
        new_vt, new_vinfo = unpack_bootimg(
            vb_img, os.path.join(verify_root, "new_vb"))
        if opt_val(new_vt, "--header_version") != "4":
            die("vendor_boot header_version is not 4")
        if "vendor boot image header version: 4" not in new_vinfo:
            die("vendor_boot info header version != 4")
        for opt in ("--pagesize", "--base", "--kernel_offset",
                    "--ramdisk_offset", "--tags_offset", "--dtb_offset",
                    "--vendor_cmdline", "--board"):
            ov = opt_val(orig_vt, opt)
            nv = opt_val(new_vt, opt)
            if opt == "--vendor_cmdline" and EXTRA_VENDOR_CMDLINE:
                ov = ((ov or "").strip() + " " + EXTRA_VENDOR_CMDLINE).strip()
            if ov != nv:
                die("vendor_boot header option %s changed: %r -> %r" %
                    (opt, ov, nv))
        # dtb identical
        orig_dtb = opt_val(orig_vt, "--dtb")
        new_dtb = opt_val(new_vt, "--dtb")
        if sha256_file(orig_dtb) != sha256_file(new_dtb):
            die("vendor_boot dtb sha256 mismatch")
        # bootconfig identical
        orig_bc = opt_val(orig_vt, "--vendor_bootconfig")
        new_bc = opt_val(new_vt, "--vendor_bootconfig")
        if sha256_file(orig_bc) != sha256_file(new_bc):
            die("vendor_boot bootconfig sha256 mismatch")
        # ramdisk table complete & metadata identical
        orig_total, orig_entries = parse_ramdisk_table(orig_vinfo)
        new_total, new_entries = parse_ramdisk_table(new_vinfo)
        if len(orig_entries) != len(new_entries):
            die("vendor ramdisk table entry count changed: %d -> %d" %
                (len(orig_entries), len(new_entries)))
        for oe, ne in zip(orig_entries, new_entries):
            for k in ("type", "name", "board_id"):
                if oe[k] != ne[k]:
                    die("vendor ramdisk table %s changed: %r -> %r" %
                        (k, oe[k], ne[k]))
        if new_total is None or sum(e["size"] for e in new_entries) != new_total:
            die("vendor ramdisk table sizes do not cover total ramdisk")

        orig_groups = fragment_groups(orig_vt)
        new_groups = fragment_groups(new_vt)
        if len(orig_groups) != len(new_groups):
            die("fragment group count changed")
        frag_report = []
        cpio_modules_dir = None
        preserved_entries = 0
        for idx, ((og, ofrag), (ng, nfrag)) in enumerate(
                zip(orig_groups, new_groups)):
            if og != ng:
                die("vendor ramdisk fragment group metadata changed: %r -> %r"
                    % (og, ng))
            raw_o = os.path.join(verify_root, "frag%d.o.cpio" % idx)
            raw_n = os.path.join(verify_root, "frag%d.n.cpio" % idx)
            decompress_fragment(ofrag, raw_o)
            decompress_fragment(nfrag, raw_n)
            o_root = os.path.join(verify_root, "frag%d.o" % idx)
            n_root = os.path.join(verify_root, "frag%d.n" % idx)
            cpio_extract(raw_o, o_root)
            cpio_extract(raw_n, n_root)
            had_modules = os.path.isdir(os.path.join(o_root, "lib", "modules"))
            if not had_modules:
                if sha256_file(ofrag) != sha256_file(nfrag):
                    die("platform/recovery fragment %d not byte-identical"
                        % idx)
                frag_report.append("frag%d=%s-verbatim(%d B)" %
                                   (idx, "platform/recovery",
                                    os.path.getsize(nfrag)))
            else:
                preserved_entries += compare_trees_non_replaced(o_root, n_root)
                # staging modules content must match exactly what is in cpio
                sdir = os.path.join(STAGING, "vendor_ramdisk", "lib",
                                    "modules")
                mdir = os.path.join(n_root, "lib", "modules")
                staged = {f for f in os.listdir(sdir)
                          if os.path.isfile(os.path.join(sdir, f))}
                in_cpio = {f for f in os.listdir(mdir)
                           if os.path.isfile(os.path.join(mdir, f))}
                for f in staged:
                    if f not in in_cpio:
                        die("cpio modules missing staged file: " + f)
                    if sha256_file(os.path.join(sdir, f)) != \
                            sha256_file(os.path.join(mdir, f)):
                        die("cpio modules content mismatch: " + f)
                ko_staged = {f for f in staged if f.endswith(".ko")}
                ko_cpio = {f for f in in_cpio if f.endswith(".ko")}
                if ko_staged != ko_cpio:
                    die("cpio .ko set differs from staging: missing=%s extra=%s"
                        % (sorted(ko_staged - ko_cpio)[:5],
                           sorted(ko_cpio - ko_staged)[:5]))
                cpio_modules_dir = mdir
                frag_report.append(
                    "frag%d=modules(type=%s,name=%r,ko=%d,non-module-preserved=%d)"
                    % (idx, ng.get("--ramdisk_type"), ng.get("--ramdisk_name"),
                       len(ko_cpio), preserved_entries))
        vavb = avb_verify(vb_img, "vendor_boot")
        log("size=%d B (limit %d), header=v4, dtb_sha256=%s, "
            "bootconfig_sha256=%s" %
            (vb_size, PARTITION_LIMIT, sha256_file(new_dtb),
             sha256_file(new_bc)))
        log("vendor_cmdline=%r ramdisk_table=%d entries total=%d B" %
            (opt_val(new_vt, "--vendor_cmdline", ""), len(new_entries),
             new_total))
        for line in frag_report:
            log("  " + line)
        log("AVB alg=%s partition=%s footer=OK verify_image=PASS" %
            (vavb.get("algorithm"), vavb.get("partition_name")))

        # ---------------- vendor_dlkm.img ----------------
        log("\n-- vendor_dlkm.img --")
        vd_size = os.path.getsize(vd_img)
        vd_extract = os.path.join(verify_root, "vd_extract")
        os.makedirs(vd_extract)
        run([FSCK_EROFS, "--extract=" + vd_extract, vd_img])
        run([FSCK_EROFS, vd_img])
        r = run([DUMP_EROFS, "-S", vd_img])
        dump_txt = r.stdout.decode("utf-8", "replace")
        vd_stats = dict(re.findall(r"^(Filesystem [^:]+):\s+(\d+)",
                                   dump_txt, re.M))
        # compare extracted tree with staging/vendor_dlkm
        vd_stage = os.path.join(STAGING, "vendor_dlkm")
        vd_sfiles = {os.path.relpath(p, vd_stage)
                     for p in tree_files(vd_stage).values()}
        vd_efiles = {os.path.relpath(p, vd_extract)
                     for p in tree_files(vd_extract).values()}
        if vd_sfiles != vd_efiles:
            die("vendor_dlkm image file set differs from staging: "
                "missing=%s extra=%s" %
                (sorted(vd_sfiles - vd_efiles)[:5],
                 sorted(vd_efiles - vd_sfiles)[:5]))
        for rel in sorted(vd_sfiles):
            if sha256_file(os.path.join(vd_stage, rel)) != \
                    sha256_file(os.path.join(vd_extract, rel)):
                die("vendor_dlkm content mismatch: " + rel)
        vd_ko = [f for f in os.listdir(os.path.join(vd_extract, "lib",
                                                    "modules"))
                 if f.endswith(".ko")]
        for req in ("lib/modules/modules.load", "lib/modules/modules.dep",
                    "lib/modules/modules.alias",
                    "lib/modules/modules.softdep"):
            if not os.path.isfile(os.path.join(vd_extract, req)):
                die("vendor_dlkm image missing " + req)
        log("size=%d B, erofs fsck=PASS dump=PASS, files=%d, ko=%d, "
            "modules.load=present" %
            (vd_size, len(vd_efiles), len(vd_ko)))
        verify_erofs_selinux(vd_img, "/lib/modules/modules.load",
                             "vendor_file")
        verify_erofs_selinux(vd_img, "/etc/build.prop",
                             "vendor_configs_file")

        # ---------------- system_dlkm.img ----------------
        log("\n-- system_dlkm.img --")
        sd_size = os.path.getsize(sd_img)
        sd_extract = os.path.join(verify_root, "sd_extract")
        os.makedirs(sd_extract)
        run([FSCK_EROFS, "--extract=" + sd_extract, sd_img])
        run([FSCK_EROFS, sd_img])
        r = run([DUMP_EROFS, "-S", sd_img])
        sd_dump = r.stdout.decode("utf-8", "replace")
        sd_stage = os.path.join(STAGING, "system_dlkm")
        sd_sfiles = {os.path.relpath(p, sd_stage)
                     for p in tree_files(sd_stage).values()}
        sd_efiles = {os.path.relpath(p, sd_extract)
                     for p in tree_files(sd_extract).values()}
        if sd_sfiles != sd_efiles:
            die("system_dlkm image file set differs from staging: "
                "missing=%s extra=%s" %
                (sorted(sd_sfiles - sd_efiles)[:5],
                 sorted(sd_efiles - sd_sfiles)[:5]))
        for rel in sorted(sd_sfiles):
            if sha256_file(os.path.join(sd_stage, rel)) != \
                    sha256_file(os.path.join(sd_extract, rel)):
                die("system_dlkm content mismatch: " + rel)
        sd_release = open(os.path.join(OUT, "include/config/kernel.release")
                          ).read().strip()
        sd_moddir = os.path.join(sd_extract, "lib", "modules", sd_release)
        if not os.path.isdir(sd_moddir):
            die("system_dlkm image missing lib/modules/%s" % sd_release)
        if not os.path.isfile(os.path.join(sd_extract, "lib", "modules",
                                           "modules.load")):
            die("system_dlkm image missing lib/modules/modules.load")
        for req in ("modules.load", "modules.dep", "modules.alias",
                    "modules.softdep"):
            if not os.path.isfile(os.path.join(sd_moddir, req)):
                die("system_dlkm image missing lib/modules/%s/%s" %
                    (sd_release, req))
        with open(os.path.join(sd_extract, "etc", "build.prop"),
                  encoding="utf-8") as prop:
            values = re.findall(r"^[ \t]*sys\.use_memfd[ \t]*=(.*)$",
                                prop.read(), re.MULTILINE)
        if values:
            die("unexpected sys.use_memfd property in system_dlkm: %r" %
                values)
        log("[PASS] system_dlkm/etc/build.prop leaves sys.use_memfd unset")
        sd_ko = [f for f in os.listdir(sd_moddir) if f.endswith(".ko")]
        log("size=%d B, erofs fsck=PASS dump=PASS, files=%d, release=%s, "
            "ko=%d, modules.load=present" %
            (sd_size, len(sd_efiles), sd_release, len(sd_ko)))
        verify_erofs_selinux(sd_img, "/lib/modules/modules.load",
                             "system_dlkm_file")
        verify_erofs_selinux(sd_img, "/lib/modules/%s/modules.load" %
                             sd_release, "system_dlkm_file")
        verify_erofs_selinux(sd_img, "/etc/build.prop",
                             "system_dlkm_file")

        # ---------------- combined modules.load topology check ----------------
        log("\n-- modules.load topology/dependency validation --")
        if cpio_modules_dir is None:
            die("no modules fragment found in generated vendor_boot")
        stats = validate_loads([
            ("vendor_ramdisk",
             os.path.join(cpio_modules_dir, "modules.load"),
             cpio_modules_dir),
            ("system_dlkm",
             os.path.join(sd_extract, "lib", "modules", "modules.load"),
             sd_moddir),
            ("vendor_dlkm",
             os.path.join(vd_extract, "lib", "modules", "modules.load"),
             os.path.join(vd_extract, "lib", "modules")),
        ])
        if stats["violations"]:
            die("modules.load dependency order violations: %s" %
                stats["violations"][:10])
        if stats["missing_hard"]:
            die("modules.load missing hard dependencies: %s" %
                stats["missing_hard"][:10])
        if stats["duplicates"]:
            die("modules.load duplicate entries: %s" %
                stats["duplicates"][:10])
        total_mods = sum(stats["modules"].values())
        in_tree_kos = [p for p in glob.glob(os.path.join(OUT, "**", "*.ko"), recursive=True)
                       if os.path.basename(p) not in EXCLUDE_MODULES]
        oot_kos = ([p for p in glob.glob(os.path.join(OOT_DIR, "**", "*.ko"), recursive=True)
                    if os.path.basename(p) not in EXCLUDE_MODULES]
                   if os.path.isdir(OOT_DIR) else [])
        total_built = len(in_tree_kos) + len(oot_kos)
        if total_mods != total_built:
            die("modules.load total %d != built .ko count %d (in_tree=%d, oot=%d)" %
                (total_mods, total_built, len(in_tree_kos), len(oot_kos)))
        log("vendor_ramdisk=%d system_dlkm=%d vendor_dlkm=%d total=%d" %
            (stats["modules"]["vendor_ramdisk"],
             stats["modules"]["system_dlkm"],
             stats["modules"]["vendor_dlkm"], total_mods))
        log("hard_edges=%d pre_softdep_edges=%d cycles=0 missing_ko=0 "
            "duplicates=0 order_violations=0" %
            (stats["hard_edges"], stats["pre_edges"]))
        if stats["optional_softdep_absent"]:
            log("optional softdep pre refs not built (ignored): %s" %
                sorted(set("%s->%s" % x
                           for x in stats["optional_softdep_absent"])))
        if total_mods != total_built:
            die("module coverage mismatch")
        log("\nRESULT: PASS")
        return 0
    finally:
        shutil.rmtree(verify_root, ignore_errors=True)


def main():
    ap = argparse.ArgumentParser(
        description=__doc__,
        formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--verify", action="store_true",
                    help="pack then run full offline round-trip verification")
    ap.add_argument("--fs", choices=("auto", "erofs", "ext4"), default="auto",
                    help="dlkm filesystem (default auto from evidence: erofs)")
    ags = ap.parse_args()
    log("=== haotian ACK 6.18 image packer ===")
    log("kernel Image : %s (%d B)" %
        (KERNEL_IMAGE, os.path.getsize(KERNEL_IMAGE)
         if os.path.isfile(KERNEL_IMAGE) else -1))
    log("staging      : %s" % STAGING)
    log("output       : %s" % IMAGES)
    pack_all(ags)
    if ags.verify:
        return verify_all(ags)
    return 0


if __name__ == "__main__":
    sys.exit(main())
