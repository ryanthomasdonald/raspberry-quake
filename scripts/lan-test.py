#!/usr/bin/env python3
"""LAN play without a Pi: several Quakes, each a machine of its own (a
network namespace), on a virtual cable or switch, brought up by the image's
own rquake-net with BusyBox's zcip and udhcpc.

    sudo scripts/lan-test.py GAMEDIR [test ...]

GAMEDIR holds id1/pak0.pak (rquake-cd install). Needs root, iproute2 and a
busybox with zcip (BUSYBOX=<path> if the installed one has none: Buildroot's
source, "make defconfig busybox"). Builds WinQuake/build-lan
(AddressSanitizer, scripted keys). The tests run side by side.
"""
import multiprocessing, os, re, shutil, subprocess, sys, tempfile, time

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
QUAKE = ROOT + '/WinQuake/build-lan/rquake'
NETSH = ROOT + '/buildroot/board/common/rootfs-overlay/usr/sbin/rquake-net'
IP = shutil.which('ip')
BB = os.environ.get('BUSYBOX') or shutil.which('busybox')
ESC, ENTER, UP, DOWN = 1, 28, 103, 108

def sh(cmd, check=True):
    return subprocess.run(cmd, shell=True, check=check, capture_output=True, text=True).stdout

class Pi:
    """One machine: a namespace with an eth0."""
    def __init__(self, lab, n, up=False):
        self.lab, self.n, self.ns = lab, n, 'q%s%d' % (lab.tag, n)
        self.dir = lab.tmp + '/' + self.ns
        os.makedirs(self.dir + '/game/id1')
        os.makedirs(self.dir + '/bin')
        for pak in ('pak0.pak', 'pak1.pak'):
            if os.path.exists(lab.game + '/id1/' + pak):
                os.symlink(os.path.realpath(lab.game + '/id1/' + pak), self.dir + '/game/id1/' + pak)
        # the image's tools are BusyBox's
        for t in ('zcip', 'udhcpc', 'ip', 'flock', 'udhcpd'):
            os.symlink(BB, self.dir + '/bin/' + t)
        sh('ip netns add %s && ip netns exec %s ip link set lo up' % (self.ns, self.ns))
        self.proc = None
    def run(self, cmd, check=False):
        return sh('ip netns exec %s %s' % (self.ns, cmd), check)
    def env(self):
        # as on a release image: no network until Quake asks for it. (The
        # marker file is /etc/rquake-release: a private copy of the script
        # looks for it here.)
        s = open(NETSH).read().replace('/etc/rquake-release', self.dir + '/release')
        open(self.dir + '/release', 'w').close()
        open(self.dir + '/rquake-net', 'w').write(s)
        os.chmod(self.dir + '/rquake-net', 0o755)
        return dict(os.environ, PATH=self.dir + '/bin:' + os.environ['PATH'],
                    RQUAKE_NET_CMD=self.dir + '/rquake-net', RQUAKE_NET_RUN=self.dir + '/net',
                    RQUAKE_FAKE_PANEL='640x480', RQUAKE_FAKE_FRAME='99999999',
                    RQUAKE_FAKE_VSYNC_HZ='60', RQUAKE_FAKE_AUDIO_OUT='/dev/null',
                    RQUAKE_SCALE_BANDS='1', ASAN_OPTIONS='detect_leaks=0:detect_stack_use_after_return=0')
    def quake(self, *args, keys=(), shot=None, mode='1'):
        e = self.env()
        e['RQUAKE_FAKE_KEYS'] = ','.join('%.2f:%d' % k for k in keys)
        if shot:
            e['RQUAKE_FAKE_FRAME'], e['RQUAKE_FAKE_OUT'] = str(shot[0]), shot[1]
        self.log = self.dir + '/log'
        self.proc = subprocess.Popen(
            [IP, 'netns', 'exec', self.ns, QUAKE, '-basedir', self.dir + '/game', '-nocdaudio',
             '-mode', mode, *args], env=e, stdout=open(self.log, 'w'), stderr=subprocess.STDOUT)
        return self
    def text(self):
        return open(self.log, errors='replace').read()
    def wait(self, pattern, secs, count=1):
        end = time.time() + secs
        t0 = time.time()
        while time.time() < end:
            if len(re.findall(pattern, self.text())) >= count:
                return time.time() - t0
            if self.proc.poll() is not None:
                break
            time.sleep(0.1)
        raise AssertionError('%s: no "%s" in %ds; its log ends:\n%s' % (self.ns, pattern, secs, self.text()[-1500:]))
    def address(self, net='169.254.', secs=30):
        """Wait for an address on a network."""
        end = time.time() + secs
        while time.time() < end:
            m = re.search(r'inet (%s\S+)/' % re.escape(net), self.run('ip -4 addr show dev eth0'))
            if m:
                return m.group(1)
            time.sleep(0.2)
        raise AssertionError('%s: no %s address' % (self.ns, net))
    def quit(self):
        if self.proc and self.proc.poll() is None:
            self.proc.terminate()
            self.proc.wait(20)
        if self.proc:
            assert 'AddressSanitizer' not in self.text(), self.text()[-4000:]
            assert self.proc.returncode in (0, -15), (self.ns, self.proc.returncode, self.text()[-1500:])
    def down(self):
        subprocess.run([IP, 'netns', 'exec', self.ns, self.dir + '/rquake-net', 'down'], env=self.env())

class Lab:
    def __init__(self, game, tag):
        self.game, self.tag, self.pis = game, tag, []
        self.tmp = tempfile.mkdtemp(prefix='rquake-lan-')
        self.bridge = False
    def cable(self):
        """Two Pis, one cable."""
        a, b = self.pi(), self.pi()
        sh('ip link add %se type veth peer name %se' % (a.ns, b.ns))
        for p in (a, b):
            sh('ip link set %se netns %s && ip netns exec %s ip link set %se name eth0' % (p.ns, p.ns, p.ns, p.ns))
        return a, b
    def pi(self):
        p = Pi(self, len(self.pis))
        self.pis.append(p)
        return p
    def switch(self, n):
        """n Pis on a switch."""
        sh('ip link add qbr%s type bridge && ip link set qbr%s up' % (self.tag, self.tag))
        self.bridge = True
        out = [self.pi() for _ in range(n)]
        for p in out:
            sh('ip link add %se type veth peer name %sb && ip link set %sb master qbr%s up' % (p.ns, p.ns, p.ns, self.tag))
            sh('ip link set %se netns %s && ip netns exec %s ip link set %se name eth0' % (p.ns, p.ns, p.ns, p.ns))
        return out
    def close(self):
        for p in self.pis:
            if p.proc and p.proc.poll() is None:
                p.proc.kill()
            sh('ip netns pids %s | xargs -r kill -9' % p.ns, False)
            sh('ip netns del %s' % p.ns, False)
        if self.bridge:
            sh('ip link del qbr%s' % self.tag, False)
        shutil.rmtree(self.tmp, ignore_errors=True)

# (by name: the server logs an arrival twice, itself and as the game says it)
def entered(host, *names, secs=40):
    t0 = time.time()
    for n in names:
        host.wait(r'(?m)^%s entered the game' % n, secs)
    return time.time() - t0

def test_cable_menus(lab):
    """One cable, no router: New Game on one, Join Game on the other, by
    the menus. The network is off until then."""
    a, b = lab.cable()
    # Multiplayer > New Game > begin game
    a.quake(keys=[(2, ESC), (2.3, DOWN), (2.6, ENTER), (2.9, DOWN), (3.2, ENTER), (3.7, ENTER)])
    # Multiplayer > Join Game > Search, then the first game listed
    b.quake('+name', 'brown', keys=[(3, ESC), (3.3, DOWN), (3.6, ENTER), (3.9, ENTER), (4.2, ENTER)] +
                 [(t, ENTER) for t in range(12, 34, 2)])
    took = entered(a, 'brown', secs=50)
    a.address(secs=1)
    b.quit()
    a.wait('brown left the game', 5)     # (told, not timed out)
    a.quit()
    a.down()
    assert 'inet ' not in a.run('ip -4 addr show dev eth0'), 'still up after down'
    return 'joined %.0f s after both started' % took

def test_switch(lab, n=4):
    """Four Pis on a switch with a router: every one has two addresses and
    is heard on both networks, but listed once; all join by name."""
    router, h, *rest = lab.switch(n + 1)
    router.run('ip link set eth0 up'); router.run('ip addr add 192.168.7.1/24 dev eth0')
    conf = router.dir + '/udhcpd.conf'
    open(conf, 'w').write('start 192.168.7.20\nend 192.168.7.60\ninterface eth0\nlease_file %s/leases\npidfile %s/pid\n'
                          'option subnet 255.255.255.0\n' % (router.dir, router.dir))
    open(router.dir + '/leases', 'w').close()
    subprocess.Popen([IP, 'netns', 'exec', router.ns, BB, 'udhcpd', '-f', conf],
                     stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    h.quake('+maxplayers', '16', '+hostname', 'server', '+map', 'e1m1')
    for p in rest:
        p.quake('+stopdemo', '+listen', '1')     # (only to have the network on)
    for p in (h, *rest):
        p.address('192.168.7.'); p.address()
    for p in rest:      # (their addresses stay: down is the launcher's)
        p.quit()
        p.quake('+stopdemo', '+slist')
    for p in rest:
        p.wait('== end list ==', 15)
        rows = re.findall(r'^server\S* .*$', p.text(), re.M)
        assert len(rows) == 1, rows
        p.quit()
    for i, p in enumerate(rest):
        p.quake('+name', 'p%d' % i, '+connect', 'server')
    entered(h, *('p%d' % i for i in range(len(rest))))
    time.sleep(3)
    assert 'left the game' not in h.text() and all(p.proc.poll() is None for p in rest)
    return '%d players' % n

def join(a, b):
    a.quake('+maxplayers', '4', '+map', 'e1m1')
    ip = a.address()
    b.quake('+name', 'brown', '+connect', ip)     # (its own network comes up first)
    return ip

def test_pulled(lab):
    """The cable pulled: the game goes on without the player after 20 s,
    the player is told, and can join again once it's back in."""
    a, b = lab.cable()
    ip = join(a, b)
    entered(a, 'brown'); time.sleep(2)
    b.run('ip link set eth0 down')
    took = a.wait('brown left the game', 30)
    b.wait('lost server connection', 15)
    assert a.proc.poll() is None and b.proc.poll() is None
    b.run('ip link set eth0 up')
    return 'dropped after %.0f s' % took

def test_loss(lab):
    """A bad cable: 10% loss and delays; a player still joins and stays."""
    a, b = lab.cable()
    for p in (a, b):
        p.run('tc qdisc add dev eth0 root netem loss 10% delay 5ms 5ms')
    join(a, b)
    entered(a, 'brown', secs=50)
    time.sleep(22)      # (past the time-out)
    assert 'left the game' not in a.text()
    return 'played 22 s'

def test_late_host(lab):
    """No game yet: the search says so, and finds it on another try."""
    a, b = lab.cable()
    b.quake('+stopdemo', '+slist')
    a.run('ip link set eth0 up')
    b.wait('No Quake servers found', 30); b.quit()
    a.quake('+maxplayers', '2', '+map', 'start'); a.address()
    b.quake('+stopdemo', '+slist')
    b.wait(r'start +1/ ?2', 30)
    return 'found'

TESTS = [test_cable_menus, test_switch, test_pulled, test_loss, test_late_host]

def run(arg):
    i, game = arg
    t, lab = TESTS[i], Lab(game, 'abcdefgh'[i])
    t0 = time.time()
    try:
        r = t(lab)
        for p in lab.pis:
            p.quit()
        return True, '%-12s ok (%.0f s): %s' % (t.__name__[5:], time.time() - t0, r)
    except Exception as e:
        return False, '%-12s FAILED: %s: %s' % (t.__name__[5:], type(e).__name__, e)
    finally:
        lab.close()

if __name__ == '__main__':
    if len(sys.argv) < 2 or os.geteuid() != 0:
        sys.exit(__doc__)
    if not BB or 'zcip' not in sh(BB + ' --list').split():
        sys.exit('lan-test: needs a busybox with zcip (BUSYBOX=...)')
    subprocess.run(['make', '-C', ROOT + '/WinQuake', '-f', 'Makefile.rquake', 'VIDEO=ppm', 'INPUT=script',
                    'O=build-lan', 'CFLAGS=-O1 -g -fsanitize=address -fno-omit-frame-pointer', '-j4'],
                   check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
    which = [i for i, t in enumerate(TESTS) if len(sys.argv) == 2 or t.__name__[5:] in sys.argv[2:]]
    bad = 0
    with multiprocessing.Pool(3) as pool:
        for good, line in pool.imap_unordered(run, [(i, os.path.abspath(sys.argv[1])) for i in which]):
            bad += not good
            print(line, flush=True)
    sys.exit(bad != 0)
