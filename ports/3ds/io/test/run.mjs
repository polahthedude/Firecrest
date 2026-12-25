// Builds the tests of the 3DS's sound and network and runs them in Azahar, with the servers net_test talks to. Everything is made in build/3ds-io of
// this checkout: a copy of Azahar with its own "user" folder (silent: the null output, volume 0), test keys and certificates made anew for each
// run. All servers listen on 127.0.0.1 only, so Windows Firewall does not ask.
//
//   node ports/3ds/io/test/run.mjs [audio_test|net_test] [--main <a checkout that has build/_deps, build-wii and REFERENCE>] [--no-build]
import { execFileSync, spawn } from 'node:child_process';
import crypto from 'node:crypto';
import dgram from 'node:dgram';
import fs from 'node:fs';
import net from 'node:net';
import path from 'node:path';
import tls from 'node:tls';
import { fileURLToPath } from 'node:url';

const root = path.resolve(path.dirname(fileURLToPath(import.meta.url)), '../../../..');
const args = process.argv.slice(2);
const option = (name) => { const i = args.indexOf(name); return i < 0 ? undefined : args.splice(i, 2)[1]; };
const main = path.resolve(option('--main') || root);
const noBuild = args.includes('--no-build');
const wanted = args.filter((a) => !a.startsWith('--'));
const tests = wanted.length ? wanted : ['audio_test', 'net_test'];
const build = path.join(root, 'build', '3ds-io');
const card = path.join(build, 'azahar/user/sdmc/3ds');
const [TLS, ECHO, SILENT, CIPHER, STATUS, GAME, DNS] = [28441, 28442, 28443, 28444, 28445, 28446, 28453];  // (net_test.cpp has them too)

const unix = (p) => p.replaceAll('\\', '/').replace(/^([A-Za-z]):/, (_, d) => '/' + d.toLowerCase());
if (!noBuild) {
  const cmake = `export DEVKITPRO=/opt/devkitpro DEVKITARM=/opt/devkitpro/devkitARM; cmake -S '${unix(root)}/ports/3ds/io' -B '${unix(build)}/cmake' -G 'Unix Makefiles' `
    + `-DCMAKE_TOOLCHAIN_FILE=$DEVKITPRO/cmake/3DS.cmake -DCMAKE_BUILD_TYPE=Release -DFALCON_DEPS='${unix(main)}/build/_deps' `
    + `-DFALCON_MBEDTLS_DIR='${unix(main)}/build-wii/third_party/mbedtls-3.6.8' && cmake --build '${unix(build)}/cmake' -j 8`;
  execFileSync('C:/devkitPro/msys2/usr/bin/bash.exe', ['-lc', cmake], { stdio: 'inherit' });
}

// ---- Azahar and its card
const azahar = path.join(build, 'azahar');
if (!fs.existsSync(path.join(azahar, 'azahar.exe'))) fs.cpSync(path.join(process.env.ProgramFiles, 'Azahar'), azahar, { recursive: true });
fs.rmSync(path.join(azahar, 'user/config'), { recursive: true, force: true });
fs.rmSync(card, { recursive: true, force: true });
for (const d of [path.join(azahar, 'user/config'), path.join(card, 'falcon')]) fs.mkdirSync(d, { recursive: true });
const settings = { System: { is_new_3ds: true }, Audio: { volume: 0, output_type: 1 }, UI: { confirmClose: false, firstStart: false, enable_discord_presence: false },
  Miscellaneous: { check_for_update_on_start: false } };
fs.writeFileSync(path.join(azahar, 'user/config/qt-config.ini'),
  Object.entries(settings).map(([s, all]) => `[${s}]\n` + Object.entries(all).map(([k, v]) => `${k}\\default=false\n${k}=${v}\n`).join('')).join('\n'));

function prepareAudio() {
  // Not the console's firmware, only a file in its place: Azahar plays the DSP's part itself and never runs it.
  fs.writeFileSync(path.join(card, 'dspfirm.cdc'), Buffer.alloc(1024));
  const sounds = path.join(main, 'build-wii/sd/falcon/data/assets/minecraft/sounds');
  fs.copyFileSync(path.join(sounds, 'ambient/cave/cave1.ogg'), path.join(card, 'falcon/test_sound.ogg'));
  fs.copyFileSync(path.join(sounds, 'music/game/a_familiar_room.ogg'), path.join(card, 'falcon/test_music.ogg'));
}

// ---- the keys and the certificates of the stand-ins
function certificates() {
  const dir = path.join(build, 'keys');
  fs.rmSync(dir, { recursive: true, force: true });
  fs.mkdirSync(path.join(dir, 'issued'), { recursive: true });
  const openssl = (...a) => execFileSync('C:/Program Files/Git/mingw64/bin/openssl.exe', a, { cwd: dir, stdio: 'pipe' });
  fs.writeFileSync(path.join(dir, 'ca.cnf'), `[req]\ndistinguished_name=dn\n[dn]\n[root]\nbasicConstraints=critical,CA:true\nkeyUsage=critical,keyCertSign\n`
    + `[ca]\ndefault_ca=c\n[c]\ndatabase=index.txt\nnew_certs_dir=issued\nserial=serial\ndefault_md=sha256\npolicy=p\ncopy_extensions=copy\nunique_subject=no\n[p]\ncommonName=supplied\n`);
  fs.writeFileSync(path.join(dir, 'index.txt'), '');
  fs.writeFileSync(path.join(dir, 'serial'), '01\n');
  const read = (n) => fs.readFileSync(path.join(dir, n));
  const stamp = (days) => new Date(Date.now() + days * 864e5).toISOString().replace(/[-:T]/g, '').slice(0, 14) + 'Z';
  // (issued two days ago: the console takes its local time for UTC, so what is made now would start in its future)
  const authority = (name) => {
    openssl('req', '-new', '-newkey', 'rsa:2048', '-nodes', '-config', 'ca.cnf', '-subj', `/CN=${name}`, '-keyout', `${name}.key`, '-out', `${name}.csr`);
    openssl('ca', '-batch', '-notext', '-selfsign', '-config', 'ca.cnf', '-extensions', 'root', '-keyfile', `${name}.key`, '-startdate', stamp(-2), '-enddate', stamp(20), '-in', `${name}.csr`, '-out', `${name}.pem`);
  };
  const leaf = (host, by, kind = ['-newkey', 'rsa:2048'], from = -2, to = 20) => {
    openssl('req', '-new', ...kind, '-nodes', '-config', 'ca.cnf', '-subj', `/CN=${host}`, '-addext', `subjectAltName=DNS:${host}`, '-keyout', `${host}.key`, '-out', `${host}.csr`);
    openssl('ca', '-batch', '-notext', '-config', 'ca.cnf', '-cert', `${by}.pem`, '-keyfile', `${by}.key`, '-startdate', stamp(from), '-enddate', stamp(to), '-in', `${host}.csr`, '-out', `${host}.pem`);
    return tls.createSecureContext({ key: read(`${host}.key`), cert: read(`${host}.pem`) });
  };
  authority('trusted');
  authority('unknown');
  const good = leaf('good.test', 'trusted');
  const contexts = {
    'good.test': good, 'other.test': good,
    'ec.test': leaf('ec.test', 'trusted', ['-newkey', 'ec', '-pkeyopt', 'ec_paramgen_curve:prime256v1']),
    'expired.test': leaf('expired.test', 'trusted', undefined, -20, -5),
    'stranger.test': leaf('stranger.test', 'unknown'),
  };
  openssl('req', '-x509', '-newkey', 'rsa:2048', '-nodes', '-config', 'ca.cnf', '-subj', '/CN=selfsigned.test', '-addext', 'subjectAltName=DNS:selfsigned.test', '-days', '30', '-keyout', 'self.key', '-out', 'self.pem');
  contexts['selfsigned.test'] = tls.createSecureContext({ key: read('self.key'), cert: read('self.pem') });
  fs.copyFileSync(path.join(dir, 'trusted.pem'), path.join(card, 'falcon/test_root.pem'));
  // a key and what OpenSSL signs with it
  openssl('genpkey', '-algorithm', 'RSA', '-pkeyopt', 'rsa_keygen_bits:2048', '-outform', 'DER', '-out', 'sign.der');
  fs.writeFileSync(path.join(dir, 'message'), 'Firecrest on a 3DS');
  openssl('dgst', '-sha256', '-sign', 'sign.der', '-keyform', 'DER', '-out', 'signature', 'message');
  fs.copyFileSync(path.join(dir, 'sign.der'), path.join(card, 'falcon/test_key.der'));
  fs.copyFileSync(path.join(dir, 'signature'), path.join(card, 'falcon/test_signature.bin'));
  return contexts;
}

// ---- the stand-ins
const varint = (v) => { const out = []; do { out.push((v & 0x7f) | (v > 0x7f ? 0x80 : 0)); v >>>= 7; } while (v); return Buffer.from(out); };
const listen = (port, handler) => net.createServer((s) => { s.on('error', () => {}); handler(s); }).listen(port, '127.0.0.1');

function dnsName(name) { return Buffer.concat([...name.split('.').map((l) => Buffer.concat([Buffer.from([l.length]), Buffer.from(l)])), Buffer.from([0])]); }
function dnsServer() {
  const s = dgram.createSocket('udp4');
  const u16 = (...v) => Buffer.concat(v.map((x) => Buffer.from([x >> 8, x & 255])));
  s.on('message', (q, from) => {
    let at = 12;
    const labels = [];
    while (q[at]) { labels.push(q.subarray(at + 1, at + 1 + q[at]).toString()); at += 1 + q[at]; }
    const name = labels.join('.'), type = q.readUInt16BE(at + 1), question = q.subarray(12, at + 5);
    const record = (t, data) => Buffer.concat([u16(0xC00C, t, 1, 0, 60, data.length), data]);  // (its name: a pointer to the question's)
    const answer = (records, code = 0, id = q.subarray(0, 2)) => Buffer.concat([id, u16(0x8180 | code, 1, records.length, 0, 0), question, ...records]);
    const send = (m) => s.send(m, from.port, from.address);
    const srv = (priority, weight, port, target) => record(33, Buffer.concat([u16(priority, weight, port), target]));
    if (type === 33 && name === '_minecraft._tcp.play.test') {
      const parent = 12 + '_minecraft'.length + 1 + '_tcp'.length + 1;  // ("play.test" inside the question)
      send(answer([srv(10, 5, 1111, dnsName('worse.test')), srv(5, 1, 2222, dnsName('light.test')), srv(5, 9, 25570, Buffer.concat([Buffer.from([4]), Buffer.from('real'), u16(0xC000 | parent)]))]));
    } else if (type !== 1) send(answer([]));
    else if (name === 'alias.test') send(answer([record(5, dnsName('alias2.test'))]));
    else if (name === 'alias2.test') send(answer([record(5, dnsName('alias3.test'))]));
    else if (name === 'alias3.test') send(answer([record(1, Buffer.from([10, 1, 2, 3]))]));
    else if (name === 'forged.test') {
      send(answer([record(1, Buffer.from([6, 6, 6, 6]))], 0, Buffer.from([q[0] ^ 1, q[1]])));
      setTimeout(() => send(answer([record(1, Buffer.from([10, 4, 5, 6]))])), 50);
    } else if (['good', 'other', 'ec', 'expired', 'stranger', 'selfsigned'].some((n) => name === n + '.test')) send(answer([record(1, Buffer.from([127, 0, 0, 1]))]));
    else send(answer([], 3));
  });
  s.bind(DNS, '127.0.0.1');
}

function startServers() {
  const contexts = certificates();
  const body = Array.from({ length: 20000 }, (_, i) => i + '\n').join('');
  const secure = tls.createServer({ SNICallback: (name, done) => done(null, contexts[name]) }, (s) => {
    s.on('error', () => {});
    s.once('data', () => s.end(`HTTP/1.1 200 OK\r\nContent-Length: ${body.length}\r\nConnection: close\r\n\r\n${body}`));
  });
  secure.on('tlsClientError', () => {});  // (the refused ones)
  secure.listen(TLS, '127.0.0.1');
  listen(ECHO, (s) => s.pipe(s));
  listen(SILENT, () => {});
  listen(CIPHER, (s) => {
    let head = Buffer.alloc(0), there, back;
    s.on('data', (d) => {
      if (!there) {
        head = Buffer.concat([head, d]);
        if (head.length < 32) return;
        const key = head.subarray(0, 16), iv = head.subarray(16, 32);
        there = crypto.createDecipheriv('aes-128-cfb8', key, iv);
        back = crypto.createCipheriv('aes-128-cfb8', iv, key);
        d = head.subarray(32);
      }
      if (d.length) s.write(back.update(there.update(d)));
    });
  });
  listen(STATUS, (s) => {
    let buf = Buffer.alloc(0);
    s.on('data', (d) => {
      buf = Buffer.concat([buf, d]);
      while (buf.length && buf.length > buf[0]) {  // (all it is sent is shorter than 128 bytes)
        const packet = buf.subarray(1, 1 + buf[0]);
        buf = buf.subarray(1 + buf[0]);
        if (packet[0] === 0 && packet.length === 1) {
          const json = Buffer.from(JSON.stringify({ description: 'a stand-in', version: { name: '26.4.1', protocol: 779 }, players: { max: 20, online: 3 } }));
          const inner = Buffer.concat([Buffer.from([0]), varint(json.length), json]);
          s.write(Buffer.concat([varint(inner.length), inner]));
        } else if (packet[0] === 1) s.write(Buffer.concat([Buffer.from([packet.length]), packet]));
      }
    });
  });
  dnsServer();
  const reference = path.join(main, 'REFERENCE');
  const game = spawn(process.execPath, [path.join(root, 'tools/fake_server/fake_server.mjs'), String(GAME), 'walk', '600'], {
    stdio: ['ignore', 'ignore', 'inherit'], windowsHide: true,
    env: { ...process.env, FALCON_DATA: path.join(reference, 'horizon-26.4.1/.local/horizon-client/26.4.1'), FALCON_REPORTS: path.join(reference, 'mc-versions/26.4.1/out/reports') },
  });
  process.on('exit', () => game.kill());
}

// ---- the runs
const sleep = (ms) => new Promise((r) => setTimeout(r, ms));
let bad = false;
if (tests.includes('audio_test')) prepareAudio();
if (tests.includes('net_test')) startServers(), await sleep(1500);
for (const test of tests) {
  const report = path.join(card, 'falcon', test + '.txt');
  const emulator = spawn(path.join(azahar, 'azahar.exe'), [path.join(build, 'cmake', test + '.3dsx')], { stdio: 'ignore' });
  let text = '', gone = false;
  emulator.on('exit', () => { gone = true; });
  for (const end = Date.now() + 240000; Date.now() < end && !gone && !/^done: /m.test(text);) {
    await sleep(1000);
    try { text = fs.readFileSync(report, 'utf8'); } catch { /* not yet */ }
  }
  if (!gone) emulator.kill();
  await sleep(500);
  console.log(text);
  if (test === 'net_test') {  // (each refusal for its own reason, by the log)
    const log = fs.readFileSync(path.join(card, 'falcon/log.txt'), 'utf8');
    for (const [host, why, not] of [['other', /does not match with the expected CN/, /validity|not correctly signed/], ['expired', /has expired/, /not match|not correctly signed/],
      ['stranger', /not correctly signed/, /validity|not match/], ['selfsigned', /not correctly signed/, /not match/]]) {
      const line = log.split('\n').find((l) => l.startsWith(`[tls] ${host}.test`)) || '';
      if (!why.test(line) || not.test(line)) bad = true, console.log(`FAIL  ${host}.test is refused for another reason: ${line}`);
    }
  }
  if (!/^done: \d+ checks, 0 failed/m.test(text)) {
    bad = true;
    console.log(`${test} did not pass; Azahar's log: ${path.join(azahar, 'user/log/azahar_log.txt')}`);
  }
}
process.exit(bad ? 1 : 0);
