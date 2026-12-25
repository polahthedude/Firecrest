// Plays recordings of the PC game's OpenGL calls (trace_gl.cpp) through c3d_gl.cpp, on a 3DS or in Azahar: sdmc:/3ds/falcon/gfx/*.trace. Of each it
// writes the last frame as <name>.bmp beside it, and the figures of every frame to result.txt. Then it plays each once more while another core uploads
// without a pause, as the game's workers may, and the meshes are written over by themselves between frames, as when the game packs them: the picture
// must come out the same.
#include "../c3d_gl.hpp"
#include "falcon/gfx/gl.hpp"
#include "trace_format.hpp"

#include <3ds.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <dirent.h>
#include <map>
#include <mutex>
#include <string>
#include <vector>

extern "C" u32 __ctru_linear_heap_size;
extern const u32 kFalconLinearHeap = 24 * 1024 * 1024;  // (as the game's: ../../heaps.cpp)

namespace falcon::gl {
namespace {
template <typename F> struct Idle;
template <typename R, typename... A> struct Idle<R(APIENTRY*)(A...)> {
    static R APIENTRY call(A...) { return R(); }
};
}  // namespace
#define FALCON_GL_DEFINE(ret, name, args) PFN_##name name = Idle<PFN_##name>::call;
FALCON_GL_FUNCTIONS(FALCON_GL_DEFINE)
FALCON_GL_OPTIONAL_FUNCTIONS(FALCON_GL_DEFINE)
#undef FALCON_GL_DEFINE
}  // namespace falcon::gl

namespace {
using namespace falcon;
using namespace falcon::gl;

constexpr const char* kFolder = "sdmc:/3ds/falcon/gfx/";
std::FILE* result = nullptr;
template <typename... A> void say(const char* format, A... a) {
    std::fprintf(result, format, a...);
    std::fflush(result);
}

float number(std::uint32_t bits) {
    float v;
    std::memcpy(&v, &bits, 4);
    return v;
}
const void* pointer(std::uint32_t offset) { return reinterpret_cast<const void*>(static_cast<std::uintptr_t>(offset)); }

// The picture as ReadPixels gives it, or (`shown`) as it lies in the memory the screen is fed from: the two must be the same.
std::vector<unsigned char> saveScreen(const std::string& path, bool shown) {
    std::vector<unsigned char> rgba(400 * 240 * 4), bgr(400 * 240 * 3);
    if (shown) {
        const u8* screen = gfxGetFramebuffer(GFX_TOP, GFX_LEFT, nullptr, nullptr);  // (columns, each from the bottom)
        GSPGPU_InvalidateDataCache(screen, 400 * 240 * 3);
        for (std::size_t y = 0; y < 240; ++y)
            for (std::size_t x = 0; x < 400; ++x) std::memcpy(&bgr[(y * 400 + x) * 3], screen + (x * 240 + y) * 3, 3);
    } else {
        ReadPixels(0, 0, 400, 240, RGBA, UNSIGNED_BYTE, rgba.data());
        for (std::size_t i = 0; i < 400 * 240; ++i) bgr[i * 3] = rgba[i * 4 + 2], bgr[i * 3 + 1] = rgba[i * 4 + 1], bgr[i * 3 + 2] = rgba[i * 4];
    }
    unsigned char head[54] = {'B', 'M'};
    const auto put = [&](int at, std::uint32_t v) { std::memcpy(head + at, &v, 4); };
    put(2, 54 + static_cast<std::uint32_t>(bgr.size())), put(10, 54), put(14, 40), put(18, 400), put(22, 240), put(26, 1 | 24 << 16);
    if (std::FILE* f = std::fopen(path.c_str(), "wb")) {  // (bottom row first, as OpenGL has it)
        std::fwrite(head, 1, 54, f);
        std::fwrite(bgr.data(), 1, bgr.size(), f);
        std::fclose(f);
    }
    return bgr;
}

// The other core's work: the block pictures written again as they are (the GPU may be reading them), and a picture and a buffer of its own made,
// written and deleted.
struct Uploader {
    struct Layer {
        std::uint32_t texture, w[10];
        std::vector<unsigned char> data;
    };
    std::mutex mutex;  // (over `layers` and the writes of them, so that an old picture never lands on a newer one)
    std::map<std::pair<std::uint32_t, std::uint32_t>, Layer> layers;
    std::atomic<bool> stop{false};
    std::atomic<int> uploads{0};
    Thread thread = nullptr;

    void run() {
        std::vector<unsigned char> noise(64 * 64 * 4);
        std::pair<std::uint32_t, std::uint32_t> next{0, 0};
        while (!stop) {
            {
                std::lock_guard<std::mutex> lock(mutex);
                auto at = layers.upper_bound(next);
                if (at == layers.end()) at = layers.begin();
                if (at != layers.end()) {
                    next = at->first;
                    const Layer& l = at->second;
                    BindTexture(TEXTURE_2D_ARRAY, l.texture);
                    TexSubImage3D(l.w[0], 0, static_cast<GLint>(l.w[2]), static_cast<GLint>(l.w[3]), static_cast<GLint>(l.w[4]), static_cast<GLint>(l.w[5]), static_cast<GLint>(l.w[6]), 1, l.w[8],
                                  l.w[9], l.data.data());
                }
            }
            for (unsigned char& c : noise) c = static_cast<unsigned char>(c * 5 + uploads + 1);
            GLuint picture = 0, buffer = 0;
            GenTextures(1, &picture), GenBuffers(1, &buffer);
            BindTexture(TEXTURE_2D, picture), BindBuffer(ARRAY_BUFFER, buffer);
            TexImage2D(TEXTURE_2D, 0, static_cast<GLint>(RGBA8), 64, 64, 0, RGBA, UNSIGNED_BYTE, noise.data());
            BufferData(ARRAY_BUFFER, static_cast<GLsizeiptr>(noise.size()), nullptr, STATIC_DRAW);
            BufferSubData(ARRAY_BUFFER, 0, static_cast<GLsizeiptr>(noise.size()), noise.data());
            DeleteTextures(1, &picture), DeleteBuffers(1, &buffer);
            ++uploads;
            svcSleepThread(20'000);
        }
    }
    bool start() {
        thread = threadCreate([](void* self) { static_cast<Uploader*>(self)->run(); }, this, 64 * 1024, 0x30, 2, false);
        return thread != nullptr;
    }
    void finish() {
        stop = true;
        if (thread != nullptr) threadJoin(thread, U64_MAX), threadFree(thread), thread = nullptr;
    }
    ~Uploader() { finish(); }
};

void sayFigures(int frame, const n3ds::FrameFigures& f) {
    double textures = 0, buffers = 0;
    n3ds::memoryUse(textures, buffers);
    say("  frame %d: %d draws (%d of pictures of their own), %d vertices, %.0f%% of the command buffer, %d KB of lists; pictures %.2f MB, buffers %.2f MB; linear free %lu of %lu KB, VRAM "
        "free %lu KB; %ld draws skipped\n",
        frame, f.draws, f.ownPictureDraws, f.vertices, static_cast<double>(f.commands) * 100.0, f.scratchBytes / 1024, textures, buffers, static_cast<unsigned long>(linearSpaceFree() / 1024),
        static_cast<unsigned long>(__ctru_linear_heap_size / 1024), static_cast<unsigned long>(vramSpaceFree() / 1024), n3ds::takeSkippedDraws());
}

// (names come from the PC's driver and are used as they are)
bool play(const std::string& name, std::vector<unsigned char>& picture, Uploader* uploader) {
    std::FILE* f = std::fopen((kFolder + name).c_str(), "rb");
    char magic[4];
    if (f == nullptr || std::fread(magic, 1, 4, f) != 4 || std::memcmp(magic, "FGT1", 4) != 0) {
        say("%s: not a recording\n", name.c_str());
        if (f != nullptr) std::fclose(f);
        return false;
    }
    say("%s\n", name.c_str());
    std::setvbuf(f, nullptr, _IOFBF, 256 * 1024);
    std::map<std::pair<std::uint32_t, std::uint32_t>, GLint> places;  // (program, its place on the PC): the place here
    std::vector<GLuint> textures, buffers;
    std::uint32_t program = 0, arrayBound = 0;
    std::map<std::uint32_t, GLuint> bufferAt;
    std::map<GLuint, GLint> meshes;  // the big buffers: their sizes
    std::vector<unsigned char> data;
    int frame = 0;
    unsigned char head[2];
    bool ended = false;
    int moved = 0;
    n3ds::FrameFigures figures;
    while (!ended && std::fread(head, 1, 2, f) == 2) {
        std::uint32_t w[24] = {}, size = 0;
        if (head[1] > 24 || std::fread(w, 4, head[1], f) != head[1] || std::fread(&size, 4, 1, f) != 1) break;
        data.resize(size);
        if (size != 0 && std::fread(data.data(), 1, size, f) != size) break;
        const auto i = [&](int k) { return static_cast<GLint>(w[k]); };
        const auto v = [&](int k) { return number(w[k]); };
        const void* bytes = size != 0 ? data.data() : nullptr;
        const std::string text(data.begin(), data.begin() + std::min<std::ptrdiff_t>(static_cast<std::ptrdiff_t>(size), 64));
        switch (head[0]) {
            case trace::End: ended = true; break;
            case trace::Program: {
                const std::string source = "// vk: " + text + ".vert\n";
                const char* s = source.c_str();
                ShaderSource(1, 1, &s, nullptr);
                AttachShader(w[0], 1);
                LinkProgram(w[0]);
                break;
            }
            case trace::UniformLocation: places[{w[0], w[1]}] = GetUniformLocation(w[0], text.c_str()); break;
            case trace::UseProgram: UseProgram(program = w[0]); break;
            case trace::Uniform: {
                const auto at = places.find({program, w[0]});
                const GLint to = at != places.end() ? at->second : -1;
                if (w[1] == 0) Uniform1i(to, i(2));
                if (w[1] == 1) Uniform1f(to, v(2));
                if (w[1] == 2) Uniform2f(to, v(2), v(3));
                if (w[1] == 3) Uniform3f(to, v(2), v(3), v(4));
                if (w[1] == 4) Uniform4f(to, v(2), v(3), v(4), v(5));
                if (w[1] == 16) {
                    float m[16];
                    std::memcpy(m, w + 2, sizeof(m));
                    UniformMatrix4fv(to, 1, 0, m);
                }
                break;
            }
            case trace::GenericTexture: 
                BindTexture(w[0], w[1]), textures.push_back(w[1]);
                if (w[0] == TEXTURE_2D_ARRAY) arrayBound = w[1];
                break;
            case trace::ActiveTexture: ActiveTexture(w[0]); break;
            case trace::TexParameter: TexParameteri(w[0], w[1], i(2)); break;
            case trace::TexImage2D: TexImage2D(w[0], i(1), i(2), i(3), i(4), 0, w[5], w[6], bytes); break;
            case trace::TexSubImage2D: TexSubImage2D(w[0], i(1), i(2), i(3), i(4), i(5), w[6], w[7], bytes); break;
            case trace::TexImage3D: TexImage3D(w[0], i(1), i(2), i(3), i(4), i(5), 0, w[6], w[7], bytes); break;
            case trace::TexSubImage3D: {
                std::unique_lock<std::mutex> lock;
                if (uploader != nullptr) {
                    lock = std::unique_lock<std::mutex>(uploader->mutex);
                    if (i(1) == 0 && i(7) == 1) {
                        Uploader::Layer& l = uploader->layers[{arrayBound, w[4]}];
                        l.texture = arrayBound, std::copy_n(w, 10, l.w), l.data = data;
                    }
                }
                TexSubImage3D(w[0], i(1), i(2), i(3), i(4), i(5), i(6), i(7), w[8], w[9], bytes);
                break;
            }
            case trace::DeleteTexture: DeleteTextures(1, w); break;
            case trace::BindBuffer: 
                BindBuffer(w[0], w[1]), buffers.push_back(w[1]);
                bufferAt[w[0]] = w[1];
                break;
            case trace::BufferData: 
                BufferData(w[0], i(1), bytes, w[2]);
                if (i(1) >= 1 << 20) meshes[bufferAt[w[0]]] = i(1);
                break;
            case trace::BufferSubData: BufferSubData(w[0], i(1), static_cast<GLsizeiptr>(size), bytes); break;
            case trace::CopyBuffer: CopyBufferSubData(w[0], w[1], i(2), i(3), i(4)); break;
            case trace::DeleteBuffer: DeleteBuffers(1, w); break;
            case trace::BindVertexArray: BindVertexArray(w[0]); break;
            case trace::DeleteVertexArray: DeleteVertexArrays(1, w); break;
            case trace::EnableAttribute: EnableVertexAttribArray(w[0]); break;
            case trace::AttributePointer: VertexAttribPointer(w[0], i(1), w[2], static_cast<GLboolean>(w[3]), i(4), pointer(w[5])); break;
            case trace::Enable: w[1] != 0 ? Enable(w[0]) : Disable(w[0]); break;
            case trace::Viewport: Viewport(i(0), i(1), i(2), i(3)); break;
            case trace::Scissor: Scissor(i(0), i(1), i(2), i(3)); break;
            case trace::BlendFunc: BlendFuncSeparate(w[0], w[1], w[2], w[3]); break;
            case trace::BlendColor: BlendColor(v(0), v(1), v(2), v(3)); break;
            case trace::DepthFunc: DepthFunc(w[0]); break;
            case trace::DepthMask: DepthMask(static_cast<GLboolean>(w[0])); break;
            case trace::ColorMask: ColorMask(w[0] != 0, w[1] != 0, w[2] != 0, w[3] != 0); break;
            case trace::CullFace: CullFace(w[0]); break;
            case trace::FrontFace: FrontFace(w[0]); break;
            case trace::ClearColor: ClearColor(v(0), v(1), v(2), v(3)); break;
            case trace::Clear: Clear(w[0]); break;
            case trace::BindFramebuffer: BindFramebuffer(FRAMEBUFFER, w[0]); break;
            case trace::DrawArrays: DrawArrays(w[0], i(1), i(2)); break;
            case trace::DrawElements: DrawElements(w[0], i(1), w[2], pointer(w[3])); break;
            case trace::DrawElementsBase: DrawElementsBaseVertex(w[0], i(1), w[2], pointer(w[3]), i(4)); break;
            case trace::Frame:
                if (uploader != nullptr) {
                    picture = saveScreen("", false);
                    n3ds::present();
                    for (const auto& [buffer, size] : meshes) {
                        BindBuffer(COPY_READ_BUFFER, buffer), BindBuffer(COPY_WRITE_BUFFER, buffer);
                        CopyBufferSubData(COPY_READ_BUFFER, COPY_WRITE_BUFFER, 0, 0, size);
                    }
                    moved = static_cast<int>(meshes.size());
                    if (uploader->thread == nullptr && !uploader->start()) say("  no thread on the other core\n");
                    break;
                }
                picture = saveScreen(kFolder + name.substr(0, name.rfind('.')) + ".bmp", false);  // (each over the one before: the last stays)
                n3ds::present();  // (ReadPixels sent the frame out once already: now both of the screen's buffers hold it)
                figures = n3ds::lastFrame();
                n3ds::present();
                gspWaitForVBlank();
                saveScreen(kFolder + name.substr(0, name.rfind('.')) + ".shown.bmp", true);
                sayFigures(++frame, figures);
                break;
            default: say("  an unknown record %d\n", head[0]); break;
        }
    }
    if (uploader != nullptr) uploader->finish();
    std::fclose(f);
    if (uploader != nullptr) say("  %d mesh buffers written over by themselves\n", moved);
    if (!ended) say("  it stops in the middle\n");
    DeleteTextures(static_cast<GLsizei>(textures.size()), textures.data());
    DeleteBuffers(static_cast<GLsizei>(buffers.size()), buffers.data());
    return ended;
}

}  // namespace

int main() {
    osSetSpeedupEnable(true);
    gfxInitDefault();
    result = std::fopen((std::string(kFolder) + "result.txt").c_str(), "w");
    if (result == nullptr) return 1;
    std::freopen((std::string(kFolder) + "log.txt").c_str(), "w", stdout);  // (what c3d_gl.cpp says)
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    n3ds::install();
    int width = 0, height = 0;
    say("linear free %lu KB, VRAM free %lu KB at the start\n", static_cast<unsigned long>(linearSpaceFree() / 1024), static_cast<unsigned long>(vramSpaceFree() / 1024));
    n3ds::startVideo(width, height);
    say("linear free %lu KB, VRAM free %lu KB with the screen\n", static_cast<unsigned long>(linearSpaceFree() / 1024), static_cast<unsigned long>(vramSpaceFree() / 1024));
    std::vector<std::string> names;
    if (DIR* d = opendir(kFolder)) {
        while (const dirent* e = readdir(d))
            if (const std::string n = e->d_name; n.size() > 6 && n.substr(n.size() - 6) == ".trace") names.push_back(n);
        closedir(d);
    }
    std::sort(names.begin(), names.end());
    for (const std::string& n : names) {
        std::vector<unsigned char> alone, together;
        play(n, alone, nullptr);
        Uploader uploader;
        play(n, together, &uploader);
        int differ = 0;
        for (std::size_t i = 0; i < std::min(alone.size(), together.size()); i += 3) differ += std::memcmp(&alone[i], &together[i], 3) != 0;
        say("  while another core made %d uploads: %d pixels differ%s\n", uploader.uploads.load(), differ, alone.size() != together.size() ? " (a picture is missing)" : "");
        for (int i = 0; i < 120 && aptMainLoop(); ++i) gspWaitForVBlank();  // (two seconds to look at it)
    }
    say("done\n");
    std::fclose(result);
    gfxExit();
    return 0;
}
