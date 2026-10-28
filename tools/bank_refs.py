#!/usr/bin/env python3
"""Which ROM banks does decoded code actually reference?

Answers "is bank $NN unreferenced?" soundly, which two simpler methods do not.

A byte-pattern scan for long-addressed opcodes is useless here: `CMP #$FFFF`
followed by `BCS +$2C` reads as `SBC $2CB0FF,X` if you match bytes instead of
decoding. That produced 110 false hits across three banks.

Decoding from every `func` root is also not enough. A routine whose only entry
is an `indirect_dispatch` target is never visited, because the disassembler
stops at a dispatch site rather than following it. That is how bank $2D spent
a long time on the unreferenced list despite `$00:A9AF` reading it twice.

So the start set here is **every `func` root plus every declared dispatch
target**.

Usage:
    python3 tools/bank_refs.py
"""
import re,glob,subprocess,sys
starts=set()
for p in sorted(glob.glob('recomp/bank0*.cfg')):
    bank=int(p[-6:-4],16)
    for ln in open(p,encoding='utf-8',errors='replace'):
        m=re.match(r'func\s+\S+\s+([0-9a-f]{4})\s+entry_mx:(\S+)',ln)
        if m:
            a=int(m.group(1),16); a=a+0x8000 if a<0x8000 else a
            starts.add((bank,a,m.group(2)))
        d=re.search(r'targets:([0-9a-f,]+)',ln)
        if d:
            for t in d.group(1).split(','):
                if len(t)==6:
                    starts.add((int(t[:2],16),int(t[2:],16),'0,0'))
starts=sorted(starts)
print("decoding %d entry points (funcs + dispatch targets)"%len(starts),file=sys.stderr)
found={}
for i,(b,a,mx) in enumerate(starts):
    try:
        r=subprocess.run([sys.executable,'tools/dis65816_mx.py','%02x:%04x'%(b,a),'--mx',mx],
                         capture_output=True,text=True,timeout=60)
    except Exception: continue
    for ln in r.stdout.splitlines():
        m=re.search(r'(LDA|STA|CMP|SBC|ADC|AND|ORA|EOR|JSL|JML)\s+\$(07|2C|2D)([0-9A-F]{4})',ln)
        if m: found.setdefault('$'+m.group(2),set()).add(ln.strip())
    if i%100==0: print("  %d/%d"%(i,len(starts)),file=sys.stderr)
for tag in ('$07','$2C','$2D'):
    hits=sorted(found.get(tag,()))
    print("\nbank %s -- %d decoded reference(s)"%(tag,len(hits)))
    for h in hits[:6]: print("   "+h)
