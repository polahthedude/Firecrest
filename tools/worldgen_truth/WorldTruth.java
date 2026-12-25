// A world made by the game's own generator (the player's 26.4.1 client jar, offline, in a folder of its own), to compare Falcon's with
// (Falcon --compare-reference <world>). The world is the game's work: it stays out of the repository. world.py starts it.
//
// usage: WorldTruth <folder> <seed> <area>...     area: <overworld|the_nether|the_end>,<chunk x>,<chunk z>,<radius>,<terrain|features|full>
//        features: every third chunk only, so that no chunk has blocks from another one's features (those depend on which came first)
//        an area can name a biome in place of x,z: overworld,@ice_caves,2,terrain (the nearest one to 0,0), or a structure: overworld,@+igloo,1,full
import java.nio.file.Path;
import java.util.*;
import com.mojang.serialization.Lifecycle;
import net.minecraft.commands.Commands;
import net.minecraft.core.*;
import net.minecraft.core.registries.Registries;
import net.minecraft.gametest.framework.GameTestServer;
import net.minecraft.resources.*;
import net.minecraft.server.*;
import net.minecraft.server.level.ServerLevel;
import net.minecraft.server.packs.repository.*;
import net.minecraft.server.permissions.LevelBasedPermissionSet;
import net.minecraft.util.Util;
import net.minecraft.world.flag.FeatureFlags;
import net.minecraft.world.level.*;
import net.minecraft.world.level.chunk.status.ChunkStatus;
import net.minecraft.world.level.dimension.LevelStem;
import net.minecraft.world.level.levelgen.*;
import net.minecraft.world.level.levelgen.presets.WorldPresets;
import net.minecraft.world.level.storage.*;

public class WorldTruth {
    public static void main(String[] args) throws Throwable {
        net.minecraft.SharedConstants.tryDetectVersion();
        Bootstrap.bootStrap();
        final var access = LevelStorageSource.createDefault(Path.of(args[0])).createAccess("world");
        final PackRepository packs = ServerPacksSource.createPackRepository(access);
        packs.reload();
        final var data = new WorldDataConfiguration(new DataPackConfig(List.of("vanilla"), List.of()), FeatureFlags.DEFAULT_FLAGS);
        final var settings = new LevelSettings("Truth", GameType.CREATIVE, LevelSettings.DifficultySettings.DEFAULT, true, data);
        final var config = new WorldLoader.InitConfig(new WorldLoader.PackConfig(packs, data, false, true), Commands.CommandSelection.DEDICATED, LevelBasedPermissionSet.OWNER);
        final WorldStem stem = Util.<WorldStem>blockUntilDone(executor -> WorldLoader.load(config, context -> {
            final Registry<LevelStem> none = new MappedRegistry<>(Registries.LEVEL_STEM, Lifecycle.stable()).freeze();
            final var dimensions = context.datapackWorldRegistries().lookupOrThrow(Registries.WORLD_PRESET).getOrThrow(WorldPresets.NORMAL).value().createWorldDimensions();
            final var complete = dimensions.bake(none);
            return new WorldLoader.DataLoadOutput<>(new LevelDataAndDimensions.WorldDataAndGenSettings(
                new PrimaryLevelData(settings, complete.specialWorldProperty(), complete.lifecycle()),
                new WorldGenSettings(new WorldOptions(Long.parseLong(args[1]), true, false), dimensions)), complete.dimensionsRegistryAccess());
        }, WorldStem::new, Util.backgroundExecutor(), executor)).get();
        final var make = GameTestServer.class.getDeclaredConstructors()[0];
        make.setAccessible(true);
        final var server = (GameTestServer) make.newInstance(Thread.currentThread(), access, packs, stem, Optional.empty(), false, 1);
        final var init = GameTestServer.class.getDeclaredMethod("initServer");
        init.setAccessible(true);
        init.invoke(server);
        final var save = net.minecraft.server.level.ChunkMap.class.getDeclaredMethod("save", net.minecraft.world.level.chunk.ChunkAccess.class);
        save.setAccessible(true);
        for (int i = 2; i < args.length; ++i) {
            final String[] a = args[i].split(",");
            final ServerLevel level = server.getLevel(ResourceKey.create(Registries.DIMENSION, Identifier.withDefaultNamespace(a[0])));
            final int from = a[1].startsWith("@") ? 2 : 3;
            int cx, cz;
            if (from == 2 && a[1].startsWith("@+")) {
                final var structure = level.registryAccess().lookupOrThrow(Registries.STRUCTURE).getOrThrow(ResourceKey.create(Registries.STRUCTURE, Identifier.withDefaultNamespace(a[1].substring(2))));
                final BlockPos at = level.findNearestMapStructure(HolderSet.direct(structure), BlockPos.ZERO, 200, false);
                if (at == null) throw new IllegalStateException("no " + a[1]);
                System.out.println(a[1] + " at " + at.toShortString());
                cx = at.getX() >> 4;
                cz = at.getZ() >> 4;
            } else if (from == 2) {
                final var at = level.findClosestBiome3d(b -> b.is(Identifier.withDefaultNamespace(a[1].substring(1))), BlockPos.ZERO, 6400, 32, 32);
                if (at == null) throw new IllegalStateException("no " + a[1]);
                System.out.println(a[1] + " at " + at.getFirst().toShortString());
                cx = at.getFirst().getX() >> 4;
                cz = at.getFirst().getZ() >> 4;
            } else {
                cx = Integer.parseInt(a[1]);
                cz = Integer.parseInt(a[2]);
            }
            final int r = Integer.parseInt(a[from]);
            final long start = System.nanoTime();
            final boolean full = a[from + 1].equals("full");
            final ChunkStatus status = full ? ChunkStatus.FULL : a[from + 1].equals("features") ? ChunkStatus.FEATURES : ChunkStatus.TERRAIN;
            final int step = status == ChunkStatus.FEATURES ? 3 : 1;
            for (int z = -r; z <= r; ++z) {
                for (int x = -r; x <= r; ++x) {
                    final var chunk = level.getChunkSource().getChunk(cx + x * step, cz + z * step, status, true);
                    if (!full) save.invoke(level.getChunkSource().chunkMap, chunk);  // (saving the world passes over a chunk nobody could have seen)
                }
            }
            System.out.printf("area %s %d,%d radius %d %s: %.1f s%n", a[0], cx, cz, r, a[from + 1], (System.nanoTime() - start) / 1e9);
        }
        server.saveEverything(true, true, true);
        System.out.println("saved");
        System.out.flush();
        Runtime.getRuntime().halt(0);
    }
}
