#include "cards.hpp"

#include "util.hpp"

#ifdef _WIN32
#include <windows.h>
#endif

#include <algorithm>

namespace launcher {

namespace fs = std::filesystem;

std::string Card::name() const {
    const std::string drive = narrow(root.root_name().wstring()), gb = std::to_string((size + 500'000'000) / 1'000'000'000) + " GB";
    return drive + " " + (label.empty() ? "" : label + ", ") + gb;
}

int Card::likely(Console console) const {
    if (!readable()) return 0;
    const bool wii = console == Console::Wii;
    if (wii ? firecrest : firecrestN3ds) return 3;
    if (wii ? homebrew : n3ds) return 2;
    return n3ds || homebrew ? 0 : 1;
}

std::string Card::about(Console console) const {
    const bool wii = console == Console::Wii;
    if (!readable()) return "Formatted as " + (format.empty() ? "something this PC cannot read" : format) + ". The console needs FAT32. Formatting erases the card, so copy what you want to keep first.";
    if (wii && firecrest) return "Has Firecrest" + (version.empty() ? "" : " " + version) + ". Your worlds, settings and packs stay.";
    if (!wii && firecrestN3ds) return "Has Firecrest. Your worlds, settings and packs stay.";
    if (wii ? homebrew : n3ds) return wii ? "Has Wii homebrew on it, which stays." : "A 3DS's card. What is on it stays.";
    if (n3ds) return "Looks like a Nintendo 3DS's card.";
    if (homebrew) return "Looks like a Wii's card.";
    return "Ready. What is on it stays.";
}

Card lookAtFolders(const fs::path& root) {
    Card card;
    card.root = root;
    std::error_code ec;
    card.firecrest = fs::is_regular_file(root / "apps" / "falcon_game" / "boot.dol", ec);
    card.homebrew = card.firecrest || fs::is_directory(root / "apps", ec) || fs::is_directory(root / "private" / "wii", ec);
    card.n3ds = fs::is_directory(root / "Nintendo 3DS", ec) || fs::is_directory(root / "3ds", ec);
    card.firecrestN3ds = fs::is_regular_file(root / "3ds" / "Firecrest.3dsx", ec) || fs::is_directory(root / "3ds" / "falcon", ec);
    std::string meta;
    if (card.firecrest && readFile(root / "apps" / "falcon_game" / "meta.xml", meta)) {
        const std::size_t from = meta.find("<version>"), to = meta.find("</version>");
        if (from != std::string::npos && to != std::string::npos && to > from + 9 && to - from < 40) card.version = meta.substr(from + 9, to - from - 9);
    }
    return card;
}

int bestCard(const std::vector<Card>& cards, Console console) {
    int best = -1, most = 0;
    bool two = false;
    for (std::size_t i = 0; i < cards.size(); ++i) {
        const int n = cards[i].likely(console);
        if (n > most) most = n, best = static_cast<int>(i), two = false;
        else if (n == most && n > 0) two = true;
    }
    return two ? -1 : best;
}

#ifdef _WIN32
std::vector<Card> findCards() {
    std::vector<Card> cards;
    DWORD before = 0;
    SetThreadErrorMode(SEM_FAILCRITICALERRORS, &before);  // (an empty card reader: no "insert a disk" window)
    const DWORD mask = GetLogicalDrives();
    for (int i = 2; i < 26; ++i) {
        const std::wstring root = {static_cast<wchar_t>(L'A' + i), L':', L'\\'};
        if ((mask >> i & 1) == 0 || GetDriveTypeW(root.c_str()) != DRIVE_REMOVABLE) continue;
        wchar_t label[MAX_PATH + 1] = {}, format[32] = {};
        ULARGE_INTEGER size{};
        const bool known = GetVolumeInformationW(root.c_str(), label, static_cast<DWORD>(std::size(label)), nullptr, nullptr, nullptr, format, static_cast<DWORD>(std::size(format))) != 0;
        if (!known && GetLastError() != ERROR_UNRECOGNIZED_VOLUME) continue;  // (no card in it)
        GetDiskFreeSpaceExW(root.c_str(), nullptr, &size, nullptr);
        Card card = lookAtFolders(root);
        card.label = narrow(label), card.format = narrow(format), card.size = size.QuadPart;
        cards.push_back(std::move(card));
    }
    SetThreadErrorMode(before, nullptr);
    return cards;
}

fs::path cardRoot(const fs::path& chosen) {
    const fs::path root = chosen.root_path();
    return chosen.has_root_name() && GetDriveTypeW(root.c_str()) == DRIVE_REMOVABLE ? root : chosen;
}
#else
std::vector<Card> findCards() { return {}; }
fs::path cardRoot(const fs::path& chosen) { return chosen; }
#endif

}  // namespace launcher
