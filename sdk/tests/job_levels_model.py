"""perf/exact-cpu (2026-12-30): the door of app/src/cpu/fnxf_xiii_job_levels.h, every interleaving of its atomic steps, one main
thread and two that help (H = 3: up to 800,000 states). Checked: no job outside its level, no level before everyone has left
the one before it, each job once, no thread left asleep after a call, no way to be stuck.

  python sdk/tests/job_levels_model.py [non|tard] [plan numbers]   (tard: with the late call of a level first thought too short)

A plan is a list of levels (shared jobs, call or not); None is the news that a shared level comes soon."""
import sys
from collections import deque
PLANS=[[(2,1),(2,1)],[(2,0),(2,1)],[(2,1),(1,0),(2,1)],[None,(2,1)],[(2,1),None,(2,1)],[(1,0),None,(2,0),(2,1)],[(3,1),(2,0),None,(2,1)]]
H=2
def explore(plan):
    # etat global : num, state_open, inside, level, asleep, jobs restants du niveau, faites (compte), dernier_appel, [fils], main pc
    # fil : (pc, seen, lvl) ; pc : S tourne, A pose asleep, N entre dans le noyau, Z endormi, E veut entrer, R prend une tache, W travaille, L sort
    init=(0,0,0,-1,0,0,0,0,tuple(("S",-1,-1) for _ in range(H)),("next",0,0))
    seen={init}; Q=deque([init]); fin=0
    while Q:
        s=Q.popleft(); num,op,ins,lvl,asl,jobs,done,app,T,M=s; out=[]
        # fil principal
        pc,i,x=M
        def m(M2,num=num,op=op,ins=ins,lvl=lvl,asl=asl,jobs=jobs,done=done,app=app,T=T): out.append((num,op,ins,lvl,asl,jobs,done,app,T,M2))
        if pc=="next":
            if i<len(plan):
                assert ins==0,("niveau suivant avec quelqu'un dedans",s)
                assert jobs==0
                if plan[i] is None: m(("num",i,1))
                else: m(("open",i,0),lvl=i,jobs=plan[i][0])
        elif pc=="open": m(("num",i,plan[i][1]),op=1)
        elif pc=="num":  # avec appel : numero et drapeau en une fois ; sans : le drapeau reste
            if x: m(("sig",i,0) if asl else ("work",i,0),num=num+1,app=num+1,asl=0)
            else: m(("work",i,1 if TARD else 0),num=num+1)
        elif pc=="late": m(("sig",i,0) if asl else ("work",i,0),asl=0,app=num)
        elif pc=="sig":  # reveille tous les endormis
            m(("work",i,0),T=tuple(("C",a,b) if p=="Z" else (p,a,b) for p,a,b in T))
        elif pc=="work":
            if plan[i] is None: m(("next",i+1,0))
            elif x and jobs: m(("late",i,0)); m(("job",i,1),jobs=jobs-1)   # appel tardif, a n'importe quelle tache
            elif jobs: m(("job",i,0),jobs=jobs-1)
            else: m(("shut",i,0),op=0)
        elif pc=="job": m(("work",i,x),done=done+1)
        elif pc=="shut":
            if ins==0: m(("next",i+1,0))
        for k,(p,a,b) in enumerate(T):
            def t(n,num=num,op=op,ins=ins,lvl=lvl,asl=asl,jobs=jobs,done=done): out.append((num,op,ins,lvl,asl,jobs,done,app,T[:k]+(n,)+T[k+1:],M))
            if p=="S":
                if num!=a: t(("E",num,-1))
                t(("A",a,-1))            # lasse d'attendre
            elif p=="A": t(("N",a,-1) if num==a else ("E",num,-1),asl=1)
            elif p=="N": t(("Z",a,-1) if num==a and asl else ("C",a,-1))   # le noyau compare le mot entier
            elif p=="C": t(("E",num,-1) if num!=a else ("S",a,-1))
            elif p=="E":
                if op: t(("G",a,-1),ins=ins+1)   # comparaison et echange en une fois
                else: t(("S",a,-1))
            elif p=="G": t(("R",a,lvl))
            elif p=="R":
                if jobs:
                    assert b==lvl and M[0] in("num","sig","late","work","job","shut"),("tache prise hors de son niveau",s)
                    t(("W",a,b),jobs=jobs-1)
                else: t(("L",a,-1))
            elif p=="W":
                assert b==lvl and M[1]==b,("tache en cours hors de son niveau",s); t(("R",a,b),done=done+1)
            elif p=="L": t(("S",a,-1),ins=ins-1)
        if not out or all(n==s for n in out) or (M[0]=="next" and M[1]==len(plan) and all(p=="Z" for p,_,_ in T)):
            if not (M[0]=="next" and M[1]==len(plan)): raise SystemExit(("blocage",s))
            assert done==sum(p[0] for p in plan if p),("taches",s)
            assert all(a>=app for p,a,b in T),("appel perdu",s); fin+=1
        for n in out:
            if n not in seen: seen.add(n); Q.append(n)
    return len(seen),fin
P=[PLANS[int(x)] for x in sys.argv[2:]] or PLANS
TARD=sys.argv[1]=="tard" if len(sys.argv)>1 else False
for p in P: print(p,"appel tardif" if TARD else "","%d etats, %d fins, tout est bon"%explore(p),flush=True)
