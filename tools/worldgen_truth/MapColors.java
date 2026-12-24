// The map colour of every block state (BlockState.getMapColor), which the game keeps in code, not data: written as text for Falcon's maps.
// Lines: "colors c0 c1 ... c63" (MapColor.col by id, 0xRRGGBB), then "minecraft:stone 11" for a block whose states all share a colour, or
// "minecraft:oak_log[axis=x] 12" per state when they differ. The output is the game's data: it goes to the game data folder, not the repository.
//
// usage (tools/worldgen_truth/map_colors.ps1 does this):
//   javac -cp <26.4.1.jar;libraries> -d <out> MapColors.java
//   java  -cp <out;26.4.1.jar;libraries> MapColors <data folder>/map-colors.txt
import java.io.FileOutputStream;
import java.io.OutputStreamWriter;
import java.io.PrintWriter;
import java.nio.charset.StandardCharsets;
import java.util.ArrayList;
import java.util.List;
import java.util.stream.Collectors;

import net.minecraft.SharedConstants;
import net.minecraft.core.BlockPos;
import net.minecraft.core.registries.BuiltInRegistries;
import net.minecraft.server.Bootstrap;
import net.minecraft.world.level.EmptyBlockGetter;
import net.minecraft.world.level.block.Block;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.block.state.properties.Property;
import net.minecraft.world.level.material.MapColor;

public final class MapColors {
    static <T extends Comparable<T>> String valueName(BlockState state, Property<T> p) { return p.getName(state.getValue(p)); }

    public static void main(String[] args) throws Exception {
        SharedConstants.tryDetectVersion();
        Bootstrap.bootStrap();
        try (PrintWriter out = new PrintWriter(new OutputStreamWriter(new FileOutputStream(args[0]), StandardCharsets.UTF_8))) {
            StringBuilder colors = new StringBuilder("colors");
            for (int i = 0; i < 64; ++i) colors.append(' ').append(Integer.toHexString(MapColor.byId(i).col));
            out.println(colors);
            for (Block block : BuiltInRegistries.BLOCK) {
                final String name = BuiltInRegistries.BLOCK.getKey(block).toString();
                final List<BlockState> states = block.getStateDefinition().getPossibleStates();
                final List<Integer> ids = new ArrayList<>();
                for (BlockState s : states) ids.add(s.getMapColor(EmptyBlockGetter.INSTANCE, BlockPos.ZERO).id);
                if (ids.stream().distinct().count() == 1) {
                    out.println(name + " " + ids.get(0));
                    continue;
                }
                for (int i = 0; i < states.size(); ++i) {
                    final BlockState s = states.get(i);
                    final String props = s.getProperties().stream().map(p -> p.getName() + "=" + valueName(s, p)).collect(Collectors.joining(","));
                    out.println(name + "[" + props + "] " + ids.get(i));
                }
            }
        }
    }
}
