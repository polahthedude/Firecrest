// The Falcon side of tools/redstone_diff: runs a script of redstone circuits and prints every block after every tick, as RedstoneOracle.java does
// with the game's own code. falcon_world_tests does this instead of its tests when FALCON_REDSTONE_SCRIPT names a script.
#include "falcon/world/block_support.hpp"
#include "falcon/world/chunk.hpp"
#include "falcon/world/redstone.hpp"

#include <chrono>
#include <cstdio>
#include <fstream>
#include <memory>
#include <sstream>

using namespace falcon;

int runRedstoneScript(const char* script, const char* output, const std::filesystem::path& dataDir, const BlockRegistry& blocks) {
    std::string error;
    const auto support = BlockSupport::loadFromGameData(dataDir, blocks, error);
    if (!support) return 1;
    constexpr int kLow = 60, kHigh = 68;
    struct Machine {  // (setBlock and settleSupport as GameSession does them, without what is not redstone)
        const BlockRegistry& blocks;
        std::shared_ptr<const BlockSupport> support;
        int cx, cz, depth = 0, sets = 0;
        bool settling = false;
        Level level;
        std::vector<std::array<int, 3>> pending;
        std::map<std::array<int, 3>, std::string> shown;
        std::unique_ptr<Redstone> redstone;
        Machine(const BlockRegistry& r, std::shared_ptr<const BlockSupport> s, int x, int z) : blocks(r), support(std::move(s)), cx(x), cz(z) {
            for (int i = 0; i < 9; ++i) level.putChunk({cx - 1 + i % 3, cz - 1 + i / 3}, std::make_shared<Chunk>());
            for (int i = 0; i < 256; ++i) level.setBlock(cx * 16 + i % 16, kLow, cz * 16 + i / 16, r.find("stone").value());
            Redstone::Host host;
            host.setBlock = [this](int bx, int by, int bz, Block b) { return set(bx, by, bz, b); };
            host.destroyBlock = [this](int bx, int by, int bz) { set(bx, by, bz, Block::Air); };
            host.containerSignal = [this](int bx, int by, int bz) {
                const std::string& n = blocks.type(level.block(bx, by, bz)).name;
                return n == "hopper" || n == "dropper" || n == "dispenser" || n == "crafter" || n == "chest" || n == "trapped_chest" || n == "barrel" || n == "jukebox" ? 0 : -1;
            };
            redstone = std::make_unique<Redstone>(level, host, 5);
            redstone->setSupport(support);
        }
        bool set(int x, int y, int z, Block b) {
            const Block old = level.block(x, y, z);
            if (redstone->onlyPower(old, b)) {
                if (!level.setBlock(x, y, z, b)) return false;
                ++sets;
                redstone->changed(x, y, z, old);
                return true;
            }
            if (!level.setBlock(x, y, z, b)) return false;
            ++sets;
            ++depth;
            pending.push_back({x, y, z});
            redstone->changed(x, y, z, old);
            if (--depth == 0) settle();
            return true;
        }
        void settle() {
            if (settling) return;
            settling = true;
            const BlockSupport::Reader at = [this](int bx, int by, int bz) { return redstone->supportState(bx, by, bz, level.block(bx, by, bz)); };
            while (!pending.empty()) {
                const auto c = pending.back();
                pending.pop_back();
                static constexpr int kDir[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
                for (const auto& d : kDir) {
                    const int x = c[0] + d[0], y = c[1] + d[1], z = c[2] + d[2];
                    const Block was = level.block(x, y, z);
                    if (blocks.isAir(was)) continue;
                    const Block now = support->afterNeighborChange(was, x, y, z, at);
                    if (now != was) set(x, y, z, now);
                }
            }
            settling = false;
        }
        void show(std::ostream& out, int k, int t, char phase) {
            std::string line;
            for (int i = 0; i < 256 * (kHigh - kLow + 1); ++i) {
                const std::array<int, 3> p{cx * 16 + i % 16, kLow + i / 256, cz * 16 + i / 16 % 16};
                const Block b = level.block(p[0], p[1], p[2]);
                std::string text = blocks.isAir(b) ? "air" : blocks.describe(b);
                if (text.starts_with("comparator")) text += "=" + std::to_string(redstone->storedOutput(p[0], p[1], p[2]));
                const auto it = shown.find(p);
                if (text == (it != shown.end() ? it->second : p[1] == kLow ? "stone" : "air")) continue;
                shown[p] = text;
                line += " " + std::to_string(p[0]) + "," + std::to_string(p[1]) + "," + std::to_string(p[2]) + ":" + text;
            }
            if (!line.empty()) out << k << ' ' << t << phase << line << '\n';
        }
    };
    std::ifstream in(script);
    std::ofstream out(output, std::ios::binary);
    std::unique_ptr<Machine> m;
    int k = -1, t = 0, sets = 0;
    double spent = 0.0, worst = 0.0;
    std::string slowest;
    bool acted = false;
    const auto timed = [&](auto&& act) {
        const auto from = std::chrono::steady_clock::now();
        act();
        const double ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - from).count();
        spent += ms;
        if (ms > worst) worst = ms, slowest = std::to_string(k) + " at tick " + std::to_string(t);
    };
    for (std::string line; std::getline(in, line);) {
        std::istringstream words(line);
        std::string what, state;
        int x = 0, y = 0, z = 0;
        words >> what >> x;
        if (what == "machine") {
            words >> z;
            if (m && acted) m->show(out, k, t, 'h');
            if (m) sets += m->sets;
            m = std::make_unique<Machine>(blocks, support, x, z);
            ++k, t = 0, acted = false;
        } else if (what == "tick") {
            if (acted) m->show(out, k, t, 'h');
            acted = false;
            for (int i = 0; i < x; ++i) {
                timed([&] { m->redstone->tick(); });
                m->show(out, k, ++t, 't');
            }
        } else if (what == "set" || what == "pull") {
            words >> y >> z >> state;
            acted = true;
            const std::string& there = blocks.type(m->level.block(x, y, z)).name;
            if (what == "pull" && there != "lever" && there != "repeater" && !there.ends_with("_button")) continue;  // (what the other side can click)
            if (what == "pull") timed([&] { (void)m->redstone->use(x, y, z); });
            else if (const auto b = blocks.parse(state)) {
                const auto at = [&](int bx, int by, int bz) { return m->redstone->supportState(bx, by, bz, m->level.block(bx, by, bz)); };
                const bool other = blocks.state(m->level.block(x, y, z)).block != blocks.state(*b).block;  // (nobody puts a block where one like it is)
                if (other && support->stands(*b, x, y, z, at)) timed([&] { m->set(x, y, z, *b); });
            }
            else std::printf("no such state: %s\n", state.c_str());
        }
    }
    if (m && acted) m->show(out, k, t, 'h');
    std::printf("redstone script: %d circuits, %d block changes, %.1f ms, the slowest step %.2f ms (circuit %s)\n", k + 1, sets + (m ? m->sets : 0), spent, worst, slowest.c_str());
    return 0;
}
