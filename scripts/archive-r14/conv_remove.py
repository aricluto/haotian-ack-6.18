#!/usr/bin/env python3
import re,sys

def conv(path):
    s=open(path).read(); orig=s
    out=[]
    i=0
    while True:
        m=re.search(r'static int (\w+_remove)\s*\(struct platform_device \*(\w+)\)\s*\n\{', s[i:])
        if not m: break
        start=i+m.start()
        brace=s.index('{', start)
        depth=0; j=brace
        while True:
            if s[j]=='{': depth+=1
            elif s[j]=='}':
                depth-=1
                if depth==0: break
            j+=1
        body=s[brace:j+1]
        nb=body
        nb=re.sub(r'return 0;','return;',nb)
        nb=re.sub(r'return -[A-Za-z0-9_]+;','return;',nb)
        nb=re.sub(r'\n\t*return;\n\}\s*$','\n}',nb)
        head='static void %s(struct platform_device *%s)\n'%(m.group(1),m.group(2))
        s=s[:start]+head+nb+s[j+1:]
        i=start+len(head)+len(nb)
    if '.remove_new' in s:
        s=s.replace('.remove_new','.remove')
    if s!=orig:
        open(path,'w').write(s)
        return True
    return False

for p in sys.argv[1:]:
    if conv(p): print('conv',p)
