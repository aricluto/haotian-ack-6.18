#!/usr/bin/env python3
"""Convert platform_driver .remove callbacks returning int to void (7.3 API)."""
import re, sys, glob

def fix(path):
    s=open(path).read()
    changed=False
    out=s
    for m in re.finditer(r'static int (\w+_remove)\s*\(struct platform_device \*(\w+)\)\s*\n\{', out):
        name=m.group(1)
        # find end of function by brace matching
        start=out.index(m.group(0))
        i=out.index('{', start)
        depth=0; j=i
        while j < len(out):
            if out[j]=='{': depth+=1
            elif out[j]=='}':
                depth-=1
                if depth==0: break
            j+=1
        body=out[i:j+1]
        new_body=body
        # replace trailing return 0; just before closing brace
        new_body=re.sub(r'\n\s*return 0;\s*\n\}\s*$', '\n}', new_body)
        new_body=re.sub(r'\n\s*return (?!0;)[^;]+;\s*\n\}\s*$', '\n}', new_body)
        new_head='static void %s(struct platform_device *%s)'%(name, m.group(2))
        new_out=out[:start]+new_head+out[start+len(m.group(0)):]
        # now replace the body occurrence after start
        idx=new_out.index('{', start)
        new_out=new_out[:idx]+new_body+new_out[idx+len(body):]
        out=new_out
        changed=True
        print('  ->',path,name)
    if changed:
        open(path,'w').write(out)
        return True
    return False

files=sys.argv[1:]
n=0
for f in files:
    if fix(f): n+=1
print('files changed:',n)
