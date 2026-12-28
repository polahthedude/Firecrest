// A TCP proxy on this PC that holds every piece back, both ways: a server far away. Pieces keep their order.
// usage: node lag_proxy.mjs <listen port> <server port> <delay ms> [jitter ms]
import net from 'node:net';

const [listen, target, delay = 100, jitter = 0] = process.argv.slice(2).map(Number);
const pipe = (from, to) => {
  const held = [];  // [when, piece], oldest first: one queue, so nothing passes what went before (timers of their own can)
  let timer = null;
  const send = () => {
    while (held.length && held[0][0] <= Date.now()) { const [, d] = held.shift(); if (!to.destroyed) d === null ? to.destroy() : to.write(d); }
    timer = held.length ? setTimeout(send, held[0][0] - Date.now()) : null;
  };
  const hold = (d) => {
    held.push([Math.max(held.length ? held[held.length - 1][0] : 0, Date.now() + delay + Math.random() * jitter), d]);
    timer ??= setTimeout(send, delay);
  };
  from.on('data', hold);
  from.on('close', () => hold(null));
  from.on('error', () => {});
};
net.createServer((client) => {
  const server = net.connect(target, '127.0.0.1');
  client.setNoDelay(true);
  server.setNoDelay(true);
  pipe(client, server);
  pipe(server, client);
}).listen(listen, '127.0.0.1', () => console.log('proxy', listen, '->', target, delay, '+', jitter, 'ms'));
