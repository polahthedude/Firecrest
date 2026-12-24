"""Has the game's own generator make a world (WorldTruth.java), to compare Falcon's with.

    python tools/worldgen_truth/world.py <folder> <seed> <area>...      e.g. build/cap/truth 12345 overworld,0,0,5,full the_nether,0,0,3,terrain

Needs the player's 26.4.1 client from Prism Launcher and a Java 25 JDK. The world is <folder>/world, made anew; it stays out of the repository."""
import glob, json, os, shutil, subprocess, sys

ROOT = os.path.abspath(os.path.join(os.path.dirname(__file__), '..', '..'))
PRISM = os.path.expandvars('%APPDATA%/PrismLauncher').replace('\\', '/')


def classpath():
    jars = [PRISM + '/libraries/com/mojang/minecraft/26.4.1/minecraft-26.4.1-client.jar']
    for lib in json.load(open(PRISM + '/meta/net.minecraft/26.4.1.json'))['libraries']:
        g, a, v, *c = lib['name'].split(':')
        jar = f"{PRISM}/libraries/{g.replace('.', '/')}/{a}/{v}/{a}-{v}{'-' + c[0] if c else ''}.jar"
        if os.path.exists(jar):
            jars.append(jar)
    return jars


def main():
    if len(sys.argv) < 4:
        sys.exit(__doc__)
    folder = os.path.abspath(sys.argv[1])
    shutil.rmtree(os.path.join(folder, 'world'), ignore_errors=True)
    classes = os.path.join(ROOT, 'build', 'cap', 'worldtruth')
    os.makedirs(classes, exist_ok=True)
    os.makedirs(folder, exist_ok=True)
    jdk = sorted(glob.glob('C:/Program Files/Java/jdk-25*'))[-1] + '/bin/'
    subprocess.run([jdk + 'javac', '-nowarn', '-cp', ';'.join(classpath()), '-d', classes, os.path.join(ROOT, 'tools', 'worldgen_truth', 'WorldTruth.java')], check=True)
    with open(os.path.join(folder, 'log.txt'), 'w') as log:
        done = subprocess.run([jdk + 'java', '-Xmx2500m', '-cp', ';'.join([classes] + classpath()), 'WorldTruth', '.', *sys.argv[2:]], cwd=folder, stdout=log, stderr=log)
    print(''.join(l for l in open(os.path.join(folder, 'log.txt')) if l.startswith('area') or ' at ' in l and 'STDOUT' in l or 'Exception' in l), end='')
    sys.exit(done.returncode)


main()
