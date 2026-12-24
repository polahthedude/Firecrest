#pragma once

#include "game_files.hpp"

namespace launcher {

// The tables Firecrest reads that no file of the game holds: launcher/tables/GameTables.java (`source`) asks the player's own copy for them. It runs on
// the player's PC, with the libraries and the Java their launcher has, or Mojang's own downloads of them. `work`: a folder for that, emptied afterwards.
[[nodiscard]] TableMaker tableMaker(HttpClient& http, std::filesystem::path work, Blob source);

struct Library {
    std::string path, sha1, url;
};
// The game's libraries that every system needs (none of the native ones), from its version's .json.
[[nodiscard]] std::vector<Library> parseLibraries(const std::string& json);
// The java program of a Java 25 with its compiler in `folder` or up to three folders down; empty: there is none.
[[nodiscard]] std::filesystem::path javaIn(const std::filesystem::path& folder);

}  // namespace launcher
