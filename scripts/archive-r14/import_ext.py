#!/usr/bin/env python3
import os, sys, shutil, re

TREE = '/home/aric/h17/gki-7.3/kernel-7.3'
SRCROOT = '/home/aric/h17/gki-7.3/vendor-modules-src/dada-closed-modules'
CFG = '/home/aric/h17/gki-7.3/overlay.config'
DSTROOT = os.path.join(TREE, 'drivers/xiaomi/ext')

def import_mod(rel, name=None):
    src = os.path.join(SRCROOT, rel)
    if not os.path.isdir(src):
        print('no dir', src); return
    name = name or os.path.basename(rel.rstrip('/'))
    name = name.replace('-', '_')
    upper = name.upper()
    dst = os.path.join(DSTROOT, name)
    os.makedirs(dst, exist_ok=True)
    cs, hs = [], []
    for f in sorted(os.listdir(src)):
        if f.endswith('.c'):
            shutil.copy2(os.path.join(src, f), os.path.join(dst, f)); cs.append(f)
        elif f.endswith('.h'):
            shutil.copy2(os.path.join(src, f), os.path.join(dst, f)); hs.append(f)
    if not cs:
        print('no C files in', rel); return
    with open(os.path.join(dst, 'Kconfig'), 'w') as f:
        f.write('config XIAOMI_EXT_%s\n\ttristate "Xiaomi vendor module %s"\n\thelp\n\t  Imported from dada-closed-modules/%s.\n' % (upper, name, rel))
    with open(os.path.join(dst, 'Makefile'), 'w') as f:
        if len(cs) == 1:
            f.write('obj-$(CONFIG_XIAOMI_EXT_%s) += %s.o\n' % (upper, name))
        else:
            objs = ' '.join(c[:-2] + '.o' for c in cs)
            f.write('%s-y := %s\nobj-$(CONFIG_XIAOMI_EXT_%s) += %s.o\n' % (name, objs, upper, name))
    # wire Kconfig/Makefile
    kc = os.path.join(TREE, 'drivers/xiaomi/Kconfig')
    mk = os.path.join(TREE, 'drivers/xiaomi/Makefile')
    s = open(kc).read()
    line = 'source "drivers/xiaomi/ext/%s/Kconfig"' % name
    if line not in s:
        open(kc, 'w').write(s.rstrip('\n') + '\n' + line + '\n')
    s = open(mk).read()
    line = 'obj-$(CONFIG_XIAOMI_EXT_%s) += ext/%s/' % (upper, name)
    if line not in s:
        open(mk, 'w').write(s.rstrip('\n') + '\n' + line + '\n')
    lines = open(CFG).read().split('\n')
    key = 'CONFIG_XIAOMI_EXT_%s=m' % upper
    if key not in lines:
        lines.append(key)
        open(CFG, 'w').write('\n'.join(lines) + '\n')
    print('imported', rel, '->', dst, '(%d c, %d h)' % (len(cs), len(hs)))

if __name__ == '__main__':
    for r in sys.argv[1:]:
        import_mod(r)
