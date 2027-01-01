# position_registers.py: for each of the game's vertex shaders that draw with the camera, the float registers its position depends on
# (a backward slice of its GLSL, read from a copy of the console's shader store in D). Writes position_registers.json; its
# registers other than c8-c11 and the bones are app/src/renut_engine/gpu/render/position_registers.inc.
# "LIBRE:" marks a bone read outside `if (FNXF_XIII_BOOL_0)` (none in the game).
import struct,sys,os,re,collections,json,compression.zstd as z
from concurrent.futures import ProcessPoolExecutor
D="shaders/"
H=open("app/thirdparty/reblue-XenosRecomp/XenosRecomp/shader_common_glsl.h","rb").read()
CAM=(8,9,10,11,16,17,18,165,166,167,168)
def dico(b,d):
    L=H.replace(b"\r\n",b"\n"); off=struct.unpack_from("<Q",b,32+196)[0]; zs=struct.unpack_from("<I",b,32+24)[0]
    for h in (H,L,L+b"\0",L.replace(b"\n",b"\r\n")):
        di=z.ZstdDict(h,is_raw=True)
        try: z.decompress(d[off:off+zs],zstd_dict=di); return h
        except Exception: pass
def bloc(lines,i):       # lignes -> arbre : ('s',ligne) ou ('if',cond,[alors],[sinon]) ou ('loop',cond,[corps])
    out=[]
    while i<len(lines):
        l=lines[i].strip()
        if l=="}" or l.startswith("} while"): return out,i,l
        if l=="" or l.startswith("//"): i+=1; continue
        if i+1<len(lines) and lines[i+1].strip()=="{":
            if l.startswith("if"):
                a,j,_=bloc(lines,i+2); e=[]
                if j+1<len(lines) and lines[j+1].strip()=="else" and lines[j+2].strip()=="{":
                    e,j,_=bloc(lines,j+3)
                out.append(("if",l,a,e)); i=j+1; continue
            a,j,fin=bloc(lines,i+2); out.append(("loop",l+" "+fin,a)); i=j+1; continue
        out.append(("s",l)); i+=1
    return out,i,""
REG=re.compile(r"\b(r\d+|ps|a0|aL|p0|oPos|oPts|lod|pixel|c25[0-9]|c\d+)\b(?:\.([xyzw]+))?")
GC=re.compile(r"g_C\(([^()]*(?:\([^()]*\)[^()]*)*)\)")
AS=re.compile(r"^(?:float[234]?|vec[234]|int|bool|uint)?\s*(\w+)(?:\.([xyzw]+))?\s*(\+|-|\*|/)?=\s*(.*);$",re.S)
DANS=[False]
def lit(expr,live,regs):
    for m in GC.finditer(expr):
        a=m[1].strip(); regs.add(int(a) if a.isdigit() else ("i:" if DANS[0] else "LIBRE:")+a.replace(" ",""))
    for m in REG.finditer(expr):
        n,sw=m[1],m[2]
        for c in (sw or "xyzw"): live.add((n,c))
def recule(stm,live,regs,durs):
    for s in reversed(stm):
        if s[0]=="s":
            m=AS.match(s[1])
            if not m:
                if not re.match(r"^(return|break|continue|renutVertexRegisters|float4 r|discard)",s[1]) and "(" in s[1]: durs.add(s[1][:80])
                continue
            n,sw,op,ex=m[1],m[2] or "xyzw",m[3],m[4]
            hit=[c for c in sw if (n,c) in live]
            if n in("ps","a0","aL","p0","lod") : hit=[c for c in "xyzw" if (n,c) in live]; sw="xyzw"
            if not hit: continue
            if not op:
                for c in sw: live.discard((n,c))
            lit(ex,live,regs)
        elif s[0]=="if":
            a,b=set(live),set(live); ra=set(regs)
            av0=DANS[0]; DANS[0]=av0 or s[1].replace(" ","")=="if(FNXF_XIII_BOOL_0)"; recule(s[2],a,regs,durs); DANS[0]=av0; recule(s[3],b,regs,durs)
            ch= a!=live or b!=live or regs!=ra or touche(s[2],live) or touche(s[3],live)
            live|=a; live|=b
            if ch: lit(s[1],live,regs)
        else:
            for _ in range(12):
                av=(set(live),set(regs)); x=set(live); recule(s[2],x,regs,durs); live|=x
                if touche(s[2],live): lit(s[1],live,regs)
                if av==(live,regs): break
def touche(stm,live):
    for s in stm:
        if s[0]=="s":
            m=AS.match(s[1])
            if m and any((m[1],c) in live for c in (m[2] or "xyzw")): return True
        elif touche(s[2],live) or (s[0]=="if" and touche(s[3],live)): return True
    return False
CONDS=set()
def un(t):
    i=t.find("void fnxf_xiiiVsMain()"); 
    if i<0: return None
    j=t.find("\n}\n",i); L=t[i:j].split("\n")[2:]
    arbre,_,_=bloc(L,0); live={("oPos",c) for c in "xyzw"}; regs=set(); durs=set(); recule(arbre,live,regs,durs)
    lits=set()
    for m in re.finditer(r"float4 c(\d+) = (.*);",t[i:j]):
        if any((f"c{m[1]}",c) in live or True for c in "x"): lits.add(int(m[1]))
    CONDS.update(re.findall(r"if \(([^\n]*)\)\n",t[i:j])); return regs,durs,{b for b in re.findall(r"FNXF_XIII_BOOL_(\d+)|BOOL_BIT\((\d+)\)",t[i:j]) for b in b if b}
def lot(a):
    entrees,h=a; d=open(D+"fnxf_xiii_shaders.dat","rb"); di=z.ZstdDict(h,is_raw=True); r=[]
    for (hs,off,zs) in entrees:
        d.seek(off); t=z.decompress(d.read(zs),zstd_dict=di).decode("utf-8","replace")
        i=t.find("void fnxf_xiiiVsMain()")
        if i<0: r.append((hs,None)); continue
        corps=t[i:t.find("\n}\n",i)]
        if not all(f"g_C({k})" in corps for k in (8,9,10,11)): r.append((hs,"sans camera")); continue
        u=un(t); r.append((hs,(sorted(map(str,u[0])),sorted(u[1]),sorted(u[2]))))
    return r
if __name__=="__main__":
    b=open(D+"fnxf_xiii_shaders.idx","rb").read(); d=open(D+"fnxf_xiii_shaders.dat","rb").read(); h=dico(b,d)
    if h is None: sys.exit("dictionnaire introuvable")
    at=32; E=[]; fin=struct.unpack("<Q",open(D+"fnxf_xiii_shaders.idx.end","rb").read()[:8])[0]; nps=0
    while at+8<=fin:
        ty,ln=struct.unpack_from("<4sI",b,at); p=at+8; at=p+ln
        if ty!=b"SHDR": continue
        hs,px,gs,zs=struct.unpack_from("<Q3I",b,p); off=struct.unpack_from("<Q",b,p+188)[0]
        if px: nps+=1
        else: E.append((hs,off,zs))
    print("programmes : pixels",nps,"sommets",len(E),flush=True)
    N=10; r=[]
    with ProcessPoolExecutor(N) as ex:
        for x in ex.map(lot,[(E[k::N*4],h) for k in range(N*4)]): r+=x
    json.dump([(f"{a:016X}",b) for a,b in r],open("position_registers.json","w"))
    sc=sum(b=="sans camera" for a,b in r); nn=sum(b is None for a,b in r); print("sans camera",sc,"sans corps",nn,"avec camera",len(r)-sc-nn)
    c=collections.Counter(); du=collections.Counter()
    for a,b in r:
        if b and b!="sans camera": c[tuple(sorted(b[0],key=lambda x:(not x.isdigit(),int(x) if x.isdigit() else 0,x)))]+=1; du.update(b[1])
    for k,n in c.most_common(40): print(n," ".join(k))
    print("lignes non comprises",du.most_common(12))
