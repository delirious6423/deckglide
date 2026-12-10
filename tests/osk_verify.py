#!/usr/bin/env python3
# On-device OSK regression harness: gate trials (immediate taps after spawn),
# burst A taps, paced pad taps, one-hand config paths (right/left).
# Requires: built build/deckglide-osk, a running Wayland session (KWin),
# python3 stdlib only. Run: python3 tests/osk_verify.py
#
import os, socket, struct, subprocess, tempfile, time, signal, threading, sys
BIN=os.path.join(os.path.dirname(os.path.abspath(__file__)),'..','build','deckglide-osk')
FRAME=struct.Struct('<IhhhhhhHH'); CMD=struct.Struct('<BBHH')
A=1<<0; X=1<<2; LT=1<<15; RT=1<<16; LP=1<<17; RP=1<<18
def fr(btns=0,rx=0,ry=0,lx=0,ly=0,force=0):
    return FRAME.pack(btns,lx,ly,rx,ry,0,0,force if btns&LP else 0, force if btns&RP else 0)
class S:
    def __init__(self,cfg=""):
        self.td=tempfile.TemporaryDirectory()
        cfgdir=os.path.join(self.td.name,'config','deckglide'); os.makedirs(cfgdir)
        open(os.path.join(cfgdir,'config.ini'),'w').write(cfg)
        path=os.path.join(self.td.name,'deckglide.sock')
        self.s=socket.socket(socket.AF_UNIX,socket.SOCK_SEQPACKET); self.s.bind(path); self.s.listen(1); self.s.settimeout(5)
        env=dict(os.environ,XDG_RUNTIME_DIR=self.td.name,XDG_CONFIG_HOME=os.path.join(self.td.name,'config'),WAYLAND_DISPLAY='/run/user/1000/wayland-0')
        self.p=subprocess.Popen([BIN],env=env,stdout=subprocess.DEVNULL,stderr=subprocess.DEVNULL)
        self.srv,_=self.s.accept(); self.srv.settimeout(0.05); self.taps=[]; self.stop=[False]
        threading.Thread(target=self._c,daemon=True).start()
        self.srv.sendall(fr(X)); time.sleep(0.03); self.srv.sendall(fr(0)); time.sleep(0.4)
    def _c(self):
        while not self.stop[0]:
            try: d=self.srv.recv(6)
            except socket.timeout: continue
            except Exception: return
            if len(d)==6:
                t,f,c,v=CMD.unpack(d)
                if t==1: self.taps.append(c)
    def tapA(self):
        self.srv.sendall(fr(A)); time.sleep(0.02); self.srv.sendall(fr(0)); time.sleep(0.12)
    def tapPad(self,side,rx=0,ry=0):
        T=RT if side=='R' else LT; P=RP if side=='R' else LP
        kw={'rx':rx,'ry':ry} if side=='R' else {'lx':rx,'ly':ry}
        for b,frc in [(T,0),(T,3000),(T,8000),(T|P,8000),(T|P,8000),(T,1000),(T,0),(0,0)]:
            self.srv.sendall(fr(b,force=frc,**kw)); time.sleep(0.004)
        time.sleep(0.15)
    def alive(self): return self.p.poll() is None
    def close(self):
        self.stop[0]=True
        try: self.p.send_signal(signal.SIGTERM); self.p.wait(timeout=3)
        except Exception: self.p.kill()
        try: self.srv.close(); self.s.close()
        except Exception: pass
        self.td.cleanup()

# Gate: immediate taps after spawn (opening window), 5 trials
ok=0
for i in range(5):
    s=S()
    s.tapA(); s.tapPad('R'); s.tapA()
    if len(s.taps)>=3: ok+=1
    s.close()
print(f"gate immediate taps: {ok}/5 trials with >=3 taps")
# Burst: 10 rapid A taps queued at once after seed
s=S()
for _ in range(10):
    s.srv.sendall(fr(A)); s.srv.sendall(fr(0))
time.sleep(1.2); print(f"burst A: {len(s.taps)}/10"); s.close()
# Paced pad taps
s=S()
for _ in range(10): s.tapPad('R')
print(f"paced pad taps: {len(s.taps)}/10 alive={s.alive()}"); s.close()
# One-hand config-right
s=S("[General]\nosk_one_hand = right\nauto_correct = false\n")
s.tapA(); n1=len(s.taps); s.tapPad('R'); print(f"onehand-right: A={n1} pad+={len(s.taps)-n1} alive={s.alive()}"); s.close()
# One-hand left via left pad
s=S("[General]\nosk_one_hand = left\nauto_correct = false\n")
s.tapPad('L'); print(f"onehand-left: Lpad taps={len(s.taps)} alive={s.alive()}"); s.close()
print("done")
