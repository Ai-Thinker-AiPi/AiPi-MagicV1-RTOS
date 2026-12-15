import serial, time, re, sys
PORT='/dev/ttyUSB0'
ANSI=re.compile(r'\x1b\[[0-9;]*[A-Za-z]')
results=[]
def check(case, ok, detail=''):
    results.append((case, ok, detail))
    print(('PASS' if ok else 'FAIL'), case, detail[:160], flush=True)
class Dev:
    def __init__(self):
        self.s=serial.Serial(PORT,1500000,timeout=0.05)
        self.s.dtr=True; self.s.rts=False; time.sleep(0.2)
    def reset(self):
        self.s.reset_input_buffer()
        self.s.rts=True; time.sleep(0.25); self.s.rts=False
        t0=time.time(); buf=''
        while time.time()-t0<25:
            c=self.s.read(8192)
            if c:
                buf+=c.decode('utf-8','replace')
                if 'bouffalolab />' in buf: break
            time.sleep(0.03)
        return ANSI.sub('',buf)
    def cmd(self, text, wait=1.5):
        self.s.reset_input_buffer()
        self.s.write((text+'\r').encode())
        t0=time.time(); b=''
        while time.time()-t0<wait:
            c=self.s.read(8192)
            if c: b+=c.decode('utf-8','replace')
            time.sleep(0.01)
        return ANSI.sub('',b)
    def close(self): self.s.close()
def st(txt):
    out={}
    m=re.search(r'\[I\] param ([^\n]+)', txt)
    if m: out['param']=m.group(1).strip()
    m=re.search(r'\[I\] state ([^\n]+)', txt)
    if m: out['state']=m.group(1).strip()
    m=re.search(r'\[I\] key=1 len=2 value=([0-9A-F]+)', txt)
    if m: out['k1']=m.group(1)
    m=re.search(r'\[I\] key=2 len=4 value=([0-9A-F]+)', txt)
    if m: out['k2']=m.group(1)
    return out
d=Dev(); d.reset()
# C3
d.cmd('m5 wipe', 2.0); f=st(d.cmd('m5 status', 1.3))
check('C3', (f.get('param')=='source=0 seq=0 degraded=0') and (f.get('state')=='phase=idle last_diag=0 boot_ok=0 source=0 seq=0 degraded=0')
      and f.get('k1')=='0000' and f.get('k2')=='00000000', str(f))
# B3 idle->idle rejected
o=d.cmd('m5 state idle', 1.0)
check('B3-idle-idle', 'm5 state idle -> FAIL' in o)
# A1
o=d.cmd('m5 set 1 AABB', 1.0); f=st(d.cmd('m5 status', 1.2))
check('A1-ram', ('m5 set key=1 -> OK' in o) and f.get('k1')=='AABB' and f.get('param')=='source=0 seq=0 degraded=0', str(f))
d.reset(); f=st(d.cmd('m5 status', 1.4))
check('A1-reboot', f.get('k1')=='0000' and f.get('param')=='source=0 seq=0 degraded=0', str(f))
# A2
d.cmd('m5 set 1 AABB', 1.0); d.cmd('m5 commit', 1.4); f=st(d.cmd('m5 status', 1.2))
check('A2-commit', f.get('param')=='source=1 seq=1 degraded=0' and f.get('k1')=='AABB', str(f))
d.reset(); f=st(d.cmd('m5 status', 1.4))
check('A2-reboot', f.get('param')=='source=1 seq=1 degraded=0' and f.get('k1')=='AABB', str(f))
# A3
d.cmd('m5 set 2 10203040', 1.0); d.cmd('m5 commit', 1.4); f=st(d.cmd('m5 status', 1.2))
check('A3-commit', f.get('param')=='source=2 seq=2 degraded=0' and f.get('k2')=='10203040', str(f))
d.reset(); f=st(d.cmd('m5 status', 1.4))
check('A3-reboot', f.get('param')=='source=2 seq=2 degraded=0' and f.get('k1')=='AABB' and f.get('k2')=='10203040', str(f))
# A4
d.cmd('m5 set 1 AABB', 1.0); d.cmd('m5 commit', 1.4); f=st(d.cmd('m5 status', 1.2))
check('A4-no-write', f.get('param')=='source=2 seq=2 degraded=0', str(f))
# B1
d.cmd('m5 state run', 1.0); d.cmd('m5 bootok 7', 1.0); d.cmd('m5 scommit', 1.4); f=st(d.cmd('m5 status', 1.2))
check('B1-commit', f.get('state')=='phase=run last_diag=0 boot_ok=7 source=1 seq=1 degraded=0', str(f))
d.reset(); f=st(d.cmd('m5 status', 1.4))
check('B1-reboot', f.get('state')=='phase=run last_diag=0 boot_ok=7 source=1 seq=1 degraded=0', str(f))
# B2
d.cmd('m5 state fault 4', 1.0); d.cmd('m5 bootok 8', 1.0); d.cmd('m5 scommit', 1.4); f=st(d.cmd('m5 status', 1.2))
check('B2-commit', f.get('state')=='phase=fault last_diag=4 boot_ok=8 source=2 seq=2 degraded=0', str(f))
d.reset(); f=st(d.cmd('m5 status', 1.4))
check('B2-reboot', f.get('state')=='phase=fault last_diag=4 boot_ok=8 source=2 seq=2 degraded=0', str(f))
# B3 fault->run rejected + commit no-op
o=d.cmd('m5 state run', 1.0); d.cmd('m5 scommit', 1.2); f=st(d.cmd('m5 status', 1.2))
check('B3-fault-run', ('m5 state run -> FAIL' in o) and f.get('state')=='phase=fault last_diag=4 boot_ok=8 source=2 seq=2 degraded=0', str(f))
# B4 transition idle uncommitted lost on reboot
d.cmd('m5 state idle', 1.0); f=st(d.cmd('m5 status', 1.2)); ok_ram=f.get('state','').startswith('phase=idle')
d.reset(); f=st(d.cmd('m5 status', 1.4))
check('B4-uncommitted-lost', ok_ram and f.get('state')=='phase=fault last_diag=4 boot_ok=8 source=2 seq=2 degraded=0', str(f))
# C1: corrupt active copies (B) of param and state
o1=d.cmd('m5 flip p 1', 1.0); o2=d.cmd('m5 flip s 1', 1.0)
d.reset(); f=st(d.cmd('m5 status', 1.5))
c1 = (f.get('param')=='source=1 seq=1 degraded=1' and f.get('k1')=='AABB' and f.get('k2')=='00000000'
      and f.get('state')=='phase=run last_diag=0 boot_ok=7 source=1 seq=1 degraded=1')
check('C1-fallback', ('-> OK' in o1) and ('-> OK' in o2) and c1, str(f))
d.cmd('m5 set 1 CCDD', 1.0); d.cmd('m5 commit', 1.4); f=st(d.cmd('m5 status', 1.2))
check('C1-repair-commit', f.get('param','').endswith('degraded=0') and f.get('k1')=='CCDD' and f.get('k2')=='00000000', str(f))
# C2: corrupt both copies of param and both copies of state
for c in ('m5 flip p 0','m5 flip p 1','m5 flip s 0','m5 flip s 1'):
    d.cmd(c, 1.0)
d.reset(); f=st(d.cmd('m5 status', 1.5))
c2 = (f.get('param')=='source=0 seq=0 degraded=1' and f.get('k1')=='0000' and f.get('k2')=='00000000'
      and f.get('state')=='phase=idle last_diag=0 boot_ok=0 source=0 seq=0 degraded=1')
check('C2-both-bad', c2, str(f))
# D1: console builtin outputs via m6 run
def con_hex(cmdtext):
    o=d.cmd('m6 run '+cmdtext, 2.0)
    m=re.search(r'\[m6\] hex=([0-9A-F]+)', o)
    if not m: return None
    return bytes.fromhex(m.group(1)).decode('utf-8','replace')
h=con_hex('help')
check('D1-help', h=='built-in: help state param slot diag link\ncustom: logdump setp commitp setstate\n', repr(h))
h=con_hex('state')
check('D1-state', h is not None and re.fullmatch(r'state phase=(idle|run|fault) last_diag=\d+ boot_ok=\d+ source=[012] seq=\d+ degraded=[01]\n', h) is not None, repr(h))
h=con_hex('param')
check('D1-param', h is not None and re.fullmatch(r'param source=[012] seq=\d+ degraded=[01]\nkey=1 len=2 value=[0-9A-F]{4}\nkey=2 len=4 value=[0-9A-F]{8}\n', h) is not None, repr(h))
h=con_hex('slot')
check('D1-slot', h is not None and re.fullmatch(r'slot active=(none|[01])\nslot idx=0 state=[0-3] seq=\d+ tries=\d+\nslot idx=1 state=[0-3] seq=\d+ tries=\d+\n', h) is not None, repr(h))
h=con_hex('diag')
check('D1-diag', h is not None and re.fullmatch(r'diag uptime_ms=\d+ heartbeats=\d+ misses=\d+ check_runs=\d+ check_fails=\d+ faults=\d+ last_fault=\d+ healthy=[01]\n', h) is not None, repr(h))
h=con_hex('link')
check('D1-link', h is not None and re.fullmatch(r'link rx_bytes=\d+ rx_blocks=\d+ rx_eot=\d+ rx_crc_err=\d+ rx_blk_err=\d+ rx_desync_bytes=\d+ rx_short_events=\d+\nlink tx_blocks=\d+ tx_bytes=\d+ tx_partial=\d+ tx_err=\d+ tx_xfers=\d+ rx_xfers_ok=\d+ rx_xfers_bad=\d+ rx_xfer_gaps=\d+\n', h) is not None, repr(h))
# D2-D5 + E1-E5 device selftest
o=d.cmd('m6 selftest', 8.0)
fails=re.findall(r'\[m6\] (\S+) FAIL', o)
m=re.search(r'\[m6\] selftest pass=(\d+) fail=(\d+)', o)
check('D2-D5/E1-E5', (m is not None) and (m.group(2)=='0') and (int(m.group(1))>=21), (m.group(0) if m else 'no summary') + ' fails=' + ','.join(fails))
d.close()
print('SUMMARY pass=%d fail=%d' % (sum(1 for _,ok,_ in results if ok), sum(1 for _,ok,_ in results if not ok)))
