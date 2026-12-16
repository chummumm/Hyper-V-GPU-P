from pathlib import Path
import re,sys
v=Path(sys.argv[1]).read_text().split('struct VADriverVTable {',1)[1].split('};',1)[0]
v=re.sub(r'/\*.*?\*/','',v,flags=re.S)
m=re.findall(r'VAStatus\s*\(\s*\*(va\w+)\s*\)\s*\((.*?)\)\s*;',v,flags=re.S)
with open('stubs.h','w') as f:
    for name,args in m:
        print('static VAStatus stub_'+name+'('+' '.join(args.split())+'){return VA_STATUS_ERROR_UNIMPLEMENTED;}',file=f)
    print('static void set_stubs(struct VADriverVTable *t){',file=f)
    for name,args in m:print('t->'+name+'=stub_'+name+';',file=f)
    print('}',file=f)
