// Makes the tables Firecrest reads (block and item facts, shapes, models) from the player's own Minecraft, on the player's PC: Firecrest Builder starts it
// with the game's own Java, the game's .jar and its libraries. The game keeps these things in code, not in files, so its own classes are asked.
// Nothing of the game is in here, and what it writes is the player's: never published.
//
// usage: GameTables <empty folder for the tables>
//
// The game's own reports (net.minecraft.data.Main) give the registries, commands, item components and biome parameters; the rest is asked below.
import com.google.gson.JsonParser;
import com.google.gson.stream.JsonWriter;
import java.io.*;
import java.lang.reflect.*;
import java.nio.charset.StandardCharsets;
import java.nio.file.*;
import java.util.*;
import net.minecraft.client.model.geom.*;
import net.minecraft.commands.Commands;
import net.minecraft.core.*;
import net.minecraft.core.registries.*;
import net.minecraft.nbt.*;
import net.minecraft.resources.*;
import net.minecraft.server.*;
import net.minecraft.server.packs.repository.*;
import net.minecraft.server.permissions.LevelBasedPermissionSet;
import net.minecraft.util.Util;
import net.minecraft.world.entity.*;
import net.minecraft.world.entity.ai.attributes.*;
import net.minecraft.world.flag.FeatureFlags;
import net.minecraft.world.item.*;
import net.minecraft.world.level.*;
import net.minecraft.world.level.block.*;
import net.minecraft.world.level.block.state.BlockState;
import net.minecraft.world.level.material.MapColor;
import net.minecraft.world.phys.shapes.*;

public class GameTables {
    static final PrintStream say = System.out;  // (the game sends System.out to its log once it is started)
    static Path out;
    static HolderLookup.Provider registries;
    static List<BlockState> states = new ArrayList<>();
    static final BlockPos ZERO = BlockPos.ZERO;
    static final BlockGetter NOWHERE = EmptyBlockGetter.INSTANCE;

    interface Body { void write(JsonWriter w) throws Exception; }

    static void json(String name, Body body) throws Exception {
        final Path file = out.resolve(name);
        Files.createDirectories(file.getParent());
        try (var w = new JsonWriter(new BufferedWriter(new OutputStreamWriter(Files.newOutputStream(file), StandardCharsets.UTF_8), 1 << 16))) {
            w.setHtmlSafe(false);
            body.write(w);
        }
        say.println(name);
    }

    static Object field(Class<?> in, Object of, String name) throws Exception {
        final Field f = in.getDeclaredField(name);
        f.setAccessible(true);
        return f.get(of);
    }

    static String id(Block b) { return BuiltInRegistries.BLOCK.getKey(b).toString(); }

    static void strings(JsonWriter w, String name, Iterable<String> all) throws IOException {
        w.name(name).beginArray();
        for (String s : all) w.value(s);
        w.endArray();
    }

    public static void main(String[] args) {
        int failed = 0;
        try {
            make(Path.of(args[0]).toAbsolutePath());
            say.println("done");
        } catch (Throwable e) {
            e.printStackTrace(say);
            failed = 1;
        }
        say.flush();
        Runtime.getRuntime().halt(failed);  // (the game's worker threads would keep it open)
    }

    static void make(Path folder) throws Throwable {
        out = folder;
        net.minecraft.SharedConstants.tryDetectVersion();
        Bootstrap.bootStrap();
        load();
        for (BlockState s : Block.BLOCK_STATE_REGISTRY) states.add(s);
        blocks();
        behaviours();
        structureBlocks();
        shapes();
        mapColors();
        attributes();
        names();
        models();
        creative();
        final Path reports = out.resolve("reports.tmp");  // (last: the report tool shuts the game's worker threads down)
        remove(reports);
        net.minecraft.data.Main.main(new String[] {"--reports", "--output", reports.toString()});
        final var over = StandardCopyOption.REPLACE_EXISTING;
        for (String n : new String[] {"registries", "commands"}) Files.move(reports.resolve("reports/" + n + ".json"), out.resolve(n + ".json"), over);
        Files.createDirectories(out.resolve("biome-parameters"));
        for (String n : new String[] {"overworld", "nether"}) Files.move(reports.resolve("reports/biome_parameters/minecraft/" + n + ".json"), out.resolve("biome-parameters/" + n + ".json"), over);
        items(reports.resolve("reports/minecraft/components/item"));
        remove(reports);
    }

    static void remove(Path folder) throws IOException {
        if (!Files.exists(folder)) return;
        try (var all = Files.walk(folder)) {
            for (Path p : all.sorted(Comparator.reverseOrder()).toList()) Files.delete(p);
        }
    }

    // The game's data as a server has it: tags, enchantments, sounds of blocks ...
    static void load() throws Throwable {
        final PackRepository packs = new PackRepository(new ServerPacksSource(new net.minecraft.world.level.validation.DirectoryValidator(p -> true)));
        packs.reload();
        final var data = new WorldDataConfiguration(new DataPackConfig(List.of("vanilla"), List.of()), FeatureFlags.DEFAULT_FLAGS);
        final var config = new WorldLoader.InitConfig(new WorldLoader.PackConfig(packs, data, false, true), Commands.CommandSelection.INTEGRATED, LevelBasedPermissionSet.OWNER);
        registries = Util.<HolderLookup.Provider>blockUntilDone(executor -> WorldLoader.load(config,
            context -> new WorldLoader.DataLoadOutput<>(0, RegistryAccess.EMPTY),
            (resources, server, layers, none) -> {
                server.updateComponentsAndStaticRegistryTags();
                return (HolderLookup.Provider) layers.compositeAccess();
            }, Util.backgroundExecutor(), executor)).get();
    }

    static void items(Path folder) throws Exception {
        json("items.json", w -> {
            w.beginObject();
            try (var all = Files.list(folder)) {
                for (Path p : all.sorted().toList()) {
                    try (var in = Files.newBufferedReader(p)) {
                        w.name("minecraft:" + p.getFileName().toString().replace(".json", "")).jsonValue(JsonParser.parseReader(in).getAsJsonObject().get("components").toString());
                    }
                }
            }
            w.endObject();
        });
    }

    static void boxes(JsonWriter w, VoxelShape shape, boolean edges) throws IOException {
        final List<double[]> all = new ArrayList<>();
        final Shapes.DoubleLineConsumer add = (a, b, c, d, e, f) -> all.add(new double[] {a, b, c, d, e, f});
        if (edges) shape.forAllEdges(add);
        else shape.forAllBoxes(add);
        w.beginArray();
        for (double[] one : all) {
            w.beginArray();
            for (double v : one) w.value(v);
            w.endArray();
        }
        w.endArray();
    }

    static boolean moves(BlockState s) {
        for (int x = 1; x < 9; ++x) if (!s.getShape(NOWHERE, ZERO).bounds().equals(s.getShape(NOWHERE, new BlockPos(x, 0, 7 * x)).bounds())) return true;
        return false;
    }

    @SuppressWarnings({"unchecked", "rawtypes"})
    static void blocks() throws Exception {
        json("model-states.json", w -> {
            w.beginObject();
            for (Block b : BuiltInRegistries.BLOCK) {
                final var definition = b.getStateDefinition();
                w.name(id(b)).beginObject().name("schema").beginObject();
                for (var p : definition.getProperties()) {
                    w.name(p.getName()).beginObject();
                    strings(w, "named", p.getPossibleValues().stream().map(v -> ((net.minecraft.world.level.block.state.properties.Property) p).getName((Comparable) v)).sorted().toList());
                    w.endObject();
                }
                w.endObject().name("states").beginArray();
                for (BlockState s : definition.getPossibleStates()) {
                    w.beginObject();
                    for (var p : definition.getProperties()) w.name(p.getName()).value(((net.minecraft.world.level.block.state.properties.Property) p).getName((Comparable) s.getValue(p)));
                    w.endObject();
                }
                w.endArray().endObject();
            }
            w.endObject();
        });
        json("facts.json", w -> {
            w.beginObject().name("defaults").beginObject();
            for (Block b : BuiltInRegistries.BLOCK) w.name(id(b)).value(Block.getId(b.defaultBlockState()));
            w.endObject().endObject();
        });
        final var sounds = registries.lookupOrThrow(Registries.BLOCK_SOUND_SET);
        json("gameplay-facts.json", w -> {
            w.beginObject().name("states").beginArray();
            for (BlockState s : states) {
                final Block b = s.getBlock();
                w.beginObject().name("id").value(Block.getId(s));
                w.name("emission").value(s.getLightEmission()).name("dampening").value(s.getLightDampening()).name("skylight_down").value(s.propagatesSkylightDown());
                w.name("shape_occlusion").value(s.useShapeForLightOcclusion()).name("can_occlude").value(s.canOcclude()).name("solid_render").value(s.isSolidRender());
                w.name("hardness").value(s.getDestroySpeed(NOWHERE, ZERO)).name("requires_tool").value(s.requiresCorrectToolForDrops()).name("replaceable").value(s.canBeReplaced());
                w.name("random_ticks").value(s.isRandomlyTicking()).name("block_entity").value(s.hasBlockEntity()).name("render_shape").value(s.getRenderShape().name());
                w.name("liquid").value(s.liquid()).name("ignited_by_lava").value(s.ignitedByLava()).name("push").value(s.getPistonPushReaction().name()).name("offset").value(s.hasOffsetFunction());
                w.name("full_collision").value(s.isCollisionShapeFullBlock(NOWHERE, ZERO)).name("map_color").value(s.getMapColor(NOWHERE, ZERO).col);
                VoxelShape outline = s.getShape(NOWHERE, ZERO);
                if (s.hasOffsetFunction() && moves(s)) {  // (a flower's outline goes with where it is put: the middle one here)
                    final var by = s.getOffset(ZERO);
                    outline = outline.move(-by.x, -by.y, -by.z);
                }
                w.name("outline");
                boxes(w, outline, false);
                w.name("outline_edges");
                boxes(w, outline, true);
                w.name("friction").value(b.getFriction()).name("speed_factor").value(b.getSpeedFactor()).name("jump_factor").value(b.getJumpFactor());
                w.name("explosion_resistance").value(b.getExplosionResistance()).name("item").value(BuiltInRegistries.ITEM.getKey(b.asItem()).toString());
                final var set = s.getSounds().map(k -> sounds.getOrThrow(k).value()).orElse(net.minecraft.world.level.block.sounds.BlockSoundSet.EMPTY);
                w.name("sound").beginObject().name("volume").value(set.volume()).name("pitch").value(set.pitch());
                w.name("step").beginObject().name("id").value(set.stepSound().map(e -> e.value().location().toString()).orElse("minecraft:intentionally_empty")).endObject().endObject();
                w.endObject();
            }
            w.endArray().endObject();
        });
    }

    static void behaviours() throws Exception {
        json("block-behaviours.json", w -> {
            w.beginObject().name("blocks").beginArray();
            for (Block b : BuiltInRegistries.BLOCK) {
                final List<String> classes = new ArrayList<>(), interfaces = new ArrayList<>();
                for (Class<?> c = b.getClass(); c != Block.class.getSuperclass(); c = c.getSuperclass()) {
                    if (!c.getSimpleName().isEmpty()) classes.add(c.getSimpleName());
                    for (Class<?> i : c.getInterfaces()) if (!interfaces.contains(i.getSimpleName())) interfaces.add(i.getSimpleName());
                }
                w.beginObject().name("name").value(id(b));
                strings(w, "class", classes);
                strings(w, "interfaces", interfaces);
                w.name("fields").beginObject();
                if (b instanceof ConcretePowderBlock) w.name("concrete").value(id((Block) field(ConcretePowderBlock.class, b, "concrete")));
                if (b instanceof FireBlock) {
                    for (String odds : new String[] {"igniteOdds", "burnOdds"}) {
                        w.name(odds).beginObject();
                        for (var e : ((Map<?, ?>) field(FireBlock.class, b, odds)).entrySet()) w.name(id((Block) e.getKey())).value((Integer) e.getValue());
                        w.endObject();
                    }
                }
                w.endObject().endObject();
            }
            // A state: the faces that hold things up (in Direction's order), for each of three kinds of hold; what it is (1 solid, 4 conducts redstone, 8 gives a signal, 16 read by comparators); its note.
            w.endArray().name("states").beginArray();
            for (BlockState s : states) {
                int sturdy = 0;
                for (int f = 0; f < 6; ++f) {
                    int k = 0;
                    for (SupportType t : new SupportType[] {SupportType.FULL, SupportType.CENTER, SupportType.RIGID}) {
                        if (s.isFaceSturdy(NOWHERE, ZERO, Direction.values()[f], t)) sturdy |= 1 << (f + 6 * k);
                        ++k;
                    }
                }
                final int flags = (s.isSolid() ? 1 : 0) | (s.isRedstoneConductor(NOWHERE, ZERO) ? 4 : 0) | (s.isSignalSource() ? 8 : 0) | (s.hasAnalogOutputSignal() ? 16 : 0);
                w.beginArray().value(sturdy).value(flags).value(s.instrument().name()).endArray();
            }
            w.endArray().endObject();
        });
    }

    static void structureBlocks() throws Exception {
        json("worldgen/blocks/structure-blocks.json", w -> {
            w.beginObject().name("states").value(states.size()).name("rotate").beginArray();
            for (BlockState s : states) {
                w.beginArray();
                for (Rotation r : new Rotation[] {Rotation.CLOCKWISE_90, Rotation.CLOCKWISE_180, Rotation.COUNTERCLOCKWISE_90}) w.value(Block.getId(s.rotate(r)));
                w.endArray();
            }
            w.endArray().name("mirror").beginArray();
            for (BlockState s : states) {
                w.beginArray();
                for (Mirror m : new Mirror[] {Mirror.LEFT_RIGHT, Mirror.FRONT_BACK}) w.value(Block.getId(s.mirror(m)));
                w.endArray();
            }
            w.endArray().name("full_block").beginArray();
            for (BlockState s : states) w.value(s.isCollisionShapeFullBlock(NOWHERE, ZERO));
            w.endArray();
            w.name("loot_containers").beginArray();
            for (BlockState s : states) {
                if (s.getBlock() instanceof EntityBlock made && made.newBlockEntity(ZERO, s) instanceof net.minecraft.world.RandomizableContainer) w.value(Block.getId(s));
            }
            w.endArray().endObject();
        });
    }

    static void nbt(String name, CompoundTag tag) throws IOException {
        NbtIo.write(tag, out.resolve(name));
        say.println(name);
    }

    static long[] lines(VoxelShape shape, Direction.Axis axis) {
        return shape.getCoords(axis).doubleStream().map(v -> v + 0.0).mapToLong(Double::doubleToLongBits).toArray();
    }

    // The collision shapes: each a grid (its lines on x, y and z) and which cells of it are filled; and the shape each state has.
    static void shapes() throws Exception {
        final ListTag list = new ListTag();
        final Map<CompoundTag, Integer> seen = new HashMap<>();
        final int[] of = new int[states.size()];
        for (int i = 0; i < of.length; ++i) {
            final BlockState s = states.get(i);
            if (s.getBlock().hasDynamicShape()) {
                of[i] = -1;  // (it depends on the world around it)
                continue;
            }
            final VoxelShape shape = s.getCollisionShape(NOWHERE, ZERO);
            final var grid = (DiscreteVoxelShape) field(VoxelShape.class, shape, "shape");
            final CompoundTag t = new CompoundTag();
            t.putLongArray("x", lines(shape, Direction.Axis.X));
            t.putLongArray("y", lines(shape, Direction.Axis.Y));
            t.putLongArray("z", lines(shape, Direction.Axis.Z));
            final int nx = grid.getSize(Direction.Axis.X), ny = grid.getSize(Direction.Axis.Y), nz = grid.getSize(Direction.Axis.Z);
            final byte[] cells = new byte[nx * ny * nz];
            for (int x = 0, k = 0; x < nx; ++x) for (int y = 0; y < ny; ++y) for (int z = 0; z < nz; ++z) cells[k++] = (byte) (grid.isFull(x, y, z) ? 1 : 0);
            t.putByteArray("occupied", cells);
            final Integer known = seen.putIfAbsent(t, list.size());
            of[i] = known != null ? known : list.size();
            if (known == null) list.add(t);
        }
        final CompoundTag root = new CompoundTag();
        root.put("shapes", list);
        root.putIntArray("cached_shapes", of);
        nbt("cached-collision.nbt", root);

        final CompoundTag blocks = new CompoundTag(), movement = new CompoundTag();
        for (Block b : BuiltInRegistries.BLOCK) {
            final CompoundTag t = new CompoundTag();
            t.putFloat("bounceRestitution", b.getBounceRestitution());
            t.putFloat("fallDistanceReduction", b.getFallDistanceReduction());
            blocks.put(id(b), t);
        }
        movement.put("blocks", blocks);
        nbt("movement-properties.nbt", movement);
    }

    @SuppressWarnings({"unchecked", "rawtypes"})
    static void mapColors() throws Exception {
        final var text = new StringBuilder("colors");
        for (int i = 0; i < 64; ++i) text.append(' ').append(Integer.toHexString(MapColor.byId(i).col));
        text.append('\n');
        for (Block b : BuiltInRegistries.BLOCK) {
            final var all = b.getStateDefinition().getPossibleStates();
            if (all.stream().map(s -> s.getMapColor(NOWHERE, ZERO).id).distinct().count() == 1) {
                text.append(id(b)).append(' ').append(all.get(0).getMapColor(NOWHERE, ZERO).id).append('\n');
                continue;
            }
            for (BlockState s : all) {
                final var parts = new StringJoiner(",", "[", "]");
                for (var p : b.getStateDefinition().getProperties()) parts.add(p.getName() + "=" + ((net.minecraft.world.level.block.state.properties.Property) p).getName((Comparable) s.getValue(p)));
                text.append(id(b)).append(parts).append(' ').append(s.getMapColor(NOWHERE, ZERO).id).append('\n');
            }
        }
        Files.writeString(out.resolve("map-colors.txt"), text);
    }

    static String bits(double v) { return String.format("%016x", Double.doubleToLongBits(v)); }

    @SuppressWarnings("unchecked")
    static void attributes() throws Exception {
        json("attributes.json", w -> {
            w.beginObject().name("data_version").value(net.minecraft.SharedConstants.getCurrentVersion().dataVersion().version()).name("attributes").beginArray();
            for (Attribute a : BuiltInRegistries.ATTRIBUTE) {
                w.beginObject().name("id").value(BuiltInRegistries.ATTRIBUTE.getKey(a).toString()).name("default").value(bits(a.getDefaultValue())).name("syncable").value(a.isClientSyncable());
                if (a instanceof RangedAttribute r) w.name("min").value(bits(r.getMinValue())).name("max").value(bits(r.getMaxValue()));
                w.endObject();
            }
            w.endArray().name("entities").beginObject();
            for (EntityType<?> type : BuiltInRegistries.ENTITY_TYPE) {
                if (!DefaultAttributes.hasSupplier(type)) continue;
                final var has = DefaultAttributes.getSupplier((EntityType<? extends LivingEntity>) type);
                w.name(BuiltInRegistries.ENTITY_TYPE.getKey(type).toString()).beginObject();
                for (var a : BuiltInRegistries.ATTRIBUTE.listElements().toList()) if (has.hasAttribute(a)) w.name(a.key().identifier().toString()).value(bits(has.getBaseValue(a)));
                w.endObject();
            }
            w.endObject().endObject();
        });
    }

    // The names commands offer: of every registry, and of the structure templates.
    static void names() throws Exception {
        final TreeMap<String, TreeSet<String>> all = new TreeMap<>();
        registries.listRegistries().forEach(r -> {
            final var names = all.computeIfAbsent(r.key().identifier().toString(), k -> new TreeSet<>());
            r.listElementIds().forEach(k -> names.add(k.identifier().toString()));
        });
        final var templates = new TreeSet<String>();
        final var from = Block.class.getProtectionDomain().getCodeSource().getLocation().toURI();
        try (var jar = new java.util.zip.ZipFile(new File(from))) {  // (recipes, loot tables and such are files, not in a registry here)
            final String[] folders = {"advancement", "recipe", "loot_table", "predicate", "item_modifier", "slot_source", "context_int_provider", "context_float_provider"};
            for (var e : Collections.list(jar.entries())) {
                final String n = e.getName();
                for (String f : folders) {
                    final String start = "data/minecraft/" + f + "/";
                    if (n.startsWith(start) && n.endsWith(".json")) all.computeIfAbsent("minecraft:" + f, k -> new TreeSet<>()).add("minecraft:" + n.substring(start.length(), n.length() - 5));
                }
                final String start = "data/minecraft/structure/";
                if (n.startsWith(start) && n.endsWith(".nbt")) templates.add("minecraft:" + n.substring(start.length(), n.length() - 4));
            }
        }
        json("command-registries.json", w -> {
            w.beginObject();
            strings(w, "templates", templates);
            w.name("by_registry").beginObject();
            for (var e : all.entrySet()) {
                w.name(e.getKey()).beginObject();
                strings(w, "ids", e.getValue());
                w.endObject();
            }
            w.endObject().endObject();
        });
    }

    static float finite(float v) { return Float.isFinite(v) ? v : 0; }  // (a model without a picture has none)

    @SuppressWarnings("unchecked")
    static void part(JsonWriter w, ModelPart p) throws Exception {
        final PartPose at = p.getInitialPose();
        w.beginObject().name("pose").beginArray();
        for (float v : new float[] {at.x(), at.y(), at.z(), at.xRot(), at.yRot(), at.zRot(), at.xScale(), at.yScale(), at.zScale()}) w.value(v);
        w.endArray().name("polygons").beginArray();
        final var cubes = (List<ModelPart.Cube>) field(ModelPart.class, p, "cubes");
        for (var c : cubes) {
            for (var face : c.polygons) {
                w.beginArray();
                for (var v : face.vertices()) w.beginArray().value(v.x()).value(v.y()).value(v.z()).value(finite(v.u())).value(finite(v.v())).endArray();
                w.endArray();
            }
        }
        w.endArray().name("normals").beginArray();
        for (var c : cubes) for (var face : c.polygons) w.beginArray().value(face.normal().x()).value(face.normal().y()).value(face.normal().z()).endArray();
        w.endArray().name("children").beginObject();
        for (var e : ((Map<String, ModelPart>) field(ModelPart.class, p, "children")).entrySet()) {
            w.name(e.getKey());
            part(w, e.getValue());
        }
        w.endObject().endObject();
    }

    static void models() throws Exception {
        final var all = new TreeMap<String, ModelPart>();
        LayerDefinitions.createRoots().forEach((at, made) -> all.put(at.model() + "#" + at.layer(), made.bakeRoot()));
        json("entity-models.json", w -> {
            w.beginObject();
            for (var e : all.entrySet()) {
                w.name(e.getKey());
                part(w, e.getValue());
            }
            w.endObject();
        });
    }

    static String stack(ItemStack s) {
        final Tag t = ItemStack.CODEC.encodeStart(registries.createSerializationContext(NbtOps.INSTANCE), s).getOrThrow();
        ((CompoundTag) t).putInt("count", s.getCount());
        return t.toString();
    }

    static void creative() throws Exception {
        CreativeModeTabs.tryRebuildTabContents(FeatureFlags.DEFAULT_FLAGS, false, registries);
        final Set<CreativeModeTab> visible = new HashSet<>();
        for (CreativeModeTab tab : CreativeModeTabs.allTabs()) if (tab.shouldDisplay()) visible.add(tab);
        CreativeModeTabs.tryRebuildTabContents(FeatureFlags.DEFAULT_FLAGS, true, registries);  // (the operator's items too, in a tab not seen without the right)
        json("creative-inventory.json", w -> {
            w.beginObject().name("schema").value(3).name("tabs").beginArray();
            for (CreativeModeTab tab : CreativeModeTabs.allTabs()) {
                final boolean search = tab.getType() == CreativeModeTab.Type.SEARCH;
                w.beginObject().name("id").value(BuiltInRegistries.CREATIVE_MODE_TAB.getKey(tab).toString()).name("type").value(tab.getType().name());
                w.name("row").value(tab.row().name()).name("column").value(tab.column()).name("title").value(tab.getDisplayName().getString()).name("icon").value(stack(tab.getIconItem()));
                w.name("visible").value(visible.contains(tab));
                final var shown = List.copyOf(tab.getDisplayItems());
                w.name("items").beginArray();
                for (ItemStack s : shown) w.value(stack(s));
                w.endArray();
                if (search) {
                    w.name("lines").beginArray();
                    for (ItemStack s : shown) {
                        w.beginArray();
                        for (var line : s.getTooltipLines(Item.TooltipContext.of(registries), null, TooltipFlag.NORMAL.asCreative())) {
                            final String text = net.minecraft.ChatFormatting.stripFormatting(line.getString()).trim();
                            if (!text.isEmpty()) w.value(text);
                        }
                        w.endArray();
                    }
                    w.endArray().name("tags").beginArray();
                    for (ItemStack s : shown) {
                        w.beginArray();
                        for (String tag : s.tags().map(t -> t.location().toString()).sorted().toList()) w.value(tag);
                        w.endArray();
                    }
                    w.endArray();
                }
                w.endObject();
            }
            w.endArray().endObject();
        });
    }
}
