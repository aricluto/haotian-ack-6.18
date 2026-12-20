#!/usr/bin/env python3
"""Inject the prelinked BakaSU module into staged vendor_ramdisk modules."""
import argparse
import os
import shutil
import subprocess
import sys

ROOT = "/home/aric/h17/gki-7.3"
DEFAULT_MODULE = os.path.join(ROOT, "out-kernelsu-618", "kernelsu.ko")
DEFAULT_STAGING = os.path.join(ROOT, "out-images-618", "staging")
KERNEL_OUT = os.path.join(ROOT, "out-gki-bringup-618")


def die(msg):
    print("ERROR: " + msg, file=sys.stderr)
    sys.exit(1)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--module", default=DEFAULT_MODULE)
    ap.add_argument("--staging", default=DEFAULT_STAGING)
    args = ap.parse_args()
    if not os.path.isfile(args.module):
        die("missing prelinked module: " + args.module)

    out = subprocess.check_output(["nm", "-u", args.module], text=True)
    if [l for l in out.splitlines() if l.strip()]:
        die("module still has undefined symbols:\n" + out[:2000])
    rel = open(os.path.join(KERNEL_OUT, "include/config/kernel.release")).read().strip()
    vermagic = subprocess.check_output(["modinfo", "-F", "vermagic", args.module],
                                       text=True).strip()
    if not vermagic.startswith(rel + " "):
        die("vermagic %r does not match kernel release %s" % (vermagic, rel))

    mdir = os.path.join(args.staging, "vendor_ramdisk", "lib", "modules")
    if not os.path.isdir(mdir):
        die("missing staging vendor_ramdisk modules: " + mdir)
    dst = os.path.join(mdir, "kernelsu.ko")
    shutil.copy2(args.module, dst)
    os.chmod(dst, 0o644)

    load = os.path.join(mdir, "modules.load")
    lines = [l.rstrip("\n") for l in open(load)]
    entries = [l.strip() for l in lines if l.strip() and not l.startswith("#")]
    if "kernelsu.ko" not in entries:
        with open(load, "a") as f:
            if lines and lines[-1] != "":
                f.write("\n")
            f.write("kernelsu.ko\n")

    dep = os.path.join(mdir, "modules.dep")
    if os.path.isfile(dep):
        dl = [l.rstrip("\n") for l in open(dep)]
        if not any(l.startswith("kernelsu.ko:") for l in dl):
            with open(dep, "a") as f:
                if dl and dl[-1] != "":
                    f.write("\n")
                f.write("kernelsu.ko:\n")

    print("injected %s -> %s (kernelsu.ko: %d B)" %
          (args.module, mdir, os.path.getsize(dst)))


if __name__ == "__main__":
    main()
