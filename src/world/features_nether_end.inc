// The Nether's and the End's features (docs/decoration-pipeline.md, "What the Nether and the End lack"): huge fungi, deltas, the
// netherrack blobs, scattered ore (ancient debris), this version's neighbour spread (glowstone, weeping vines' wart), block pillars,
// projected patchy squares and stepped column clusters (basalt), the End's spikes, platform, gateway, chorus plants and islands.
// Included by features.cpp inside FeatureSet::Impl's definitions. Horizon is a behaviour reference only (LGPL).

// Mth.nextInt: lo when the range is empty, else a roll.
static int mthNextInt(WorldgenRandom& r, int lo, int hi) { return lo >= hi ? lo : r.nextInt(hi - lo + 1) + lo; }

int FeatureSet::Impl::groundAt(const DecorationRegion& region, int x, int y, int z, int layer) const {
    // CountOnEveryLayerPlacement.findOnGroundYPosition: the layer-th floor down from y (a non-empty block, not bedrock, under an empty one).
    const auto empty = [&](Block b) {
        const int block = static_cast<int>(blockOf(b));
        return registry->isAir(b) || block == waterBlock || block == lavaBlock;
    };
    Block above = region.get(x, y, z);
    int found = 0;
    for (int j = y; j >= dim.levelMinY + 1; --j) {
        const Block below = region.get(x, j - 1, z);
        if (!empty(below) && empty(above) && static_cast<int>(blockOf(below)) != bedrockBlock) {
            if (found == layer) return j;
            ++found;
        }
        above = below;
    }
    return kNoGround;
}

bool FeatureSet::Impl::placeNetherEnd(const Feature& f, DecorationRegion& region, WorldgenRandom& r, int x, int y, int z, std::size_t top,
                                      const std::function<worldgen::BiomeId(int, int, int)>& biomeAt) const {
    const auto isAir = [&](Block b) { return registry->isAir(b); };
    const auto blockAt = [&](int px, int py, int pz) { return static_cast<int>(blockOf(region.get(px, py, pz))); };
    const auto provided = [&](int px, int py, int pz) { return stateFrom(f.providers[0], r, region, px, py, pz); };
    constexpr int kDirs6[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {0, 0, 1}, {-1, 0, 0}, {1, 0, 0}};
    switch (f.type) {
        case Feature::Type::HugeFungus: {  // HugeFungusFeature (not planted)
            if (blockAt(x, y - 1, z) != f.baseBlock) return false;
            int height = mthNextInt(r, 4, 13);
            if (r.nextInt(12) == 0) height *= 2;
            if (y + height + 1 >= dim.genHeight) return false;  // (ChunkGenerator.getGenDepth against the absolute y)
            const bool huge = r.nextFloat() < 0.06f;
            region.set(x, y, z, air);
            const Block stem = f.state, hat = f.state2, decor = f.state3;
            const bool vines = static_cast<int>(blockOf(hat)) == netherWartBlock;
            const auto replaceableAt = [&](int px, int py, int pz, bool plants) {
                if (registry->state(region.get(px, py, pz)).has(kStateReplaceable)) return true;
                return plants && test(f.predicate, region, px, py, pz);
            };
            // the stem
            const int sr = huge ? 1 : 0;
            for (int dx = -sr; dx <= sr; ++dx) {
                for (int dz = -sr; dz <= sr; ++dz) {
                    const bool corner = huge && std::abs(dx) == sr && std::abs(dz) == sr;
                    for (int dy = 0; dy < height; ++dy) {
                        if (!replaceableAt(x + dx, y + dy, z + dz, true)) continue;
                        if (corner) {
                            if (r.nextFloat() < 0.1f) region.set(x + dx, y + dy, z + dz, stem);
                        } else {
                            region.set(x + dx, y + dy, z + dz, stem);
                        }
                    }
                }
            }
            // the hat
            const auto weeping = [&](int hx, int hy, int hz) {  // HugeFungusFeature.tryPlaceWeepingVines
                int py = hy - 1;
                if (!isAir(region.get(hx, py, hz))) return;
                int goal = mthNextInt(r, 1, 5);
                if (r.nextInt(7) == 0) goal *= 2;
                for (int h = 0; h <= goal; ++h) {
                    if (isAir(region.get(hx, py, hz))) {
                        if (h == goal || !isAir(region.get(hx, py - 1, hz))) {
                            region.set(hx, py, hz, registry->with(weepingVines, "age", std::to_string(mthNextInt(r, 23, 25))));
                            break;
                        }
                        region.set(hx, py, hz, weepingVinesPlant);
                    }
                    --py;
                }
            };
            const auto hatBlock = [&](int px, int py, int pz, float decorChance, float hatChance, float vineChance) {
                if (r.nextFloat() < decorChance) {
                    region.set(px, py, pz, decor);
                } else if (r.nextFloat() < hatChance) {
                    region.set(px, py, pz, hat);
                    if (r.nextFloat() < vineChance) weeping(px, py, pz);
                }
            };
            const int hatRoll = r.nextInt(1 + height / 3);
            const int hatHeight = std::min(hatRoll + 5, height);
            const int start = height - hatHeight;
            for (int dy = start; dy <= height; ++dy) {
                const int cut = r.nextInt(3);
                int radius = dy < height - cut ? 2 : 1;
                if (hatHeight > 8 && dy < start + 4) radius = 3;
                if (huge) ++radius;
                for (int dx = -radius; dx <= radius; ++dx) {
                    for (int dz = -radius; dz <= radius; ++dz) {
                        const bool edgeX = dx == -radius || dx == radius, edgeZ = dz == -radius || dz == radius;
                        const bool inside = !edgeX && !edgeZ && dy != height;
                        const bool corner = edgeX && edgeZ;
                        const bool bottom = dy < start + 3;
                        const int px = x + dx, py = y + dy, pz = z + dz;
                        if (!replaceableAt(px, py, pz, false)) continue;
                        if (bottom) {
                            if (inside) continue;
                            if (blockOf(region.get(px, py - 1, pz)) == blockOf(hat)) {  // (HugeFungusFeature.placeHatDropBlock)
                                region.set(px, py, pz, hat);
                            } else if (static_cast<double>(r.nextFloat()) < 0.15) {
                                region.set(px, py, pz, hat);
                                if (vines && r.nextInt(11) == 0) weeping(px, py, pz);
                            }
                        } else if (inside) {
                            hatBlock(px, py, pz, 0.1f, 0.2f, vines ? 0.1f : 0.0f);
                        } else if (corner) {
                            hatBlock(px, py, pz, 0.01f, 0.7f, vines ? 0.083f : 0.0f);
                        } else {
                            hatBlock(px, py, pz, 5.0e-4f, 0.98f, vines ? 0.07f : 0.0f);
                        }
                    }
                }
            }
            return true;
        }
        case Feature::Type::Delta: {  // DeltaFeature: lava (or the contents) in a diamond, with a rim of magma
            const auto clear = [&](int px, int py, int pz) {
                if (const Block here = region.get(px, py, pz); blockOf(here) == blockOf(f.state) || in(&deltaBlocked, here)) return false;
                for (int d = 0; d < 6; ++d) {
                    const bool open = isAir(region.get(px + kDirs6[d][0], py + kDirs6[d][1], pz + kDirs6[d][2]));
                    if (open != (d == 1)) return false;
                }
                return true;
            };
            const bool drawRim = r.nextDouble() < 0.9;
            const int rimX = drawRim ? f.heights[1].sample(r) : 0;
            const int rimZ = drawRim ? f.heights[1].sample(r) : 0;
            const bool rim = drawRim && rimX != 0 && rimZ != 0;
            const int rx = f.heights[0].sample(r);
            const int rz = f.heights[0].sample(r);
            bool any = false;
            const auto at = [&](int px, int pz) {
                if (!clear(px, y, pz)) return;
                if (rim) {
                    region.set(px, y, pz, f.state2);
                    any = true;
                }
                if (clear(px + rimX, y, pz + rimZ)) {
                    region.set(px + rimX, y, pz + rimZ, f.state);
                    any = true;
                }
            };
            for (int depth = 0; depth <= std::max(rx, rz); ++depth) {  // (BlockPos.withinManhattan, up to the larger radius)
                const int maxX = std::min(rx, depth);
                for (int dx = -maxX; dx <= maxX; ++dx) {
                    const int dz = depth - std::abs(dx);
                    if (dz > rz) continue;
                    at(x + dx, z + dz);
                    if (dz != 0) at(x + dx, z - dz);
                }
            }
            return any;
        }
        case Feature::Type::ReplaceBlobs: {  // ReplaceBlobsFeature: the target block round the first one found below, in a diamond
            const int target = static_cast<int>(blockOf(f.state2));
            int py = std::clamp(y, dim.levelMinY + 1, dim.levelMinY + dim.levelHeight - 1);
            for (;; --py) {
                if (py <= dim.levelMinY + 1) return false;
                if (blockAt(x, py, z) == target) break;
            }
            const int rx = f.heights[0].sample(r);
            const int ry = f.heights[0].sample(r);
            const int rz = f.heights[0].sample(r);
            bool any = false;
            const auto replace = [&](int px, int qy, int pz) {
                if (blockAt(px, qy, pz) != target) return;
                region.set(px, qy, pz, f.state);
                any = true;
            };
            for (int depth = 0; depth <= std::max({rx, ry, rz}); ++depth) {
                const int maxX = std::min(rx, depth);
                for (int dx = -maxX; dx <= maxX; ++dx) {
                    const int maxY = std::min(ry, depth - std::abs(dx));
                    for (int dy = -maxY; dy <= maxY; ++dy) {
                        const int dz = depth - std::abs(dx) - std::abs(dy);
                        if (dz > rz) continue;
                        replace(x + dx, py + dy, z + dz);
                        if (dz != 0) replace(x + dx, py + dy, z - dz);
                    }
                }
            }
            return any;
        }
        case Feature::Type::ScatteredOre: {  // ScatteredOreFeature
            const int count = r.nextInt(f.size + 1);
            for (int i = 0; i < count; ++i) {
                const float spread = static_cast<float>(std::min(i, 7));
                std::array<int, 3> p{x, y, z};
                for (int& c : p) {
                    const float a = r.nextFloat();
                    const float b = r.nextFloat();
                    c += static_cast<int>(std::floor(static_cast<double>((a - b) * spread) + 0.5));  // (Math.round)
                }
                const Block current = region.get(p[0], p[1], p[2]);
                for (const Feature::Target& target : f.targets) {
                    if (!test(target.rule, current, p[1], r)) continue;
                    bool skipAirCheck = true;  // (AbstractOreFeature.checkAirExposure)
                    if (f.discardOnAir > 0.0f) skipAirCheck = f.discardOnAir >= 1.0f ? false : r.nextFloat() >= f.discardOnAir;
                    if (!skipAirCheck) {
                        bool exposed = false;
                        for (const auto& d : kDirs6) exposed = exposed || isAir(region.get(p[0] + d[0], p[1] + d[1], p[2] + d[2]));
                        if (exposed) break;  // (the first target that fits is the only one tried)
                    }
                    region.set(p[0], p[1], p[2], target.state);
                    break;
                }
            }
            return true;
        }
        case Feature::Type::NeighborSpread: {  // this version's random_neighbor_spread: the block, then more where exactly one neighbour is accepted
            region.set(x, y, z, provided(x, y, z));
            const int attempts = f.heights[0].sample(r);
            for (int i = 0; i < attempts; ++i) {
                const int dx = f.heights[1].sample(r);
                const int dy = f.heights[2].sample(r);
                const int dz = f.heights[1].sample(r);
                const int px = x + dx, py = y + dy, pz = z + dz;
                if (!test(f.predicate, region, px, py, pz)) continue;
                int found = 0;
                for (const auto& d : kDirs6) {
                    found += in(f.replaceableSet, region.get(px + d[0], py + d[1], pz + d[2])) ? 1 : 0;
                    if (found > 1) break;
                }
                if (found == 1) region.set(px, py, pz, provided(px, py, pz));
            }
            return true;
        }
        case Feature::Type::Pillar: {  // this version's single_block_pillar: a column while it can replace and the chance holds, then the cap
            int py = y;
            for (;; py += f.direction) {
                if (!test(f.predicate, region, x, py, z)) break;
                if (r.nextFloat() >= f.probability) break;
                if (py < dim.levelMinY || py >= dim.levelMinY + dim.levelHeight) break;
                region.set(x, py, z, provided(x, py, z));
            }
            py -= f.direction;
            if (!f.choices.empty() && f.choices[0] != nullptr) (void)run(*f.choices[0], 0, x, py, z, region, r, top, biomeAt);
            return true;
        }
        case Feature::Type::PatchySquare: {  // this version's projected_random_patchy_square: a square, thinner at the corners, each block dropped down
            const int size = f.heights[0].sample(r);
            const int bound = size * size + 1;
            for (int dx = -size; dx <= size; ++dx) {
                for (int dz = -size; dz <= size; ++dz) {
                    const int corner = std::abs(dx) * std::abs(dz);
                    if (r.nextInt(bound) >= bound - corner) continue;
                    int by = y;
                    int drop = f.size;
                    while (test(f.predicate, region, x + dx, by - 1, z + dz)) {
                        --by;
                        if (--drop <= 0) break;
                    }
                    const Block s = provided(x + dx, by, z + dz);
                    if (s != kNoBlock) region.set(x + dx, by, z + dz, s);
                }
            }
            return true;
        }
        case Feature::Type::SteppedColumns: {  // this version's stepped_column_cluster (basalt columns)
            const Predicate& continueThrough = f.predicate;
            const Predicate& canReplace = f.predicate2;
            const auto canPlaceAt = [&](int px, int py, int pz) {
                if (!test(canReplace, region, px, py, pz)) return false;
                const Block below = region.get(px, py - 1, pz);
                return !isAir(below) && !in(f.replaceableSet, below);
            };
            if (!canPlaceAt(x, y, z)) return false;
            const int columnHeight = f.heights[3].sample(r);
            const int reach = std::min(columnHeight, f.heights[0].sample(r));
            const int count = f.heights[1].sample(r);
            const int width = reach * 2 + 1;
            bool placedAny = false;
            for (int i = 0; i < count; ++i) {
                const int cx = x - reach + r.nextInt(width);
                const int cy = y + r.nextInt(1);
                const int cz = z - reach + r.nextInt(width);
                const int blocksY = columnHeight - (std::abs(cx - x) + std::abs(cy - y) + std::abs(cz - z));
                if (blocksY < 0) continue;
                const int columnReach = f.heights[2].sample(r);
                for (int dz = -columnReach; dz <= columnReach; ++dz) {
                    for (int dx = -columnReach; dx <= columnReach; ++dx) {
                        const int px = cx + dx, pz = cz + dz;
                        const int limitStart = std::abs(dx) + std::abs(dz);
                        std::optional<int> start;
                        if (test(canReplace, region, px, cy, pz)) {  // down to a place it can stand
                            int limit = limitStart;
                            for (int qy = cy; qy > dim.levelMinY + 1 && limit > 0; --qy) {
                                --limit;
                                if (canPlaceAt(px, qy, pz)) {
                                    start = qy;
                                    break;
                                }
                            }
                        } else {  // up to air
                            int limit = limitStart;
                            for (int qy = cy; qy <= dim.levelMinY + dim.levelHeight - 1 && limit > 0; ++qy) {
                                --limit;
                                const Block s = region.get(px, qy, pz);
                                if (in(f.replaceableSet, s)) break;
                                if (isAir(s)) {
                                    start = qy;
                                    break;
                                }
                            }
                        }
                        if (!start) continue;
                        int qy = *start;
                        for (int left = blocksY - limitStart / 2; left >= 0; --left) {
                            if (test(canReplace, region, px, qy, pz)) {
                                region.set(px, qy, pz, provided(px, qy, pz));
                                placedAny = true;
                            } else if (!test(continueThrough, region, px, qy, pz)) {
                                break;
                            }
                            ++qy;
                        }
                    }
                }
            }
            return placedAny;
        }
        case Feature::Type::EndSpike: {  // EndSpikeFeature: the pillars standing in this chunk (the crystals are mobs; their yaw is still drawn)
            for (const EndSpike& s : endSpikes(region.worldSeed())) {
                if ((s.centerX >> 4) != (x >> 4) || (s.centerZ >> 4) != (z >> 4)) continue;
                const int rr = s.radius;
                for (int pz = s.centerZ - rr; pz <= s.centerZ + rr; ++pz) {
                    for (int py = dim.levelMinY; py <= s.height + 10; ++py) {
                        for (int px = s.centerX - rr; px <= s.centerX + rr; ++px) {
                            const int dx = px - s.centerX, dz = pz - s.centerZ;
                            if (dx * dx + dz * dz <= rr * rr + 1 && py < s.height) region.set(px, py, pz, obsidian);
                            else if (py > 65) region.set(px, py, pz, air);
                        }
                    }
                }
                if (s.guarded) {
                    for (int dx = -2; dx <= 2; ++dx) {
                        for (int dz = -2; dz <= 2; ++dz) {
                            for (int dy = 0; dy <= 3; ++dy) {
                                const bool sideX = std::abs(dx) == 2, sideZ = std::abs(dz) == 2, roof = dy == 3;
                                if (!sideX && !sideZ && !roof) continue;
                                const bool edgeX = dx == -2 || dx == 2 || roof, edgeZ = dz == -2 || dz == 2 || roof;
                                Block bars = ironBars;
                                bars = registry->with(bars, "north", edgeX && dz != -2 ? "true" : "false");
                                bars = registry->with(bars, "south", edgeX && dz != 2 ? "true" : "false");
                                bars = registry->with(bars, "west", edgeZ && dx != -2 ? "true" : "false");
                                bars = registry->with(bars, "east", edgeZ && dx != 2 ? "true" : "false");
                                region.set(s.centerX + dx, s.height + dy, s.centerZ + dz, bars);
                            }
                        }
                    }
                }
                (void)r.nextFloat();  // (the crystal's yaw)
                region.set(s.centerX, s.height, s.centerZ, bedrock);
                region.set(s.centerX, s.height + 1, s.centerZ, fireState);
            }
            return true;
        }
        case Feature::Type::EndPlatform:  // EndPlatformFeature: obsidian under three blocks of air
            for (int dz = -2; dz <= 2; ++dz) {
                for (int dx = -2; dx <= 2; ++dx) {
                    for (int dy = -1; dy < 3; ++dy) {
                        const Block want = dy == -1 ? obsidian : air;
                        if (region.get(x + dx, y + dy, z + dz) != want) region.set(x + dx, y + dy, z + dz, want);
                    }
                }
            }
            return true;
        case Feature::Type::EndGateway:  // EndGatewayFeature: the gateway between two bedrock caps, in a box of air (x, then y, then z)
            for (int pz = z - 1; pz <= z + 1; ++pz) {
                for (int py = y - 2; py <= y + 2; ++py) {
                    for (int px = x - 1; px <= x + 1; ++px) {
                        const bool onX = px == x, onY = py == y, onZ = pz == z, cap = std::abs(py - y) == 2;
                        Block s = air;
                        if (onX && onY && onZ) s = endGateway;
                        else if (!onY && ((cap && onX && onZ) || (!cap && (onX || onZ)))) s = bedrock;
                        region.set(px, py, pz, s);
                    }
                }
            }
            if (f.gatewayExitValid) region.addGateway(x, y, z, f.gatewayExit, f.gatewayExact);  // (TheEndGatewayBlockEntity's exit, for end_gateway_return's)
            return true;
        case Feature::Type::ChorusPlant: {  // ChorusPlantFeature / ChorusFlowerBlock.generatePlant
            constexpr int kHorizontalDirs[4][3] = {{0, 0, -1}, {1, 0, 0}, {0, 0, 1}, {-1, 0, 0}};
            constexpr int kNeighbours[6][3] = {{0, -1, 0}, {0, 1, 0}, {0, 0, -1}, {1, 0, 0}, {0, 0, 1}, {-1, 0, 0}};  // (the plant's property order)
            const auto empty = [&](int px, int py, int pz) { return isAir(region.get(px, py, pz)); };
            const auto connector = [&](Block b) {
                const int block = static_cast<int>(blockOf(b));
                return block == chorusPlantBlock || block == chorusFlowerBlock;
            };
            if (!empty(x, y, z) || !in(chorusSupport, region.get(x, y - 1, z))) return false;
            const auto connect = [&](int px, int py, int pz) {
                int mask = 0;
                for (int i = 0; i < 6; ++i) {
                    const Block b = region.get(px + kNeighbours[i][0], py + kNeighbours[i][1], pz + kNeighbours[i][2]);
                    if (connector(b) || (i == 0 && in(chorusSupport, b))) mask |= 1 << i;
                }
                region.set(px, py, pz, chorusPlant[static_cast<std::size_t>(mask)]);
            };
            const auto neighboursEmpty = [&](int px, int py, int pz, int except) {
                for (int i = 0; i < 4; ++i) {
                    if (i != except && !empty(px + kHorizontalDirs[i][0], py, pz + kHorizontalDirs[i][2])) return false;
                }
                return true;
            };
            const std::function<void(int, int, int, int)> grow = [&](int px, int py, int pz, int depth) {
                const int height = r.nextInt(4) + 1 + (depth == 0 ? 1 : 0);
                for (int step = 1; step <= height; ++step) {
                    if (!neighboursEmpty(px, py + step, pz, -1)) return;
                    connect(px, py + step, pz);
                    connect(px, py + step - 1, pz);
                }
                bool branched = false;
                if (depth < 4) {
                    const int attempts = r.nextInt(4) + (depth == 0 ? 1 : 0);
                    for (int i = 0; i < attempts; ++i) {
                        const int d = r.nextInt(4);
                        const int bx = px + kHorizontalDirs[d][0], by = py + height, bz = pz + kHorizontalDirs[d][2];
                        if (std::abs(bx - x) >= 8 || std::abs(bz - z) >= 8) continue;
                        const int opposite = (d + 2) % 4;
                        if (empty(bx, by, bz) && empty(bx, by - 1, bz) && neighboursEmpty(bx, by, bz, opposite)) {
                            branched = true;
                            connect(bx, by, bz);
                            connect(bx + kHorizontalDirs[opposite][0], by, bz + kHorizontalDirs[opposite][2]);
                            grow(bx, by, bz, depth + 1);
                        }
                    }
                }
                if (!branched) region.set(px, py + height, pz, chorusFlower);
            };
            connect(x, y, z);
            grow(x, y, z, 0);
            return true;
        }
        case Feature::Type::EndIsland: {  // EndIslandFeature: discs of end stone, smaller each layer down
            float radius = static_cast<float>(r.nextInt(3)) + 4.0f;
            for (int dy = 0; radius > 0.5f; --dy) {
                const int lo = static_cast<int>(std::floor(-radius)), hi = static_cast<int>(std::ceil(radius));
                for (int dx = lo; dx <= hi; ++dx) {
                    for (int dz = lo; dz <= hi; ++dz) {
                        if (static_cast<float>(dx * dx + dz * dz) <= (radius + 1.0f) * (radius + 1.0f)) region.set(x + dx, y + dy, z + dz, endStone);
                    }
                }
                radius -= static_cast<float>(r.nextInt(2)) + 0.5f;
            }
            return true;
        }
        default: return false;
    }
}
