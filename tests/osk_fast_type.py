#!/usr/bin/env python3
# On-device fast-typing harness: types a full paragraph through the real
# OSK at burst speed and at 30ms/char using both trackpads (key centers
# from compute_layout(1280,268) inverted through PadHoverFilter::project),
# decodes received KEY_TAPs, and diffs against the intended text.
# Requires: built build/deckglide-osk, a running Wayland session (KWin)
# (1280px wide), python3 stdlib only. Run: python3 tests/osk_fast_type.py
#
import os, socket, struct, subprocess, tempfile, time, signal, threading, sys, difflib
BIN=os.path.join(os.path.dirname(os.path.abspath(__file__)),'..','build','deckglide-osk')
FRAME=struct.Struct('<IhhhhhhHH'); CMD=struct.Struct('<BBHH')
LT=1<<15; RT=1<<16; LP=1<<17; RP=1<<18; X=1<<2
def fr(btns=0,rx=0,ry=0,lx=0,ly=0,force=0):
    return FRAME.pack(btns,lx,ly,rx,ry,0,0,force if btns&LP else 0, force if btns&RP else 0)

# Key centers from real compute_layout(1280,268,false): grid 20.5,34 1239x228
CENTERS={}
_dump="""
q 195.2 101.6
w 294.0 101.6
e 392.9 101.6
r 491.7 101.6
t 590.6 101.6
y 689.4 101.6
u 788.3 101.6
i 887.1 101.6
o 986.0 101.6
p 1084.8 101.6
a 211.8 148.0
s 304.9 148.0
d 398.1 148.0
f 491.3 148.0
g 584.5 148.0
h 677.7 148.0
j 770.9 148.0
k 864.0 148.0
l 957.2 148.0
z 220.7 194.4
x 313.9 194.4
c 407.0 194.4
v 500.2 194.4
b 593.4 194.4
n 686.6 194.4
m 779.8 194.4
, 873.0 194.4
. 966.1 194.4
' 1050.4 148.0
  710.8 240.8
"""
for ln in _dump.strip().splitlines():
    parts=ln.split()
    if len(parts)==3: CENTERS[parts[0]]=(float(parts[1]),float(parts[2]))
CENTERS[' ']=(710.8,240.8)
CENTERS['bksp']=(1183.6,55.2)
GRID_X,GW,OV,SPAN,H=20.5,1239.0,0.62,32767.0/1.85,268
def raw_for(ch):
    cx,cy=CENTERS[ch.lower()]
    ny=(cy-8.0)/(H-16.0); ry=int(round(SPAN-2*SPAN*ny))
    if cx<640:
        nx=(cx-GRID_X)/(GW*OV); return 'L',int(round(nx*2*SPAN-SPAN)),ry
    nx=(cx-(GRID_X+GW*(1-OV)))/(GW*OV); return 'R',int(round(nx*2*SPAN-SPAN)),ry

CODE2CH={30:'a',31:'s',32:'d',33:'f',34:'g',35:'h',36:'j',37:'k',38:'l',40:"'",
44:'z',45:'x',46:'c',47:'v',48:'b',49:'n',50:'m',51:',',52:'.',53:'/',
16:'q',17:'w',18:'e',19:'r',20:'t',21:'y',22:'u',23:'i',24:'o',25:'p',
2:'1',3:'2',4:'3',5:'4',6:'5',7:'6',8:'7',9:'8',10:'9',11:'0',12:'-',57:' ',14:'\b',28:'\n',15:'\t'}
SHIFT=1
def decode(cmds):
    out=[]
    for t,f,c,v in cmds:
        if t==4: # WORD_DELETE
            while out and out[-1]==' ': out.pop()
            while out and out[-1]!=' ': out.pop()
            continue
        if t!=1: continue
        ch=CODE2CH.get(c,f'<{c}>')
        if ch=='\b':
            if out: out.pop()
            continue
        if f&SHIFT and ch.isalpha(): ch=ch.upper()
        elif f&SHIFT and ch==',': ch='<'
        elif f&SHIFT and ch=='.': ch='>'
        out.append(ch)
    return ''.join(out)

class S:
    def __init__(self,cfg=""):
        self.td=tempfile.TemporaryDirectory()
        cfgdir=os.path.join(self.td.name,'config','deckglide'); os.makedirs(cfgdir)
        open(os.path.join(cfgdir,'config.ini'),'w').write(cfg)
        path=os.path.join(self.td.name,'deckglide.sock')
        self.s=socket.socket(socket.AF_UNIX,socket.SOCK_SEQPACKET); self.s.bind(path); self.s.listen(1); self.s.settimeout(5)
        env=dict(os.environ,XDG_RUNTIME_DIR=self.td.name,XDG_CONFIG_HOME=os.path.join(self.td.name,'config'),WAYLAND_DISPLAY='/run/user/1000/wayland-0')
        self.p=subprocess.Popen([BIN],env=env,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        self.srv,_=self.s.accept(); self.srv.settimeout(0.05); self.cmds=[]; self.stop=[False]
        threading.Thread(target=self._c,daemon=True).start()
        self.srv.sendall(fr(X)); time.sleep(0.03); self.srv.sendall(fr(0)); time.sleep(0.4)
    def _c(self):
        while not self.stop[0]:
            try: d=self.srv.recv(6)
            except socket.timeout: continue
            except Exception: return
            if len(d)==6: self.cmds.append(CMD.unpack(d))
    def tap_char(self,ch):
        side,rx,ry=raw_for(ch)
        T=RT if side=='R' else LT; P=RP if side=='R' else LP
        kw={'rx':rx,'ry':ry} if side=='R' else {'lx':rx,'ly':ry}
        for b,frc in [(T,0),(T,3000),(T,8000),(T|P,8000),(T|P,8000),(T,1000),(T,0),(0,0)]:
            self.srv.sendall(fr(b,force=frc,**kw))
    def bksp_down(self):
        side,rx,ry=raw_for('Bksp')
        assert side=='R'
        for b,frc in [(RT,0),(RT,3000),(RT|RP,8000)]:
            self.srv.sendall(fr(b,rx=rx,ry=ry,force=frc))
        return rx,ry
    def bksp_hold_frames(self,rx,ry,seconds):
        t_end=time.time()+seconds
        while time.time()<t_end:
            self.srv.sendall(fr(RT|RP,rx=rx,ry=ry,force=8000))
            time.sleep(0.03)
    def bksp_up(self,rx,ry):
        for b,frc in [(RT,0),(0,0)]:
            self.srv.sendall(fr(b,rx=rx,ry=ry,force=frc))
    def hold_bksp(self, seconds):
        rx,ry=self.bksp_down()
        self.bksp_hold_frames(rx,ry,seconds)
        self.bksp_up(rx,ry)
    def alive(self): return self.p.poll() is None
    def close(self):
        self.stop[0]=True
        try: self.p.send_signal(signal.SIGTERM); self.p.wait(timeout=3)
        except Exception: self.p.kill()
        try: self.srv.close(); self.s.close()
        except Exception: pass
        self.td.cleanup()

PARA=("the quick brown fox jumps over the lazy dog. "
      "Typing very fast on a tiny keyboard is easy when every tap lands "
      "where it should and the words keep flowing without a single lost "
      "letter, ever.")

def run(label, delay):
    s=S("")
    t0=time.time()
    for ch in PARA:
        s.tap_char(ch)
        if delay: time.sleep(delay)
    sent=time.time()-t0
    # wait for drain: no new cmds for 1.5s
    last=0; t_end=time.time()+30
    while time.time()<t_end:
        time.sleep(0.25)
        if len(s.cmds)==last and time.time()-t0>2: break
        last=len(s.cmds)
    total=time.time()-t0
    got=decode(s.cmds)
    s.close()
    # accuracy via opcode alignment
    sm=difflib.SequenceMatcher(a=PARA,b=got,autojunk=False)
    match=sum(m.size for m in sm.get_matching_blocks())
    print(f"== {label}: delay={delay*1000:.0f}ms/char send={sent:.1f}s drain_total={total:.1f}s ({len(PARA)/max(sent,0.01):.0f} chars/s sent)")
    print(f"   intended ({len(PARA)}): {PARA!r}")
    print(f"   received ({len(got)}): {got!r}")
    print(f"   exact={got==PARA} matched_chars={match}/{len(PARA)} ({100*match/len(PARA):.1f}%) cmds={len(s.cmds)} alive_seen")
    if got!=PARA:
        for tag,i1,i2,j1,j2 in sm.get_opcodes():
            if tag!='equal':
                print(f"   {tag}: intended[{i1}:{i2}]={PARA[i1:i2]!r} got[{j1}:{j2}]={got[j1:j2]!r} ctx={PARA[max(0,i1-15):i2+15]!r}")
    return got

print(f"paragraph: {len(PARA)} chars")
run("BURST (zero delay, all queued)", 0.0)
run("FAST PACED (30ms/char ~ 33cps)", 0.030)

def settle(s, quiet=1.2):
    last=0; t_end=time.time()+20
    while time.time()<t_end:
        time.sleep(0.2)
        if len(s.cmds)==last: break
        last=len(s.cmds)
    time.sleep(0.2)

def keytap_count(s, code=None):
    return sum(1 for t,f,c,v in s.cmds if t==1 and (code is None or c==code))

print("== Bksp hold-to-repeat trials")
s=S(""); t0_global=time.time()
for ch in "abcdefghij": s.tap_char(ch)
settle(s)
n0=keytap_count(s,14)
s.tap_char('Bksp'); settle(s)
print(f"   single Bksp tap: decoded={decode(s.cmds)!r} backspaces={keytap_count(s,14)-n0} (expect 1, 'abcdefghi')")
s.close()

s=S("")
for ch in "abcdefghijklmnopqrst": s.tap_char(ch)  # 20 chars
settle(s)
n0=keytap_count(s,14)
rx,ry=s.bksp_down()
s.bksp_hold_frames(rx,ry,1.0)
time.sleep(0.25)  # still holding; repeats may add a couple more, snapshot below
before_release=keytap_count(s,14)-n0
s.bksp_up(rx,ry); settle(s)
after_release=keytap_count(s,14)-n0
print(f"   1.0s Bksp hold on 20 chars: decoded={decode(s.cmds)!r} backspaces_before_release={before_release} after_release={after_release} (expect equal: no extra delete on release)")
s.close()

s=S("")
for ch in "hello world ": s.tap_char(ch)
settle(s)
s.hold_bksp(4.0); settle(s)
wd=sum(1 for t,f,c,v in s.cmds if t==4)
print(f"   4s Bksp hold (word-delete escalation): decoded={decode(s.cmds)!r} word_deletes={wd} (expect '' and >=1)")
s.close()
