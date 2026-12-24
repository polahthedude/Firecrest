// the scenarios of the fake server (imported by fakeserver.mjs): each sets players up and returns a function that moves them every tick (t counts ticks)
export function scenarios(h) {
  const { P, idIn, itemId, componentId, addPlayer, spawn, equipment, entityData, frame, W, typeId, angle, players, chunkPacket, packPos, blockState } = h;
  const table = {};

  // the viewer stands at the back, looking at where things happen
  table.walk = (sock) => {
    const a = addPlayer({ id: 1, name: 'Walker', x: 4.5, y: 64, z: 6.5, yaw: 0, pitch: 0, head: 0 });
    const b = addPlayer({ id: 2, name: 'Looker', x: -2.5, y: 64, z: 5, yaw: 0, pitch: 0, head: 0 });
    const c = addPlayer({ id: 3, name: 'Sneaker', x: 0.5, y: 64, z: 8, yaw: 90, pitch: 0, head: 90 });
    for (const p of players) spawn(sock, p);
    equipment(sock, a, [[0, 'diamond_sword'], [5, 'iron_helmet'], [4, 'iron_chestplate'], [3, 'iron_leggings'], [2, 'iron_boots']]);
    equipment(sock, b, [[0, 'golden_apple'], [1, 'shield']]);
    entityData(sock, c, [[0, 0, 0x02], [6, 20, 5]]);
    return {
      view: { x: 0.5, y: 64, z: -2, yaw: 0, pitch: 5 },
      tick: (t) => {
        const ang = t / 30;
        a.x = 0.5 + 4 * Math.cos(ang); a.z = 6.5 + 2.5 * Math.sin(ang);
        a.yaw = (Math.atan2(4 * Math.sin(ang), 2.5 * Math.cos(ang)) * 180) / Math.PI;
        a.head = a.yaw - 25 * Math.sin(t / 10); a.pitch = 10;
        b.head = 70 * Math.sin(t / 30); b.yaw = b.head * 0.5; b.pitch = 30 * Math.sin(t / 20);
        c.x = 0.5 + 3 * Math.sin(t / 40); c.yaw = 90; c.head = 90 + 40 * Math.sin(t / 25);
        if (t % 40 === 10) sock.write(frame(P.animate, new W().varint(100 + a.id).u8(0).buf()));
        if (t % 40 === 30) sock.write(frame(P.entity_event, new W().i32(100 + b.id).i8(2).buf()));  // a hit
      },
    };
  };

  // mobs being hit: a cow by damage_event and a zombie by hurt_animation (red all the time), a sheep left alone, a pig that dies again and again
  table.hurt = (sock) => {
    ['cow', 'zombie', 'sheep', 'pig'].forEach((type, i) => mob(sock, 101 + i, type, 5 - 3 * i, 64, 5, 180));
    return {
      view: { x: 0.5, y: 64, z: -2, yaw: 0, pitch: 8 },
      tick: (t) => {
        if (t % 8 === 0) sock.write(frame(P.damage_event, new W().varint(101).varint(0).varint(0).varint(0).bool(false).buf()));
        if (t % 8 === 0) sock.write(frame(P.hurt_animation, new W().varint(102).f32(0).buf()));
        if (t % 80 === 0) sock.write(frame(P.entity_event, new W().i32(104).i8(3).buf()));
      },
    };
  };

  table.elytra = (sock) => {
    const a = addPlayer({ id: 1, name: 'Glider', x: 3.5, y: 67, z: 3.5, yaw: 0, pitch: 35, head: 0 });
    const b = addPlayer({ id: 2, name: 'Wearer', x: 0.5, y: 64, z: 6, yaw: 180, pitch: 0, head: 180 });
    const c = addPlayer({ id: 3, name: 'Tucked', x: 3.5, y: 64, z: 6, yaw: 180, pitch: 0, head: 180 });
    for (const p of players) spawn(sock, p);
    equipment(sock, a, [[4, 'elytra']]);
    equipment(sock, b, [[4, 'elytra'], [0, 'firework_rocket']]);
    equipment(sock, c, [[4, 'elytra']]);
    entityData(sock, a, [[0, 0, 0x80], [6, 20, 1]]);  // gliding
    entityData(sock, c, [[0, 0, 0x02], [6, 20, 5]]);  // crouching
    return {
      view: { x: 0.5, y: 64, z: -2, yaw: 0, pitch: 8 },
      tick: (t) => { const g = t / 45; a.x = 0.5 + 3 * Math.cos(g); a.z = 3.5 + 1.5 * Math.sin(g); a.y = 67 - 1.2 * Math.sin(t / 25); a.yaw = (Math.atan2(3 * Math.sin(g), 1.5 * Math.cos(g)) * 180) / Math.PI; a.head = a.yaw; a.pitch = 35; },
    };
  };

  table.poses = (sock) => {
    const swim = addPlayer({ id: 1, name: 'Swimmer', x: -4.5, y: 64, z: 6, yaw: 180, pitch: 40, head: 180 });
    const bow = addPlayer({ id: 2, name: 'Archer', x: -1.5, y: 64, z: 6, yaw: 180, pitch: -10, head: 180 });
    const lefty = addPlayer({ id: 3, name: 'Lefty', x: 1.5, y: 64, z: 6, yaw: 180, pitch: 0, head: 180 });
    const block = addPlayer({ id: 4, name: 'Shield', x: 4.5, y: 64, z: 6, yaw: 180, pitch: 0, head: 180 });
    for (const p of players) spawn(sock, p);
    entityData(sock, swim, [[0, 0, 0x10], [6, 20, 3]]);
    equipment(sock, bow, [[0, 'bow']]);
    entityData(sock, bow, [[8, 0, 0x01]]);              // using the bow
    equipment(sock, lefty, [[0, 'diamond_sword'], [1, 'shield']]);
    entityData(sock, lefty, [[15, 42, 0]]);             // left-handed
    equipment(sock, block, [[0, 'iron_sword'], [1, 'shield']]);
    entityData(sock, block, [[8, 0, 0x03]]);            // using the off hand (the shield)
    return {
      view: { x: 0.5, y: 64, z: -1, yaw: 0, pitch: 5 },
      tick: (t) => { if (t % 30 === 5) sock.write(frame(P.animate, new W().varint(100 + lefty.id).u8(0).buf())); },
    };
  };

  // after a few seconds the server moves the viewer to another dimension: the old chunks and players must go and the new floor (stone) must show
  table.switch = (sock) => {
    const a = addPlayer({ id: 1, name: 'Stays', x: 0.5, y: 64, z: 5, yaw: 180, pitch: 0, head: 180 });
    spawn(sock, a);
    return {
      view: { x: 0.5, y: 64, z: -1, yaw: 0, pitch: 5 },
      tick: (t) => {
        if (t === 100) {
          sock.write(frame(P.respawn, new W().varint(0).str('minecraft:the_nether').varint(0).varint(0).bool(false).bool(false).varint(0).varint(63).u8(0).buf()));
          sock.write(frame(P.chunk_batch_start));
          for (let cx = -8; cx <= 8; cx++) for (let cz = -8; cz <= 8; cz++) sock.write(chunkPacket(cx, cz, 'stone'));
          sock.write(frame(P.chunk_batch_finished, new W().varint(289).buf()));
          sock.write(frame(P.player_position, new W().varint(2).f64(0.5).f64(64).f64(0.5).f64(0).f64(0).f64(0).f32(0).f32(5).i32(0).buf()));
          players.length = 0;  // (the server no longer talks of them)
        }
      },
    };
  };

  // a crossbow drawn (the string hand pulls back), one held loaded, and a loaded one in the left hand
  table.crossbow = (sock) => {
    const draw = addPlayer({ id: 1, name: 'Drawing', x: -3, y: 64, z: 6, yaw: 180, pitch: 0, head: 180 });
    const loaded = addPlayer({ id: 2, name: 'Loaded', x: 0, y: 64, z: 6, yaw: 180, pitch: 0, head: 180 });
    const lefty = addPlayer({ id: 3, name: 'LeftLoaded', x: 3, y: 64, z: 6, yaw: 180, pitch: 0, head: 180 });
    for (const p of players) spawn(sock, p);
    equipment(sock, draw, [[0, 'crossbow']]);
    entityData(sock, draw, [[8, 0, 0x01]]);              // drawing it
    equipment(sock, loaded, [[0, 'crossbow+charged']]);
    equipment(sock, lefty, [[0, 'crossbow+charged']]);
    entityData(sock, lefty, [[15, 42, 0]]);              // left-handed
    return { view: { x: 0.5, y: 64, z: -1, yaw: 0, pitch: 5 }, tick: () => {} };
  };

  // two players asleep in beds that face different ways (the body lies along the bed, the head at the pillow)
  table.sleep = (sock) => {
    const east = addPlayer({ id: 1, name: 'SleepsEast', x: 3.5, y: 64.6875, z: 6.5, yaw: 90, pitch: 0, head: 90 });
    const north = addPlayer({ id: 2, name: 'SleepsNorth', x: -2.5, y: 64.6875, z: 6.5, yaw: 180, pitch: 0, head: 180 });
    for (const p of players) spawn(sock, p);
    const bed = (x, y, z, facing, part) => sock.write(frame(P.block_update, new W().i64(packPos(x, y, z)).varint(blockState('red_bed', { facing, part, occupied: 'true' })).buf()));
    entityData(sock, east, [[6, 20, 2], [14, 11, packPos(3, 64, 6)]]);
    entityData(sock, north, [[6, 20, 2], [14, 11, packPos(-3, 64, 6)]]);
    return {
      view: { x: 0.5, y: 64, z: -1, yaw: 0, pitch: 12 },
      tick: (tick) => {
        if (tick === 40) {  // (the beds go in once the chunks are there)
          bed(2, 64, 6, 'east', 'foot');  // the foot, and the head one block further east
          bed(3, 64, 6, 'east', 'head');
          bed(-3, 64, 7, 'north', 'foot');
          bed(-3, 64, 6, 'north', 'head');
        }
      },
    };
  };

  table.ride = (sock) => {
    const rider = addPlayer({ id: 1, name: 'BoatRider', x: 3, y: 64, z: 6, yaw: 90, pitch: 0, head: 90 });
    const horseman = addPlayer({ id: 2, name: 'Horseman', x: -3, y: 64, z: 6, yaw: 0, pitch: 0, head: 0 });
    spawn(sock, rider);
    spawn(sock, horseman);
    const boat = { x: 3, y: 64.2, z: 6, yaw: 90, q: { x: Math.round(3 * 4096), y: Math.round(64.2 * 4096), z: Math.round(6 * 4096) } };
    sock.write(frame(P.add_entity, new W().varint(109).uuid(99).varint(typeId('oak_boat')).f64(boat.x).f64(boat.y).f64(boat.z).u8(0).i8(0).i8(angle(boat.yaw)).i8(0).varint(0).buf()));
    sock.write(frame(P.add_entity, new W().varint(110).uuid(98).varint(typeId('horse')).f64(-3).f64(64).f64(6).u8(0).i8(0).i8(angle(0)).i8(0).varint(0).buf()));
    sock.write(frame(P.set_passengers, new W().varint(109).varint(1).varint(101).buf()));
    sock.write(frame(P.set_passengers, new W().varint(110).varint(1).varint(102).buf()));
    return {
      view: { x: 0.5, y: 64, z: -1, yaw: 0, pitch: 5 },
      tick: (t) => {
        const x = 3 + 1.5 * Math.sin(t / 50), qx = Math.round(x * 4096);
        sock.write(frame(P.move_entity_pos, new W().varint(109).varint(1).i16(qx - boat.q.x).i16(0).i16(0).buf()));
        boat.q.x = qx;
      },
    };
  };
  // What a server tells past players (net/play_extras.hpp), a scenario for each thing to look at.
  const T = (text, color) => (color ? { text, color } : text);
  const server = {
    set: (sock, x, y, z, name, props) => sock.write(frame(P.block_update, new W().i64(packPos(x, y, z)).varint(blockState(name, props)).buf())),
    data: (sock, x, y, z, kind, nbt) => sock.write(frame(P.block_entity_data, new W().i64(packPos(x, y, z)).varint(idIn('block_entity_type', kind)).nbt(nbt).buf())),
    event: (sock, x, y, z, name, b0, b1) => sock.write(frame(P.block_event, new W().i64(packPos(x, y, z)).u8(b0).u8(b1).varint(idIn('block', name)).buf())),
    level: (sock, type, x, y, z, data) => sock.write(frame(P.level_event, new W().i32(type).i64(packPos(x, y, z)).i32(data).bool(false).buf())),
    time: (sock, game, day, rate = 1) => sock.write(frame(P.set_time, new W().i64(game).varint(1).varint(0).varint(day).f32(0).f32(rate).buf())),
    game: (sock, event, value) => sock.write(frame(P.game_event, new W().u8(event).f32(value).buf())),
    effect: (sock, name, amp, ticks) => sock.write(frame(P.update_mob_effect, new W().varint(200).varint(idIn('mob_effect', name)).varint(amp).varint(ticks).u8(6).buf())),
    particles: (sock, name, options, x, y, z, spread, speed, count) => {
      const w = new W().varint(idIn('particle_type', name));
      options(w);
      w.bool(false).bool(false).f64(x).f64(y).f64(z);
      for (let i = 0; i < 3; i++) w.f32(spread);
      for (let i = 0; i < 3; i++) w.f32(speed);
      sock.write(frame(P.level_particles, w.varint(count).varint(0).buf()));
    },
  };
  const none = () => {};

  // signs, a banner, a pot, a shelf, a spawner; a chest that opens, a piston that pushes, cracks, a geyser
  table.blocks = (sock) => {
    server.set(sock, -3, 64, 3, 'oak_sign', { rotation: '8', waterlogged: 'false' });
    server.data(sock, -3, 64, 3, 'sign', { front_text: { messages: ['Hello', T('from the', 'red'), '{"text":"server"}', ''], color: 'black', has_glowing_text: false }, back_text: { messages: ['', '', '', ''] }, is_waxed: false });
    server.set(sock, -2, 64, 4, 'red_banner', { rotation: '8' });
    server.data(sock, -2, 64, 4, 'banner', { patterns: [{ pattern: 'minecraft:creeper', color: 'black' }, { pattern: 'minecraft:border', color: 'yellow' }] });
    server.set(sock, -1, 64, 3, 'decorated_pot', { facing: 'north', cracked: 'false', waterlogged: 'false' });
    server.data(sock, -1, 64, 3, 'decorated_pot', { sherds: ['minecraft:skull_pottery_sherd', 'minecraft:skull_pottery_sherd', 'minecraft:skull_pottery_sherd', 'minecraft:skull_pottery_sherd'] });
    server.set(sock, 0, 64, 4, 'chest', { facing: 'north', type: 'single', waterlogged: 'false' });
    server.set(sock, 1, 64, 3, 'oak_shelf', { facing: 'north', powered: 'false', side_chain: 'unconnected', waterlogged: 'false' });
    server.data(sock, 1, 64, 3, 'shelf', { Items: [{ Slot: 0, id: 'minecraft:apple', count: 1 }, { Slot: 2, id: 'minecraft:diamond', count: 3 }] });
    server.set(sock, 2, 64, 4, 'spawner');
    server.data(sock, 2, 64, 4, 'mob_spawner', { SpawnData: { entity: { id: 'minecraft:pig' } } });
    server.set(sock, 3, 64, 3, 'player_head', { rotation: '8', powered: 'false' });
    server.data(sock, 3, 64, 3, 'skull', { profile: { id: { ints: [0x069a79f4, 0x44e94726, 0xa5befca9, 0x0e38aaf5] } } });  // (an account anyone may look up)
    server.set(sock, 4, 64, 5, 'sticky_piston', { facing: 'up', extended: 'false' });
    server.set(sock, 4, 65, 5, 'diamond_block');
    server.set(sock, -5, 63, 7, 'potent_sulfur', { potent_sulfur_state: 'continuous' });
    server.data(sock, -5, 63, 7, 'potent_sulfur', {});
    server.set(sock, -5, 64, 7, 'water', { level: '0' });
    return {
      view: { x: 0.5, y: 65, z: -2, yaw: 0, pitch: 15 },
      tick: (t) => {
        if (t === 2) server.time(sock, 1000, 6000);
        if (t % 100 === 60) server.event(sock, 0, 64, 4, 'chest', 1, 1), server.event(sock, 4, 64, 5, 'sticky_piston', 0, 1);
        if (t % 40 === 20) sock.write(frame(P.block_destruction, new W().varint(777).i64(packPos(1, 63, 1)).u8(6).buf()));
      },
    };
  };

  // night, rain, effects with their icons, particles of several kinds, explosions, a boss bar and a sidebar of team lines
  table.world = (sock) => {
    const sidebar = () => {
      sock.write(frame(P.set_objective, new W().str('board').i8(0).nbt(T('My Server', 'gold')).varint(0).bool(false).buf()));
      sock.write(frame(P.set_display_objective, new W().varint(1).str('board').buf()));
      sock.write(frame(P.set_player_team, new W().str('t1').i8(0).nbt(T('t1')).nbt(T('Coins: ', 'yellow')).nbt(T('42', 'green')).varint(0).varint(0).bool(false).u8(0).varint(1).str('line1').buf()));
      sock.write(frame(P.set_score, new W().str('line1').str('board').varint(3).bool(false).bool(true).varint(0).buf()));
      sock.write(frame(P.set_score, new W().str('x').str('board').varint(2).bool(true).nbt(T('Named row', 'aqua')).bool(false).buf()));
      sock.write(frame(P.set_score, new W().str('plain').str('board').varint(1).bool(false).bool(false).buf()));
    };
    return {
      view: { x: 0.5, y: 64, z: -4, yaw: 0, pitch: 0 },
      tick: (t) => {
        if (t === 2) {
          sidebar();
          server.time(sock, 1000, 13500);
          server.game(sock, 1, 0);
          server.effect(sock, 'speed', 1, 2000), server.effect(sock, 'night_vision', 0, 2000), server.effect(sock, 'poison', 0, 2000);
          sock.write(frame(P.boss_event, new W().uuid(5).varint(0).nbt(T('The Boss', 'red')).f32(0.6).varint(2).varint(2).u8(0).buf()));
          sock.write(frame(P.cooldown, new W().str('minecraft:ender_pearl').varint(200).buf()));
        }
        if (t < 100) server.game(sock, 7, Math.min(1, t / 100));
        if (t % 5 === 0) {
          server.particles(sock, 'dust', (w) => w.i32(0xff2020).f32(2), -4, 65.5, 4, 0.3, 0, 6);
          server.particles(sock, 'end_rod', none, -2, 65.5, 4, 0.3, 0.02, 3);
          server.particles(sock, 'cloud', none, 0, 65.5, 4, 0.3, 0.02, 3);
          server.particles(sock, 'block', (w) => w.varint(blockState('gold_block')), 2, 65.5, 4, 0.3, 0.02, 6);
          server.particles(sock, 'item', (w) => w.varint(itemId('apple')).varint(1).varint(0).varint(0), 4, 65.5, 4, 0.3, 0.02, 6);
          server.particles(sock, 'totem_of_undying', none, 6, 65.5, 6, 0.3, 0.2, 4);
          server.particles(sock, 'soul', none, -6, 65.5, 6, 0.3, 0.02, 3);
        }
        if (t % 40 === 0) {
          const w = new W().f64(0).f64(64.5).f64(12).f32(3).i32(60).bool(true).varint(idIn('particle_type', 'explosion_emitter')).bool(true).varint(idIn('sound_event', 'entity.generic.explode') + 1);
          w.varint(1).varint(idIn('particle_type', 'poof')).f32(1).f32(1).varint(1);
          sock.write(frame(P.explode, w.buf()));
        }
      },
    };
  };

  // ---- the windows and what is in the hand
  const stack = (w, name, count = 1, component) => {  // an item stack; component: [name, writer]
    w.varint(count).varint(itemId(name));
    if (!component) return w.varint(0).varint(0);
    w.varint(1).varint(0).varint(componentId(component[0]));
    component[1](w);
    return w;
  };
  const inHand = (sock, name, component, slot = 0) => sock.write(frame(P.set_player_inventory, stack(new W().varint(slot), name, 1, component).buf()));
  const still = (then) => ({ view: { x: 0.5, y: 64, z: -2, yaw: 0, pitch: 15 }, tick: (t) => { if (t === 40) then(); } });
  const content = (sock, id, stacks) => {
    const w = new W().varint(id).varint(1).varint(stacks.length);
    for (const s of stacks) s ? stack(w, ...s) : w.varint(0);
    sock.write(frame(P.container_set_content, w.varint(0).buf()));
  };
  const open = (sock, id, menu, title) => sock.write(frame(P.open_screen, new W().varint(id).varint(idIn('menu', menu)).nbt(T(title)).buf()));
  const mob = (sock, id, type, x, y, z, yaw = 0, data = 0) => sock.write(frame(P.add_entity, new W().varint(id).uuid(id).varint(typeId(type)).f64(x).f64(y).f64(z).u8(0).i8(0).i8(angle(yaw)).i8(angle(yaw)).varint(data).buf()));
  const map = (sock) => {  // map 7: a bull's eye and two markers
    const w = new W().varint(7).u8(0).bool(false).bool(true).varint(2);
    w.varint(idIn('map_decoration_type', 'player')).i8(20).i8(20).i8(4).bool(false);
    w.varint(idIn('map_decoration_type', 'red_x')).i8(-60).i8(-60).i8(8).bool(false);
    const colors = Array.from({ length: 128 * 128 }, (_, i) => (Math.floor(Math.hypot((i % 128) - 64, Math.floor(i / 128) - 64) / 8) % 12 + 1) * 4 + 2);
    sock.write(frame(P.map_item_data, w.u8(128).u8(128).u8(0).u8(0).varint(colors.length).raw(colors).buf()));
  };
  const written = (w) => {  // written_book_content: the title and author, how often copied, the pages
    w.str('A Tale').bool(false).str('Someone').varint(0).varint(2);
    w.nbt(T('The first page of a book that the server opened.')).bool(false).nbt(T('The second.')).bool(false).bool(true);
  };

  table.sign_edit = (sock) => {
    server.set(sock, 0, 64, 2, 'oak_sign', { rotation: '8', waterlogged: 'false' });
    server.data(sock, 0, 64, 2, 'sign', { front_text: { messages: ['Old line', '', '', ''], color: 'black', has_glowing_text: false }, back_text: { messages: ['', '', '', ''] }, is_waxed: false });
    return still(() => sock.write(frame(P.open_sign_editor, new W().i64(packPos(0, 64, 2)).bool(true).buf())));
  };
  table.book = (sock) => { inHand(sock, 'written_book', ['written_book_content', written]); return still(() => sock.write(frame(P.open_book, new W().varint(0).buf()))); };
  table.lectern = (sock) => still(() => {
    open(sock, 3, 'lectern', 'Lectern');
    content(sock, 3, [['written_book', 1, ['written_book_content', written]]]);
    sock.write(frame(P.container_set_data, new W().varint(3).i16(0).i16(1).buf()));  // on its second page
  });
  table.horse = (sock) => {
    mob(sock, 300, 'donkey', 2, 64, 3, 180);
    return still(() => {
      sock.write(frame(P.mount_screen_open, new W().varint(4).varint(5).i32(300).buf()));
      content(sock, 4, [['saddle'], null, ['apple', 5], null, null, null, null, ['diamond', 3]]);
    });
  };
  table.crafter = (sock) => still(() => {
    open(sock, 5, 'crafter_3x3', 'Crafter');
    content(sock, 5, [['oak_planks', 4], null, null, ['oak_planks', 4]]);
    for (const [slot, off] of [[2, 1], [8, 1], [9, 1]]) sock.write(frame(P.container_set_data, new W().varint(5).i16(slot).i16(off).buf()));
  });
  table.map = (sock) => {
    inHand(sock, 'filled_map', ['map_id', (w) => w.varint(7)]);
    mob(sock, 301, 'item_frame', 0.5, 65.5, 2.97, 0, 2);
    server.set(sock, 0, 65, 3, 'stone');
    const w = new W().varint(301).u8(9).varint(7);
    stack(w, 'filled_map', 1, ['map_id', (v) => v.varint(7)]).u8(0xff);
    sock.write(frame(P.set_entity_data, w.buf()));
    map(sock);
    return { view: { x: 0.5, y: 64, z: 0, yaw: 0, pitch: 0 }, tick: () => {} };
  };
  table.recipes = (sock) => {
    // SlotDisplay: 0 empty, 4 an item, 5 a stack, 6 a tag
    const item = (w, n) => w.varint(idIn('slot_display', 'item')).varint(itemId(n));
    const tag = (w, n) => w.varint(idIn('slot_display', 'tag')).varint(0).str('minecraft:' + n);
    const result = (w, n, count) => w.varint(idIn('slot_display', 'item_stack')).varint(itemId(n)).varint(count).varint(0).varint(0);
    const shaped = (w, wide, high, cells, out, count) => {
      w.varint(1).varint(wide).varint(high).varint(cells.length);
      for (const c of cells) c === null ? w.varint(idIn('slot_display', 'empty')) : c[0] === '#' ? tag(w, c.slice(1)) : item(w, c);
      result(w, out, count);
      return item(w, 'crafting_table');
    };
    const list = [[2, 2, ['#planks', '#planks', '#planks', '#planks'], 'crafting_table', 1, 3], [1, 2, ['#planks', '#planks'], 'stick', 4, 3], [3, 3, ['#planks', '#planks', '#planks', null, 'stick', null, null, 'stick', null], 'wooden_pickaxe', 1, 2]];
    const w = new W().varint(list.length);
    list.forEach(([wide, high, cells, out, count, category], i) => { w.varint(i + 10); shaped(w, wide, high, cells, out, count).varint(0).varint(category).bool(false).u8(i === 2 ? 3 : 0); });
    sock.write(frame(P.recipe_book_settings, new W().bool(true).bool(false).bool(false).bool(false).bool(false).bool(false).bool(false).bool(false).buf()));
    sock.write(frame(P.recipe_book_add, w.bool(true).buf()));
    return still(() => {
      open(sock, 6, 'crafting', 'Crafting');
      content(sock, 6, [null]);
      setTimeout(() => sock.write(frame(P.place_ghost_recipe, shaped(new W().varint(6), 3, 3, list[2][2], 'wooden_pickaxe', 1).buf())), 1000);
    });
  };
  table.advancements = (sock) => {
    const w = new W().bool(true).varint(2);
    const entry = (id, parent, title, icon, frameKind, background, x) => {
      w.str('server:' + id).bool(!!parent);
      if (parent) w.str('server:' + parent);
      w.bool(true).nbt(T(title)).nbt(T('Do what ' + title + ' says'));
      w.varint(itemId(icon)).varint(1).varint(0).varint(0).varint(frameKind).i32((background ? 1 : 0) | 2);
      if (background) w.str('minecraft:gui/advancements/backgrounds/stone');
      w.varint(1).varint(1).str('done').bool(false).f32(x).f32(0);
    };
    entry('root', '', 'My Server', 'diamond', 0, true, 0);
    entry('first', 'root', 'First Steps', 'leather_boots', 2, false, 1);
    sock.write(frame(P.update_advancements, w.varint(0).varint(1).str('server:root').varint(1).str('done').bool(true).i64(0n).bool(true).buf()));
    return still(() => sock.write(frame(P.update_advancements, new W().bool(false).varint(0).varint(0).varint(1).str('server:first').varint(1).str('done').bool(true).i64(0n).bool(true).buf())));
  };
  // a led horse, one tied to a fence, a cart on its rails, a mob that is moved in steps
  table.leads = (sock) => {
    for (let x = -4; x <= 5; x++) server.set(sock, x, 64, 6, 'rail', { shape: 'east_west', waterlogged: 'false' });
    server.set(sock, 3, 64, 3, 'oak_fence');
    mob(sock, 310, 'horse', -2, 64, 3, 90), mob(sock, 311, 'pig', 1.5, 64, 4.5, 180), mob(sock, 312, 'leash_knot', 3.5, 64.375, 3.5), mob(sock, 313, 'minecart', -3.5, 64.0625, 6.5), mob(sock, 314, 'cow', -4, 64, 8, 0);
    sock.write(frame(P.set_entity_link, new W().i32(310).i32(200).buf())), sock.write(frame(P.set_entity_link, new W().i32(311).i32(312).buf()));
    return {
      view: { x: 0.5, y: 65, z: -2, yaw: 0, pitch: 15 },
      tick: (t) => {
        if (t % 3 === 0 && t < 120) {
          const w = new W().varint(313).varint(1).f64(-3.5 + t / 20).f64(64.0625).f64(6.5).f64(0.15).f64(0).f64(0).i8(0).i8(0).f32(1);
          sock.write(frame(P.move_minecart_along_track, w.buf()));
          sock.write(frame(P.move_entity_pos, new W().varint(314).varint((2 << 1) | 1).bool(false).varint(1).i16(300).i16(0).i16(0).varint(2).i16(600).i16(0).i16(0).buf()));
        }
      },
    };
  };
  // the off hand: a stick does nothing, so the pearl in the other hand is thrown (use_item with hand 1); then a snowball in the main hand (hand 0 only)
  table.offhand = (sock) => {
    inHand(sock, 'stick'), inHand(sock, 'ender_pearl', undefined, 40);
    return { view: { x: 0.5, y: 64, z: -2, yaw: 0, pitch: -20 }, tick: (t) => { if (t === 1200) console.log('a snowball in the main hand'), inHand(sock, 'snowball'); } };
  };
  // the border close by, a block someone else digs, a note block that plays and a pig that oinks
  table.edge = (sock) => {
    server.set(sock, -1, 64, 1, 'stone'), server.set(sock, 1, 64, 1, 'note_block');
    mob(sock, 320, 'pig', 3, 64, 3, 180);
    sock.write(frame(P.initialize_border, new W().f64(0).f64(0).f64(12).f64(12).varint(0).varint(29999984).varint(5).varint(15).buf()));
    return {
      view: { x: 0.5, y: 64, z: -2, yaw: 0, pitch: 15 },
      tick: (t) => {
        if (t % 20 === 0) sock.write(frame(P.block_destruction, new W().varint(320).i64(packPos(-1, 64, 1)).u8(7).buf()));
        if (t % 40 === 0) {
          sock.write(frame(P.block_event, new W().i64(packPos(1, 64, 1)).u8(0).u8(0).varint(idIn('block', 'note_block')).buf()));
          sock.write(frame(P.sound_entity, new W().varint(idIn('sound_event', 'entity.pig.ambient') + 1).varint(6).varint(320).f32(1).f32(1).i64(0).buf()));
        }
      },
    };
  };
  table.conduct = () => still(none);
  return table;
}
