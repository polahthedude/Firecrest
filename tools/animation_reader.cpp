#include "animation_reader.hpp"

#include "falcon/assets/zip_archive.hpp"

#include <algorithm>
#include <bit>
#include <charconv>
#include <cstdint>
#include <stdexcept>

namespace falcon {
namespace {

// A class file's bytes, big-endian; reading past the end throws.
struct Reader {
    const std::vector<unsigned char>& bytes;
    std::size_t at = 0;
    std::uint32_t u(int n) {
        std::uint32_t v = 0;
        for (; n > 0; --n) v = v << 8 | bytes.at(at++);
        return v;
    }
    void skip(std::size_t n) {
        if (n > bytes.size() - at) throw std::runtime_error("it ends early");
        at += n;
    }
};

struct Constant {
    int tag = 0;
    std::uint32_t a = 0, b = 0;  // (indices of others, or a number's bits)
    std::string text;
};

std::string number(float v) {
    char out[32];
    return {out, std::to_chars(out, out + sizeof out, v).ptr};  // (the shortest that reads back as the same float)
}

std::string read(Reader r, const std::string& className) {
    if (r.u(4) != 0xCAFEBABE) throw std::runtime_error("not a class file");
    r.skip(4);
    std::vector<Constant> pool(r.u(2));
    for (std::size_t i = 1; i < pool.size(); ++i) {
        Constant& c = pool[i];
        c.tag = static_cast<int>(r.u(1));
        switch (c.tag) {
            case 1: {
                const std::size_t n = r.u(2), from = r.at;
                r.skip(n);
                c.text.assign(r.bytes.begin() + static_cast<std::ptrdiff_t>(from), r.bytes.begin() + static_cast<std::ptrdiff_t>(r.at));
                break;
            }
            case 3: case 4: c.a = r.u(4); break;
            case 5: case 6: c.a = r.u(4), c.b = r.u(4), ++i; break;  // (long and double take two places)
            case 7: case 8: case 16: case 19: case 20: c.a = r.u(2); break;
            case 9: case 10: case 11: case 12: case 17: case 18: c.a = r.u(2), c.b = r.u(2); break;
            case 15: c.a = r.u(1), c.b = r.u(2); break;
            default: throw std::runtime_error("an unknown constant");
        }
    }
    const auto utf = [&](std::uint32_t i) -> const std::string& { return pool.at(i).text; };
    const auto member = [&](std::uint32_t i) {  // "Class.name" of a field or method, without the package
        const Constant& m = pool.at(i);
        const std::string& owner = utf(pool.at(m.a).a);
        return owner.substr(owner.rfind('/') + 1) + "." + utf(pool.at(m.b).a);
    };
    r.skip(6);
    r.skip(2 * std::size_t{r.u(2)});  // interfaces
    const auto skipAttributes = [&] {
        for (std::uint32_t n = r.u(2); n > 0; --n) r.skip(2), r.skip(r.u(4));
    };
    for (std::uint32_t n = r.u(2); n > 0; --n) r.skip(6), skipAttributes();  // fields
    std::size_t code = 0, end = 0;
    for (std::uint32_t n = r.u(2); n > 0; --n) {  // methods: only the static block's code
        r.skip(2);
        const bool wanted = utf(r.u(2)) == "<clinit>";
        r.skip(2);
        for (std::uint32_t k = r.u(2); k > 0; --k) {
            const bool isCode = utf(r.u(2)) == "Code";
            const std::uint32_t size = r.u(4);
            const std::size_t from = r.at;
            if (wanted && isCode) r.skip(4), end = r.u(4), code = r.at, end += code;
            r.at = from;
            r.skip(size);
        }
    }

    // The static block is one long chain of builder calls without a branch, so its instructions are gone through once in order: numbers and
    // names are kept until the call that takes them.
    std::string out, channels, part, keys;
    float length = 0.0f;
    bool looping = false, built = false;
    char target = 0;
    std::vector<float> numbers;
    const auto take = [&](std::size_t n) {
        if (numbers.size() != n) throw std::runtime_error("a call with other numbers than expected");
        std::string text;
        for (const float v : numbers) text += ' ' + number(v);
        numbers.clear();
        return text;
    };
    const auto load = [&](std::uint32_t i) {
        const Constant& c = pool.at(i);
        if (c.tag == 4) numbers.push_back(std::bit_cast<float>(c.a));
        else if (c.tag == 6) numbers.push_back(static_cast<float>(std::bit_cast<double>(std::uint64_t{c.a} << 32 | c.b)));
        else if (c.tag == 8) part = utf(c.a);
        else throw std::runtime_error("an unexpected constant");
    };
    for (r.at = code; r.at < end;) {
        const std::uint32_t op = r.u(1);
        if (op >= 0x02 && op <= 0x08) continue;                                                 // iconst: places in the arrays of keyframes
        if (op >= 0x0B && op <= 0x0D) numbers.push_back(static_cast<float>(op - 0x0B));         // fconst
        else if (op == 0x0E || op == 0x0F) numbers.push_back(static_cast<float>(op - 0x0E));    // dconst
        else if (op == 0x10) r.skip(1);                                                         // bipush
        else if (op == 0x11 || op == 0xBB || op == 0xBD) r.skip(2);                             // sipush, new, anewarray
        else if (op == 0x12) load(r.u(1));                                                      // ldc
        else if (op == 0x13 || op == 0x14) load(r.u(2));                                        // ldc_w, ldc2_w
        else if (op == 0x53 || op == 0x59 || op == 0xB1) continue;                              // aastore, dup, return
        else if (op == 0xB2) {                                                                  // getstatic
            const std::string name = member(r.u(2));
            if (name == "AnimationChannel$Targets.ROTATION") target = 'R';
            else if (name == "AnimationChannel$Targets.POSITION") target = 'P';
            else if (name == "AnimationChannel$Targets.SCALE") target = 'S';
            else if (name == "AnimationChannel$Interpolations.CATMULLROM") keys += " c";
            else if (name == "AnimationChannel$Interpolations.LINEAR") keys += " l";
            else throw std::runtime_error("unexpected " + name);
        } else if (op == 0xB6 || op == 0xB7 || op == 0xB8) {                                    // invokevirtual, invokespecial, invokestatic
            const std::string name = member(r.u(2));
            if (name == "AnimationDefinition$Builder.withLength") {
                if (numbers.size() != 1) throw std::runtime_error("an animation without a length");
                length = numbers[0], looping = false, channels.clear(), numbers.clear();
            } else if (name == "AnimationDefinition$Builder.looping") looping = true;
            else if (name == "KeyframeAnimations.degreeVec" || name == "KeyframeAnimations.posVec" || name == "KeyframeAnimations.scaleVec") keys += take(4);  // (the keyframe's time and the three)
            else if (name == "AnimationDefinition$Builder.addAnimation") channels += part + ' ' + target + keys + '\n', keys.clear();
            else if (name == "AnimationDefinition$Builder.build") built = true;
            else if (name != "Keyframe.<init>" && name != "AnimationChannel.<init>") throw std::runtime_error("unexpected " + name);
        } else if (op == 0xB3) {                                                                // putstatic
            const std::string name = member(r.u(2));
            if (!built) throw std::runtime_error("unexpected " + name);
            out += '@' + className + name.substr(name.rfind('.')) + ' ' + number(length) + (looping ? " 1\n" : " 0\n") + channels;
            built = false;
        } else {
            throw std::runtime_error("an unexpected instruction");
        }
    }
    return out;
}

}  // namespace

std::optional<std::string> readAnimationClass(const std::vector<unsigned char>& bytes, const std::string& name, std::string& error) {
    try {
        return read(Reader{bytes}, name);
    } catch (const std::exception& e) {
        error = name + ": " + e.what();
        return std::nullopt;
    }
}

std::optional<std::string> readAnimations(const ZipArchive& jar, std::string& error) {
    const std::string folder = "net/minecraft/client/animation/definitions/", ending = "Animation.class";
    std::vector<std::string> names = jar.entryNames();
    std::sort(names.begin(), names.end());
    std::string out;
    for (const std::string& name : names) {
        if (!name.starts_with(folder) || !name.ends_with(ending)) continue;
        const auto bytes = jar.read(name);
        const auto text = bytes ? readAnimationClass(*bytes, name.substr(folder.size(), name.size() - folder.size() - 6), error) : std::nullopt;
        if (!text) return std::nullopt;
        out += *text;
    }
    return out;
}

}  // namespace falcon
