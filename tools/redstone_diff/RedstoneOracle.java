// Runs redstone circuits in the game's own server code (the player's 26.4.1 client jar, offline, no world of the player's) and prints every block
// after every tick. diff.py starts it. Input: "machine <chunk x> <chunk z>", then "set x y z <state>", "pull x y z" (a lever), "tick <n>".
import java.io.*;
import java.lang.invoke.*;
import java.lang.reflect.*;
import java.nio.file.*;
import java.util.*;
import java.util.function.*;
import net.minecraft.core.*;
import net.minecraft.core.registries.*;
import net.minecraft.commands.arguments.blocks.BlockStateParser;
import net.minecraft.gametest.framework.GameTestServer;
import net.minecraft.server.*;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.server.packs.repository.ServerPacksSource;
import net.minecraft.world.level.ChunkPos;
import net.minecraft.world.level.block.*;
import net.minecraft.world.level.block.entity.ComparatorBlockEntity;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.gamerules.GameRules;
import net.minecraft.world.level.storage.LevelStorageSource;

public class RedstoneOracle {
    record Step(int at, String[] words) {}
    record Machine(int cx, int cz, List<Step> steps) {}
    static final int Y0 = 60, Y1 = 68;

    public static void main(String[] args) throws Throwable {
        final PrintStream out = new PrintStream(new BufferedOutputStream(new FileOutputStream(args[1])), false, "UTF-8");
        final List<Machine> machines = new ArrayList<>();
        int at = 0, last = 0;
        for (String line : Files.readAllLines(Path.of(args[0]))) {
            final String[] w = line.trim().split(" ");
            if (w[0].equals("machine")) {
                machines.add(new Machine(Integer.parseInt(w[1]), Integer.parseInt(w[2]), new ArrayList<>()));
                at = 0;
            } else if (w[0].equals("tick")) {
                at += Integer.parseInt(w[1]);
                last = Math.max(last, at);
            } else if (w.length > 1) {
                machines.get(machines.size() - 1).steps().add(new Step(at, w));
            }
        }
        net.minecraft.SharedConstants.tryDetectVersion();
        Bootstrap.bootStrap();
        final var access = LevelStorageSource.createDefault(Path.of(args[2])).createAccess("redstone");
        final var server = GameTestServer.create(Thread.currentThread(), access, ServerPacksSource.createPackRepository(access), Optional.empty(), false, 1);
        final Method init = GameTestServer.class.getDeclaredMethod("initServer");
        init.setAccessible(true);
        init.invoke(server);
        final ServerLevel level = server.overworld();
        final GameRules rules = level.getGameRules();
        rules.set(GameRules.RANDOM_TICK_SPEED, 0, server);
        rules.set(GameRules.BLOCK_DROPS, false, server);
        rules.set(GameRules.ADVANCE_TIME, false, server);
        for (Machine m : machines) {
            for (int dx = -1; dx <= 1; ++dx) for (int dz = -1; dz <= 1; ++dz) level.setChunkForced(m.cx() + dx, m.cz() + dz, true);
        }
        final Field due = MinecraftServer.class.getDeclaredField("nextTickTimeNanos");
        due.setAccessible(true);
        due.setLong(server, Long.MAX_VALUE);  // (it always has time: the chunks' own work runs only then)
        final var tick = MethodHandles.privateLookupIn(GameTestServer.class, MethodHandles.lookup())
            .findSpecial(MinecraftServer.class, "tickServer", MethodType.methodType(void.class, BooleanSupplier.class), GameTestServer.class);
        final BooleanSupplier time = () -> true;
        final Method poll = Class.forName("net.minecraft.util.thread.BlockableEventLoop").getDeclaredMethod("runAllTasks");
        poll.setAccessible(true);
        // (delayed ticks wait for a chunk's entities, which never come in here: there are none, so they are marked as come)
        final Field manager = ServerLevel.class.getDeclaredField("entityManager");
        manager.setAccessible(true);
        final Field statuses = manager.getType().getDeclaredField("chunkLoadStatuses");
        statuses.setAccessible(true);
        final Object loaded = Class.forName("net.minecraft.world.level.entity.PersistentEntitySectionManager$ChunkLoadStatus").getEnumConstants()[2];
        final Runnable markLoaded = () -> {
            try {
                @SuppressWarnings("unchecked") final var map = (Map<Long, Object>) statuses.get(manager.get(level));
                for (Machine m : machines) for (int dx = -1; dx <= 1; ++dx) for (int dz = -1; dz <= 1; ++dz) map.put(ChunkPos.pack(m.cx() + dx, m.cz() + dz), loaded);
            } catch (IllegalAccessException e) {
                throw new RuntimeException(e);
            }
        };
        final Predicate<Machine> runs = m -> level.isPositionTickingWithEntitiesLoaded(ChunkPos.pack(m.cx(), m.cz()));  // (no circuit leaves its chunk)
        for (int i = 0; i < 2000 && !machines.stream().allMatch(runs); ++i) {
            tick.invoke(server, time);
            poll.invoke(server);
            markLoaded.run();
            Thread.sleep(5);
        }
        final var blocks = BuiltInRegistries.BLOCK;
        final BlockState stone = Blocks.STONE.defaultBlockState();
        for (Machine m : machines) {
            for (int i = 0; i < 256; ++i) level.setBlock(new BlockPos(m.cx() * 16 + i % 16, Y0, m.cz() * 16 + i / 16), stone, 2);
        }
        if (!machines.stream().allMatch(runs)) throw new IllegalStateException(machines.stream().filter(runs.negate()).count() + " circuits do not tick");
        final int[] next = new int[machines.size()];
        final List<Map<BlockPos, String>> shown = new ArrayList<>();
        for (Machine m : machines) shown.add(new HashMap<>());
        for (int t = 0; t <= last; ++t) {
            if (t > 0) {
                tick.invoke(server, time);
                poll.invoke(server);
            }
            for (int phase = 0; phase < 2; ++phase) {  // (as the tick left it, then as the hand left it)
                for (int k = 0; k < machines.size(); ++k) {
                    final Machine m = machines.get(k);
                    if (phase == 1) {
                        boolean any = false;
                        for (; next[k] < m.steps().size() && m.steps().get(next[k]).at() == t; ++next[k]) {
                            final String[] w = m.steps().get(next[k]).words();
                            final BlockPos p = new BlockPos(Integer.parseInt(w[1]), Integer.parseInt(w[2]), Integer.parseInt(w[3]));
                            final BlockState now = level.getBlockState(p);
                            if (w[0].equals("set")) {  // (as a hand puts it: joined to what is round it, and only where it can stand)
                                BlockState put = BlockStateParser.parseForBlock(blocks, w[4], false).blockState();
                                final Block kind = put.getBlock();
                                if (!(kind instanceof ObserverBlock || kind instanceof DoorBlock)) put = Block.updateFromNeighbourShapes(put, level, p);
                                if (kind instanceof RedstoneLampBlock) put = put.setValue(RedstoneLampBlock.LIT, level.hasNeighborSignal(p));
                                if (kind instanceof TrapDoorBlock) put = put.setValue(TrapDoorBlock.OPEN, level.hasNeighborSignal(p)).setValue(TrapDoorBlock.POWERED, level.hasNeighborSignal(p));
                                if (kind instanceof FenceGateBlock) put = put.setValue(FenceGateBlock.OPEN, level.hasNeighborSignal(p)).setValue(FenceGateBlock.POWERED, level.hasNeighborSignal(p));
                                if (!level.getBlockState(p).is(kind) && put.isAir() == w[4].equals("air") && put.canSurvive(level, p) && level.setBlock(p, put, 3) && level.getBlockState(p).is(kind)) {
                                    kind.setPlacedBy(level, p, level.getBlockState(p), null, net.minecraft.world.item.ItemStack.EMPTY);
                                }
                            }
                            else if (now.getBlock() instanceof LeverBlock lever) lever.pull(now, level, p, null);
                            else if (now.getBlock() instanceof ButtonBlock button) { if (!now.getValue(ButtonBlock.POWERED)) button.press(now, level, p, null); }
                            else if (now.getBlock() instanceof RepeaterBlock) level.setBlock(p, now.cycle(RepeaterBlock.DELAY), 3);
                            any = true;
                        }
                        if (!any) continue;
                    }
                    final StringBuilder line = new StringBuilder();
                    for (int y = Y0; y <= Y1; ++y) for (int z = 0; z < 16; ++z) for (int x = 0; x < 16; ++x) {
                        final BlockPos p = new BlockPos(m.cx() * 16 + x, y, m.cz() * 16 + z);
                        final BlockState s = level.getBlockState(p);
                        String text = s.isAir() ? "air" : BlockStateParser.serialize(s).replace("minecraft:", "");
                        if (level.getBlockEntity(p) instanceof ComparatorBlockEntity c) text += "=" + c.getOutputSignal();
                        if (text.equals(shown.get(k).getOrDefault(p, y == Y0 ? "stone" : "air"))) continue;
                        shown.get(k).put(p, text);
                        line.append(' ').append(p.getX()).append(',').append(y).append(',').append(p.getZ()).append(':').append(text);
                    }
                    if (line.length() > 0) out.println(k + " " + t + (phase == 0 ? "t" : "h") + line);
                }
            }
        }
        out.close();
        Runtime.getRuntime().halt(0);  // (nothing of it is kept)
    }
}
