# shipbot.py -- plays the command phase of a ship battle: pad input from gdb that follows the turn state.  (A fixed SOA_PAD_SCRIPT
# does not work there: the animations of the command ring and the lists take a variable number of frames.)
#   SOA_GDB=1 SOA_GDBX="-x port/tools/run/shipbot.py" [BOT_PLAN="3:0,5:0,5:0,3:3"] [BOT_GAP=30] sh port/tools/run/shotat.sh <pfx> <frames> SOA_WARP=me520a SOA_WARP_AT=7000
# BOT_PLAN = per crew member "ring column:weapon index" (ring: 2 Guard, 3 Attack, 4 Magic, 5 Focus, 6 S-Cannon, 7 Crew; DOWN = +1).
# Hooks sbPlayerInputProc once per game frame, reads sbPlayerAction (state/ship/action), writes the one-frame pad record
# (*padRecPtrs + 0/8 and padRepeatTbl + 0xC).  Any state it does not drive gets an A every BOT_GAP frames (message boxes, results).
# Tried only for the command phase and the first turns.
import gdb, os, struct
PLAN=[x for x in os.environ.get("BOT_PLAN","3:0,5:0,5:0,3:3").split(",")]   # per ship "ringcol:weaponIndex"
GAP=int(os.environ.get("BOT_GAP","30"))
COLS=[int(x) for x in os.environ.get("BOT_COLS","0,0,0,0").split(",")]   # grid column per crew member (RIGHTs sent at the attack grid pick, wst==6)
TABS=[int(x) for x in os.environ.get("BOT_TABS","-1,-1,-1,-1").split(",")]   # magic-list colour tab per crew member (-1 = leave the default); 0 Green 1 Red(Increm) 2 Purple 3 Blue 4 Yellow 5 Silver
MAGCUR=[int(x) for x in os.environ.get("BOT_MAGCUR","0,0,0,0").split(",")]   # spell cursor (0..5) inside the tab, per crew member
A,B,LEFT,RIGHT,DOWN,UP=0x100,0x200,1,2,4,8
st={"n":0,"last":-GAP,"log":0,"rights":{}}
inf=lambda: gdb.selected_inferior()
def rb(sym,off,n):
    a=int(gdb.parse_and_eval("(unsigned long)&%s"%sym))+off
    return bytes(inf().read_memory(a,n))
def press(mask):
    gdb.execute("set {unsigned int}(*(char**)&padRecPtrs + 8) = %d"%mask)
    gdb.execute("set {unsigned int}(*(char**)&padRecPtrs + 0) = %d"%mask)
    gdb.execute("set {unsigned int}((char*)&padRepeatTbl + 12) = %d"%mask)
def col(): return -2
def sgn(v): return v-256 if v>127 else v
import random
RND=os.environ.get("BOT_RAND")   # BOT_RAND=<seed>: random d-pad / A / B in the command states instead of BOT_PLAN (fuzzing)
if RND: random.seed(int(RND))
class P(gdb.Breakpoint):
    def stop(self):
        st["n"]+=1
        try:
            t=rb("sbPlayerAction",0,0x10)
            state,sub0,ship,action=t[0],t[1],t[2],t[3]
            if st["n"]-st["last"]<GAP: return False
            if RND and state in (4,5,6,9,10,11,12,13,14,15):
                m=random.choice([A,A,A,A,DOWN,DOWN,UP,LEFT,RIGHT,RIGHT,B])
                press(m); st["last"]=st["n"]
                if st["log"]<400: print("== BOT n=%d state=%d ship=%d act=%d rnd -> %x"%(st["n"],state,ship,action,m)); st["log"]+=1
                gdb.flush(); return False
            if state==6:
                tgt=int(PLAN[min(ship,len(PLAN)-1)].split(":")[0]); c=action
                if c==tgt: m=A; why="A"
                elif c>tgt and c<9: m=UP; why="UP"
                else: m=DOWN; why="DOWN"
                press(m); st["last"]=st["n"]
                if st["log"]<400: print("== BOT n=%d state=6 ship=%d col=%d tgt=%d -> %s"%(st["n"],ship,c,tgt,why)); st["log"]+=1
            elif state==9 and action==3:
                wsub=t[4+0]  # unused
                p=rb("sbPlayerAction",0,0x1c)
                wst=p[1]; wep=sgn(p[4])
                want=int(PLAN[min(ship,len(PLAN)-1)].split(":")[1])
                if wst==2:
                    if wep==want: m=A
                    elif wep<want: m=DOWN
                    else: m=UP
                else: m=A
                if wst==6 and st["rights"].get(ship,0)<COLS[min(ship,len(COLS)-1)]:
                    m=RIGHT; st["rights"][ship]=st["rights"].get(ship,0)+1
                press(m); st["last"]=st["n"]
                if st["log"]<400: print("== BOT n=%d state=9 act=3 ship=%d wst=%d wep=%d want=%d -> %x"%(st["n"],ship,wst,wep,want,m)); st["log"]+=1
            elif state==9 and action==4 and TABS[min(ship,len(TABS)-1)]>=0:
                # magic command window (SbMagicSel: state +1, colour +5, cur +7); LEFT/RIGHT = colour tab, UP/DOWN = spell cursor
                p=rb("sbPlayerAction",0,0x1c)
                wst=p[1]; colr=sgn(p[5]); cur=sgn(p[7]); i=min(ship,len(TABS)-1)
                if wst==2 and TABS[i]>=0 and colr!=TABS[i]: m=RIGHT
                elif wst==2 and cur<MAGCUR[i]: m=DOWN
                elif wst==2 and cur>MAGCUR[i]: m=UP
                else: m=A
                press(m); st["last"]=st["n"]
                if st["log"]<400: print("== BOT n=%d state=9 act=%d(magic) ship=%d wst=%d col=%d cur=%d ids=%s -> %x"%(st["n"],action,ship,wst,colr,cur,[sgn(x) for x in p[0x10:0x16]],m)); st["log"]+=1
            elif state in (4,5,8):
                pass
            else:
                press(A); st["last"]=st["n"]
                if st["log"]<400: print("== BOT n=%d state=%d ship=%d act=%d -> A"%(st["n"],state,ship,action)); st["log"]+=1
            gdb.flush()
        except Exception as e:
            print("== BOT err",e)
        return False
gdb.execute("handle SIGPIPE nostop noprint")
P("sbPlayerInputProc",internal=True)
gdb.execute("run")
gdb.execute("bt 30")
