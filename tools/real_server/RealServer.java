// The game's own server code (the player's 26.4.1 client jar), on this machine alone and without sign-in, to try Falcon against: a flat empty world made
// anew each time. run.py starts it. Every line it is given is a server command; "pack <url> <sha1 or -> <required>" offers everyone a resource pack,
// "unpack" takes them all off, "ghost" shows everyone the elder guardian, "follow <sound> <type>" plays a sound that goes with each entity of a type,
// "links" gives two server links, "transient <x> <y> <z> <block>" a block that is only shown, "send <host> <port>" sends everyone on to another server,
// "stop" ends it. It prints "ready" once players can join, and what the clients answer about packs.
import com.mojang.authlib.minecraft.SessionService;
import com.mojang.authlib.services.ProfileResult;
import java.io.*;
import java.lang.invoke.*;
import java.lang.reflect.*;
import java.net.InetAddress;
import java.nio.file.*;
import java.util.*;
import java.util.concurrent.ConcurrentLinkedQueue;
import java.util.function.BooleanSupplier;
import net.minecraft.gametest.framework.GameTestServer;
import net.minecraft.network.chat.Component;
import net.minecraft.network.protocol.common.*;
import net.minecraft.network.protocol.game.ClientboundGameEventPacket;
import net.minecraft.server.*;
import net.minecraft.server.packs.repository.ServerPacksSource;
import net.minecraft.world.level.storage.LevelStorageSource;

public class RealServer {
    public static void main(String[] args) throws Throwable {
        net.minecraft.SharedConstants.tryDetectVersion();
        Bootstrap.bootStrap();
        final var access = LevelStorageSource.createDefault(Path.of(args[0])).createAccess("world");
        final var server = GameTestServer.create(Thread.currentThread(), access, ServerPacksSource.createPackRepository(access), Optional.empty(), false, 1);
        final Method init = GameTestServer.class.getDeclaredMethod("initServer");
        init.setAccessible(true);
        init.invoke(server);
        final boolean online = args.length > 2 && args[2].equals("online");
        server.setUsesAuthentication(online);
        if (online) {  // the encrypted login of a server in online mode, with something in place of the account service that believes everyone and asks nobody
            final var believes = (SessionService) Proxy.newProxyInstance(RealServer.class.getClassLoader(), new Class<?>[] {SessionService.class}, (self, method, a) -> {
                if (!method.getName().equals("hasJoinedServer")) return null;
                System.out.println("login of " + a[0] + " with session hash " + a[1]);
                return new ProfileResult(net.minecraft.core.UUIDUtil.createOfflineProfile((String) a[0]));
            });
            final Field services = MinecraftServer.class.getDeclaredField("services");
            services.setAccessible(true);
            final var none = server.services();
            services.set(server, new Services(believes, none.servicesKeySet(), none.profileRepository(), none.nameToIdCache(), none.profileResolver()));
        }
        org.apache.logging.log4j.core.config.Configurator.setLevel("net.minecraft.server.MinecraftServer", org.apache.logging.log4j.Level.DEBUG);  // (it says what a dialog answered)
        server.getConnection().startTcpServerListener(InetAddress.getLoopbackAddress(), Integer.parseInt(args[1]));
        final Field due = MinecraftServer.class.getDeclaredField("nextTickTimeNanos");
        due.setAccessible(true);
        final Field late = MinecraftServer.class.getDeclaredField("delayedTasksMaxNextTickTimeNanos");  // (without it the chunks' own work stops for good)
        late.setAccessible(true);
        final var tick = MethodHandles.privateLookupIn(GameTestServer.class, MethodHandles.lookup())
            .findSpecial(MinecraftServer.class, "tickServer", MethodType.methodType(void.class, BooleanSupplier.class), GameTestServer.class);
        final Method poll = Class.forName("net.minecraft.util.thread.BlockableEventLoop").getDeclaredMethod("runAllTasks");
        poll.setAccessible(true);
        final var lines = new ConcurrentLinkedQueue<String>();
        final Thread reader = new Thread(() -> {
            try (var in = new BufferedReader(new InputStreamReader(System.in))) {
                for (String line; (line = in.readLine()) != null;) lines.add(line);
            } catch (IOException e) {
                // (the starter is gone)
            }
            lines.add("stop");
        });
        reader.setDaemon(true);
        reader.start();
        System.out.println("ready");
        for (long next = System.nanoTime();;) {
            for (String line; (line = lines.poll()) != null;) {
                final String[] w = line.trim().split(" ");
                if (w[0].equals("stop")) Runtime.getRuntime().halt(0);
                if (w[0].equals("pack")) {
                    final UUID id = UUID.nameUUIDFromBytes(w[1].getBytes());
                    server.getPlayerList().broadcastAll(new ClientboundResourcePackPushPacket(id, w[1], w[2].equals("-") ? "" : w[2], Boolean.parseBoolean(w[3]), Optional.of(Component.literal("A test pack"))));
                } else if (w[0].equals("unpack")) {
                    server.getPlayerList().broadcastAll(new ClientboundResourcePackPopPacket(Optional.empty()));
                } else if (w[0].equals("ghost")) {
                    server.getPlayerList().broadcastAll(new ClientboundGameEventPacket(ClientboundGameEventPacket.GUARDIAN_ELDER_EFFECT, 1.0F));
                } else if (w[0].equals("links")) {
                    server.getPlayerList().broadcastAll(new ClientboundServerLinksPacket(new ServerLinks(List.of(ServerLinks.KnownLinkType.WEBSITE.create(java.net.URI.create("https://example.org/")),
                        ServerLinks.Entry.custom(Component.literal("Our map"), java.net.URI.create("https://example.org/map")))).untrust()));
                } else if (w[0].equals("transient")) {
                    final var block = net.minecraft.core.registries.BuiltInRegistries.BLOCK.getValue(net.minecraft.resources.Identifier.parse(w[4]));
                    server.getPlayerList().broadcastAll(new net.minecraft.network.protocol.game.ClientboundAddTransientBlockPacket(
                        new net.minecraft.core.BlockPos(Integer.parseInt(w[1]), Integer.parseInt(w[2]), Integer.parseInt(w[3])), block.defaultBlockState()));
                } else if (w[0].equals("send")) {
                    server.getPlayerList().broadcastAll(new ClientboundTransferPacket(w[1], Integer.parseInt(w[2]), Map.of()));
                } else if (w[0].equals("follow")) {
                    final var sound = net.minecraft.sounds.SoundEvent.createVariableRangeEvent(net.minecraft.resources.Identifier.parse(w[1]));
                    for (var e : server.overworld().getAllEntities()) {
                        if (net.minecraft.core.registries.BuiltInRegistries.ENTITY_TYPE.getKey(e.getType()).getPath().equals(w[2]))
                            server.overworld().playSound(null, e, sound, net.minecraft.sounds.SoundSource.NEUTRAL, 1.0F, 1.0F);
                    }
                } else if (!line.isBlank()) {
                    server.getCommands().performPrefixedCommand(server.createCommandSourceStack(), line);
                }
            }
            due.setLong(server, Long.MAX_VALUE);
            late.setLong(server, Long.MAX_VALUE);
            server.packetProcessor().processQueuedPackets();
            tick.invoke(server, (BooleanSupplier) () -> true);
            next += 50_000_000L;
            do {
                poll.invoke(server);
                Thread.sleep(2);
            } while (System.nanoTime() < next);
            if (System.nanoTime() - next > 1_000_000_000L) next = System.nanoTime();
        }
    }
}
