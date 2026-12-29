// Client tests: audio, zip, save.
#include "test_support.hpp"
#include "falcon/assets/file_bundle.hpp"

#include "falcon/assets/data_packs.hpp"
#include "falcon/world/new_world.hpp"
#include "falcon/world/dimensions.hpp"
#include "falcon/world/enchantments.hpp"
#include "falcon/worldgen/random.hpp"
#include "falcon/game/command_data.hpp"

#include "falcon/text/text_layout.hpp"
#include "falcon/game/how_to_play_screen.hpp"
#include "falcon/ui/keyboard_screen.hpp"
#include "falcon/platform/memory.hpp"

void test_audio_mixer() {
    using falcon::AudioEngine;
    AudioEngine engine(AudioEngine::Mode::Offline, 48000);
    CHECK(engine.available() && engine.sampleRate() == 48000);
    std::vector<float> out(2 * 480);

    // A mono sound plays on both channels at its volume.
    engine.playSound(makeSound(48000, 1, 1000, 0.8f), 0.5f);
    engine.render(out.data(), 480);
    CHECK(near(out[0], 0.4f) && near(out[1], 0.4f) && near(out[2 * 479], 0.4f));
    CHECK(near(engine.takePeak(), 0.4f));
    CHECK(near(engine.takePeak(), 0.0f));  // the peak resets when read

    // One still being decoded is silent but there; it starts from its beginning when the sound comes, and ends if none does.
    {
        AudioEngine later(AudioEngine::Mode::Offline, 48000);
        const std::uint64_t id = later.playLater(0.5f), missing = later.playLater(0.5f);
        later.render(out.data(), 480);
        CHECK(near(out[0], 0.0f) && later.isSoundActive(id) && later.isSoundActive(missing));
        later.giveSound(id, makeSound(48000, 1, 480, 0.8f));
        later.giveSound(missing, nullptr);
        CHECK(!later.isSoundActive(missing));
        later.render(out.data(), 480);
        CHECK(near(out[0], 0.4f) && near(out[2 * 479], 0.4f));
        const std::uint64_t noStream = later.playLater(0.5f);  // (a streamed one whose file did not open)
        later.giveStream(noStream, nullptr);
        CHECK(!later.isSoundActive(noStream));
        const std::uint64_t stopped = later.playLater(0.5f);
        later.stopSound(stopped);
        later.giveSound(stopped, makeSound(48000, 1, 480, 0.8f));
        CHECK(!later.isSoundActive(stopped));
    }

    // 1000 frames at 48 kHz: still playing after 480, finished after 1000.
    engine.render(out.data(), 480);
    CHECK(near(out[2 * 479], 0.4f));
    engine.render(out.data(), 480);  // frames 960..1000 play, then silence
    CHECK(near(out[2 * 39], 0.4f) && near(out[2 * 41], 0.0f));
    engine.render(out.data(), 480);
    CHECK(near(out[0], 0.0f));

    // A sound from the right is louder there, and one played faster ends sooner.
    {
        const std::uint64_t voice = engine.playSound(makeSound(48000, 1, 1000, 0.4f), 0.5f);
        engine.setSoundPan(voice, 1.0f);
        engine.setSoundPitch(voice, 4.0f);
        engine.render(out.data(), 480);
        CHECK(out[1] > 0.25f && out[0] < 0.1f && out[0] > 0.0f && near(out[2 * 300], 0.0f));
        engine.takePeak();
    }

    // Directional Audio: from the right the left ear hears it later, and less of it.
    {
        engine.setDirectional(true);
        const std::uint64_t voice = engine.playSound(makeSound(48000, 1, 1000, 0.4f), 0.5f);
        engine.setSoundPan(voice, 1.0f);
        engine.render(out.data(), 480);
        CHECK(out[2 * 20] == 0.0f && out[2 * 20 + 1] > 0.2f && out[2 * 400] > 0.0f && out[2 * 400] < out[2 * 400 + 1]);
        engine.stopSound(voice);
        engine.setDirectional(false);
        engine.takePeak();
    }

    // A looping voice starts over and keeps playing; its volume can change while it plays; stopped, it is gone.
    {
        const std::uint64_t loop = engine.playSound(makeSound(48000, 1, 300, 0.8f), 0.5f, 1.0f, true);
        for (int i = 0; i < 3; ++i) engine.render(out.data(), 480);
        CHECK(engine.isSoundActive(loop) && near(out[2 * 479], 0.4f));
        engine.setSoundVolume(loop, 0.25f);
        engine.render(out.data(), 480);
        CHECK(near(out[0], 0.2f));
        engine.stopSound(loop);
        engine.render(out.data(), 480);
        CHECK(!engine.isSoundActive(loop) && near(out[0], 0.0f));
    }

    // Two voices add up and the output is clipped to [-1, 1].
    engine.playSound(makeSound(48000, 1, 500, 0.9f), 1.0f);
    engine.playSound(makeSound(48000, 1, 500, 0.9f), 1.0f);
    engine.render(out.data(), 480);
    CHECK(near(out[0], 1.0f));
    engine.render(out.data(), 480);  // let the last 20 frames of both voices finish

    // Stereo sounds keep their channels; pitch 2 plays twice as fast.
    auto stereo = std::make_shared<falcon::PcmSound>();
    stereo->sampleRate = 48000;
    stereo->channels = 2;
    for (int i = 0; i < 400; ++i) {
        stereo->samples.push_back(0.2f);
        stereo->samples.push_back(-0.6f);
    }
    engine.playSound(stereo, 1.0f, 2.0f);
    engine.render(out.data(), 480);
    CHECK(near(out[0], 0.2f) && near(out[1], -0.6f));
    CHECK(near(out[2 * 150], 0.2f));  // 150 output frames = 300 source frames: still playing
    CHECK(near(out[2 * 250], 0.0f));  // 250 output frames > 200: finished
    CHECK(engine.stats().soundsStarted == 7);

    // A sample rate mismatch resamples: 300 frames at 24 kHz last 600 frames at 48 kHz.
    engine.playSound(makeSound(24000, 1, 300, 0.5f), 1.0f);
    engine.render(out.data(), 480);
    CHECK(near(out[2 * 479], 0.5f));  // output frame 479 is still inside the sound
    engine.render(out.data(), 480);
    CHECK(near(out[2 * 119], 0.5f) && near(out[2 * 121], 0.0f));  // ends at output frame 600
}

void test_sound_registry() {
    const auto registry = falcon::SoundRegistry::parse(R"({
      "ui.button.click": {"sounds": ["random/click_stereo"]},
      "music.menu": {"sounds": [
        {"name": "music/game/ebb", "stream": true, "volume": 0.4, "weight": 2},
        {"name": "music/menu/mutation", "stream": true}]},
      "redirect": {"sounds": [{"name": "ui.button.click", "type": "event", "volume": 0.5, "pitch": 2.0}]},
      "loop_a": {"sounds": [{"name": "loop_b", "type": "event"}]},
      "loop_b": {"sounds": [{"name": "loop_a", "type": "event"}]},
      "empty": {"sounds": []},
      "broken": 7
    })");
    CHECK(registry.size() == 6);  // "broken" is not an event
    std::mt19937 rng(1);

    const auto click = registry.pick("ui.button.click", rng);
    CHECK(click && click->name == "random/click_stereo" && click->volume == 1.0f && !click->stream);

    // Redirects follow the other event and multiply volume and pitch.
    const auto redirected = registry.pick("redirect", rng);
    CHECK(redirected && redirected->name == "random/click_stereo");
    CHECK(redirected && near(redirected->volume, 0.5f) && near(redirected->pitch, 2.0f));

    CHECK(!registry.pick("empty", rng).has_value());
    CHECK(!registry.pick("nope", rng).has_value());
    CHECK(!registry.pick("loop_a", rng).has_value());  // redirect cycles terminate

    // Weights: "ebb" (weight 2, volume 0.4) is picked about twice as often as "mutation".
    int ebb = 0;
    const int rolls = 3000;
    for (int i = 0; i < rolls; ++i) {
        const auto m = registry.pick("music.menu", rng);
        CHECK(m && m->stream);
        if (m && m->name == "music/game/ebb") {
            ++ebb;
            CHECK(near(m->volume, 0.4f));
        }
    }
    CHECK(ebb > rolls * 60 / 100 && ebb < rolls * 73 / 100);  // expected 66.7%
}

void test_sound_system_and_music() {
    namespace fs = std::filesystem;
    const fs::path empty = fs::temp_directory_path() / "falcon_empty_assets";
    fs::create_directories(empty);
    const falcon::ResourceManager resources(empty);
    falcon::AudioEngine engine(falcon::AudioEngine::Mode::Offline, 48000);
    falcon::GameOptions options;
    falcon::SoundSystem sounds(resources, engine, options, 1);

    // Volume math: clamp(instance) * clamp(category slider * master slider).
    options.setVolume(falcon::SoundSource::Master, 0.5);
    options.setVolume(falcon::SoundSource::Ui, 0.5);
    CHECK(near(sounds.calculateVolume(0.25f, falcon::SoundSource::Ui), 0.25f * 0.25f));
    CHECK(near(sounds.calculateVolume(1.0f, falcon::SoundSource::Master), 0.5f));  // master alone
    CHECK(near(sounds.calculateVolume(4.0f, falcon::SoundSource::Music), 0.5f));   // instance clamps to 1
    options.setVolume(falcon::SoundSource::Master, 0.0);
    CHECK(sounds.calculateVolume(1.0f, falcon::SoundSource::Music) == 0.0f);
    options.setVolume(falcon::SoundSource::Master, 1.0);
    options.setVolume(falcon::SoundSource::Ui, 1.0);

    // Preview sounds by category (master, music and voice have none).
    CHECK(std::string(falcon::SoundSystem::previewEvent(falcon::SoundSource::Weather)) ==
          "entity.lightning_bolt.thunder");
    CHECK(std::string(falcon::SoundSystem::previewEvent(falcon::SoundSource::Ui)) == "ui.button.click");
    CHECK(std::string(falcon::SoundSystem::previewEvent(falcon::SoundSource::Master)).empty());
    CHECK(std::string(falcon::SoundSystem::previewEvent(falcon::SoundSource::Voice)).empty());
    CHECK(std::string(falcon::soundSourceLangKey(falcon::SoundSource::Records)) == "soundCategory.record");

    // Music scheduling (with CONSTANT frequency so the gaps are deterministic). There are no
    // sounds in the empty asset folder, so every attempt fails - the schedule is what is tested.
    options.musicFrequency = falcon::MusicFrequency::Constant;
    falcon::MusicManager music(sounds, options, 7);
    for (int i = 0; i < 99; ++i) music.tick();
    CHECK(!music.hasCurrentTrack());      // still counting down from 100 ticks (5 s)
    music.tick();                         // tick 100: the first track is started
    CHECK(music.hasCurrentTrack());
    music.tick();                         // it never started, so the game schedules the next try
    CHECK(!music.hasCurrentTrack() && music.nextSongDelay() == 99);
    for (int i = 0; i < 98; ++i) music.tick();
    CHECK(!music.hasCurrentTrack());
    music.tick();                         // 100 ticks after the failure: tries again
    CHECK(music.hasCurrentTrack());

    // update() converts real time into 50 ms ticks and never catches up by more than a second.
    falcon::MusicManager music2(sounds, options, 9);
    music2.update(0.4f);
    music2.update(0.4f);
    CHECK(music2.nextSongDelay() == falcon::MusicManager::kStartingDelay);  // 0.8 ticks: none yet
    music2.update(0.4f);                                                   // 1.2 ticks: one tick
    CHECK(music2.nextSongDelay() == falcon::MusicManager::kStartingDelay - 1);
    music2.update(1000.0f);                                                // capped at 20 ticks
    CHECK(music2.nextSongDelay() == falcon::MusicManager::kStartingDelay - 21);

    // Default frequency: the gap after a track is a uniform 20..600 ticks.
    options.musicFrequency = falcon::MusicFrequency::Default;
    falcon::MusicManager music3(sounds, options, 11);
    int lo = 1 << 30;
    int hi = 0;
    for (int i = 0; i < 500; ++i) {
        const int d = music3.nextMenuDelay();
        lo = std::min(lo, d);
        hi = std::max(hi, d);
    }
    CHECK(lo >= 20 && hi <= 600 && lo < 100 && hi > 500);
    fs::remove_all(empty);
}

void test_now_playing_toast() {
    using falcon::NowPlayingToast;
    NowPlayingToast toast;
    CHECK(toast.visiblePortion(0.0) == 0.0 && !toast.active());
    toast.show("fingerspit - Ebb", 1000.0);
    CHECK(toast.active());
    CHECK(near(static_cast<float>(toast.visiblePortion(1000.0)), 0.0f));    // just started
    CHECK(near(static_cast<float>(toast.visiblePortion(1300.0)), 0.25f));   // halfway: eased (0.5^2)
    CHECK(near(static_cast<float>(toast.visiblePortion(1600.0)), 1.0f));    // slide-in done
    CHECK(near(static_cast<float>(toast.visiblePortion(6500.0)), 1.0f));    // 5 s hold
    CHECK(near(static_cast<float>(toast.visiblePortion(6900.0)), 0.75f));   // sliding out: 1 - 0.5^2
    CHECK(near(static_cast<float>(toast.visiblePortion(7300.0)), 0.0f));    // gone
    toast.hide();
    CHECK(toast.visiblePortion(3000.0) == 0.0);

    // The notes cycle white -> light grey -> ... : at tick 0 it is the (fixed) white.
    CHECK(NowPlayingToast::noteColor(0.0) == 0xFFE6E6E6u);
    CHECK(NowPlayingToast::noteColor(0.0) != NowPlayingToast::noteColor(15 * 25.0));
    CHECK(NowPlayingToast::noteColor(12 * 30 * 25.0) == NowPlayingToast::noteColor(0.0));  // 9 s cycle
}

// ---- helpers to build zips in memory ----------------------------------------------------------
void put16(std::vector<unsigned char>& b, unsigned v) {
    b.push_back(static_cast<unsigned char>(v & 0xFF));
    b.push_back(static_cast<unsigned char>((v >> 8) & 0xFF));
}
void put32(std::vector<unsigned char>& b, unsigned v) {
    put16(b, v & 0xFFFF);
    put16(b, v >> 16);
}


std::vector<unsigned char> makeZip(const std::vector<ZipFile>& files) {
    std::vector<unsigned char> out;
    std::vector<unsigned> offsets;
    std::vector<std::vector<unsigned char>> payloads;
    for (const ZipFile& f : files) {
        std::vector<unsigned char> payload;
        if (f.deflateStored) {
            payload.push_back(0x01);  // BFINAL=1, BTYPE=00 (stored)
            put16(payload, static_cast<unsigned>(f.data.size()));
            put16(payload, static_cast<unsigned>(~f.data.size()) & 0xFFFF);
        }
        payload.insert(payload.end(), f.data.begin(), f.data.end());
        payloads.push_back(payload);

        offsets.push_back(static_cast<unsigned>(out.size()));
        put32(out, 0x04034b50);
        put16(out, 20); put16(out, 0); put16(out, f.deflateStored ? 8 : 0);
        put16(out, 0); put16(out, 0); put32(out, 0);
        put32(out, static_cast<unsigned>(payload.size())); put32(out, static_cast<unsigned>(f.data.size()));
        put16(out, static_cast<unsigned>(f.name.size())); put16(out, 0);
        out.insert(out.end(), f.name.begin(), f.name.end());
        out.insert(out.end(), payload.begin(), payload.end());
    }
    const auto centralStart = static_cast<unsigned>(out.size());
    for (std::size_t i = 0; i < files.size(); ++i) {
        put32(out, 0x02014b50);
        put16(out, 20); put16(out, 20); put16(out, 0); put16(out, files[i].deflateStored ? 8 : 0);
        put16(out, 0); put16(out, 0); put32(out, 0);
        put32(out, static_cast<unsigned>(payloads[i].size())); put32(out, static_cast<unsigned>(files[i].data.size()));
        put16(out, static_cast<unsigned>(files[i].name.size())); put16(out, 0); put16(out, 0);
        put16(out, 0); put16(out, 0); put32(out, 0); put32(out, offsets[i]);
        out.insert(out.end(), files[i].name.begin(), files[i].name.end());
    }
    const auto centralSize = static_cast<unsigned>(out.size()) - centralStart;
    put32(out, 0x06054b50);
    put16(out, 0); put16(out, 0); put16(out, static_cast<unsigned>(files.size()));
    put16(out, static_cast<unsigned>(files.size())); put32(out, centralSize); put32(out, centralStart);
    put16(out, 0);
    return out;
}

void writeBytes(const std::filesystem::path& file, const std::vector<unsigned char>& bytes) {
    std::filesystem::create_directories(file.parent_path());
    std::ofstream out(file, std::ios::binary);
    out.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

void test_recipe_toast() {
    using falcon::Item;
    using falcon::RecipeToast;
    RecipeToast toast;
    CHECK(!toast.active() && toast.portion() == 0.0 && toast.shown() == Item::Air);
    const Item a = falcon::itemRegistry().find("stone").value();
    const Item b = falcon::itemRegistry().find("dirt").value();
    const Item c = falcon::itemRegistry().find("cobblestone").value();
    toast.add({a, b});
    CHECK(toast.update(1000.0, 1.0) == 1 && toast.active());  // slides in: 600 ms, eased by the square
    CHECK(toast.update(1300.0, 1.0) == 0 && near(static_cast<float>(toast.portion()), 0.25f));
    CHECK(toast.update(1600.0, 1.0) == 0 && near(static_cast<float>(toast.portion()), 1.0f) && toast.shown() == a);
    toast.update(4100.0, 1.0);  // 5 s split between the two: the second one from 4100
    CHECK(toast.shown() == b);
    // An unlock while it is up is added to it and pushes the hiding back: 4200 + 5000 = 9200, not 6600.
    toast.add({c});
    CHECK(toast.update(4200.0, 1.0) == 0);
    CHECK(toast.update(8900.0, 1.0) == 0 && near(static_cast<float>(toast.portion()), 1.0f));
    CHECK(toast.update(9200.0, 1.0) == -1);  // the slide-out starts
    CHECK(toast.update(9900.0, 1.0) == 0 && !toast.active());  // gone after the 600 ms slide
}

// A data pack's files over the game's: a .zip over a folder, an overlay, a filter, tags put together, names of another namespace.
void test_data_packs() {
    namespace fs = std::filesystem;
    namespace dp = falcon::datapacks;
    const fs::path base = fs::temp_directory_path() / "falcon_test_packs";
    fs::remove_all(base);
    const auto write = [&](const std::string& path, const std::string& text) {
        fs::create_directories((base / path).parent_path());
        std::ofstream(base / path, std::ios::binary) << text;
    };
    const fs::path game = base / "game" / "data" / "minecraft";
    write("game/data/minecraft/worldgen/noise/a.json", "game a");
    write("game/data/minecraft/worldgen/noise/b.json", "game b");
    write("game/data/minecraft/tags/block/t.json", R"({"values":["stone"]})");
    write("one/pack.mcmeta", R"({"pack":{"description":"One","min_format":129,"max_format":129},"filter":{"block":[{"path":"worldgen/noise/b.*"}]}})");
    write("one/data/minecraft/tags/block/t.json", R"({"values":["dirt"]})");
    write("one/data/x/worldgen/noise/deep/c.json", "one c");
    writeBytes(base / "two.zip", makeZip({{"pack.mcmeta", R"({"pack":{"description":"Two","pack_format":129},"overlays":{"entries":[{"directory":"new","min_format":129,"max_format":200}]}})"},
                                          {"data/minecraft/worldgen/noise/a.json", "two a"},
                                          {"new/data/minecraft/worldgen/noise/a.json", "two new a", true}}));
    write("old/pack.mcmeta", R"({"pack":{"description":"Old","pack_format":61}})");
    // A world type a pack adds, and its flat one as layers.
    write("types/pack.mcmeta", R"({"pack":{"description":"Types","min_format":129,"max_format":129}})");
    write("types/data/minecraft/tags/worldgen/world_preset/normal.json", R"({"values":["minecraft:normal","x:low"]})");
    write("types/data/x/worldgen/world_preset/low.json",
          R"({"dimensions":{"minecraft:overworld":{"generator":{"type":"minecraft:flat","settings":{"biome":"minecraft:desert","layers":[{"block":"sand","height":3}]}}}}})");
    const auto types = falcon::worldTypeIds({base / "types"});
    CHECK(types.size() == 6 && types.back() == "x:low" && falcon::worldTypeKey(types.back()) == "generator.x.low" && falcon::worldTypeFallback("x:very_low") == "Very Low");
    falcon::NewWorldSettings chosen;
    chosen.dataPacks = {base / "types"};
    falcon::chooseWorldType(chosen, types, 5);
    CHECK(chosen.preset == "x:low" && falcon::worldTypeIndex(chosen, types) == 5);
    CHECK(falcon::withPackPreset(chosen).type == falcon::NewWorldType::Superflat && falcon::withPackPreset(chosen).flat == "3*minecraft:sand;minecraft:desert");
    write("types/data/minecraft/dimension/overworld.json", R"({"generator":{"type":"minecraft:noise","settings":"minecraft:overworld"}})");
    chosen.preset.clear();
    chosen.type = falcon::NewWorldType::Superflat;
    CHECK(falcon::withPackPreset(chosen).type == falcon::NewWorldType::Default);  // (the pack's own Overworld stands)
    fs::remove_all(base / "types");
    // A pack's enchantment provider for mobs' gear; without one there is none.
    write("gear/data/minecraft/enchantment/mending.json", R"({"max_level":1})");
    std::string problem;
    falcon::worldgen::XoroshiroRandomSource roll(1);
    CHECK(!falcon::Enchantments::load(base / "gear", problem)->spawnGear(roll, falcon::ItemStack{}, 1.0f));
    write("gearpack/pack.mcmeta", R"({"pack":{"description":"Gear","min_format":129,"max_format":129}})");
    write("gearpack/data/minecraft/enchantment_provider/mob_spawn_equipment.json", R"({"type":"minecraft:single","enchantment":"minecraft:mending","level":5})");
    dp::use(base / "gear", {base / "gearpack"});
    const auto changed = falcon::Enchantments::load(base / "gear", problem);  // (the picks point into it)
    const auto gear = changed->spawnGear(roll, falcon::ItemStack{}, 1.0f);
    CHECK(gear && gear->size() == 1 && (*gear)[0].first->id == "mending" && (*gear)[0].second == 1);
    dp::use(base / "gear", {});
    fs::remove_all(base / "gear"), fs::remove_all(base / "gearpack");
    // Armour trims: the game's and a pack's own, by id.
    write("trims/data/minecraft/trim_material/quartz.json", R"({"palette_id":"minecraft:trim/quartz","description":{"color":"#E3D4C4","translate":"trim_material.minecraft.quartz"}})");
    write("trimpack/pack.mcmeta", R"({"pack":{"description":"T","min_format":129,"max_format":129}})");
    write("trimpack/data/x/trim_material/ruby.json", R"({"palette_id":"x:trim/ruby","description":{"color":"#FF0000","translate":"ruby"}})");
    dp::use(base / "trims", {base / "trimpack"});
    falcon::loadTrims(base / "trims");
    CHECK(falcon::trimMaterial("quartz") && falcon::trimMaterial("quartz")->color == 0xFFE3D4C4u);
    CHECK(falcon::trimMaterial("x:ruby") && falcon::trimMaterial("x:ruby")->asset == "x:trim/ruby" && !falcon::trimPattern("x:ruby"));
    dp::use(base / "trims", {});
    fs::remove_all(base / "trims"), fs::remove_all(base / "trimpack");
    // A pack's dimensions: listed, with their type's rules; a world keeps each one's number when the packs change.
    write("dims/pack.mcmeta", R"({"pack":{"description":"D","min_format":129,"max_format":129}})");
    write("dims/data/x/dimension/sky.json", R"({"type":"x:sky","generator":{"type":"minecraft:flat","settings":{"layers":[]}}})");
    write("dims/data/x/dimension_type/sky.json", R"({"has_skylight":false,"has_ceiling":false,"coordinate_scale":16,"min_y":0,"height":256,"attributes":{"minecraft:gameplay/water_evaporates":true}})");
    write("dimworld/data/minecraft/dummy.json", "{}");
    CHECK(falcon::dimensionRules(base / "dimworld", "minecraft:the_nether").scale == 8.0 && falcon::packDimensions(base / "dimworld").empty());
    dp::use(base / "dimworld", {base / "dims"});
    CHECK(falcon::packDimensions(base / "dimworld") == std::vector<std::string>{"x:sky"});
    const falcon::DimensionRules sky = falcon::dimensionRules(base / "dimworld", "x:sky");
    CHECK(sky.monsterLightMax == 7 && sky.monsterBlockLight == 0);
    CHECK(!sky.skylight && sky.waterEvaporates && sky.scale == 16.0 && sky.minY == 0 && sky.height == 256);
    CHECK(falcon::worldDimensions(base / "dimworld", {"x:sky"}).at(3) == "x:sky");
    const auto later = falcon::worldDimensions(base / "dimworld", {"a:new"});  // (x:sky's pack off, another on)
    CHECK(later.size() == 5 && later[3] == "x:sky" && later[4] == "a:new");
    dp::use(base / "dimworld", {});
    fs::remove_all(base / "dims"), fs::remove_all(base / "dimworld");
    CHECK(dp::discover(base).size() == 3);  // one, old, two.zip
    CHECK(dp::inspect(base / "two.zip").description == "Two" && dp::inspect(base / "two.zip").problem.empty());
    CHECK(dp::inspect(base / "old").usable && !dp::inspect(base / "old").problem.empty());
    CHECK(!dp::inspect(base / "game").usable);
    // (A format written as a float is the same number: Nice Mob Variants says 129.0.)
    write("float/pack.mcmeta", R"({"pack":{"description":"F","min_format":129.0,"max_format":129.0}})");
    CHECK(dp::inspect(base / "float").usable && dp::inspect(base / "float").problem.empty());
    fs::remove_all(base / "float");

    dp::use(base / "game", {base / "one", base / "two.zip"});
    CHECK(dp::read(game / "worldgen" / "noise" / "a.json") == std::optional<std::string>("two new a"));
    CHECK(!dp::read(game / "worldgen" / "noise" / "b.json"));  // (the first pack's filter)
    CHECK(dp::read(dp::in(game / "worldgen" / "noise", "x:deep/c")) == std::optional<std::string>("one c"));
    CHECK(dp::read(game / "tags" / "block" / "t.json") == std::optional<std::string>(R"({"values":["stone","dirt"]})"));
    const auto files = dp::list(game / "worldgen" / "noise");
    CHECK(files.size() == 2 && dp::idOf(game / "worldgen" / "noise", files[0]) == "minecraft:a" && dp::idOf(game / "worldgen" / "noise", files[1]) == "x:deep/c");
    const auto revision = dp::revision();
    dp::use(base / "game", {});
    CHECK(revision != 0 && dp::revision() == 0 && dp::read(game / "worldgen" / "noise" / "b.json") == std::optional<std::string>("game b"));
    // A pack's chat type: the format as its own key, the parameters in the order it names, its colour.
    CHECK(falcon::decorateChat(R"({"chat":{"translation_key":"* %2$s by %1$s","parameters":["sender","content"],"style":{"color":"gold"}}})",
                               [](const std::string& key) { return key; }, "A", "hi") == "\xC2\xA7" "6* hi by A");
    // The player is told once when a world's packs have changed.
    fs::create_directories(base / "world");
    const std::vector<fs::path> one{base / "one"};
    CHECK(falcon::worldPackNotes(base / "world", one).empty() && falcon::worldPackNotes(base / "world", one).empty());
    CHECK(falcon::worldPackNotes(base / "world", {}).size() == 1 && falcon::worldPackNotes(base / "world", {}).empty());
    fs::remove_all(base);
}

// The consoles' one file of small files reads as the files themselves do, and what is not in it comes from the card.
void test_file_bundle() {
    using namespace falcon;
    namespace fs = std::filesystem;
    const fs::path root = fs::temp_directory_path() / "falcon_bundle_test";
    fs::remove_all(root);
    const auto write = [&](const std::string& name, const std::string& text) {
        fs::create_directories((root / name).parent_path());
        std::ofstream(root / name, std::ios::binary) << text;
    };
    const auto text = [&](const std::string& name) {
        const auto b = readWholeFile(root / name);
        return b ? std::string(b->begin(), b->end()) : std::string("(none)");
    };
    for (int i = 0; i < 3000; ++i) write("data/minecraft/recipe/r" + std::to_string(i) + ".json", "{\"n\": " + std::to_string(i) + "}");
    std::string big;  // (more than a block, and not one that packs well)
    std::uint32_t r = 1;
    for (int i = 0; i < 100000; ++i) big += static_cast<char>((r = r * 1664525u + 1013904223u) >> 24);
    write("data/minecraft/structure/deep/big.nbt", big);
    write("data/minecraft/tags/item/empty.json", "");
    write("assets/minecraft/models/block/stone.json", "stone");
    write("assets/minecraft/lang/en_us.json", "words");
    write("assets/minecraft/sounds/a.ogg", "sound");
    const auto before = datapacks::list(root / "data/minecraft/recipe");
    const auto made = bundle::makeOf(root);
    CHECK(made.error.empty() && made.names.size() == 3003);
    std::ofstream(root / "files.fcb", std::ios::binary).write(reinterpret_cast<const char*>(made.bytes.data()), static_cast<std::streamsize>(made.bytes.size()));
    std::string huge(200 * 1024, 'x');
    write("data/minecraft/structure/deep/huge.nbt", huge);
    const auto withHuge = bundle::makeOf(root);
    CHECK(withHuge.names.size() == 3003);  // (too big to go in, but its folder's list has it)
    std::ofstream(root / "files.fcb", std::ios::binary).write(reinterpret_cast<const char*>(withHuge.bytes.data()), static_cast<std::streamsize>(withHuge.bytes.size()));
    fs::remove_all(root / "data"), fs::remove_all(root / "assets/minecraft/models");
    write("data/minecraft/structure/deep/huge.nbt", huge);
    CHECK(text("data/minecraft/recipe/r7.json") == "(none)");
    CHECK(bundle::mount(root / "files.fcb", root));
    bool same = true;
    for (int i = 0; i < 3000; ++i) same = same && text("data/minecraft/recipe/r" + std::to_string(i) + ".json") == "{\"n\": " + std::to_string(i) + "}";
    CHECK(same);
    CHECK(text("data/minecraft/structure/deep/big.nbt") == big);
    CHECK(text("data/minecraft/tags/item/empty.json").empty());
    CHECK(text("assets/minecraft/models/block/stone.json") == "stone");
    CHECK(text("assets/minecraft/lang/en_us.json") == "words");  // (from the card)
    CHECK(text("data/minecraft/recipe/none.json") == "(none)" && bundle::missing(root / "data/minecraft/recipe/none.json"));
    CHECK(text("data/minecraft/structure/deep/huge.nbt") == huge && !bundle::missing(root / "data/minecraft/structure/deep/huge.nbt"));
    CHECK(bundle::missing(root / "data/somepack/tags/block/a.json") && !bundle::isFolder(root / "data/somepack/tags") && !bundle::isFolder(root / "data/minecraft/none") && bundle::isFolder(root / "data/minecraft/recipe"));
    CHECK(!bundle::missing(root / "assets/minecraft/sounds/b.ogg"));  // (not one of its folders: the card knows)
    CHECK(datapacks::list(root / "data/minecraft/recipe") == before);
    CHECK(datapacks::list(root / "data/minecraft/structure", ".nbt").size() == 2);
    CHECK(datapacks::exists(root / "data/minecraft/recipe/r1.json") && !datapacks::exists(root / "data/minecraft/recipe/none.json"));
    CHECK(bundle::isFolder(root / "data/minecraft/recipe") && bundle::isFolder(root / "data/minecraft/structure/deep") && !bundle::isFolder(root / "data/minecraft/loot_table"));
    bundle::unmount();
    fs::resize_file(root / "files.fcb", withHuge.bytes.size() - 10);  // (a copy that was cut off: the files themselves are read)
    CHECK(!bundle::mount(root / "files.fcb", root) && !bundle::mounted());
    fs::remove_all(root);
}

void test_zip_archive() {
    {  // The PNG decoder's memory is operator new's (malloc's failures never reached the Wii's reserve: a villager's screen ended the game).
        const std::filesystem::path file = std::filesystem::temp_directory_path() / "falcon_decode_test.png";
        const std::vector<unsigned char> grey(2048 * 2048 * 4, 0x80);
        CHECK(falcon::writePng(file, 2048, 2048, grey.data()));
        {  // a world's picture: the middle square, the right way up, however many rows are read at a time
            for (const auto& [w, h] : {std::pair{400, 240}, std::pair{640, 480}, std::pair{1920, 1080}}) {
                const auto icon = falcon::worldIcon(w, h, [&, w = w, h = h](int x, int y, int cw, int ch, unsigned char* out) {
                    CHECK(x >= 0 && y >= 0 && x + cw <= w && y + ch <= h);
                    for (int r = 0; r < ch; ++r)
                        for (int c = 0; c < cw; ++c, out += 4) out[0] = x + c < w / 2 ? 0 : 200, out[1] = y + r < h / 2 ? 0 : 200, out[2] = static_cast<unsigned char>(x + c < (w - h) / 2 ? 255 : 0), out[3] = 0;
                });
                const auto at = [&](int x, int y, int c) { return static_cast<int>(icon[static_cast<std::size_t>((y * 64 + x) * 4 + c)]); };
                CHECK(icon.size() == 64 * 64 * 4 && at(0, 0, 0) == 0 && at(63, 0, 0) == 200 && at(0, 0, 1) == 200 && at(0, 63, 1) == 0);
                CHECK(at(31, 5, 0) == 0 && at(32, 5, 0) == 200 && at(0, 31, 1) == 200 && at(0, 32, 1) == 0 && at(0, 9, 2) == 0 && at(9, 9, 3) == 255);
            }
        }
        std::ifstream in(file, std::ios::binary);
        std::vector<unsigned char> png((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
        in.close();
        std::filesystem::remove(file);
        const std::size_t before = falcon::heapBytes();
        const auto image = falcon::decodePng(png);
        CHECK(image && image->width == 2048 && image->rgba == grey);
        CHECK(before == 0 || falcon::heapPeakBytes() >= before + 2 * grey.size());  // (the decoder's copy and ours, both counted)
        png.resize(png.size() / 2);
        CHECK(!falcon::decodePng(png));  // cut short: no picture, no crash
    }
    const auto zip = falcon::ZipArchive::fromBytes(makeZip({
        {"pack.mcmeta", R"({"pack":{"description":"hi"}})", false},
        {"assets/x.txt", "deflated payload", true},
    }));
    CHECK(zip.has_value());
    if (!zip) return;
    CHECK(zip->entryCount() == 2 && zip->contains("pack.mcmeta") && !zip->contains("nope"));
    CHECK(zip->readText("pack.mcmeta") == R"({"pack":{"description":"hi"}})");
    CHECK(zip->readText("assets/x.txt") == "deflated payload");  // method 8 goes through the inflater
    CHECK(!zip->read("missing").has_value());
    CHECK(!falcon::ZipArchive::fromBytes({1, 2, 3}).has_value());   // not a zip
    {  // with FALCON_LOW_MEM the file is read piece by piece instead of mapped
        const auto file = std::filesystem::temp_directory_path() / "falcon_zip_test.zip";
        const auto bytes = makeZip({{"a/b.txt", "stored", false}, {"c.txt", "deflated deflated deflated", true}});
        std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
#ifdef _WIN32
        _putenv_s("FALCON_LOW_MEM", "1");
#else
        setenv("FALCON_LOW_MEM", "1", 1);
#endif
        {
            const auto onDisk = falcon::ZipArchive::open(file);
            CHECK(onDisk && onDisk->entryCount() == 2 && onDisk->readText("a/b.txt") == "stored" && onDisk->readText("c.txt") == "deflated deflated deflated");
        }
        {  // a table of contents larger than the piece that is read at once
            std::vector<ZipFile> many;
            for (int i = 0; i < 3000; ++i) many.push_back({"assets/pack/textures/item/picture_" + std::to_string(i) + ".png", std::to_string(i * 7), false});
            const auto big = makeZip(many);
            std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(big.data()), static_cast<std::streamsize>(big.size()));
            const auto onDisk = falcon::ZipArchive::open(file);
            bool all = onDisk && onDisk->entryCount() == 3000 && onDisk->entryNames().size() == 3000 && !onDisk->contains("assets/pack/textures/item/picture_3000.png");
            for (int i = 0; all && i < 3000; i += 37) all = onDisk->readText("assets/pack/textures/item/picture_" + std::to_string(i) + ".png") == std::to_string(i * 7);
            CHECK(all);
            // The stamp (what kept item pictures are filed under) goes by what is in a zip, never by its date: the Wii's are not to be trusted.
            const std::string before = onDisk ? onDisk->stamp() : std::string();
            std::filesystem::last_write_time(file, std::filesystem::last_write_time(file) - std::chrono::hours(1));
            const auto dated = falcon::ZipArchive::open(file);
            CHECK(dated && !before.empty() && dated->stamp() == before);
            auto other = many;
            other.back().data += "!";
            const auto changed = makeZip(other);
            std::ofstream(file, std::ios::binary).write(reinterpret_cast<const char*>(changed.data()), static_cast<std::streamsize>(changed.size()));
            const auto again = falcon::ZipArchive::open(file);
            CHECK(again && again->stamp() != before);
        }
#ifdef _WIN32
        _putenv_s("FALCON_LOW_MEM", "");
#else
        unsetenv("FALCON_LOW_MEM");
#endif
        std::filesystem::remove(file);
    }
}

void writeText(const std::filesystem::path& file, const std::string& text) {
    writeBytes(file, std::vector<unsigned char>(text.begin(), text.end()));
}

// --- tiny NBT writer for the tests (big-endian, like the real format) ---
void nbtBE(std::vector<unsigned char>& out, unsigned long long v, int bytes) {
    for (int i = bytes - 1; i >= 0; --i) out.push_back(static_cast<unsigned char>(v >> (8 * i)));
}
void nbtName(std::vector<unsigned char>& out, const std::string& s) {
    nbtBE(out, s.size(), 2);
    out.insert(out.end(), s.begin(), s.end());
}
void nbtHead(std::vector<unsigned char>& out, int type, const std::string& name) {
    out.push_back(static_cast<unsigned char>(type));
    nbtName(out, name);
}

// A gzip stream around `data` using one stored deflate block (the CRC is not checked by the reader).
std::vector<unsigned char> gzipStored(const std::vector<unsigned char>& data) {
    std::vector<unsigned char> out = {0x1f, 0x8b, 8, 0, 0, 0, 0, 0, 0, 0xff, 0x01};
    out.push_back(static_cast<unsigned char>(data.size() & 0xFF));
    out.push_back(static_cast<unsigned char>(data.size() >> 8));
    out.push_back(static_cast<unsigned char>(~data.size() & 0xFF));
    out.push_back(static_cast<unsigned char>((~data.size() >> 8) & 0xFF));
    out.insert(out.end(), data.begin(), data.end());
    for (int i = 0; i < 4; ++i) out.push_back(0);  // CRC32 (unchecked)
    for (int i = 0; i < 4; ++i) out.push_back(static_cast<unsigned char>(data.size() >> (8 * i)));
    return out;
}

void test_nbt() {
    std::vector<unsigned char> nbt;
    nbtHead(nbt, 10, "");                                          // root compound
    nbtHead(nbt, 10, "Data");
    nbtHead(nbt, 8, "LevelName"); nbtName(nbt, "My World");
    nbtHead(nbt, 3, "GameType"); nbtBE(nbt, 1, 4);
    nbtHead(nbt, 1, "hardcore"); nbtBE(nbt, 1, 1);
    nbtHead(nbt, 4, "LastPlayed"); nbtBE(nbt, 1700000000123ULL, 8);
    nbtHead(nbt, 5, "SpawnAngle"); nbtBE(nbt, 0x3FC00000u, 4);       // float 1.5
    nbtHead(nbt, 7, "Bytes"); nbtBE(nbt, 2, 4); nbt.push_back(0xFF); nbt.push_back(0x05);
    nbtHead(nbt, 9, "List"); nbt.push_back(3); nbtBE(nbt, 2, 4); nbtBE(nbt, 7, 4); nbtBE(nbt, 8, 4);
    nbtHead(nbt, 10, "Version");
    nbtHead(nbt, 8, "Name"); nbtName(nbt, "26.3");
    nbt.push_back(0);                                              // end Version
    nbt.push_back(0);                                              // end Data
    nbt.push_back(0);                                              // end root

    for (const auto& bytes : {nbt, gzipStored(nbt)}) {            // raw and gzip-compressed
        const auto root = falcon::parseNbt(bytes);
        CHECK(root.has_value());
        if (!root) continue;
        const falcon::NbtTag* data = root->get("Data");
        CHECK(data != nullptr);
        if (data == nullptr) continue;
        CHECK(data->getString("LevelName") == "My World" && data->getString("nope", "dflt") == "dflt");
        CHECK(data->getInt("GameType") == 1 && data->getBool("hardcore") && !data->getBool("missing"));
        CHECK(data->getInt("LastPlayed") == 1700000000123LL && data->getInt("absent", 42) == 42);
        CHECK(near(static_cast<float>(data->getDouble("SpawnAngle")), 1.5f));
        const falcon::NbtTag* bytesTag = data->get("Bytes");
        CHECK(bytesTag != nullptr && bytesTag->numbers.size() == 2 && bytesTag->numbers[0] == -1 && bytesTag->numbers[1] == 5);
        const falcon::NbtTag* list = data->get("List");
        CHECK(list != nullptr && list->items.size() == 2 && list->items[1].integer == 8);
        CHECK(data->get("Version") != nullptr && data->get("Version")->getString("Name") == "26.3");
        CHECK(data->getString("GameType", "x") == "x");           // wrong type falls back
    }

    // Corrupt input must fail cleanly: truncation, a huge list count, a bad gzip body.
    auto truncated = nbt;
    truncated.resize(truncated.size() - 6);
    CHECK(!falcon::parseNbt(truncated).has_value());
    std::vector<unsigned char> hugeList;
    nbtHead(hugeList, 10, ""); nbtHead(hugeList, 9, "L"); hugeList.push_back(3); nbtBE(hugeList, 0x7FFFFFFFu, 4);
    CHECK(!falcon::parseNbt(hugeList).has_value());
    auto badGzip = gzipStored(nbt);
    badGzip[badGzip.size() - 1] ^= 0x55;  // wrong ISIZE
    CHECK(!falcon::parseNbt(badGzip).has_value());
    CHECK(!falcon::parseNbt({}).has_value());
}

void test_options_file() {
    namespace fs = std::filesystem;
    falcon::OptionsFile f = falcon::OptionsFile::parse("fov:90\nname:a:b\r\nflag:true\nratio:0.25\nbroken line\n:nokey\nbad:12x\n");
    CHECK(f.getInt("fov", 70) == 90 && f.getInt("missing", 7) == 7 && f.getInt("bad", 5) == 5);
    CHECK(f.getString("name") == "a:b");                      // only the first ':' splits
    CHECK(f.getBool("flag", false) && !f.getBool("absent", false) && f.getBool("bad", true));
    CHECK(near(static_cast<float>(f.getDouble("ratio", 0.0)), 0.25f) && f.getDouble("bad", 1.5) == 1.5);

    f.set("fov", 100);
    f.set("music", 0.5);
    f.set("hc", true);
    const fs::path file = fs::temp_directory_path() / "falcon_options_test" / "o.txt";
    std::error_code ignored;
    fs::remove_all(file.parent_path(), ignored);
    CHECK(f.save(file));                                        // creates the folder, replaces atomically
    CHECK(f.save(file));                                        // saving again over an existing file works
    const falcon::OptionsFile back = falcon::OptionsFile::load(file);
    CHECK(back.getInt("fov", 0) == 100 && back.getBool("hc", false) && near(static_cast<float>(back.getDouble("music", 0)), 0.5f));
    CHECK(back.getString("name") == "a:b");                     // unknown/unused keys survive a round trip
    CHECK(!fs::exists(file.string() + ".tmp"));
    CHECK(!falcon::OptionsFile::load(file.parent_path() / "nope.txt").contains("fov"));
    fs::remove_all(file.parent_path(), ignored);
}

// Writes a world folder whose level.dat holds the given `Data` fields (gzip NBT) plus a session.lock.
void makeWorld(const std::filesystem::path& saves, const std::string& id, const std::vector<unsigned char>& dataFields,
               bool lock) {
    std::vector<unsigned char> nbt;
    nbtHead(nbt, 10, "");
    nbtHead(nbt, 10, "Data");
    nbt.insert(nbt.end(), dataFields.begin(), dataFields.end());
    nbt.push_back(0);  // end Data
    nbt.push_back(0);  // end root
    writeBytes(saves / id / "level.dat", gzipStored(nbt));
    if (lock) writeBytes(saves / id / "session.lock", {1, 2});
}

// The two examples from docs/UI.md, kept here so the documentation cannot go stale: if the library's
// API changes they stop compiling.
class GreetingScreen : public falcon::Screen {
public:
    using Screen::Screen;

protected:
    void init() override {
        addCenteredLabel(text("greeting.title"), width_ / 2, 40);
        auto row = falcon::layout::centeredRow(width_, 100, {falcon::metrics::kButtonWidth, falcon::metrics::kButtonWidth}, 8);
        addButton(text("gui.yes"), row[0], [this] { onClose(); });
        addButton(text("gui.no"), row[1], [this] { onClose(); });
        addLockedButton(text("greeting.locked"), falcon::layout::Column::centered(width_, 140, 200).next());
        addEditBox({falcon::layout::centeredX(width_, 200), 170, 200, 20}, text("greeting.hint"));
        addSlider({falcon::layout::centeredX(width_, 200), 200, 200, 20}, 0.5, [](double v) { return std::to_string(v); }, nullptr);
    }
};

class ExampleListScreen : public falcon::ListScreen {
public:
    explicit ExampleListScreen(falcon::ScreenNavigator& n) : ListScreen(n, "my.title") {}

protected:
    void addOptions() override {
        addHeader(text("my.section"));
        addPair(makeToggle("my.fast", fast_, kSmallWidth, [this](bool on) { fast_ = on; }),
                makeChoice("my.mode", {"my.mode.a", "my.mode.b"}, mode_, kSmallWidth, [this](int i) { mode_ = i; }));
        addBig(makeIntSlider(1, 10, level_, kBigWidth, [this](int v) { return optionLabel("my.level", std::to_string(v)); },
                             [this](int v) { level_ = v; }));
        addPair(withTooltip(makeSlider(0.5, kSmallWidth, [this](double v) { return percentLabel("my.opacity", v); }, nullptr),
                            "my.opacity.tooltip"),
                makeLink("my.more", kSmallWidth, [] { return std::unique_ptr<falcon::Screen>(); }));
    }
    bool fast_ = false;
    int mode_ = 0;
    int level_ = 5;
};
static_assert(!std::is_abstract_v<GreetingScreen> && !std::is_abstract_v<ExampleListScreen>,
              "the documented example screens must be complete");

// Two tabs over a list's wide row, as Play Game has them.
class TabsOverRowScreen : public falcon::Screen {
public:
    using Screen::Screen;
    using Screen::moveFocus;
    void init() override {}
    void render(falcon::GuiGraphics&, int, int, const falcon::FrameTime&) override {}
    void addNavTargets(std::vector<falcon::NavTarget>& out) override {
        for (int i = 0; i < 3; ++i) out.push_back({falcon::consoleTabRect({10, 30, 200, 100}, 3, i, 18)});
        out.push_back({{20, 36, 180, 30}});
        if (slots) out.push_back({{120, 140, 16, 16}});
    }
    bool slots = false;
};
class PointerNavigator : public falcon::ScreenNavigator {
public:
    void push(std::unique_ptr<falcon::Screen>) override {}
    void pop() override {}
    void quit() override {}
    void playButtonClick() override {}
    bool isShiftDown() const override { return false; }
    falcon::UiContext& ui() override { std::abort(); }
    void pointerPosition(double& x, double& y) const override { x = px, y = py; }
    void pointAt(double x, double y) override { px = x, py = y; }
    double px = 80.0, py = 20.0;
};

void test_console_tabs() {
    const falcon::Rect panel{10, 30, 200, 100}, first = falcon::consoleTabRect(panel, 3, 0, 18), last = falcon::consoleTabRect(panel, 3, 2, 18);
    CHECK(first.x == 10 && first.y == 12 && last.x + last.width == 210);  // flush with the panel at both ends
    PointerNavigator nav;
    TabsOverRowScreen screen(nav);
    nav.px = 110.0;  // on the middle tab: right goes to the last one, not to the row under it; down goes to the row
    CHECK(screen.moveFocus(262, 0) && nav.py < 30.0 && nav.px > last.x);
    CHECK(screen.moveFocus(264, 0) && nav.py > 36.0);
    // The bumpers open the next tab, or with shift the one before, round and round; a press that lays the screen out anew is safe.
    class Tabbed : public TabsOverRowScreen {
    public:
        using TabsOverRowScreen::TabsOverRowScreen;
        void init() override {
            addConsoleTabs({10, 30, 200, 100}, {"Load", "Create", "Join"}, tab, [this](int i) { tab = i, relayout(); });
        }
        int tab = 0;
    } tabbed(nav);
    tabbed.resize(320, 240);
    CHECK(tabbed.moveFocus(258, 0) && tabbed.tab == 1 && tabbed.moveFocus(258, 0) && tabbed.tab == 2 && tabbed.moveFocus(258, 0) && tabbed.tab == 0);
    CHECK(tabbed.moveFocus(258, 1) && tabbed.tab == 2 && !screen.moveFocus(258, 0));
    // A stick's pointer settles on the small thing it is at, not on a wide one and not from far away.
    TabsOverRowScreen settles(nav);
    settles.slots = true;
    const auto on = settles.settlesOn(131.0, 153.0), beside = settles.settlesOn(119.0, 145.0);
    CHECK(on && on->first == 128.0 && on->second == 148.0 && beside && beside->first == 128.0);
    CHECK(!settles.settlesOn(100.0, 148.0) && !settles.settlesOn(60.0, 50.0));
}

// The HOME Menu: "Wii Menu" asks first (starting on No), saves before it leaves, and stays when the world could not be saved.
void test_home_menu() {
    PointerNavigator nav;
    TabsOverRowScreen below(nav);
    falcon::ControlSettings controls;
    bool saves = false;
    int tried = 0, left = 0;
    falcon::HomeMenuScreen::Actions actions;
    actions.inWorld = true;
    actions.save = [&] { return ++tried, saves; };
    actions.toSystemMenu = [&] { ++left; };
    falcon::HomeMenuScreen menu(nav, below, controls, actions);
    menu.resize(427, 240);
    menu.focusFirst();
    const auto press = [&] { menu.mouseClicked(nav.px, nav.py, 0); };
    press();  // Wii Menu
    press();  // No
    CHECK(tried == 0 && left == 0);
    press(), menu.keyPressed(263, 0), press();  // Wii Menu, Yes: the save fails
    CHECK(tried == 1 && left == 0);
    press();  // Go Back
    saves = true;
    press(), menu.keyPressed(263, 0), press();
    CHECK(tried == 2 && left == 1);
}

// The on-screen keyboard's buttons: 2 or Y is Space, - Shift, the bumpers the caret, + the tick, B back.
void test_keyboard_buttons() {
    PointerNavigator nav;
    std::string text;
    int caret = 0, done = 0, back = 0;
    falcon::KeyboardTarget target;
    target.type = [&](unsigned int c) { text += static_cast<char>(c); };
    target.key = [&](int key, int) { return caret += key == 262 ? 1 : key == 263 ? -1 : 0, true; };
    target.text = [&] { return text; };
    target.done = [&] { ++done; };
    target.back = [&] { ++back; };
    falcon::KeyboardScreen keys(nav, target);
    keys.resize(320, 240);
    const auto first = [&] {  // the key at the well's top left, which the pointer starts on: 1, or ! with Shift
        keys.focusFirst();
        keys.mouseClicked(nav.px, nav.py, 0);
    };
    first(), keys.mouseClicked(0.0, 0.0, 1), keys.keyPressed(280, 0), first(), keys.keyPressed(280, 0), first();
    CHECK(text == "1 !1");
    keys.keyPressed(258, 0), keys.keyPressed(258, 0), keys.keyPressed(258, 1);
    CHECK(caret == 1);
    // The arrows on the keys: a grid that goes round, where a wide key does not lose the column.
    const auto pressed = [&](std::initializer_list<int> arrows) {
        for (const int key : arrows) keys.keyPressed(key, 0);
        text.clear();
        keys.mouseClicked(nav.px, nav.py, 0);
        return text;
    };
    keys.focusFirst();
    const double left = nav.px, top = nav.py;
    CHECK(pressed({262, 262}) == "3");
    CHECK(pressed({264, 264, 264, 264}) == " " && pressed({265, 265, 265, 265}) == "3");  // (down onto Space, and back)
    CHECK(pressed({263, 263}) == "1" && nav.px == left && nav.py == top);
    keys.keyPressed(263, 0);  // the column beside the keys, and round to the one at the other side, and back
    const double beside = nav.px;
    keys.keyPressed(263, 0);
    CHECK(beside < left && nav.px > left + 100.0);
    CHECK(pressed({262, 262}) == "1");
    nav.px = 0.0, nav.py = 0.0;  // (pointed at nothing: the nearest key)
    keys.keyPressed(264, 0);
    CHECK(nav.px > 0.0 && nav.py > 0.0);
    keys.keyPressed(257, 0), keys.keyPressed(256, 0);
    CHECK(done == 1 && back == 1);
}

// How To Play's texts and the loading tips: every word in its order, no line wider than its room, a new line where one is asked for.
void test_glyph_text() {
    falcon::FontData letters;  // (every letter six wide, no pictures)
    for (char32_t c = U' '; c < 127; ++c) letters.glyphs[c].glyph.advance = 6;
    const falcon::Font font = falcon::Font::fromData(std::move(letters));
    const falcon::GlyphText words(font, "one two three four five six\nseven", 60);
    std::string all;
    for (const auto& line : words.lines) {
        CHECK(line.width <= 60 || line.words.size() == 1);
        for (const std::string& w : line.words) all += w + " ";
    }
    CHECK(all == "one two three four five six seven " && words.lines.back().words.size() == 1);
    // A label too long for its place: cut with dots, and pointed at it waits, slides to its end, waits and comes back.
    const std::string label = "A label that is too long for it", cut = falcon::ellipsize(font, label, 80);
    CHECK(font.width(cut) <= 80 && cut.ends_with("...") && label.starts_with(cut.substr(0, cut.size() - 3)) && falcon::ellipsize(font, "short", 80) == "short");
    CHECK(falcon::textSlide(500.0, 35.0) == 0.0 && std::abs(falcon::textSlide(1300.0, 35.0) - 17.5) < 1e-9 && falcon::textSlide(2000.0, 35.0) == 35.0);
    CHECK(std::abs(falcon::textSlide(3100.0, 35.0) - 17.5) < 1e-9 && falcon::textSlide(3700.0, 35.0) == 0.0 && falcon::textSlide(5000.0, -3.0) == 0.0);
}

void test_ui_library_layout() {
    using falcon::Rect;
    namespace layout = falcon::layout;
    test_console_tabs();
    falcon::consoleStyle = true;  // (the d-pad moves the pointer)
    test_home_menu();
    test_keyboard_buttons();
    test_glyph_text();
    falcon::consoleStyle = false;
    // Everything is positioned with truncating integer math, like the game's layout code.
    CHECK(layout::centeredX(427, 200) == 113 && layout::centeredY(240, 21) == 109);
    const auto row = layout::centeredRow(427, 100, {150, 150}, 8);
    CHECK(row.size() == 2 && (row[0] == Rect{59, 100, 150, 20}) && (row[1] == Rect{217, 100, 150, 20}));
    const auto footer = layout::footerRow(427, 240, 2, 150);  // Accessibility's Guide | Done
    CHECK((footer[0] == Rect{59, 213, 150, 20}) && (footer[1] == Rect{217, 213, 150, 20}));
    CHECK((layout::gridCell(427, 37, 0, 0) == Rect{58, 37, 150, 20}) && (layout::gridCell(427, 37, 1, 2) == Rect{218, 87, 150, 20}));

    auto column = layout::Column::centered(427, 108, 200, 20, 4);  // like the title screen's buttons
    CHECK((column.next() == Rect{113, 108, 200, 20}) && (column.next() == Rect{113, 132, 200, 20}));
    column.skip(12);
    CHECK((column.next() == Rect{113, 168, 200, 20}));

    // The list screen shell: title at y=12, list between the 33px strips, Done at H-27.
    const auto l = falcon::computeListScreenLayout(427, 240, 100);
    CHECK((l.title == Rect{163, 12, 100, 9}) && (l.list == Rect{0, 33, 427, 174}) && (l.done == Rect{113, 213, 200, 20}));
}

void test_languages() {
    namespace fs = std::filesystem;
    const fs::path base = fs::temp_directory_path() / "falcon_lang_test";
    std::error_code ignored;
    fs::remove_all(base, ignored);
    const fs::path assets = base / "assets";
    writeText(assets / "minecraft" / "lang" / "en_us.json", R"({"a":"Alpha","b":"Beta","c":"Gamma"})");
    writeText(assets / "minecraft" / "lang" / "de_de.json", R"j({"a":"Alfa","c":"Gamma (de)"})j");
    writeText(assets / "minecraft" / "lang" / "empty.json", "not json");
    writeText(assets / "pack.mcmeta",
              R"({"language":{"fr_fr":{"name":"Francais","region":"France","bidirectional":false},)"
              R"("de_de":{"name":"Deutsch","region":"Deutschland","bidirectional":false},)"
              R"("ar_sa":{"name":"Arabic","region":"Saudi","bidirectional":true}}})");

    const falcon::ResourceManager resources(assets);
    const falcon::Language english = falcon::Language::load(resources, "en_us");
    CHECK(english.get("a") == "Alpha" && english.get("missing") == "missing");
    // Another language goes on top of English: its lines win, the rest stays English.
    const falcon::Language german = falcon::Language::load(resources, "de_de");
    CHECK(german.get("a") == "Alfa" && german.get("b") == "Beta" && german.get("c") == "Gamma (de)");
    bool threw = false;
    try { (void)falcon::Language::load(resources, "xx_xx"); } catch (const std::exception&) { threw = true; }
    CHECK(threw);  // a language with no file is an error the caller can handle
    threw = false;
    try { (void)falcon::Language::load(resources, "empty"); } catch (const std::exception&) { threw = true; }
    CHECK(threw);

    // The list is ordered by code, not by name, and carries name, region and direction.
    const auto list = falcon::loadLanguageList(resources);
    CHECK(list.size() == 3 && list[0].code == "ar_sa" && list[1].code == "de_de" && list[2].code == "fr_fr");
    CHECK(list[1].display() == "Deutsch (Deutschland)" && list[0].rtl && !list[1].rtl);
    fs::remove_all(assets / "pack.mcmeta", ignored);
    const auto fallback = falcon::loadLanguageList(resources);  // no list: English only, like the game
    CHECK(fallback.size() == 1 && fallback[0].code == "en_us" && fallback[0].display() == "English (US)");

    falcon::LanguageInfo korean{"ko_kr", "Korean", "South Korea", false};
    CHECK(falcon::languageMatchesFilter(korean, "") && falcon::languageMatchesFilter(korean, "KOR") &&
          falcon::languageMatchesFilter(korean, "south") && !falcon::languageMatchesFilter(korean, "japan"));
    fs::remove_all(base, ignored);
}

// The Graphics API setting: OpenGL or Vulkan (no "Default"), kept by name, with the old numeric option migrated.
void test_graphics_api_setting() {
    using falcon::GraphicsApi;
    CHECK(falcon::graphicsApiId(GraphicsApi::OpenGL) == "opengl" && falcon::graphicsApiId(GraphicsApi::Vulkan) == "vulkan");
    CHECK(falcon::parseGraphicsApi("vulkan") == GraphicsApi::Vulkan && falcon::parseGraphicsApi("opengl", GraphicsApi::Vulkan) == GraphicsApi::OpenGL);
    CHECK(falcon::parseGraphicsApi("default") == GraphicsApi::OpenGL && falcon::parseGraphicsApi("nonsense", GraphicsApi::Vulkan) == GraphicsApi::Vulkan);  // not a choice any more
    CHECK(falcon::graphicsApiTranslationKey(GraphicsApi::OpenGL) == "options.graphicsApi.opengl" && falcon::graphicsApiTranslationKey(GraphicsApi::Vulkan) == "options.graphicsApi.vulkan");
    CHECK(falcon::kGraphicsApiCount == 2);
    // A build that has the Vulkan renderer can be asked for it (whether this PC can run it is found when the window is made); one without it remembers the choice but draws with OpenGL, and says so.
    std::string note = "stale";
#ifdef FALCON_HAS_VULKAN
    const bool vulkanBuilt = true;
#else
    const bool vulkanBuilt = false;
#endif
    CHECK(falcon::graphicsApiRenders(GraphicsApi::OpenGL) && falcon::graphicsApiRenders(GraphicsApi::Vulkan) == vulkanBuilt);
    CHECK(falcon::effectiveGraphicsApi(GraphicsApi::OpenGL, &note) == GraphicsApi::OpenGL && note.empty());
    CHECK(falcon::effectiveGraphicsApi(GraphicsApi::Vulkan, &note) == (vulkanBuilt ? GraphicsApi::Vulkan : GraphicsApi::OpenGL) && (vulkanBuilt ? note.empty() : note.find("vulkan") != std::string::npos));
    CHECK(falcon::effectiveGraphicsApi(GraphicsApi::Vulkan) == (vulkanBuilt ? GraphicsApi::Vulkan : GraphicsApi::OpenGL));  // (also without a note to fill)
    CHECK(falcon::graphicsApiTooltip(GraphicsApi::Vulkan).find("OpenGL") != std::string::npos && falcon::graphicsApiTooltip(GraphicsApi::OpenGL).find("Not available") == std::string::npos);

    // The option: OpenGL by default, saved by name, read back.
    falcon::GameOptions defaults;
    CHECK(defaults.graphicsApi == GraphicsApi::OpenGL);
    falcon::GameOptions chosen;
    chosen.graphicsApi = GraphicsApi::Vulkan;
    falcon::OptionsFile file;
    chosen.save(file);
    CHECK(file.getString("graphicsBackend") == "vulkan");
    falcon::GameOptions back;
    back.load(falcon::OptionsFile::parse(file.toString()));
    CHECK(back.graphicsApi == GraphicsApi::Vulkan);
    // An options file from before: the number had a "Default" (0), OpenGL (1) and Vulkan (2). Only Vulkan stays a different choice.
    for (const auto& [number, expected] : {std::pair<int, GraphicsApi>{0, GraphicsApi::OpenGL}, {1, GraphicsApi::OpenGL}, {2, GraphicsApi::Vulkan}}) {
        falcon::GameOptions old;
        old.load(falcon::OptionsFile::parse("graphicsApi:" + std::to_string(number) + "\n"));
        CHECK(old.graphicsApi == expected);
    }
    // The new key wins over a stale old one.
    falcon::GameOptions both;
    both.load(falcon::OptionsFile::parse("graphicsApi:2\ngraphicsBackend:opengl\n"));
    CHECK(both.graphicsApi == GraphicsApi::OpenGL);
}

// The game mode switcher (F3 + F4): the game's slot order and geometry, F4 cycling and the mode that is picked when it opens.
void test_gamemode_switcher_logic() {
    using falcon::GameModeSwitcherScreen;
    // GameModeIcon order: Creative, Survival, Adventure, Spectator; the game types are 0 survival, 1 creative, 2 adventure, 3 spectator.
    CHECK(GameModeSwitcherScreen::gameTypeOfSlot(0) == 1 && GameModeSwitcherScreen::gameTypeOfSlot(1) == 0 && GameModeSwitcherScreen::gameTypeOfSlot(2) == 2 && GameModeSwitcherScreen::gameTypeOfSlot(3) == 3);
    for (int type = 0; type < 4; ++type) CHECK(GameModeSwitcherScreen::gameTypeOfSlot(GameModeSwitcherScreen::slotOfGameType(type)) == type);
    // F4 goes round: Creative -> Survival -> Adventure -> Spectator -> Creative.
    CHECK(GameModeSwitcherScreen::nextMode(0) == 1 && GameModeSwitcherScreen::nextMode(1) == 2 && GameModeSwitcherScreen::nextMode(2) == 3 && GameModeSwitcherScreen::nextMode(3) == 0);
    // What is picked when it opens: the mode before this one if there was one, else Survival from Creative and Creative from the rest.
    CHECK(GameModeSwitcherScreen::defaultSlot(/*current*/ 1, /*previous*/ -1) == GameModeSwitcherScreen::slotOfGameType(0));
    CHECK(GameModeSwitcherScreen::defaultSlot(0, -1) == GameModeSwitcherScreen::slotOfGameType(1));
    CHECK(GameModeSwitcherScreen::defaultSlot(3, -1) == GameModeSwitcherScreen::slotOfGameType(1) && GameModeSwitcherScreen::defaultSlot(2, -1) == GameModeSwitcherScreen::slotOfGameType(1));
    CHECK(GameModeSwitcherScreen::defaultSlot(1, 3) == GameModeSwitcherScreen::slotOfGameType(3) && GameModeSwitcherScreen::defaultSlot(0, 2) == GameModeSwitcherScreen::slotOfGameType(2));
    // Geometry: four 26 x 26 slots 31 apart (119 wide), centred, their top 31 above the middle of the screen.
    CHECK(GameModeSwitcherScreen::kAllSlotsWidth == 119 && GameModeSwitcherScreen::kSlotArea == 26 && GameModeSwitcherScreen::kSlotAreaPadded == 31);
    CHECK(GameModeSwitcherScreen::slotLeft(427, 0) == 427 / 2 - 59 && GameModeSwitcherScreen::slotLeft(427, 3) == 427 / 2 - 59 + 93);
    CHECK(GameModeSwitcherScreen::slotTop(240) == 120 - 31);
}

// The compressed chunk cache: a chunk that goes in comes back with the same blocks and biomes, in much fewer bytes.
void test_chunk_cache() {
    using namespace falcon;
    const auto sameBlocks = [](const Chunk& a, const Chunk& b) {
        for (int y = kMinY; y < kMaxY; y += 3) {
            for (int z = 0; z < 16; z += 3) {
                for (int x = 0; x < 16; x += 3) {
                    if (a.at(x, y, z) != b.at(x, y, z)) return false;
                }
            }
        }
        return true;
    };
    auto chunk = std::make_shared<Chunk>();
    // A solid section, a nibble-packed one (up to 16 kinds), a byte-packed one (up to 256) and a wide one (more kinds than that).
    {
        SectionBuilder solid;
        solid.fill(static_cast<Block>(7));
        chunk->sections[0] = solid.build();
        SectionBuilder few;
        for (int i = 0; i < 4096; ++i) few.set(i & 15, i >> 8, (i >> 4) & 15, static_cast<Block>(1 + (i * 7) % 5));
        chunk->sections[3] = few.build();
        SectionBuilder some;
        for (int i = 0; i < 4096; ++i) some.set(i & 15, i >> 8, (i >> 4) & 15, static_cast<Block>(1 + (i * 13) % 60));
        chunk->sections[5] = some.build();
        SectionBuilder many;
        for (int i = 0; i < 4096; ++i) many.set(i & 15, i >> 8, (i >> 4) & 15, static_cast<Block>(1 + (i * 37) % 700));
        chunk->sections[9] = many.build();
        // (the rest stays air)
    }
    auto grid = std::make_shared<BiomeGrid>();
    for (std::size_t i = 0; i < grid->ids.size(); ++i) grid->ids[i] = static_cast<std::uint8_t>(i % 11);
    chunk->biomes = grid;

    const std::vector<unsigned char> packed = ChunkCache::compress(*chunk);
    CHECK(!packed.empty());
    const auto back = ChunkCache::decompress(packed);
    CHECK(back != nullptr);
    if (!back) return;
    CHECK(sameBlocks(*chunk, *back) && back->sections[1] == nullptr && back->sections[0] != nullptr && back->sections[9] != nullptr);
    CHECK(back->biomes != nullptr && back->biomes->ids == grid->ids);
    CHECK(packed.size() < chunk->memoryBytes());  // smaller than the chunk as it sits in memory
    CHECK(ChunkCache::decompress({1, 2, 3}) == nullptr && ChunkCache::decompress({}) == nullptr);  // garbage is refused, not trusted
    for (std::size_t n = 0; n < packed.size(); n += 97) CHECK(ChunkCache::decompress({packed.begin(), packed.begin() + static_cast<std::ptrdiff_t>(n)}) == nullptr);

    // The cache: hold, pack (what a worker does), take back; forgotten once taken.
    ChunkCache cache(1u << 20);
    const ChunkPos here{4, -2};
    CHECK(!cache.contains(here) && cache.take(here) == nullptr);
    cache.hold(here, chunk);
    CHECK(cache.contains(here) && cache.count() == 1 && cache.packedBytes() == 0);  // not packed yet
    const auto early = cache.take(here);  // taken before it was packed: the chunk itself, minus its light
    CHECK(early != nullptr && sameBlocks(*chunk, *early) && !cache.contains(here));
    cache.hold(here, chunk);
    cache.pack(here);
    CHECK(cache.contains(here) && cache.packedBytes() > 0 && cache.packedBytes() < 40000);
    const auto restored = cache.take(here);
    CHECK(restored != nullptr && sameBlocks(*chunk, *restored) && !cache.contains(here) && cache.packedBytes() == 0);

    // Over the budget the chunks furthest from the player are forgotten first.
    ChunkCache smallCache(packed.size() * 3 + packed.size() / 2);
    for (int i = 0; i < 6; ++i) {
        smallCache.hold({i * 10, 0}, chunk);
        smallCache.pack({i * 10, 0});
    }
    CHECK(smallCache.count() == 6);
    smallCache.trim({0, 0});
    CHECK(smallCache.count() == 3 && smallCache.contains({0, 0}) && smallCache.contains({10, 0}) && smallCache.contains({20, 0}) && !smallCache.contains({50, 0}));
    // Two players (splitscreen): what is near either of them stays.
    ChunkCache shared(packed.size() * 3 + packed.size() / 2);
    for (int i = 0; i < 6; ++i) {
        shared.hold({i * 10, 0}, chunk);
        shared.pack({i * 10, 0});
    }
    shared.trim({0, 0}, {51, 0});
    CHECK(shared.count() == 3 && shared.contains({0, 0}) && shared.contains({10, 0}) && shared.contains({50, 0}) && !shared.contains({30, 0}));
}

// The decoded-sound cache stays inside its byte budget, lets go of the sounds played longest ago, and never keeps a sound bigger than a
// quarter of the budget (with the game's real sounds: needs a game install).
void test_sound_cache_budget() {
    const auto assets = falcon::locateAssets(std::nullopt);
    if (!assets.location) {
        std::printf("  (sound cache budget skipped: no game data)\n");
        return;
    }
    const falcon::ResourceManager resources(assets.location->root);
    falcon::AudioEngine engine(falcon::AudioEngine::Mode::Offline, 48000);
    falcon::GameOptions options;
    falcon::SoundSystem sounds(resources, engine, options, 1);
    constexpr std::size_t kBudget = 1024u * 1024u;
    sounds.setCacheBudget(kBudget);

    const char* const events[] = {"block.grass.step", "block.stone.break", "entity.zombie.ambient", "entity.cow.ambient", "block.wood.place",
                                  "entity.player.hurt", "block.gravel.step", "entity.chicken.ambient", "block.sand.break", "ui.button.click"};
    std::size_t largest = 0;
    for (int i = 0; i < 300; ++i) {
        sounds.play(events[i % 10], falcon::SoundSource::Master);
        CHECK(sounds.cacheBytes() <= kBudget);
        largest = std::max(largest, sounds.cacheBytes());
    }
    CHECK(largest > kBudget / 2);  // the sounds really were cached (and then evicted), not skipped

    const std::size_t before = sounds.cacheBytes();
    for (int i = 0; i < 25; ++i) sounds.play("ambient.cave", falcon::SoundSource::Ambient);  // 1-3 MB each decoded: over a quarter of 1 MB
    CHECK(sounds.cacheBytes() <= before);

    sounds.setCacheBudget(0);  // lowering the budget trims at once
    CHECK(sounds.cacheBytes() == 0);
}

// A streamed sound decodes the same samples as the whole decode, and a looping one runs straight on from its first frame when it ends,
// read by hand and through the mixer; the ambience loops play streamed and are never decoded whole (needs a game install).
void test_streamed_sound_loop() {
    const auto assets = falcon::locateAssets(std::nullopt);
    if (!assets.location) {
        std::printf("  (streamed sound loop skipped: no game data)\n");
        return;
    }
    const falcon::ResourceManager resources(assets.location->root);
    const auto bytes = resources.readBytes(falcon::ResourceLocation("minecraft", "sounds/random/click.ogg"));
    CHECK(bytes.has_value());
    if (!bytes) return;
    const auto whole = falcon::decodeOgg(*bytes);
    CHECK(whole.has_value() && whole->frames() > 1000);
    if (!whole) return;

    // Three passes in odd-sized reads, rewinding at each end: three copies of the whole decode.
    {   // A stream opened later is heard as one opened at once.
        falcon::AudioEngine now(falcon::AudioEngine::Mode::Offline, 48000), later(falcon::AudioEngine::Mode::Offline, 48000);
        std::vector<float> a(2 * 480), b(2 * 480);
        now.playSound(falcon::OggStream::open(*bytes), 0.5f);
        const std::uint64_t id = later.playLater(0.5f);
        later.render(b.data(), 480);
        later.giveStream(id, falcon::OggStream::open(*bytes));
        for (int i = 0; i < 20; ++i) now.render(a.data(), 480), later.render(b.data(), 480);
        CHECK(a == b);
    }
    // A long one decoded as it plays (many times round its ring, and 192 kHz) is heard as one decoded whole, to its end.
    if (const auto cave = resources.readBytes(falcon::ResourceLocation("minecraft", "sounds/ambient/cave/cave1.ogg"))) {
        falcon::AudioEngine streamed(falcon::AudioEngine::Mode::Offline, 48000), decoded(falcon::AudioEngine::Mode::Offline, 48000);
        std::vector<float> a(2 * 4800), b(2 * 4800);
        const auto all = falcon::decodeOgg(*cave);
        CHECK(all && all->frames() > 40000);
        const std::uint64_t one = streamed.playSound(falcon::OggStream::open(*cave), 0.5f, 1.3f);
        const std::uint64_t other = decoded.playSound(std::make_shared<const falcon::PcmSound>(*all), 0.5f, 1.3f);
        float off = 0.0f;
        int blocks = 0;
        for (; decoded.isSoundActive(other) && blocks < 1000; ++blocks) {
            streamed.render(a.data(), 4800), decoded.render(b.data(), 4800);
            for (std::size_t i = 0; i < a.size(); ++i) off = std::max(off, std::fabs(a[i] - b[i]));
        }
        if (off >= 1.0e-3f || blocks <= 5) std::printf("  (cave: %d blocks, off by %g)\n", blocks, static_cast<double>(off));
        CHECK(blocks > 5 && off < 1.0e-3f && !streamed.isSoundActive(one));
    }
    auto stream = falcon::OggStream::open(*bytes);
    CHECK(stream && stream->channels() == whole->channels && stream->sampleRate() == whole->sampleRate);
    std::vector<float> read;
    std::vector<float> chunk(static_cast<std::size_t>(777 * whole->channels));
    for (int pass = 0; pass < 3; ++pass) {
        for (int n; (n = stream->read(chunk.data(), 777)) > 0;) read.insert(read.end(), chunk.begin(), chunk.begin() + n * whole->channels);
        CHECK(stream->rewind());
    }
    bool same = read.size() == whole->samples.size() * 3;
    for (std::size_t i = 0; same && i < read.size(); ++i) same = read[i] == whole->samples[i % whole->samples.size()];
    CHECK(same);

    // In the mixer at the file's own rate (no interpolation): a streamed loop gives the same output as the decoded loop, over 2.5 loops.
    falcon::AudioEngine engine(falcon::AudioEngine::Mode::Offline, whole->sampleRate);
    const int total = static_cast<int>(whole->frames() * 5 / 2);
    const auto render = [&](std::uint64_t voice) {
        std::vector<float> out(static_cast<std::size_t>(total) * 2);
        for (int at = 0; at < total; at += 480) engine.render(out.data() + at * 2, std::min(480, total - at));
        CHECK(engine.isSoundActive(voice));
        engine.stopSound(voice);
        return out;
    };
    const auto decoded = render(engine.playSound(std::make_shared<falcon::PcmSound>(*whole), 0.5f, 1.0f, true));
    const std::uint64_t streamed = engine.playSound(falcon::OggStream::open(*bytes), 0.5f, 1.0f, true);
    CHECK(render(streamed) == decoded && !engine.isSoundActive(streamed));

    // Not looping, it ends; its volume changes while it plays.
    const std::uint64_t once = engine.playSound(falcon::OggStream::open(*bytes), 1.0f);
    std::vector<float> out(2 * 480);
    engine.render(out.data(), 480);
    engine.setSoundVolume(once, 0.5f);
    engine.render(out.data(), 480);
    CHECK(out[2 * 10] == whole->samples[static_cast<std::size_t>(490 * whole->channels)] * 0.5f);
    for (int i = 0; i < total / 480; ++i) engine.render(out.data(), 480);
    CHECK(!engine.isSoundActive(once));

    // The Nether wastes loop ("stream": true) plays through the sound system without filling the decoded-sound cache; stopSounds stops it.
    falcon::GameOptions options;
    falcon::SoundSystem sounds(resources, engine, options, 1);
    const std::uint64_t loop = sounds.play("ambient.nether_wastes.loop", falcon::SoundSource::Ambient, 1.0f, 1.0f, true);
    engine.render(out.data(), 480);
    CHECK(loop != 0 && sounds.active(loop) && sounds.cacheBytes() == 0);
    CHECK(sounds.stopSounds("", falcon::SoundSource::Ambient) == 1 && !sounds.active(loop));
}
