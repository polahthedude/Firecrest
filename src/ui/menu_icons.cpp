#include "falcon/assets/image.hpp"
#include "falcon/ui/widgets.hpp"

#include <cstdint>
#include <iterator>

namespace falcon {

// The pictures of the 3DS's main menu, drawn for this project after the ideas of the New 3DS Edition's (a world, a gear, a page), 16 by 16.
Image menuIcon(std::string_view name) {
    static constexpr struct { char key; std::uint32_t rgb; } kColours[] = {
        {'k', 0x1B1D24u}, {'w', 0xFFFFFFu}, {'p', 0xE9EDF2u}, {'q', 0xC3CAD6u}, {'r', 0x8F98A8u}, {'s', 0x5D6675u}, {'G', 0x7FD14Fu},
        {'g', 0x56A83Au}, {'h', 0x3C7D2Cu}, {'B', 0x5FB4F5u}, {'b', 0x3A86DCu}, {'c', 0x2A62B0u}, {'A', 0xA5DCFFu}, {'H', 0xA9E873u},
        {'o', 0xC98A4Bu}, {'n', 0x9C6431u}, {'m', 0x6E4320u}, {'y', 0xFFD84Au}, {'R', 0xE8574Au}, {'e', 0xB23A34u}, {'f', 0xF0C096u},
        {'d', 0xD49A6Cu},
    };
    static constexpr struct { std::string_view name, dots; } kIcons[] = {
        {"world",
         ".......kk......."
         ".....kkHHkk....."
         "....kHHHHHHk...."
         "..kkAAHHHHAAkk.."
         ".kAAAAHHHHAAAAk."
         "kbbAAAAAAAAAAcck"
         "kbbbbAHHHHAcccck"
         "kgbggggHHhhhhcck"
         "kbgggbgghhhhhcck"
         "kbbgggbbchchhcck"
         "kbbggggbcccchcck"
         ".kbbbbbbcccccck."
         "..kkbbbbcccckk.."
         "....kkbbcckk...."
         "......kkkk......"
         "................"},
        {"gear",
         "......kkkk......"
         "..kk.kwwwwk.kk.."
         ".kwwkkwwwpkkppk."
         ".kwwwwwwpppppqk."
         "..kwwwwpppppqk.."
         ".kkwwwkkkkpqqkk."
         "kwwwwk....kqqqqk"
         "kwwwpk....kqqqrk"
         "kwwppk....kqqrrk"
         "kwpppk....kqrrrk"
         ".kkpppkkkkqrrkk."
         "..kppqqqqqrrrk.."
         ".kppqqqqqrrrrrk."
         ".kpqkkqqrrkkrrk."
         "..kk.kqrrrk.kk.."
         "......kkkk......"},
        {"players",
         "................"
         "........kkkkkk.."
         "........kmmmmk.."
         ".kkkkkk.kmmmmk.."
         ".kmmmmk.kffffk.."
         ".kmmmmk.kcffck.."
         ".kffffk.kffddk.."
         ".kcffck.kkddkk.."
         ".kffddkkkRRRRkk."
         ".kkddkkkRRRRRek."
         "kkBBBBkkRRRRRek."
         "kBBBBBbkRRRRRek."
         "kBBBBBbkRRRRRek."
         "kBBBBBbkkkkkkkk."
         "kBBBBbck........"
         "kkkkkkkk........"},
        {"paper",
         "................"
         "...kkkkkkkkk...."
         "...kwwwwwwpkk..."
         "...kwwwwwwpkqk.."
         "...kwsssswpkkkk."
         "...kwwwwwwppppk."
         "...kwssssssswqk."
         "...kwwwwwwwwwqk."
         "...kwsssssswwqk."
         "...kwwwwwwwwwqk."
         "...kwssssssswqk."
         "...kwwwwwwwwwqk."
         "...kwssssswwwqk."
         "...kwwwwwwwwpqk."
         "...kqqqqqqqqqrk."
         "...kkkkkkkkkkkk."},
        {"door",
         ".kkkkkkkkk......"
         ".koooooook......"
         ".konnonnok......"
         ".konnonnok......"
         ".konnonnok..kk.."
         ".koooooook..kGk."
         ".konnonnokkkkGGk"
         ".konnonnokGGGGGG"
         ".konnonyokgggggg"
         ".koooooookkkkggk"
         ".konnonnok..kgk."
         ".konnonnok..kk.."
         ".konnonnok......"
         ".konnonnok......"
         ".kmmmmmmmk......"
         ".kkkkkkkkk......"},
    };
    Image out;
    for (const auto& icon : kIcons) {
        if (icon.name != name) continue;
        out.width = out.height = 16;
        out.rgba.resize(16 * 16 * 4);
        for (std::size_t i = 0; i < icon.dots.size(); ++i) {
            for (const auto& c : kColours) {
                if (c.key != icon.dots[i]) continue;
                unsigned char* to = &out.rgba[i * 4];
                to[0] = static_cast<unsigned char>(c.rgb >> 16), to[1] = static_cast<unsigned char>(c.rgb >> 8), to[2] = static_cast<unsigned char>(c.rgb), to[3] = 255;
            }
        }
    }
    return out;
}

}  // namespace falcon
