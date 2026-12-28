// Client tests: core.
#include "test_support.hpp"
#include "falcon/ui/touch_panel.hpp"
#include "falcon/game/end_screen.hpp"
#include "falcon/render/entity_model.hpp"
#include "falcon/render/stereo.hpp"
#include "falcon/util/free_spans.hpp"

void test_client_identity() {
    falcon::Client client{falcon::ClientOptions{}};
    CHECK(client.name() == "Firecrest");
    CHECK(!client.version().empty());
}

void test_options() {
    const char* argv[] = {"Falcon", "--size", "1280x720", "--seed", "7", "--capture", "a.png"};
    const auto o = falcon::parseOptions(7, argv);
    CHECK(o.width == 1280 && o.height == 720);
    CHECK(o.seed && *o.seed == 7u);
    CHECK(o.capturePath && o.capturePath->string() == "a.png");

    const char* bad[] = {"Falcon", "--nope"};
    bool threw = false;
    try {
        (void)falcon::parseOptions(2, bad);
    } catch (const std::invalid_argument&) {
        threw = true;
    }
    CHECK(threw);

    // The loading-screen test hooks.
    const char* loading[] = {"Falcon", "--play", "w", "--hold-loading", "2.5", "--capture-loading"};
    const auto l = falcon::parseOptions(6, loading);
    CHECK(l.holdLoading && *l.holdLoading == 2.5);
    CHECK(l.captureLoading);
    const char* plain[] = {"Falcon", "--play", "w"};
    const auto p = falcon::parseOptions(3, plain);
    CHECK(!p.captureLoading && !p.holdLoading);  // off unless asked for
    CHECK(falcon::usageText().find("--hold-loading") != std::string::npos);
}

// Regression test for "the loading screen never goes away" at a small render distance. A chunk is ready once it and its 8
// neighbours are lit, and a chunk is lit once ITS 8 neighbours exist (Chebyshev distance 2 from the chunk). Every chunk the
// ready area needs must therefore be inside the disk the streaming code generates - for the loading area (radius min(R, 4)) and
// for the whole drawn disk (radius R, whose rim chunks must be meshable too).
void test_stream_radius_covers_ready_area() {
    const auto farthestNeed = [](int radius) {  // the largest squared distance of a chunk needed by a chunk of the disk
        int worst = 0;
        for (int px = -radius; px <= radius; ++px) {
            for (int pz = -radius; pz <= radius; ++pz) {
                if (px * px + pz * pz > radius * radius) continue;
                for (int sx = -2; sx <= 2; ++sx) {
                    for (int sz = -2; sz <= 2; ++sz) worst = std::max(worst, (px + sx) * (px + sx) + (pz + sz) * (pz + sz));
                }
            }
        }
        return worst;
    };
    bool oldMarginFailed = false;
    for (int r = 1; r <= 32; ++r) {
        const int stream = falcon::streamRadius(r);
        CHECK(farthestNeed(r) <= stream * stream);                // the drawn disk
        CHECK(farthestNeed(std::min(r, 4)) <= stream * stream);   // the loading area
        if (farthestNeed(std::min(r, 4)) > (r + 2) * (r + 2)) oldMarginFailed = true;
    }
    CHECK(oldMarginFailed);  // the old R + 2 margin really was too small for some render distance (that was the bug)
    CHECK(farthestNeed(2) > 4 * 4);  // render distance 2 (the user's): the chunk (4, 2) is needed but R + 2 = 4 does not reach it
}

// The game's mip level generator (MipmapGenerator), ported: averaging in linear light, the dark and plain cutout strategies, and the
// alpha that keeps the share of a picture passing the alpha test the same at every level.
void test_mipmaps() {
    using falcon::Image;
    using falcon::MipmapStrategy;
    const auto makeImage = [](int size, auto&& pixel) {  // pixel(x, y) -> {r, g, b, a}
        Image image;
        image.width = image.height = size;
        image.rgba.resize(static_cast<std::size_t>(size) * static_cast<std::size_t>(size) * 4);
        for (int y = 0; y < size; ++y) {
            for (int x = 0; x < size; ++x) {
                const std::array<int, 4> p = pixel(x, y);
                for (int c = 0; c < 4; ++c) image.rgba[(static_cast<std::size_t>(y) * static_cast<std::size_t>(size) + static_cast<std::size_t>(x)) * 4 + static_cast<std::size_t>(c)] = static_cast<unsigned char>(p[static_cast<std::size_t>(c)]);
            }
        }
        return image;
    };
    CHECK(falcon::parseMipmapStrategy("dark_cutout") == MipmapStrategy::DarkCutout && falcon::parseMipmapStrategy("strict_cutout") == MipmapStrategy::StrictCutout);
    CHECK(falcon::parseMipmapStrategy("mean") == MipmapStrategy::Mean && falcon::parseMipmapStrategy("cutout") == MipmapStrategy::Cutout);
    CHECK(falcon::parseMipmapStrategy("") == MipmapStrategy::Auto && falcon::parseMipmapStrategy("nonsense") == MipmapStrategy::Auto);

    // Mean averages in LINEAR light: black and white texels make the sRGB value of half the light (188), not 128.
    {
        const Image img = makeImage(2, [](int x, int y) { return ((x + y) & 1) == 0 ? std::array<int, 4>{0, 0, 0, 255} : std::array<int, 4>{255, 255, 255, 255}; });
        const auto levels = falcon::generateMipLevels(img, 1, MipmapStrategy::Mean);
        CHECK(levels.size() == 2 && levels[1].width == 1 && levels[1].height == 1);
        CHECK(std::abs(levels[1].rgba[0] - 188) <= 1 && std::abs(levels[1].rgba[1] - 188) <= 1 && levels[1].rgba[3] == 255);
        CHECK(levels[0].rgba == img.rgba);  // an opaque picture is not touched
    }
    // A picture that says nothing and has no transparent texel is Mean too (Auto).
    {
        const Image img = makeImage(4, [](int x, int) { return x < 2 ? std::array<int, 4>{200, 0, 0, 255} : std::array<int, 4>{0, 0, 200, 255}; });
        CHECK(falcon::generateMipLevels(img, 2, MipmapStrategy::Auto)[1].rgba == falcon::generateMipLevels(img, 2, MipmapStrategy::Mean)[1].rgba);
    }
    // Dark cutout: the holes start out as three quarters of the darkest opaque texel (alpha 0), and in the average a transparent texel
    // is black: one white texel in four gives a quarter of the light, a darker grey than the plain average of the colours.
    {
        const Image img = makeImage(2, [](int x, int y) { return x == 0 && y == 0 ? std::array<int, 4>{255, 255, 255, 255} : std::array<int, 4>{10, 20, 30, 0}; });
        const auto levels = falcon::generateMipLevels(img, 1, MipmapStrategy::DarkCutout);
        CHECK(levels[0].rgba[0] == 255 && levels[0].rgba[3] == 255);                                                                  // the opaque texel
        CHECK(levels[0].rgba[4] == 191 && levels[0].rgba[5] == 191 && levels[0].rgba[6] == 191 && levels[0].rgba[7] == 0);            // a hole: 3/4 of it, alpha 0
        CHECK(std::abs(levels[1].rgba[0] - 137) <= 1 && std::abs(levels[1].rgba[1] - 137) <= 1);                                       // linear 0.25 -> sRGB 137
    }
    // Cutout (and Auto, for a picture with transparent texels): holes take the colour of the nearest opaque texel, alpha stays 0.
    {
        const Image img = makeImage(4, [](int x, int y) { return x == 0 && y == 0 ? std::array<int, 4>{200, 50, 10, 255} : std::array<int, 4>{0, 0, 0, 0}; });
        const auto levels = falcon::generateMipLevels(img, 1, MipmapStrategy::Auto);
        CHECK(levels[0].rgba[0] == 200 && levels[0].rgba[1] == 50 && levels[0].rgba[2] == 10 && levels[0].rgba[3] == 255);
        const std::size_t far = (3 * 4 + 3) * 4;  // the far corner takes the only colour there is
        CHECK(levels[0].rgba[far] == 200 && levels[0].rgba[far + 1] == 50 && levels[0].rgba[far + 2] == 10 && levels[0].rgba[far + 3] == 0);
    }
    // The alpha of every cutout level is scaled to keep the share of the picture that passes the alpha test (the game does it in five
    // bisection steps, so it is a good match for a typical texture but not exact): a solid picture stays solid and an empty one stays
    // below the test, whatever the strategy; a leaf-like picture makes the full chain.
    {
        const Image solid = makeImage(8, [](int, int) { return std::array<int, 4>{30, 90, 20, 255}; });
        const Image empty = makeImage(8, [](int, int) { return std::array<int, 4>{0, 0, 0, 0}; });
        for (const MipmapStrategy s : {MipmapStrategy::Cutout, MipmapStrategy::StrictCutout, MipmapStrategy::DarkCutout}) {
            for (const Image& level : falcon::generateMipLevels(solid, 3, s)) {
                for (std::size_t i = 3; i < level.rgba.size(); i += 4) CHECK(level.rgba[i] == 255);
            }
            for (const Image& level : falcon::generateMipLevels(empty, 3, s)) {
                for (std::size_t i = 3; i < level.rgba.size(); i += 4) CHECK(level.rgba[i] < 128);
            }
        }
        const Image leaf = makeImage(16, [](int x, int y) { return ((x * 7 + y * 3) % 5) < 2 ? std::array<int, 4>{30, 90, 20, 255} : std::array<int, 4>{0, 0, 0, 0}; });
        const auto levels = falcon::generateMipLevels(leaf, 4, MipmapStrategy::DarkCutout);
        CHECK(levels.size() == 5 && levels[1].width == 8 && levels[2].width == 4 && levels[3].width == 2 && levels[4].width == 1);
        const float base = falcon::alphaTestCoverage(leaf, 0.5f, 1.0f);
        CHECK(base > 0.1f && base < 0.7f);
    }
}

// sectionWithBlock against a plain array: block after block, through few kinds, many kinds, and back to one.
void test_section_edits() {
    std::array<falcon::Block, falcon::kSectionVolume> want;
    want.fill(falcon::Block::Air);
    falcon::SectionPtr section;
    std::uint32_t seed = 7;
    const auto next = [&seed](std::uint32_t n) { return (seed = seed * 1664525u + 1013904223u) >> 8 & 0xFFFFu, (seed >> 8) % n; };
    bool same = true;
    for (const std::uint32_t kinds : {3u, 15u, 40u, 300u, 2u}) {
        for (int i = 0; i < 1500; ++i) {
            const int x = static_cast<int>(next(16)), y = static_cast<int>(next(16)), z = static_cast<int>(next(16));
            const auto b = static_cast<falcon::Block>(next(kinds));
            const falcon::SectionPtr before = section;
            const falcon::Block old = before ? before->at(x, y, z) : falcon::Block::Air;
            section = falcon::sectionWithBlock(section, x, y, z, b);
            want[static_cast<std::size_t>(falcon::SectionData::index(x, y, z))] = b;
            same = same && (before ? before->at(x, y, z) : falcon::Block::Air) == old;  // (a shared section never changes)
        }
        for (int i = 0; i < falcon::kSectionVolume; ++i) same = same && (section ? section->atIndex(i) : falcon::Block::Air) == want[static_cast<std::size_t>(i)];
    }
    CHECK(same);
    for (int i = 0; i < falcon::kSectionVolume; ++i) section = falcon::sectionWithBlock(section, i & 15, i >> 8, i >> 4 & 15, falcon::Block::Air);
    CHECK(section == nullptr);  // (all air is no section at all)
}

// A level with a stone floor whose top is at y = -60, 7 x 7 chunks (the same floor the physics tests use).
falcon::Level makeFluidFloor() {
    falcon::Level level;
    falcon::SectionBuilder builder;
    builder.fillLayers(0, 4, falcon::commonBlocks().stone);  // y -64 .. -61
    const falcon::SectionPtr floor = builder.build();
    for (int cz = -3; cz <= 3; ++cz) {
        for (int cx = -3; cx <= 3; ++cx) {
            auto chunk = std::make_shared<falcon::Chunk>();
            chunk->sections[0] = floor;
            level.putChunk({cx, cz}, chunk);
        }
    }
    return level;
}

// Water that flows (FluidSimulator): the rules of FlowingFluid, checked tick by tick on a stone floor whose top is at y = -60.
void test_fluids() {
    using falcon::FluidSimulator;
    const falcon::Block source = FluidSimulator::waterBlock({true, true, false, 8});
    const auto flowing = [](int amount) { return FluidSimulator::waterBlock({true, false, false, amount}); };
    const falcon::Block falling = FluidSimulator::waterBlock({true, false, true, 8});
    const falcon::Block air = falcon::commonBlocks().air;
    struct Run {
        falcon::Level level = makeFluidFloor();
        FluidSimulator sim;
        void set(int x, int y, int z, falcon::Block b) {
            level.setBlock(x, y, z, b);
            sim.blockChanged(level, x, y, z);
        }
        void ticks(int n) {
            for (int i = 0; i < n; ++i) sim.tick(level, [this](int x, int y, int z, falcon::Block b) { return level.setBlock(x, y, z, b); });
        }
        FluidSimulator::Water at(int x, int y, int z) const { return FluidSimulator::waterAt(level.block(x, y, z)); }
    };

    // What a water state is: a source, flowing water with its height, falling water, and no water.
    CHECK(FluidSimulator::waterAt(source).source && FluidSimulator::waterAt(source).amount == 8);
    CHECK(!FluidSimulator::waterAt(flowing(3)).source && FluidSimulator::waterAt(flowing(3)).amount == 3 && !FluidSimulator::waterAt(flowing(3)).falling);
    CHECK(FluidSimulator::waterAt(falling).falling && !FluidSimulator::waterAt(falling).source && FluidSimulator::waterAt(falling).amount == 8);
    CHECK(!FluidSimulator::waterAt(air).water && !FluidSimulator::waterAt(falcon::commonBlocks().stone).water);

    // A source on the floor spreads one ring every 5 ticks, a block of height less each: a diamond that reaches 7 blocks.
    {
        Run r;
        r.set(0, -60, 0, source);
        r.ticks(4);
        CHECK(!r.at(1, -60, 0).water);                                                    // nothing yet: the delay is 5 ticks
        r.ticks(1);
        CHECK(r.at(1, -60, 0).water && r.at(1, -60, 0).amount == 7 && !r.at(2, -60, 0).water);
        r.ticks(45);
        CHECK(r.at(3, -60, 0).amount == 5 && r.at(1, -60, 1).amount == 6 && r.at(-2, -60, -3).amount == 3);  // 8 minus the blocks away
        CHECK(r.at(7, -60, 0).amount == 1 && !r.at(8, -60, 0).water && !r.at(4, -60, 4).water);            // the edge of the diamond
        CHECK(r.at(0, -60, 0).source);
        CHECK(r.sim.pending() == 0);  // it has settled: nothing left to do
    }
    // Water falls down through air, then spreads at the bottom at 7.
    {
        Run r;
        r.set(0, -54, 0, source);
        r.ticks(5);
        CHECK(r.at(0, -55, 0).falling && !r.at(0, -56, 0).water);
        r.ticks(60);
        CHECK(r.at(0, -57, 0).falling && r.at(0, -60, 0).falling);  // a column of falling water to the floor
        // A source in mid-air also fans out at its own level once there is water under it (as pouring a bucket in the air does), and
        // those side blocks fall too: the waterfall is a plus-shaped bundle of falling columns.
        CHECK(r.at(1, -54, 0).water && r.at(1, -54, 0).amount == 7 && r.at(1, -58, 0).falling && r.at(0, -58, 1).falling);
    }
    // Boxed in on its sides, a source only falls: a single column, which spreads along the floor at 7 when it lands.
    {
        Run r;
        for (const auto& s : {std::array<int, 2>{1, 0}, std::array<int, 2>{-1, 0}, std::array<int, 2>{0, 1}, std::array<int, 2>{0, -1}}) r.level.setBlock(s[0], -54, s[1], falcon::commonBlocks().stone);
        r.set(0, -54, 0, source);
        r.ticks(60);
        CHECK(r.at(0, -57, 0).falling && r.at(0, -60, 0).falling && !r.at(1, -58, 0).water);
        CHECK(r.at(1, -60, 0).water && r.at(1, -60, 0).amount == 7 && !r.at(1, -59, 0).water);
    }
    // Two sources make a third between them (the infinite pool); one source does not.
    {
        Run r;
        r.set(-1, -60, 0, source);
        r.set(1, -60, 0, source);
        r.ticks(20);
        CHECK(r.at(0, -60, 0).source);
        Run one;
        one.set(-1, -60, 0, source);
        one.ticks(20);
        CHECK(one.at(0, -60, 0).water && !one.at(0, -60, 0).source);
    }
    // Take the source away and the flow dries up.
    {
        Run r;
        r.set(0, -60, 0, source);
        r.ticks(60);
        CHECK(r.at(4, -60, 0).water);
        r.set(0, -60, 0, air);
        r.ticks(200);
        bool anyWater = false;
        for (int x = -8; x <= 8; ++x) {
            for (int z = -8; z <= 8; ++z) anyWater = anyWater || r.at(x, -60, z).water;
        }
        CHECK(!anyWater);
        CHECK(r.sim.pending() == 0);
    }
    // Solid blocks stop it: no water behind a wall it cannot get round in 7 blocks.
    {
        Run r;
        for (int y = -60; y <= -50; ++y) {
            for (int z = -4; z <= 4; ++z) r.level.setBlock(2, y, z, falcon::commonBlocks().stone);
        }
        r.set(0, -60, 0, source);
        r.ticks(100);
        CHECK(r.at(1, -60, 0).water && !r.at(2, -60, 0).water && !r.at(3, -60, 0).water && !r.at(6, -60, 0).water);
    }
    // Water washes a torch away (a block with no collision can hold water).
    {
        Run r;
        const falcon::Block torch = falcon::blockRegistry().find("torch").value();
        r.level.setBlock(1, -60, 0, torch);
        r.set(0, -60, 0, source);
        r.ticks(5);
        CHECK(r.at(1, -60, 0).water && r.level.block(1, -60, 0) != torch);
    }
    // It runs for the nearest drop: with a hole in the floor three blocks east, the water goes that way and no other.
    {
        Run r;
        r.level.setBlock(3, -61, 0, air);
        r.set(0, -60, 0, source);
        r.ticks(5);
        CHECK(r.at(1, -60, 0).water && !r.at(-1, -60, 0).water && !r.at(0, -60, 1).water && !r.at(0, -60, -1).water);
        r.ticks(40);
        CHECK(r.at(3, -61, 0).water);  // and it pours into the hole
    }
    // The current (FlowingFluid.getFlow): water pulls towards where the surface is lower - outwards from a source - and not at all where
    // it is level; falling water against a wall is pulled straight down.
    {
        Run r;
        r.set(0, -60, 0, source);
        r.ticks(50);
        const auto east = FluidSimulator::flowAt(r.level, 2, -60, 0);
        const auto west = FluidSimulator::flowAt(r.level, -2, -60, 0);
        const auto diag = FluidSimulator::flowAt(r.level, 2, -60, 2);
        CHECK(std::abs(east[0] - 1.0) < 1e-9 && std::abs(east[1]) < 1e-9 && std::abs(east[2]) < 1e-9);  // downhill, away from the source
        CHECK(std::abs(west[0] + 1.0) < 1e-9 && std::abs(west[2]) < 1e-9);
        CHECK(diag[0] > 0.7 && diag[2] > 0.7 && std::abs(diag[0] - diag[2]) < 1e-9);                   // away at 45 degrees
        const auto middle = FluidSimulator::flowAt(r.level, 0, -60, 0);
        CHECK(middle[0] == 0.0 && middle[1] == 0.0 && middle[2] == 0.0);                               // the source: pulled every way equally
        CHECK(FluidSimulator::flowAt(r.level, 9, -60, 0) == (std::array<double, 3>{0.0, 0.0, 0.0}));   // no water there
        Run fall;
        for (const auto& s : {std::array<int, 2>{1, 0}, std::array<int, 2>{-1, 0}, std::array<int, 2>{0, 1}, std::array<int, 2>{0, -1}}) fall.level.setBlock(s[0], -54, s[1], falcon::commonBlocks().stone);
        fall.set(0, -54, 0, source);
        fall.ticks(40);
        const auto down = FluidSimulator::flowAt(fall.level, 0, -57, 0);  // falling water in a stone-walled column? no walls below -54: still down
        CHECK(down[0] == 0.0 && down[2] == 0.0);                          // (open sides below the box: nothing pulls it sideways)
        fall.level.setBlock(1, -57, 0, falcon::commonBlocks().stone);
        const auto pinned = FluidSimulator::flowAt(fall.level, 0, -57, 0);  // a stone beside it: pulled down
        CHECK(pinned[1] < -0.99 && std::abs(pinned[0]) < 0.01);
    }
    // A waterlogged block is a source that spreads through its open faces (FlowingFluid.canPassThroughWall with the shapes' faces): a
    // bottom slab in the air spreads sideways but cannot fall through its own floor; a top slab pours down through its open bottom.
    {
        const falcon::Block bottomSlab = falcon::blockRegistry().parse("stone_slab[type=bottom,waterlogged=true]").value();
        const falcon::Block topSlab = falcon::blockRegistry().parse("stone_slab[type=top,waterlogged=true]").value();
        falcon::installCollisionShapes(falcon::CollisionShapes::makeFromBoxes(
            falcon::blockRegistry(), {{bottomSlab, {falcon::Aabb{0, 0, 0, 1, 0.5, 1}}}, {topSlab, {falcon::Aabb{0, 0.5, 0, 1, 1, 1}}}}));
        CHECK(FluidSimulator::canPassThroughWall(5, bottomSlab, air) && !FluidSimulator::canPassThroughWall(0, bottomSlab, air));
        CHECK(FluidSimulator::canPassThroughWall(0, topSlab, air) && !FluidSimulator::canPassThroughWall(5, topSlab, bottomSlab));  // (two halves close the face)
        CHECK(!FluidSimulator::canPassThroughWall(5, air, falcon::commonBlocks().stone));  // a full block stops it either way
        Run b;
        b.set(0, -55, 0, bottomSlab);
        b.ticks(5);
        CHECK(b.at(1, -55, 0).water && b.at(1, -55, 0).amount == 7 && !b.at(0, -56, 0).water);
        Run t;
        t.set(0, -55, 0, topSlab);
        t.ticks(5);
        CHECK(t.at(0, -56, 0).falling);
        falcon::installCollisionShapes(nullptr);
    }
    // The cap on changes a tick: a flood is spread over several ticks, never lost.
    {
        Run r;
        r.set(0, -60, 0, source);
        int placed = 0, worst = 0;
        for (int i = 0; i < 80; ++i) {
            int thisTick = 0;
            r.sim.tick(r.level, [&](int x, int y, int z, falcon::Block b) { ++thisTick; return r.level.setBlock(x, y, z, b); }, 3);
            worst = std::max(worst, thisTick);
            placed += thisTick;
        }
        CHECK(worst <= 3 + 3 && placed > 20);  // (one update may change a few blocks past the cap)
    }
}

// What the world looks like from under water: the vision ramp, the fog colour and reach, and the biomes' own water fog.
void test_water_fog() {
    CHECK(falcon::waterVision(0, false) == 0.0f && falcon::waterVision(600, false) == 0.0f);  // eyes out of the water: no vision
    CHECK(falcon::waterVision(0, true) == 0.0f);
    CHECK(std::abs(falcon::waterVision(50, true) - 0.3f) < 1e-6f);    // the first 100 ticks give 0.6
    CHECK(std::abs(falcon::waterVision(100, true) - 0.6f) < 1e-6f);
    CHECK(std::abs(falcon::waterVision(350, true) - 0.8f) < 1e-5f);   // then 0.4 more over 500 ticks
    CHECK(falcon::waterVision(600, true) == 1.0f && falcon::waterVision(5000, true) == 1.0f);
    // The tick counter: up one a tick under water (ten for a spectator, to 600), down ten a tick out of it.
    CHECK(falcon::nextWaterVisionTicks(0, true, false) == 1 && falcon::nextWaterVisionTicks(0, true, true) == 10);
    CHECK(falcon::nextWaterVisionTicks(595, true, true) == 600 && falcon::nextWaterVisionTicks(600, true, false) == 600);
    CHECK(falcon::nextWaterVisionTicks(25, false, false) == 15 && falcon::nextWaterVisionTicks(5, false, false) == 0 && falcon::nextWaterVisionTicks(0, false, false) == 0);
    // The default fog colour 0x050533 is dark at first and a vivid blue once the eyes are used to it (its strongest channel goes to full).
    const falcon::WaterFog fog;
    const auto dark = falcon::underwaterFogColor(fog.color, 0.0f);
    const auto bright = falcon::underwaterFogColor(fog.color, 1.0f);
    CHECK(std::abs(dark[2] - 0.2f) < 1e-6f && std::abs(dark[0] - 5.0f / 255.0f) < 1e-6f);
    CHECK(std::abs(bright[2] - 1.0f) < 1e-5f && std::abs(bright[0] - 5.0f / 255.0f * 5.0f) < 1e-5f);
    CHECK(falcon::underwaterFogColor({0.0f, 0.5f, 0.5f}, 1.0f) == (std::array<float, 3>{0.0f, 0.5f, 0.5f}));  // an empty channel: left alone
    // The fog reaches 24 blocks at first (a quarter of 96) and the full 96 after 600 ticks; the swamp's factor 0.85 shortens it.
    CHECK(falcon::underwaterFogEnd(1.0f, 0.0f) == 24.0f && falcon::underwaterFogEnd(1.0f, 1.0f) == 96.0f && std::abs(falcon::underwaterFogEnd(0.85f, 1.0f) - 81.6f) < 1e-4f);
    CHECK(falcon::kWaterFogStart == -8.0f);

    // The table reads each biome's attributes from the game's data files.
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "falcon_water_fog_test";
    fs::remove_all(root);
    fs::create_directories(root / "data" / "minecraft" / "worldgen" / "biome");
    const auto write = [&](const char* name, const char* json) { std::ofstream(root / "data" / "minecraft" / "worldgen" / "biome" / name) << json; };
    write("swamp.json", R"({"attributes":{"minecraft:visual/water_fog_color":"#232317","minecraft:visual/water_fog_end_distance":{"argument":0.85,"modifier":"multiply"}}})");
    write("warm_ocean.json", R"({"attributes":{"minecraft:visual/water_fog_color":"#041f33"}})");
    write("plains.json", R"({"attributes":{"minecraft:visual/sky_color":"#78a7ff"}})");
    write("broken.json", "{ this is not json");
    const falcon::WaterFogTable table = falcon::WaterFogTable::load(root);
    CHECK(table.size() == 2);
    CHECK(std::abs(table.forBiome("minecraft:swamp").endFactor - 0.85f) < 1e-6f && std::abs(table.forBiome("swamp").color[0] - 35.0f / 255.0f) < 1e-6f);
    CHECK(std::abs(table.forBiome("minecraft:warm_ocean").color[1] - 31.0f / 255.0f) < 1e-6f && table.forBiome("warm_ocean").endFactor == 1.0f);
    CHECK(table.forBiome("minecraft:plains").color == fog.color && table.forBiome("no_such_biome").endFactor == 1.0f && table.forBiome("").endFactor == 1.0f);
    CHECK(falcon::WaterFogTable::load(root / "missing").size() == 0);  // no data folder: every biome is the default
    fs::remove_all(root);
}

void test_resource_location() {
    const auto a = falcon::ResourceLocation::parse("minecraft:font/include/default");
    CHECK(a.ns == "minecraft" && a.path == "font/include/default");
    const auto b = falcon::ResourceLocation::parse("widget/button");
    CHECK(b.ns == "minecraft" && b.path == "widget/button");
    CHECK(b.decorated("textures/gui/sprites/", ".png").path == "textures/gui/sprites/widget/button.png");
}

void test_gui_scale() {
    // The game's default 854x480 window runs at GUI scale 2 (427x240 units).
    CHECK(falcon::calculateGuiScale(854, 480, 0, false) == 2);
    CHECK(falcon::scaledSize(854, 2) == 427 && falcon::scaledSize(480, 2) == 240);
    CHECK(falcon::calculateGuiScale(1920, 1080, 0, false) == 4);
    CHECK(falcon::calculateGuiScale(320, 240, 0, false) == 1);
    CHECK(falcon::calculateGuiScale(1920, 1080, 3, false) == 3);  // explicit scale is honoured
    CHECK(falcon::calculateGuiScale(854, 480, 0, true) == 2);
    CHECK(falcon::calculateGuiScale(1920, 1080, 3, true) == 4);   // unicode forces an even scale
    CHECK(falcon::scaledSize(855, 2) == 428);                     // rounds up
}

void test_title_layout() {
    using falcon::Rect;
    // 854x480 window at scale 2 -> 427x240 GUI units; "Copyright ..." is 188 wide.
    const auto l = falcon::computeTitleScreenLayout(427, 240, 188);
    CHECK((l.singleplayer == Rect{113, 108, 200, 20}));
    CHECK((l.multiplayer == Rect{113, 132, 200, 20}));
    CHECK((l.realms == Rect{113, 156, 200, 20}));
    CHECK((l.friends == Rect{179, 180, 20, 20}));
    CHECK((l.language == Rect{203, 180, 20, 20}));
    CHECK((l.accessibility == Rect{227, 180, 20, 20}));
    CHECK((l.options == Rect{113, 204, 98, 20}));
    CHECK((l.quit == Rect{215, 204, 98, 20}));
    CHECK(l.copyrightX == 427 - 188 - 2);
    CHECK(l.copyrightY == 230);
}

// The survival bars: positions as Hud.extractPlayerHealth and ContextualBar place them (checked against the 26.3 behaviour), and which icon is full.
void test_survival_hud() {
    // 854x480 at GUI scale 2: 427x240 units.
    const auto l = falcon::computeSurvivalLayout(427, 240);
    CHECK(l.left == 122 && l.right == 304);  // 427 / 2 = 213: 213 - 91 and 213 + 91, the edges of the 182-wide hotbar
    CHECK(l.rowY == 201);                    // 39 above the bottom
    CHECK(l.heartX(0) == 122 && l.heartX(9) == 194 && l.heartX(10) == 122);  // 8 apart, ten to a row
    CHECK(l.heartY(0) == 201 && l.heartY(10) == 190);                        // a second row is rowHeight (11 with one row's worth of health) higher
    CHECK(l.foodX(0) == 295 && l.foodX(9) == 223);                           // from the right edge, 9 wide icons 8 apart
    CHECK(l.xpLeft == 122 && l.xpTop == 211);                                // (427 - 182) / 2, and 24 + 5 above the bottom
    CHECK(l.levelBaselineY == 205);                                          // 24 + 9 + 2 above the bottom
    CHECK(falcon::computeSurvivalLayout(427, 240, 60.0f).rowHeight == 9);    // three rows of hearts squeeze together: max(10 - (3 - 2), 3)
    CHECK(falcon::computeSurvivalLayout(427, 240, 20.0f).rowHeight == 11);
    CHECK(l.airY == 191 && l.armorY == 191);
    // With the hotbar on a second screen the bars go to the corners of the first, more hearts downwards.
    const auto corner = falcon::cornerSurvivalLayout(400 / falcon::kCornerScale, 222 / falcon::kCornerScale);
    CHECK(corner.heartX(0) == 9 && corner.heartY(10) == 18 && corner.foodX(0) == 182 && corner.xpLeft == 9 && corner.xpWidth == 182);  // (the bar as wide as its picture: not stretched)
    CHECK(corner.heartX(9) + 9 < corner.foodX(9) && corner.armorY == 100 && falcon::cornerFoot(2) == 56);

    // That screen's panel: what a finger is on, and that nothing on it overlaps or leaves it.
    namespace panel = falcon::touch_panel;
    CHECK(panel::at(3, 5) == 0 && panel::at(38, 34) == 1 && panel::at(317, 1) == 8 && panel::at(318, 1) == panel::kNothing && panel::at(100, 60) == panel::kNothing);
    CHECK(panel::at(250, 100) == panel::kInventory && panel::at(250, 150) == panel::kCrafting && panel::at(250, 200) == panel::kPause && panel::at(250, 129) == panel::kNothing);
    CHECK(panel::at(100, 150) == panel::kNothing);  // (the map)
    CHECK(panel::kMap.x + panel::kMap.width < panel::button(0).x && panel::button(2).y + panel::button(2).height <= 240 && panel::slot(8).x + panel::slot(8).width <= 320);

    // Full health is ten full hearts; 13 points is six full, one half; 0 is none.
    for (int i = 0; i < 10; ++i) CHECK(falcon::heartFill(i, 20.0f) == falcon::BarFill::Full);
    CHECK(falcon::heartFill(5, 13.0f) == falcon::BarFill::Full);
    CHECK(falcon::heartFill(6, 13.0f) == falcon::BarFill::Half);
    CHECK(falcon::heartFill(7, 13.0f) == falcon::BarFill::Empty);
    CHECK(falcon::heartFill(0, 0.5f) == falcon::BarFill::Half);  // the health is rounded up: half a point still shows a half heart
    CHECK(falcon::heartFill(0, 0.0f) == falcon::BarFill::Empty);
    CHECK(falcon::foodFill(9, 20) == falcon::BarFill::Full && falcon::foodFill(3, 7) == falcon::BarFill::Half && falcon::foodFill(4, 7) == falcon::BarFill::Empty);
    CHECK(falcon::experienceFillWidth(0.0f) == 0 && falcon::experienceFillWidth(0.5f) == 91 && falcon::experienceFillWidth(0.999f) == 182 && falcon::experienceFillWidth(1.0f) == 182);

    // The shakes only happen at 2 hearts or less, and with no saturation left, and the jitter stays inside what it is asked for.
    CHECK(falcon::heartsShake(4.0f) && !falcon::heartsShake(5.0f));
    CHECK(falcon::foodShakes(0.0f, 7, 22) && !falcon::foodShakes(0.0f, 7, 23) && !falcon::foodShakes(5.0f, 7, 22));
    bool sawZero = false, sawOne = false;
    for (long long tick = 0; tick < 200; ++tick) {
        const int j = falcon::tickJitter(tick, 3, 2);
        CHECK(j == 0 || j == 1);
        (j == 0 ? sawZero : sawOne) = true;
    }
    CHECK(sawZero && sawOne);
}

void test_system_info() {
    // The CPU name without the marketing.
    CHECK(falcon::cleanCpuName("AMD Ryzen 5 5600G with Radeon Graphics") == "AMD Ryzen 5 5600G");
    CHECK(falcon::cleanCpuName("Intel(R) Core(TM) i7-9700K CPU @ 3.60GHz") == "Intel Core i7-9700K");
    CHECK(falcon::cleanCpuName("AMD Ryzen 5 3600 6-Core Processor        ") == "AMD Ryzen 5 3600");
    CHECK(falcon::cleanCpuName("") == "");
    CHECK(falcon::formatByteSize(34'359'738'368ull) == "32.0 GB");
    CHECK(falcon::formatByteSize(512ull * 1024 * 1024) == "512 MB");
    // The PC this runs on has a processor, an operating system and some memory; and what is free cannot be more than what there is.
    const falcon::SystemInfo& pc = falcon::systemInfo();
    CHECK(pc.logicalProcessors >= 1);
    CHECK(!pc.os.empty());
    CHECK(pc.totalMemory > 256ull * 1024 * 1024);
    const falcon::SystemMemory m = falcon::systemMemory();
    CHECK(m.total > 0 && m.available > 0 && m.available <= m.total);
    CHECK(!falcon::findGpuAdapter("").has_value());
}

// What makes a step sound, and how the world's sounds are mixed (checked against Entity.applyMovementEmissionAndPlaySound, SoundType and
// LivingEntity.getFallDamageSound in the 26.3 behaviour).
void test_world_sounds() {
    falcon::StepClock clock;
    CHECK(!clock.due() && clock.nextStep() == 1.0f);
    for (int i = 0; i < 16; ++i) clock.add(0.1);  // 1.6 blocks: 0.96 of the clock
    CHECK(!clock.due());
    clock.add(0.1);  // 1.7 blocks: 1.02, past the first mark
    CHECK(clock.due());
    clock.played();
    CHECK(clock.nextStep() == 2.0f && !clock.due());
    // A jump: the distance flown while there was nothing to land on is added without a sound, and the landing makes the sound at once.
    for (int i = 0; i < 12; ++i) clock.add(0.4);  // 4.8 blocks: 2.88 + 1.02 = 3.9
    CHECK(clock.due());
    clock.played();
    CHECK(clock.nextStep() == 4.0f);

    CHECK(falcon::blockSoundEvent("stone", "break") == "block.stone.break");
    CHECK(falcon::breakOrPlaceMix(1.0f, 1.0f).volume == 1.0f && std::abs(falcon::breakOrPlaceMix(1.0f, 1.0f).pitch - 0.8f) < 1e-6f);
    CHECK(std::abs(falcon::breakOrPlaceMix(0.3f, 1.0f).volume - 0.65f) < 1e-6f);  // an anvil's own volume is 0.3
    CHECK(std::abs(falcon::stepMix(1.0f, 1.2f).volume - 0.15f) < 1e-6f && falcon::stepMix(1.0f, 1.2f).pitch == 1.2f);
    CHECK(std::abs(falcon::mutedStepMix(1.0f, 1.0f).volume - 0.05f) < 1e-6f && std::abs(falcon::mutedStepMix(1.0f, 1.0f).pitch - 0.8f) < 1e-6f);
    CHECK(std::abs(falcon::fallMix(1.0f, 1.0f).volume - 0.5f) < 1e-6f && std::abs(falcon::fallMix(1.0f, 1.0f).pitch - 0.75f) < 1e-6f);
    CHECK(std::string(falcon::fallDamageEvent(4)) == "entity.player.small_fall" && std::string(falcon::fallDamageEvent(5)) == "entity.player.big_fall");
}

// Items lying in the world: they fall with the game's gravity and drag, settle on the ground, count their pickup delay down, join a neighbour of the
// same kind, and are gone after five minutes.
void test_item_entities() {
    falcon::Level level = makeFlatLevel();  // the ground's surface is at y = -60
    {  // a chunk put in another's place, or taken away, is what the next look finds (Level keeps the last ones found)
        falcon::Level copy = level;
        const auto other = std::make_shared<falcon::Chunk>();
        CHECK(copy.chunk({0, 0}) == level.chunk({0, 0}) && copy.chunk({0, 0}) != nullptr);
        copy.putChunk({0, 0}, other);
        CHECK(copy.chunk({0, 0}) == other.get() && level.chunk({0, 0}) != other.get() && copy.chunk({4, 0}) == level.chunk({4, 0}));
        copy.removeChunk({0, 0});
        CHECK(copy.chunk({0, 0}) == nullptr && level.chunk({0, 0}) != nullptr);
    }
    const falcon::Item stone = falcon::itemRegistry().find("stone").value();
    falcon::ItemEntities items;
    falcon::ItemEntity& a = items.spawn(falcon::ItemStack(stone, 1), 0.5, -57.0, 0.5, 0.0, 0.0, 0.0, 10, 0.0f);
    CHECK(!a.onGround);
    items.tick(level);
    CHECK(std::abs(items.items()[0].vy - (-0.04 * 0.98)) < 1e-9 || std::abs(items.items()[0].vy - (-0.04)) < 1e-9);  // gravity 0.04, then the drag of 0.98
    CHECK(items.items()[0].pickupDelay == 9);
    for (int i = 0; i < 40; ++i) items.tick(level);
    CHECK(items.items().size() == 1);
    const falcon::ItemEntity& landed = items.items()[0];
    CHECK(landed.onGround && std::abs(landed.y - (-60.0)) < 1e-6);   // on top of the grass
    CHECK(std::abs(landed.vy) < 0.2 && landed.pickupDelay == 0);  // (resting, it only moves every fourth tick, so gravity builds up a little in between)
    CHECK(landed.age == 41);

    // Two stacks of the same kind side by side become one (the bigger stays), and a different kind stays apart.
    falcon::ItemEntities pile;
    pile.spawn(falcon::ItemStack(stone, 5), 3.5, -60.0, 3.5, 0.0, 0.0, 0.0, 0, 0.0f);
    pile.spawn(falcon::ItemStack(stone, 3), 3.7, -60.0, 3.6, 0.0, 0.0, 0.0, 0, 0.0f);
    pile.spawn(falcon::ItemStack(falcon::itemRegistry().find("dirt").value(), 2), 3.6, -60.0, 3.5, 0.0, 0.0, 0.0, 0, 0.0f);
    for (int i = 0; i < 80; ++i) pile.tick(level);
    int stoneCount = 0, stacks = 0;
    for (const falcon::ItemEntity& e : pile.items()) {
        ++stacks;
        if (e.stack.item == stone) stoneCount += e.stack.count;
    }
    CHECK(stacks == 2 && stoneCount == 8);

    // Five minutes (6000 ticks) and it is gone; what has not been picked up by then vanishes.
    falcon::ItemEntities old;
    old.spawn(falcon::ItemStack(stone, 1), 5.5, -60.0, 5.5, 0.0, 0.0, 0.0, 0, 0.0f).age = falcon::ItemEntity::kLifetimeTicks - 1;
    old.tick(level);
    CHECK(old.items().empty());
    CHECK(falcon::ItemEntities::renderedAmount(1) == 1 && falcon::ItemEntities::renderedAmount(16) == 2 && falcon::ItemEntities::renderedAmount(17) == 3 &&
          falcon::ItemEntities::renderedAmount(33) == 4 && falcon::ItemEntities::renderedAmount(49) == 5);
}

// Experience orbs: points split into the game's orb sizes, the orbs fall and land, are drawn to a player within 8 blocks, and age out.
void test_experience_orbs() {
    CHECK(falcon::ExperienceOrbs::orbValue(1) == 1 && falcon::ExperienceOrbs::orbValue(2) == 1 && falcon::ExperienceOrbs::orbValue(3) == 3 &&
          falcon::ExperienceOrbs::orbValue(16) == 7 && falcon::ExperienceOrbs::orbValue(2477) == 2477 && falcon::ExperienceOrbs::orbValue(99999) == 2477);
    falcon::Level level = makeFlatLevel();  // the ground's surface is at y = -60
    falcon::ExperienceOrbs orbs;
    orbs.award(0.5, -59.0, 0.5, 20);  // 17 + 3
    int total = 0;
    for (const falcon::ExperienceOrb& o : orbs.orbs()) total += o.value * o.count;
    CHECK(total == 20 && orbs.orbs().size() <= 2);
    CHECK(orbs.orbs()[0].value == 17 && orbs.orbs()[0].icon() == 3);
    for (int i = 0; i < 60; ++i) orbs.tick(level, std::nullopt, 0.81);
    for (const falcon::ExperienceOrb& o : orbs.orbs()) CHECK(o.onGround && std::abs(o.y - (-60.0)) < 1e-6);
    // A player 4 blocks away pulls them in.
    const double px = orbs.orbs()[0].x + 4.0;  // (4 blocks from where it landed: the orbs fly off at random)
    for (int i = 0; i < 40; ++i) orbs.tick(level, std::array<double, 3>{px, -60.0, orbs.orbs()[0].z}, 0.81);
    CHECK(std::abs(orbs.orbs()[0].x - px) < 3.5);
    orbs.orbs()[0].age = falcon::ExperienceOrb::kLifetimeTicks - 1;
    const std::size_t n = orbs.orbs().size();
    orbs.tick(level, std::nullopt, 0.81);
    CHECK(orbs.orbs().size() == n - 1);    falcon::ExperienceOrbs back;  // (saved and read back)
    back.fromNbt(orbs.toNbt());
    CHECK(back.orbs().size() == orbs.orbs().size() && back.orbs()[0].value == orbs.orbs()[0].value && back.orbs()[0].x == orbs.orbs()[0].x &&
          back.orbs()[0].age == orbs.orbs()[0].age);
}

// The weather cycle: a clear spell holds the rain off; /weather rain starts it and the rain level fades in by a hundredth a tick; thunder counts only
// while it rains; the state survives NBT.
void test_weather() {
    std::mt19937 random(5);
    falcon::Weather w;
    w.set(100, 0, false, false);
    for (int i = 0; i < 99; ++i) w.tick(true, random);
    CHECK(w.clearTime == 1 && !w.raining && w.rainLevel == 0.0f);
    w.set(0, 1000, true, true);
    for (int i = 0; i < 50; ++i) w.tick(true, random);
    CHECK(w.raining && w.thundering && std::abs(w.rainLevel - 0.5f) < 1e-4f && w.rainTime == 950);
    CHECK(std::abs(w.thunder(1.0) - 0.25f) < 1e-4f);  // (0.5 thunder times 0.5 rain)
    for (int i = 0; i < 950; ++i) w.tick(true, random);
    CHECK(!w.raining && !w.thundering);  // (the timers ran out: they flip)
    w.tick(true, random);
    CHECK(w.rainTime >= 12000 && w.rainTime <= 180000);  // (a new delay is drawn)
    falcon::Weather back;
    back.fromNbt(w.toNbt());
    CHECK(back.rainTime == w.rainTime && back.raining == w.raining && std::abs(back.rainLevel - w.rainLevel) < 1e-3f);
    w.tick(false, random);  // (advance_weather off: only the levels move)
    CHECK(w.rainTime == back.rainTime);
}

// The scheduled block ticks run by due tick, then priority, then the order they came in; a place waits once per owner.
void test_tick_queue() {
    falcon::TickQueue q;
    std::vector<int> ran;
    CHECK(q.schedule({1, 0, 0}, falcon::TickQueue::kPhysics, 2));
    CHECK(q.schedule({2, 0, 0}, falcon::TickQueue::kRedstone, 2, -1));  // (higher priority: first, though it came second)
    CHECK(q.schedule({3, 0, 0}, falcon::TickQueue::kRedstone, 1));
    CHECK(!q.schedule({3, 0, 0}, falcon::TickQueue::kRedstone, 5));       // (already waiting)
    CHECK(q.schedule({3, 0, 0}, falcon::TickQueue::kPhysics, 2));         // (another owner may)
    const auto run = [&](falcon::TickQueue::Owner, const falcon::TickQueue::Pos& p) { ran.push_back(p[0]); };
    q.tick(run);
    CHECK(ran == std::vector<int>{3});
    q.tick(run);
    CHECK((ran == std::vector<int>{3, 2, 1, 3}) && q.size() == 0);
    CHECK(q.schedule({3, 0, 0}, falcon::TickQueue::kRedstone, 1));  // (free again once it ran)
    // Those of a chunk that is not in wait for it, and run in their order in the first tick after it is back.
    falcon::TickQueue away;
    ran.clear();
    CHECK(away.schedule({40, 0, 0}, falcon::TickQueue::kRedstone, 1) && away.schedule({41, 0, 0}, falcon::TickQueue::kRedstone, 1, -3) && away.schedule({1, 0, 0}, falcon::TickQueue::kRedstone, 1));
    bool in = false;
    const auto loaded = [&](int x, int) { return in || x < 32; };
    for (int i = 0; i < 30; ++i) away.tick(run, loaded);
    CHECK(ran == std::vector<int>{1} && away.size() == 2 && away.hasScheduled({40, 0, 0}, falcon::TickQueue::kRedstone));
    in = true;
    away.tick(run, loaded);
    CHECK((ran == std::vector<int>{1, 41, 40}) && away.size() == 0);
}

// The world border: a square round its centre; set over time it moves a step a tick; it survives NBT.
void test_world_border() {
    falcon::WorldBorder b;
    CHECK(b.inside(1.0e6, -1.0e6));
    b.setSize(100.0, 0);
    CHECK(b.inside(49.0, -49.0) && !b.inside(51.0, 0.0) && std::abs(b.distanceInside(40.0, 0.0) - 10.0) < 1e-9);
    b.setSize(200.0, 10);
    for (int i = 0; i < 5; ++i) b.tick();
    CHECK(std::abs(b.size() - 150.0) < 1e-9);
    for (int i = 0; i < 5; ++i) b.tick();
    CHECK(b.size() == 200.0 && b.lerpLeft == 0);
    b.centerX = 10.5;
    falcon::WorldBorder back;
    back.fromNbt(b.toNbt());
    CHECK(back.size() == 200.0 && back.centerX == 10.5 && back.damagePerBlock == 0.2);
    // The world spawn gives way to the centre when its block is outside the border (a border from -8 to 8 holds blocks -8..7).
    falcon::WorldBorder tiny;
    tiny.setSize(16.0, 0);
    CHECK(!falcon::spawnGivesWay(tiny, 0.5, 0.5) && !falcon::spawnGivesWay(tiny, -7.5, 7.5) && falcon::spawnGivesWay(tiny, 8.5, 0.5));
    CHECK(falcon::spawnGivesWay(tiny, -8.5, 0.5));
}

// Status effects: a stronger one replaces a weaker, a weaker never a stronger, the same strength the longer; they run out; NBT round trip.
void test_status_effects() {
    falcon::StatusEffects fx;
    CHECK(fx.add({"speed", 0, 100, true}) && fx.level("speed") == 0);
    CHECK(fx.add({"speed", 1, 20, true}) && fx.level("speed") == 1 && fx.find("speed")->duration == 20);
    CHECK(!fx.add({"speed", 0, 1000, true}) && fx.level("speed") == 1);
    CHECK(fx.add({"speed", 1, 50, true}) && fx.find("speed")->duration == 50);
    CHECK(fx.add({"poison", 0, -1, true}));
    for (int i = 0; i < 49; ++i) fx.tick();
    CHECK(fx.level("speed") == 1);
    const auto ended = fx.tick();
    CHECK(ended.size() == 1 && ended[0].id == "speed" && fx.level("speed") == -1 && fx.level("poison") == 0);  // (an infinite one stays)
    falcon::StatusEffects back;
    back.fromNbt(fx.toNbt());
    CHECK(back.level("poison") == 0 && back.find("poison")->infinite());
    CHECK(falcon::StatusEffects::beneficial("regeneration") && !falcon::StatusEffects::beneficial("poison"));
}

// A world's save: the block edits go into chunks as they are made, and the player, the inventory and the items lying about survive a write and a read.
// The end scroll: the poem names the player and its scrambled words are marked, then the credits, then what follows them.
void test_end_credits() {
    const falcon::TextMeasure measure = [](std::string_view t, bool) { return static_cast<int>(t.size()) * 6; };
    const std::string poem = "Hello PLAYERNAME \xC2\xA7""f\xC2\xA7""k\xC2\xA7""a\xC2\xA7""b\xC2\xA7""3there";
    const std::string credits = R"([{"section":"S","disciplines":[{"discipline":"","titles":[{"title":"T","names":["N"]}]}]}])";
    CHECK(!falcon::endCreditsLines(measure, "Hi PLAYERNAME.", "", "", "PLAYERNAME").empty());  // (a player of that very name: it ends)
    const auto lines = falcon::endCreditsLines(measure, poem, credits, "bye", "Ada");
    CHECK(falcon::plainText(lines.front().text).starts_with("Hello Ada "));
    CHECK(lines.front().scrambled.size() >= 3 && lines.front().scrambled.size() <= 6);
    bool named = false, last = false;
    for (const falcon::CreditsLine& l : lines) {
        named = named || falcon::plainText(l.text) == "           N";
        last = last || falcon::plainText(l.text) == "bye";
    }
    CHECK(named && last);
    CHECK(falcon::endCreditsLines(measure, "", "not json", "", "Ada").empty());
}

// Editing a world: a new name keeps the rest of level.dat, a backup is a second copy that leaves the world and earlier backups alone, and
// Re-Create reads back what the world was made with.
void test_world_edit() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "falcon_test_edit";
    std::error_code ec;
    std::filesystem::remove_all(dir, ec);
    falcon::NewWorldSettings made;
    made.name = "First";
    made.mode = falcon::NewWorldMode::Hardcore;
    made.type = falcon::NewWorldType::Amplified;
    made.generateStructures = false;
    std::string error;
    CHECK(falcon::createWorldFolder(dir / "saves", "w", made, -42, 1000, error));
    const std::filesystem::path world = dir / "saves" / "w";
    CHECK(falcon::updateWorldVersion(world) && !std::filesystem::exists(world / "before 26.4.1"));  // (made by this version: nothing to do)
    {  // an older version's world: its save is kept as it was, once, and level.dat says this version
        falcon::NbtTag version = falcon::NbtTag::compound();
        version.put("Id", falcon::NbtTag::ofInteger(falcon::NbtTag::Type::Int, 5023)).put("Name", falcon::NbtTag::ofString("26.3"));
        falcon::NbtTag data = falcon::NbtTag::compound();
        data.put("version", falcon::NbtTag::ofInteger(falcon::NbtTag::Type::Int, 19133)).put("DataVersion", falcon::NbtTag::ofInteger(falcon::NbtTag::Type::Int, 5023)).put("LevelName", falcon::NbtTag::ofString("Old")).put("Version", version);
        falcon::NbtTag root = falcon::NbtTag::compound();
        root.put("Data", data);
        const std::filesystem::path old = dir / "saves" / "old";
        std::filesystem::create_directories(old);
        const auto bytes = falcon::gzipStored(falcon::serializeNbt(root));
        std::ofstream(old / "level.dat", std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
        std::ofstream(old / "session.lock", std::ios::binary) << "x";
        std::ofstream(old / "falcon_save_nether.dat", std::ios::binary) << "first";
        CHECK(falcon::updateWorldVersion(old));
        const auto now = falcon::readLevelSummary(old);
        CHECK(now && now->versionName == "26.4.1" && now->versionId == falcon::kCurrentDataVersion && now->levelName == "Old");
        CHECK(std::filesystem::file_size(old / "before 26.4.1" / "falcon_save_nether.dat", ec) == 5 && std::filesystem::exists(old / "before 26.4.1" / "level.dat"));
        std::ofstream(old / "falcon_save_nether.dat", std::ios::binary) << "second one";
        CHECK(falcon::updateWorldVersion(old) && std::filesystem::file_size(old / "before 26.4.1" / "falcon_save_nether.dat", ec) == 5);
    }
    CHECK(falcon::renameWorld(world, "  Second "));
    const auto read = falcon::readWorldSettings(world);
    CHECK(read && read->name == "Second" && read->seedText == "-42" && read->mode == falcon::NewWorldMode::Hardcore);
    CHECK(read && read->type == falcon::NewWorldType::Amplified && !read->generateStructures && read->difficulty == falcon::NewWorldDifficulty::Hard);
    CHECK(std::filesystem::exists(world / "level.dat_old") && !std::filesystem::exists(world / "level.dat_new"));
    std::filesystem::create_directories(world / "sub");
    std::ofstream(world / "sub" / "a.bin", std::ios::binary) << "abc";
    const auto first = falcon::backupWorld(world, dir / "backups", "t");
    const auto second = falcon::backupWorld(world, dir / "backups", "t");
    CHECK(first && second && *first != *second);
    const auto zip = first ? falcon::ZipArchive::open(dir / "backups" / *first) : std::nullopt;
    const std::string inZip = world.filename().string() + "/";
    CHECK(zip && zip->readText(inZip + "sub/a.bin") == "abc" && zip->contains(inZip + "level.dat") && !zip->contains(inZip + "session.lock"));
    CHECK(std::filesystem::file_size(world / "sub" / "a.bin", ec) == 3);
    // Copy Save, and what level.dat says of a world after it was played: the mode it was made in stays known.
    CHECK(falcon::copyWorld(dir / "saves", "w") && std::distance(std::filesystem::directory_iterator(dir / "saves"), {}) == 3);
    for (const auto& each : std::filesystem::directory_iterator(dir / "saves")) {
        const std::string name = each.path().filename().string();
        if (name == "w" || name == "old") continue;
        const auto copy = falcon::readLevelSummary(each.path());
        CHECK(copy && copy->levelName != "Second" && std::filesystem::file_size(each.path() / "sub" / "a.bin", ec) == 3 && std::filesystem::exists(each.path() / "session.lock"));  // (the worlds' list wants one)
    }
    falcon::PlayedWorld played;
    played.atMillis = 5000, played.gameType = 1, played.difficulty = 1, played.allowCommands = true, played.gameRules["keep_inventory"] = "true";
    CHECK(falcon::noteWorldPlayed(world, played));
    const auto left = falcon::readLevelSummary(world);
    CHECK(left && left->lastPlayed == 5000 && left->gameType == 1);
    const auto after = falcon::readWorldSettings(world);
    CHECK(after && after->mode == falcon::NewWorldMode::Hardcore && after->name == "Second" && after->gameRules.at("keep_inventory") == "true");
    CHECK(!falcon::backupWorld(dir / "saves" / "none", dir / "backups", "t") && !falcon::renameWorld(dir / "saves" / "none", "x"));
    std::filesystem::remove_all(dir, ec);
}

// What Create World's More tab and Customise set: through level.dat and back, and Superflat's layers in the chunks.
void test_world_customising() {
    const auto known = [](const std::string& block) { return falcon::blockRegistry().find(block).has_value(); };
    const std::string text = "minecraft:bedrock,20*minecraft:stone,minecraft:sand;minecraft:desert";
    const falcon::FlatSettings flat = falcon::FlatSettings::parse(text, known);
    CHECK(flat.text() == text && flat.height() == 22);
    CHECK(falcon::FlatSettings::parse("bedrock,2*nothing_like_it;desert", known).layers.empty());
    CHECK(falcon::FlatSettings::parse("500*stone", known).height() == falcon::FlatSettings::kMostBlocks);

    const falcon::TerrainGenerator made(1, falcon::TerrainStyle::Flat, &flat);
    const auto chunk = made.generate(0, 0);
    CHECK(chunk->at(3, falcon::kMinY, 3) == falcon::blockRegistry().find("bedrock") && chunk->at(3, falcon::kMinY + 20, 3) == falcon::blockRegistry().find("stone"));
    CHECK(chunk->at(3, falcon::kMinY + 21, 3) == falcon::blockRegistry().find("sand") && chunk->at(3, falcon::kMinY + 22, 3) == falcon::Block::Air);
    CHECK(made.findSpawn().y == falcon::kMinY + 22.0);

    std::error_code ec;
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "falcon_customising";
    std::filesystem::remove_all(dir, ec);
    std::filesystem::create_directories(dir / "packs" / "one");
    std::ofstream(dir / "packs" / "one" / "pack.mcmeta") << "{}";
    falcon::NewWorldSettings s;
    s.name = "a", s.type = falcon::NewWorldType::Superflat, s.flat = text, s.tradeRebalance = true;
    s.gameRules["keep_inventory"] = "true";
    s.dataPacks.push_back(dir / "packs" / "one");
    std::string error;
    CHECK(falcon::createWorldFolder(dir / "saves", "a", s, 5, 0, error));
    const auto info = falcon::readLevelInfo(dir / "saves" / "a");
    CHECK(info && info->flat == text && info->tradeRebalance && info->gameRules.at("keep_inventory") == "true");
    const auto again = falcon::readWorldSettings(dir / "saves" / "a");
    CHECK(again && again->flat == text && again->tradeRebalance && again->gameRules == s.gameRules && again->dataPacks.size() == 1);
    s.type = falcon::NewWorldType::SingleBiome, s.singleBiome = "minecraft:desert";
    CHECK(falcon::createWorldFolder(dir / "saves", "b", s, 5, 0, error));
    const auto one = falcon::readLevelInfo(dir / "saves" / "b");
    CHECK(one && one->preset == "minecraft:single_biome_surface" && one->singleBiome == "minecraft:desert" && one->flat.empty());
    std::filesystem::remove_all(dir, ec);
}

void test_world_save() {
    const falcon::BlockRegistry& registry = falcon::blockRegistry();
    const falcon::Block stone = registry.find("stone").value();
    const falcon::Block dirt = registry.find("dirt").value();
    falcon::WorldEdits edits;
    edits.set(5, 70, -3, stone);
    edits.set(5, 71, -3, dirt);
    edits.set(100, falcon::kMinY, 100, stone);
    edits.set(1, falcon::kMaxY, 1, stone);  // outside the world: ignored
    CHECK(edits.size() == 3 && edits.chunkCount() == 2 && edits.changed());
    falcon::Chunk chunk;
    edits.applyTo({0, -1}, chunk);  // x 5, z -3 is local x 5, z 13 in chunk (0, -1)
    CHECK(chunk.at(5, 70, 13) == stone && chunk.at(5, 71, 13) == dirt && chunk.at(5, 72, 13) == falcon::Block::Air);
    falcon::Chunk untouched;
    edits.applyTo({3, 3}, untouched);
    CHECK(untouched.at(5, 70, 13) == falcon::Block::Air);

    // Through NBT and back.
    falcon::WorldEdits again;
    CHECK(again.fromNbt(edits.toNbt(registry), registry) && !edits.changed());
    {  // the copy a save is written from stays as it was while the world goes on changing
        falcon::WorldEdits copy(edits);
        const std::size_t before = edits.size();
        copy.set(1000, 70, 1000, falcon::Block::Air);
        CHECK(copy.size() == before + 1 && edits.size() == before);
    }
    CHECK(again.size() == 3 && again.chunkCount() == 2);
    falcon::Chunk restored;
    again.applyTo({0, -1}, restored);
    CHECK(restored.at(5, 70, 13) == stone && restored.at(5, 71, 13) == dirt);
    // An edit that was overwritten counts once, with the last block.
    edits.set(5, 70, -3, dirt);
    falcon::Chunk last;
    edits.applyTo({0, -1}, last);
    CHECK(edits.size() == 3 && last.at(5, 70, 13) == dirt);

    // The whole file.
    falcon::WorldSave save;
    save.hasPlayer = true;
    save.player.x = 12.5;
    save.player.y = 70.0;
    save.player.z = -3.25;
    save.player.yaw = 135.0f;
    save.player.pitch = -20.0f;
    save.player.health = 13.0f;
    save.player.food = 17;
    save.player.selectedSlot = 4;
    save.player.gameType = 0;
    save.player.recipeBook = 16 | 4;
    falcon::ItemStack pick(falcon::itemRegistry().find("stone").value(), 42);
    pick.customName = "Rocky";
    save.player.inventory.emplace_back(4, pick);
    falcon::ItemEntity lying;
    lying.stack = falcon::ItemStack(falcon::itemRegistry().find("dirt").value(), 3);
    lying.x = 1.5;
    lying.y = 64.0;
    lying.z = 2.5;
    lying.age = 77;
    lying.pickupDelay = 9;
    save.items.push_back(lying);
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "falcon-save-test";
    std::filesystem::remove_all(dir);
    const std::filesystem::path file = dir / "falcon_save.dat";
    save.gatewayExits = {{96, 75, 0, 1040, 88, -5}, {1040, 88, -5, 96, 75, 0}};
    save.seenCredits = true;
    CHECK(falcon::writeWorldSave(file, save, edits, registry).empty() && std::filesystem::exists(file));
    CHECK(falcon::writeWorldSave(file, save, edits, registry).empty() && std::filesystem::exists(dir / "falcon_save.dat_old"));  // the previous save is kept
    falcon::WorldSave loaded;
    falcon::WorldEdits loadedEdits;
    std::string error;
    CHECK(falcon::readWorldSave(file, loaded, loadedEdits, registry, error) && error.empty());
    CHECK(loaded.seenCredits);
    CHECK(loaded.gatewayExits == save.gatewayExits);
    CHECK(loaded.hasPlayer && loaded.player.x == 12.5 && loaded.player.z == -3.25 && loaded.player.yaw == 135.0f && loaded.player.health == 13.0f && loaded.player.food == 17);
    CHECK(loaded.player.selectedSlot == 4 && loaded.player.inventory.size() == 1 && loaded.player.inventory[0].first == 4);
    CHECK(loaded.player.recipeBook == (16 | 4));
    CHECK(loaded.player.inventory[0].second.count == 42 && loaded.player.inventory[0].second.customName == "Rocky");
    CHECK(loaded.items.size() == 1 && loaded.items[0].stack.count == 3 && loaded.items[0].age == 77 && loaded.items[0].pickupDelay == 9 && loaded.items[0].y == 64.0);
    CHECK(loadedEdits.size() == 3);
    // A world that was never saved says nothing; a damaged file falls back on the spare, and with no spare says so.
    falcon::WorldSave none;
    falcon::WorldEdits noneEdits;
    CHECK(!falcon::readWorldSave(dir / "missing.dat", none, noneEdits, registry, error) && error.empty());
    {
        std::ofstream damaged(file, std::ios::binary | std::ios::trunc);
        damaged << "not nbt";
    }
    falcon::WorldSave fromSpare;
    CHECK(falcon::readWorldSave(file, fromSpare, noneEdits, registry, error) && fromSpare.hasPlayer);
    // The spare is the save before the last one, whole; and it is read when the game stopped between the two renames, which leaves no other.
    save.player.x = 100.5;
    CHECK(falcon::writeWorldSave(file, save, edits, registry).empty());
    save.player.x = 200.5;
    CHECK(falcon::writeWorldSave(file, save, edits, registry).empty());
    falcon::WorldSave newest, spareOnly;
    CHECK(falcon::readWorldSave(file, newest, noneEdits, registry, error) && newest.player.x == 200.5);
    std::filesystem::remove(file);
    CHECK(falcon::readWorldSave(file, spareOnly, noneEdits, registry, error) && error.empty() && spareOnly.player.x == 100.5);
    CHECK(falcon::writeWorldSave(file, save, edits, registry).empty());  // (the damaged one below needs a file)
    std::ofstream(file, std::ios::binary | std::ios::trunc) << "not nbt";
    std::filesystem::remove(dir / "falcon_save.dat_old");
    CHECK(!falcon::readWorldSave(file, none, noneEdits, registry, error) && !error.empty());
    std::filesystem::remove_all(dir);
}

// The part of the ownership check that needs no network: reading the platform vendor's two answers.
void test_ownership_answers() {
    CHECK(falcon::entitlementsListGame(R"({"items":[{"name":"product_minecraft","signature":"x"},{"name":"game_minecraft","signature":"y"}],"signature":"z","keyId":"1"})"));
    CHECK(falcon::entitlementsListGame(R"({"items":[{"name":"game_minecraft"}]})"));
    CHECK(!falcon::entitlementsListGame(R"({"items":[]})"));  // an account that owns nothing
    CHECK(!falcon::entitlementsListGame(R"({"items":[{"name":"game_minecraft_bedrock"}]})"));
    CHECK(!falcon::entitlementsListGame("not json") && !falcon::entitlementsListGame("{}") && !falcon::entitlementsListGame(""));
    std::string why;
    const std::string profile = R"({"id":"069a79f444e94726a5befca90e38aaf5","name":"Notch","skins":[]})";
    CHECK(falcon::profileMatches(profile, "069a79f444e94726a5befca90e38aaf5", "Notch", why));
    CHECK(falcon::profileMatches(profile, "069A79F4-44E9-4726-A5BE-FCA90E38AAF5", "Notch", why));  // dashes and case do not matter
    CHECK(falcon::profileMatches(profile, "", "", why));                                           // nothing to compare
    CHECK(!falcon::profileMatches(profile, "11111111111111111111111111111111", "Notch", why) && !why.empty());
    CHECK(!falcon::profileMatches(profile, "069a79f444e94726a5befca90e38aaf5", "Jeb_", why) && !why.empty());
    CHECK(!falcon::profileMatches(R"({"error":"NOT_FOUND"})", "", "", why) && !why.empty());
    // With no token there is nothing to ask: the check says what to do and does not go to the network.
    const falcon::OwnershipCheck none = falcon::verifyGameOwnership("", "", "");
    CHECK(!none.ok && none.message.find("launcher") != std::string::npos);
}

void test_options_layout() {
    using falcon::Rect;
    // 854x480 window at scale 2 -> 427x240 GUI units; "Options" is 36 wide.
    const auto l = falcon::computeOptionsScreenLayout(427, 240, 36);
    CHECK((l.title == Rect{195, 12, 36, 9}));
    CHECK((l.fov == Rect{59, 29, 150, 20}));
    CHECK((l.online == Rect{217, 29, 150, 20}));
    const int rowY[5] = {87, 111, 135, 159, 183};
    for (int i = 0; i < 10; ++i) {
        CHECK((l.grid[static_cast<std::size_t>(i)] ==
               Rect{i % 2 == 0 ? 59 : 217, rowY[i / 2], 150, 20}));
    }
    CHECK((l.done == Rect{113, 214, 200, 20}));  // (33 - 20) / 2 = 6.5 rounds up to 7

    // A taller window pins the grid 30px under the header instead (y = 91).
    const auto tall = falcon::computeOptionsScreenLayout(427, 270, 36);
    CHECK(tall.grid[0].y == 91 && tall.grid[8].y == 91 + 96);
    CHECK(tall.done.y == 270 - 33 + 7);
}

void test_fov_mapping() {
    CHECK(near(static_cast<float>(falcon::fovToSliderValue(70)), 0.5f));
    CHECK(falcon::fovToSliderValue(30) == 0.0 && falcon::fovToSliderValue(110) == 1.0);
    CHECK(falcon::sliderValueToFov(0.5) == 70);
    CHECK(falcon::sliderValueToFov(0.0) == 30);
    CHECK(falcon::sliderValueToFov(1.0) == 110);
    for (int fov = 30; fov <= 110; ++fov) {  // every value survives the round trip
        CHECK(falcon::sliderValueToFov(falcon::fovToSliderValue(fov)) == fov);
    }
}

void test_format_language_string() {
    CHECK(falcon::formatLanguageString("%s: %s", {"FOV", "Normal"}) == "FOV: Normal");
    CHECK(falcon::formatLanguageString("%2$s then %1$s", {"a", "b"}) == "b then a");
    CHECK(falcon::formatLanguageString("100%% sure", {}) == "100% sure");
    CHECK(falcon::formatLanguageString("no placeholders", {"x"}) == "no placeholders");
    CHECK(falcon::formatLanguageString("%s", {}) == "");
}

void test_slider() {
    // 150px wide slider at x=59: the handle travels over the middle 142px (4px margins).
    falcon::SliderWidget slider(59, 29, 150, 20, 0.5, [](double v) { return std::to_string(v); });
    double last = -1.0;
    int changes = 0;
    slider.onValueChanged = [&](double v) {
        last = v;
        ++changes;
    };

    CHECK(slider.mouseClicked(59.0 + 4.0 + 142.0, 35.0, 0));  // far right of the track
    CHECK(slider.dragging() && near(static_cast<float>(last), 1.0f));
    slider.mouseDragged(0.0, 35.0);                            // dragged past the left end clamps
    CHECK(slider.value() == 0.0);
    slider.mouseDragged(59.0 + 4.0 + 71.0, 35.0);
    CHECK(near(static_cast<float>(slider.value()), 0.5f));
    const int before = changes;
    slider.mouseDragged(59.0 + 4.0 + 71.0, 35.0);              // same position: no change event
    CHECK(changes == before);
    slider.mouseReleased(0.0, 0.0, 0);
    CHECK(!slider.dragging());
    slider.mouseDragged(100.0, 35.0);                          // not dragging any more
    CHECK(near(static_cast<float>(slider.value()), 0.5f));
    CHECK(!slider.mouseClicked(59.0, 60.0, 0));                // below the slider
    slider.active = false;
    CHECK(!slider.mouseClicked(100.0, 35.0, 0));               // inactive sliders ignore clicks
}

std::shared_ptr<falcon::PcmSound> makeSound(int rate, int channels, std::size_t frames, float value) {
    auto s = std::make_shared<falcon::PcmSound>();
    s->sampleRate = rate;
    s->channels = channels;
    s->samples.assign(frames * static_cast<std::size_t>(channels), value);
    return s;
}

// entity-models.json read through its index of where each model starts: a model with children, the one after it, one not there.
void test_entity_model_index() {
    const std::filesystem::path dir = std::filesystem::temp_directory_path() / "falcon_entity_model_test";
    std::filesystem::create_directories(dir);
    std::ofstream(dir / "entity-models.json", std::ios::binary)
        << R"({"minecraft:a#main":{"pose":[1,2,3,0,0,0,1,1,1],"polygons":[],"normals":[],"children":{"head":{"pose":[0,9,0,0,0,0,1,1,1],)"
           R"("polygons":[],"normals":[],"children":{}}}},"minecraft:b#main":{"pose":[4,5,6,0,0,0,2,2,2],"polygons":[],"normals":[],"children":{}}})";
    std::string error;
    const auto a = falcon::loadEntityModel(dir, "minecraft:a#main", error);
    CHECK(a && a->offset[0] == 1.0f && a->children.size() == 1 && a->children[0].name == "head" && a->children[0].offset[1] == 9.0f);
    const auto b = falcon::loadEntityModel(dir, "minecraft:b#main", error);
    CHECK(b && b->offset[2] == 6.0f && b->scale[0] == 2.0f && b->children.empty());
    CHECK(!falcon::loadEntityModel(dir, "minecraft:head", error));  // (a child's name is not a model)
    std::filesystem::remove_all(dir);
}

// The mesh buffer's free stretches: neighbours joined, the smallest that fits given out, and never one piece given out twice.
void test_free_spans() {
    {  // (packing a piece at a time: what stands after the first hole moves down into it, and the hole joins the next one)
        falcon::FreeSpans slide;
        slide.give(10, 5), slide.give(35, 5);
        slide.slideFirst(20);  // (15..35 moved down to 10..30)
        CHECK(slide.count() == 1 && slide.firstAt() == 30 && slide.firstSize() == 10 && slide.total() == 10);
    }
    {  // (the cheapest run to move for one bigger hole, against every run there is)
        std::uint32_t seed = 3;
        const auto next = [&](std::uint32_t n) { return ((seed = seed * 1664525u + 1013904223u) >> 16) % n; };
        bool same = true;
        for (int round = 0; round < 3000; ++round) {
            std::vector<falcon::UsedPiece> used;
            std::uint32_t at = 0;
            for (std::uint32_t n = next(8); n > 0; --n) {
                at += next(3) * next(6);
                used.push_back({at, 1 + next(9)});
                at += used.back().size;
            }
            const std::uint32_t end = at + next(6), want = 1 + next(12), most = next(30);
            std::uint32_t least = ~0u;
            for (std::size_t first = 0; first <= used.size(); ++first) {
                std::uint32_t moved = 0;
                for (std::size_t last = first; last <= used.size(); ++last) {
                    if (last > first) moved += used[last - 1].size;
                    const std::uint32_t from = first == 0 ? 0 : used[first - 1].at + used[first - 1].size, to = last == used.size() ? end : used[last].at;
                    if (to - from - moved >= want && moved <= most) least = std::min(least, moved);
                }
            }
            const auto run = falcon::cheapestHole(used, end, want, most);
            same = same && (run ? run->moved : ~0u) == least;
        }
        CHECK(same);
    }
    // Two pages of 64 with 27 and 50 used, and 10 free in the buffer: the first one's 27 do not fit in 10 + 14. With 30 free they do, 17 to spare.
    CHECK(!falcon::pageToSpare(10 + 37 + 14, 64, 0));
    CHECK(falcon::pageToSpare(30 + 37 + 14, 64, 17) && !falcon::pageToSpare(30 + 37 + 14, 64, 18));
    falcon::FreeSpans s;
    s.give(100, 20), s.give(140, 40), s.give(0, 8);
    CHECK(s.count() == 3 && s.total() == 68);
    CHECK(s.take(10) == 100u);        // (the smallest that holds it)
    CHECK(!s.take(41));
    s.give(120, 20);                  // joins 110..120 and 140..180
    CHECK(s.count() == 2 && s.take(70) == 110u && s.total() == 8);
    CHECK(s.takeLast(100) == 0 && s.takeLast(8) == 8 && s.count() == 0 && s.total() == 0);

    std::vector<int> owner(4096, 0);  // 0: free
    std::vector<std::pair<std::uint32_t, std::uint32_t>> held;
    s.give(0, 4096);
    std::uint32_t seed = 7;
    const auto next = [&] { return (seed = seed * 1664525u + 1013904223u) >> 16; };
    bool sound = true;
    for (int i = 0; i < 20000; ++i) {
        if (const std::uint32_t size = (next() % 64 + 1) * 4; next() % 2 == 0) {
            if (const auto at = s.take(size)) {
                for (std::uint32_t k = 0; k < size; ++k) sound = sound && owner[*at + k]++ == 0;
                held.emplace_back(*at, size);
            }
        } else if (!held.empty()) {
            std::swap(held[next() % held.size()], held.back());
            for (std::uint32_t k = 0; k < held.back().second; ++k) --owner[held.back().first + k];
            s.give(held.back().first, held.back().second);
            held.pop_back();
        }
    }
    for (const auto& [at, size] : held) s.give(at, size);
    CHECK(sound && s.count() == 1 && s.total() == 4096);
}

// Level::find against a look at every block: packed, uniform, wide and missing sections, over chunk borders and the world's bottom.
void test_level_find() {
    using namespace falcon;
    {  // Chunk::top: kept, and right again after every change to its column
        Level level;
        level.putChunk({0, 0}, std::make_shared<Chunk>());
        const Chunk& c = *level.chunk({0, 0});
        const Block some = static_cast<Block>(1);
        CHECK(c.top(3, 4) == kMinY);
        CHECK(level.setBlock(3, 70, 4, some) && c.top(3, 4) == 71);
        CHECK(level.setBlock(3, 200, 4, some) && c.top(3, 4) == 201 && c.top(4, 4) == kMinY);
        CHECK(level.setBlock(3, 200, 4, Block::Air) && c.top(3, 4) == 71);
        CHECK(level.setBlock(3, kMaxY - 1, 4, some) && c.top(3, 4) == kMaxY);
        Chunk copy = c;  // (a copy looks for itself: its sections may be other ones)
        copy.sections = {};
        CHECK(copy.top(3, 4) == kMinY && c.top(3, 4) == kMaxY);
        level.putChunk({16, 0}, std::make_shared<Chunk>());  // (the same place among the chunks found last)
        CHECK(level.chunk({16, 0}) != level.chunk({0, 0}) && level.chunk({0, 0}) == &c && level.chunk({32, 0}) == nullptr);
    }
    Level level;
    std::uint32_t seed = 3;
    const auto next = [&] { return (seed = seed * 1664525u + 1013904223u) >> 16; };
    for (int cx = -1; cx <= 1; ++cx) {
        for (int cz = -1; cz <= 0; ++cz) {
            auto c = std::make_shared<Chunk>();
            for (int s = 0; s < 4; ++s) {
                SectionBuilder b;
                const unsigned kinds = s == 0 ? 3u : s == 1 ? 40u : 600u;
                if (s == 3) b.fill(static_cast<Block>(cx + 6));
                else
                    for (Block& at : b.raw()) at = static_cast<Block>(next() % kinds);
                c->sections[static_cast<std::size_t>(s)] = b.build();
            }
            level.putChunk({cx, cz}, c);
        }
    }
    for (const int wanted : {1, 5, 6, 39, 599, 601}) {
        const auto is = [&](Block b) { return static_cast<int>(b) == wanted; };
        std::vector<std::array<int, 3>> plain, found;
        for (int y = kMinY - 5; y <= kMinY + 60; ++y)
            for (int z = -13; z <= 20; ++z)
                for (int x = -20; x <= 13; ++x)
                    if (is(level.block(x, y, z))) plain.push_back({x, y, z});
        level.find(-20, kMinY - 5, -13, 13, kMinY + 60, 20, is, [&](int x, int y, int z, Block) { found.push_back({x, y, z}); });
        std::sort(plain.begin(), plain.end());
        std::sort(found.begin(), found.end());
        CHECK(plain == found && plain.empty() == (wanted == 601));
    }
}

// The 3DS's 3D: whatever is nearest is about on the screen, the horizon 8 pixels behind it, and nothing far out of it.
void test_stereo() {
    using namespace falcon;
    const auto pixels = [](const Stereo& s, float w) {
        const auto line = stereoLine(s);
        return 8.0f * (line[0] * w + line[1]) / w;
    };
    for (float nearest = kNearestLeast; nearest <= kNearestMost; nearest += 0.05f) {
        const Stereo s{nearest, false};
        CHECK(std::abs(pixels(s, nearest)) < 0.45f);
        CHECK(std::abs(pixels(s, 16.0f) - 8.0f) < 1.0f / 3.0f && std::abs(pixels(s, 96.0f) - 8.0f) < 0.45f);
        CHECK(pixels(s, 4.0f) > 5.5f && pixels(s, 4.0f) < pixels(s, 8.0f));
    }
    const Stereo hand{1.0f, true};
    CHECK(pixels(hand, 0.35f) > -2.0f && pixels(hand, 1.2f) < 2.0f);
    float now = kNearestMost;
    for (int i = 0; i < 15; ++i) now = nearestLater(now, 0.0f, 1.0f / 60.0f);
    CHECK(now < 0.3f && now >= kNearestLeast);  // (a quarter of a second to a wall)
    CHECK(nearestLater(now, 1.0f, 1.0f / 60.0f) < 0.4f && nearestLater(now, 9.0f, 100.0f) <= kNearestMost);
}
