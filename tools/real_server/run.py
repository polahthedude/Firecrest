"""Runs the game's own server code on this machine (localhost only, no sign-in), to try Falcon against it.

    python tools/real_server/run.py [--port 25599] [--script FILE] [--online]

Needs the player's 26.4.1 client from Prism Launcher and a Java 25 JDK. The world is a flat empty one made anew under build/cap/realserver. What is typed
here, or the lines of the script ("@5 give @a stone" waits until 5 s after "ready"; "@join 2 ..." until 2 s after a player joined), goes to the server
as commands; RealServer.java lists the extra ones. Join with: Falcon.exe --connect 127.0.0.1:25599 --username Viewer"""
import argparse, glob, json, os, re, shutil, subprocess, sys, threading, time

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
WORK = os.path.join(ROOT, 'build', 'cap', 'realserver')


def classpath():
    prism = os.path.expandvars('%APPDATA%/PrismLauncher').replace('\\', '/')
    jars = [prism + '/libraries/com/mojang/minecraft/26.4.1/minecraft-26.4.1-client.jar']
    for lib in json.load(open(prism + '/meta/net.minecraft/26.4.1.json'))['libraries']:
        group, name, version, *more = lib['name'].split(':')
        jar = f"{prism}/libraries/{group.replace('.', '/')}/{name}/{version}/{name}-{version}{'-' + more[0] if more else ''}.jar"
        if os.path.exists(jar):
            jars.append(jar)
    return ';'.join(jars)


def main():
    a = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    a.add_argument('--port', type=int, default=25599)
    a.add_argument('--script')
    a.add_argument('--seconds', type=float, help='stop by itself this long after it is ready')
    a.add_argument('--online', action='store_true', help='the encrypted login of online mode, with a stand-in for the account service inside the server: start Falcon with FALCON_TEST_SKIP_SESSION_JOIN=1')
    args = a.parse_args()
    jdk = sorted(glob.glob('C:/Program Files/Java/jdk-25*/bin'))[-1]
    global WORK
    if args.port != 25599:
        WORK += '-%d' % args.port  # (two can run side by side)
    shutil.rmtree(WORK, ignore_errors=True)
    os.makedirs(WORK + '/classes')
    paths = classpath()
    open(WORK + '/javac.txt', 'w').write('-proc:none -cp "%s" -d "%s"' % (paths, (WORK + '/classes').replace('\\', '/')))
    subprocess.run([jdk + '/javac.exe', '@' + WORK + '/javac.txt', os.path.join(ROOT, 'tools/real_server/RealServer.java')], check=True)
    open(WORK + '/java.txt', 'w').write('-Xmx2G -cp "%s;%s"' % ((WORK + '/classes').replace('\\', '/'), paths))
    server = subprocess.Popen([jdk + '/java.exe', '@' + WORK + '/java.txt', 'RealServer', WORK + '/worlds', str(args.port)] + (['online'] if args.online else []), cwd=WORK, stdin=subprocess.PIPE, stdout=subprocess.PIPE,
                              stderr=subprocess.STDOUT, text=True, encoding='utf-8', errors='replace')
    ready, joined = threading.Event(), threading.Event()

    def show():
        for line in server.stdout:
            print(line, end='', flush=True)
            if line.rstrip().endswith('ready'):
                ready.set()
            if 'joined the game' in line or 'logged in with entity id' in line:
                joined.set()

    threading.Thread(target=show, daemon=True).start()

    def say(line):
        print('>', line, flush=True)
        try:
            server.stdin.write(line + '\n')
            server.stdin.flush()
        except OSError:
            sys.exit(0)  # (it has stopped)

    if not ready.wait(60):
        server.kill()
        sys.exit('it did not start')
    if args.seconds:
        timer = threading.Timer(args.seconds, server.kill)
        timer.daemon = True
        timer.start()
    start = {'': time.time()}
    for line in (open(args.script, encoding='utf-8') if args.script else sys.stdin):
        line = line.strip()
        m = re.match(r'@(join )?([\d.]+) (.*)', line)
        if m:
            if m[1] and 'join' not in start:
                joined.wait()
                start['join'] = time.time()
            time.sleep(max(0.0, start['join' if m[1] else ''] + float(m[2]) - time.time()))
            line = m[3]
        if line and not line.startswith('#'):
            say(line)
        if line == 'stop':
            break
    server.wait()


main()
