// Takes the place of src/gfx/gl.cpp in a PC build of its own (trace_pc.cmake): the same loader, with every call that matters to
// the picture written down on its way to the driver. FALCON_GL_TRACE=<file> asks for a recording. The last few frames before the game's
// own --capture reads the picture are kept, after a snapshot of all that OpenGL held when the first of them began.
#include "falcon/gfx/gl.hpp"
#include "trace_format.hpp"

#include <GLFW/glfw3.h>
#include <algorithm>
#include <array>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <stdexcept>
#include <string>
#include <vector>

#define load loadDriver
#include "../../../../src/gfx/gl.cpp"
#undef load

namespace falcon::gl {
namespace {

using Bytes = std::vector<unsigned char>;
using Words = std::vector<std::uint32_t>;
constexpr int kFrames = 4;  // at most this many frames in a recording

Bytes out;
bool recording = false;
int frames = 0;

std::uint32_t bits(float v) {
    std::uint32_t b;
    std::memcpy(&b, &v, 4);
    return b;
}
std::uint32_t small(const void* p) { return static_cast<std::uint32_t>(reinterpret_cast<std::uintptr_t>(p)); }
void put(const void* p, std::size_t n) { out.insert(out.end(), static_cast<const unsigned char*>(p), static_cast<const unsigned char*>(p) + n); }
void write(trace::Op op, const Words& words, const void* data = nullptr, std::size_t size = 0) {
    const unsigned char head[2] = {static_cast<unsigned char>(op), static_cast<unsigned char>(words.size())};
    put(head, 2);
    put(words.data(), words.size() * 4);
    const auto n = static_cast<std::uint32_t>(data != nullptr ? size : 0);
    put(&n, 4);
    if (n != 0) put(data, n);
}
void rec(trace::Op op, const Words& words, const void* data = nullptr, std::size_t size = 0) {
    if (recording) write(op, words, data, size);
}

// ---- what OpenGL holds ----
struct Level {
    GLint inner = 0;
    GLsizei w = 0, h = 0, d = 1;
    GLenum format = 0, type = 0;
    bool whole = false;            // came with its pixels
    Bytes pixels;
    std::vector<bool> layerSet;
};
struct Tex {
    GLenum target = 0;
    std::map<std::pair<GLenum, GLint>, Level> levels;  // (face or target, level)
    std::map<GLenum, GLint> parameters;
};
struct Buffer {
    Bytes bytes;
    GLenum usage = 0;
    std::size_t written = 0;  // the end of what was ever written
};
struct Attribute {
    bool on = false;
    Words pointer;
    GLuint buffer = 0;
};
struct Vao {
    std::array<Attribute, 16> attributes;
    GLuint elements = 0;
};
struct Prog {
    std::string name;
    std::map<std::string, GLint> locations;
    std::map<GLint, Words> uniforms;
};
std::map<GLuint, Tex> textures;
std::map<GLuint, Buffer> buffers;
std::map<GLuint, Vao> vaos;
std::map<GLuint, Prog> programs;
std::map<GLuint, std::string> shaders;
std::map<std::pair<GLuint, GLenum>, GLuint> boundTextures;
std::map<GLenum, GLuint> boundBuffers;
GLuint unit = 0, vao = 0, program = 0, framebuffer = 0;
std::map<GLenum, bool> enabled;
std::map<int, Words> state;  // by op

std::size_t texelBytes(GLenum format, GLenum type) { return (format == RGBA ? 4 : 1) * (type == FLOAT ? 4 : 1); }
GLenum bindingOf(GLenum target) { return target >= TEXTURE_CUBE_MAP_POSITIVE_X && target < TEXTURE_CUBE_MAP_POSITIVE_X + 6 ? TEXTURE_CUBE_MAP : target; }
Tex& texture(GLenum target) {
    Tex& t = textures[boundTextures[{unit, bindingOf(target)}]];
    t.target = bindingOf(target);
    return t;
}
GLuint bufferName(GLenum target) { return target == ELEMENT_ARRAY_BUFFER ? vaos[vao].elements : boundBuffers[target]; }

void snapshot() {
    out.clear();
    put("FGT1", 4);
    for (const auto& [name, p] : programs) {
        write(trace::Program, {name}, p.name.data(), p.name.size());
        for (const auto& [uniform, at] : p.locations) write(trace::UniformLocation, {name, static_cast<std::uint32_t>(at)}, uniform.data(), uniform.size());
        write(trace::UseProgram, {name});
        for (const auto& [at, words] : p.uniforms) write(trace::Uniform, words);
    }
    write(trace::ActiveTexture, {TEXTURE0});
    for (const auto& [name, t] : textures) {
        if (name == 0 || t.target == TEXTURE_3D) continue;
        write(trace::GenericTexture, {t.target, name});
        for (const auto& [key, l] : t.levels) {
            const auto [target, level] = key;
            const Words size = {target, static_cast<std::uint32_t>(level), static_cast<std::uint32_t>(l.inner), static_cast<std::uint32_t>(l.w), static_cast<std::uint32_t>(l.h)};
            const std::uint32_t at = static_cast<std::uint32_t>(level), w = static_cast<std::uint32_t>(l.w), h = static_cast<std::uint32_t>(l.h);
            if (t.target == TEXTURE_2D_ARRAY) {
                write(trace::TexImage3D, {target, at, static_cast<std::uint32_t>(l.inner), w, h, static_cast<std::uint32_t>(l.d), l.format, l.type});
            } else {
                write(trace::TexImage2D, {target, at, static_cast<std::uint32_t>(l.inner), w, h, l.format, l.type}, l.whole ? l.pixels.data() : nullptr, l.pixels.size());
                if (!l.whole && l.layerSet[0]) write(trace::TexSubImage2D, {target, at, 0, 0, w, h, l.format, l.type}, l.pixels.data(), l.pixels.size());
            }
        }
        for (const auto& [parameter, value] : t.parameters) write(trace::TexParameter, {t.target, parameter, static_cast<std::uint32_t>(value)});
        for (const auto& [key, l] : t.levels) {
            if (t.target != TEXTURE_2D_ARRAY) continue;
            const std::size_t bytes = static_cast<std::size_t>(l.w) * l.h * texelBytes(l.format, l.type);
            for (std::size_t z = 0; z < l.layerSet.size(); ++z) {
                if (!l.layerSet[z]) continue;
                write(trace::TexSubImage3D, {key.first, static_cast<std::uint32_t>(key.second), 0, 0, static_cast<std::uint32_t>(z), static_cast<std::uint32_t>(l.w), static_cast<std::uint32_t>(l.h), 1,
                                             l.format, l.type}, l.pixels.data() + bytes * z, bytes);
            }
        }
    }
    for (const auto& [name, b] : buffers) {
        if (name == 0) continue;
        write(trace::BindBuffer, {COPY_WRITE_BUFFER, name});
        const bool full = b.written == b.bytes.size() && b.written != 0;
        write(trace::BufferData, {COPY_WRITE_BUFFER, static_cast<std::uint32_t>(b.bytes.size()), b.usage}, full ? b.bytes.data() : nullptr, b.bytes.size());
        if (!full && b.written != 0) write(trace::BufferSubData, {COPY_WRITE_BUFFER, 0}, b.bytes.data(), b.written);
    }
    for (const auto& [name, v] : vaos) {
        write(trace::BindVertexArray, {name});
        write(trace::BindBuffer, {ELEMENT_ARRAY_BUFFER, v.elements});
        for (std::uint32_t i = 0; i < v.attributes.size(); ++i) {
            const Attribute& a = v.attributes[i];
            if (a.on) write(trace::EnableAttribute, {i});
            if (a.pointer.empty()) continue;
            write(trace::BindBuffer, {ARRAY_BUFFER, a.buffer});
            write(trace::AttributePointer, a.pointer);
        }
    }
    write(trace::BindVertexArray, {vao});
    for (const auto& [target, name] : boundBuffers) write(trace::BindBuffer, {target, name});
    for (const auto& [key, name] : boundTextures) {
        if (key.second == TEXTURE_3D) continue;
        write(trace::ActiveTexture, {TEXTURE0 + key.first});
        write(trace::GenericTexture, {key.second, name});
    }
    write(trace::ActiveTexture, {TEXTURE0 + unit});
    write(trace::UseProgram, {program});
    write(trace::BindFramebuffer, {framebuffer});
    for (const auto& [what, on] : enabled) write(trace::Enable, {what, on ? 1u : 0u});
    for (const auto& [op, words] : state) write(static_cast<trace::Op>(op), words);
}

// ---- the calls: each does what the driver does, notes it, and writes it down ----
#define REAL(name) PFN_##name real##name = nullptr
REAL(ShaderSource); REAL(AttachShader); REAL(DeleteProgram); REAL(UseProgram); REAL(GetUniformLocation); REAL(Uniform1i); REAL(Uniform1f); REAL(Uniform2f); REAL(Uniform3f);
REAL(Uniform4f); REAL(UniformMatrix4fv); REAL(BindTexture); REAL(ActiveTexture); REAL(TexParameteri); REAL(TexImage2D); REAL(TexSubImage2D); REAL(TexImage3D); REAL(TexSubImage3D);
REAL(DeleteTextures); REAL(BindBuffer); REAL(BufferData); REAL(BufferSubData); REAL(CopyBufferSubData); REAL(DeleteBuffers); REAL(BindVertexArray); REAL(DeleteVertexArrays);
REAL(EnableVertexAttribArray); REAL(VertexAttribPointer); REAL(Enable); REAL(Disable); REAL(Viewport); REAL(Scissor); REAL(BlendFuncSeparate); REAL(BlendColor); REAL(DepthFunc);
REAL(DepthMask); REAL(ColorMask); REAL(CullFace); REAL(FrontFace); REAL(ClearColor); REAL(Clear); REAL(BindFramebuffer); REAL(DrawArrays); REAL(DrawElements);
REAL(DrawElementsBaseVertex); REAL(ReadPixels);
#undef REAL

std::uint32_t u(GLint v) { return static_cast<std::uint32_t>(v); }
void setState(trace::Op op, Words words) {
    rec(op, words);
    state[op] = std::move(words);
}
void setUniform(Words words) {
    rec(trace::Uniform, words);
    const auto at = static_cast<GLint>(words[0]);
    if (at >= 0) programs[program].uniforms[at] = std::move(words);
}

void APIENTRY tShaderSource(GLuint shader, GLsizei n, const GLchar* const* strings, const GLint* lengths) {
    realShaderSource(shader, n, strings, lengths);
    std::string all;
    for (GLsizei i = 0; i < n; ++i) all += lengths != nullptr && lengths[i] >= 0 ? std::string(strings[i], static_cast<std::size_t>(lengths[i])) : std::string(strings[i]);
    if (const auto at = all.find("// vk: "); at != std::string::npos) shaders[shader] = all.substr(at + 7, all.find_first_of("\r\n", at) - at - 7);
}
void APIENTRY tAttachShader(GLuint p, GLuint shader) {
    realAttachShader(p, shader);
    const std::string& name = shaders[shader];
    if (name.size() <= 5 || name.substr(name.size() - 5) != ".vert") return;
    programs[p].name = name.substr(0, name.size() - 5);
    rec(trace::Program, {p}, programs[p].name.data(), programs[p].name.size());
}
void APIENTRY tDeleteProgram(GLuint p) { realDeleteProgram(p), programs.erase(p); }
void APIENTRY tUseProgram(GLuint p) { realUseProgram(p), program = p, rec(trace::UseProgram, {p}); }
GLint APIENTRY tGetUniformLocation(GLuint p, const GLchar* name) {
    const GLint at = realGetUniformLocation(p, name);
    if (at >= 0) programs[p].locations[name] = at, rec(trace::UniformLocation, {p, u(at)}, name, std::strlen(name));
    return at;
}
void APIENTRY tUniform1i(GLint at, GLint v) { realUniform1i(at, v), setUniform({u(at), 0, u(v)}); }
void APIENTRY tUniform1f(GLint at, GLfloat a) { realUniform1f(at, a), setUniform({u(at), 1, bits(a)}); }
void APIENTRY tUniform2f(GLint at, GLfloat a, GLfloat b) { realUniform2f(at, a, b), setUniform({u(at), 2, bits(a), bits(b)}); }
void APIENTRY tUniform3f(GLint at, GLfloat a, GLfloat b, GLfloat c) { realUniform3f(at, a, b, c), setUniform({u(at), 3, bits(a), bits(b), bits(c)}); }
void APIENTRY tUniform4f(GLint at, GLfloat a, GLfloat b, GLfloat c, GLfloat d) { realUniform4f(at, a, b, c, d), setUniform({u(at), 4, bits(a), bits(b), bits(c), bits(d)}); }
void APIENTRY tUniformMatrix4fv(GLint at, GLsizei n, GLboolean turned, const GLfloat* m) {
    realUniformMatrix4fv(at, n, turned, m);
    Words words = {u(at), 16};
    for (int i = 0; i < 16; ++i) words.push_back(bits(m[i]));
    setUniform(std::move(words));
}

void APIENTRY tBindTexture(GLenum target, GLuint name) {
    realBindTexture(target, name);
    boundTextures[{unit, target}] = name;
    if (target != TEXTURE_3D) rec(trace::GenericTexture, {target, name});
}
void APIENTRY tActiveTexture(GLenum which) { realActiveTexture(which), unit = which - TEXTURE0, rec(trace::ActiveTexture, {which}); }
void APIENTRY tTexParameteri(GLenum target, GLenum name, GLint value) {
    realTexParameteri(target, name, value);
    texture(target).parameters[name] = value;
    if (target != TEXTURE_3D) rec(trace::TexParameter, {target, name, u(value)});
}
void image(GLenum target, GLint level, GLint inner, GLsizei w, GLsizei h, GLsizei d, GLenum format, GLenum type, const void* pixels) {
    Level& l = texture(target).levels[{target, level}];
    const std::size_t size = static_cast<std::size_t>(w) * h * d * texelBytes(format, type);
    l.inner = inner, l.w = w, l.h = h, l.d = d, l.format = format, l.type = type, l.whole = pixels != nullptr;
    l.layerSet.assign(static_cast<std::size_t>(d), pixels != nullptr);
    l.pixels.assign(size, 0);
    if (pixels != nullptr) std::memcpy(l.pixels.data(), pixels, size);
}
void subImage(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d, GLenum format, GLenum type, const void* pixels) {
    Level& l = texture(target).levels[{target, level}];
    const std::size_t texel = texelBytes(format, type), row = static_cast<std::size_t>(w) * texel;
    const auto* from = static_cast<const unsigned char*>(pixels);
    for (GLsizei k = 0; k < d; ++k) {
        l.layerSet[static_cast<std::size_t>(z + k)] = true;
        for (GLsizei j = 0; j < h; ++j, from += row)
            std::memcpy(l.pixels.data() + ((static_cast<std::size_t>(z + k) * l.h + static_cast<std::size_t>(y + j)) * l.w + static_cast<std::size_t>(x)) * texel, from, row);
    }
}
void APIENTRY tTexImage2D(GLenum target, GLint level, GLint inner, GLsizei w, GLsizei h, GLint border, GLenum format, GLenum type, const void* pixels) {
    realTexImage2D(target, level, inner, w, h, border, format, type, pixels);
    image(target, level, inner, w, h, 1, format, type, pixels);
    rec(trace::TexImage2D, {target, u(level), u(inner), u(w), u(h), format, type}, pixels, static_cast<std::size_t>(w) * h * texelBytes(format, type));
}
void APIENTRY tTexSubImage2D(GLenum target, GLint level, GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, const void* pixels) {
    realTexSubImage2D(target, level, x, y, w, h, format, type, pixels);
    subImage(target, level, x, y, 0, w, h, 1, format, type, pixels);
    rec(trace::TexSubImage2D, {target, u(level), u(x), u(y), u(w), u(h), format, type}, pixels, static_cast<std::size_t>(w) * h * texelBytes(format, type));
}
void APIENTRY tTexImage3D(GLenum target, GLint level, GLint inner, GLsizei w, GLsizei h, GLsizei d, GLint border, GLenum format, GLenum type, const void* pixels) {
    realTexImage3D(target, level, inner, w, h, d, border, format, type, pixels);
    if (target == TEXTURE_3D) return;
    image(target, level, inner, w, h, d, format, type, pixels);
    rec(trace::TexImage3D, {target, u(level), u(inner), u(w), u(h), u(d), format, type}, pixels, static_cast<std::size_t>(w) * h * d * texelBytes(format, type));
}
void APIENTRY tTexSubImage3D(GLenum target, GLint level, GLint x, GLint y, GLint z, GLsizei w, GLsizei h, GLsizei d, GLenum format, GLenum type, const void* pixels) {
    realTexSubImage3D(target, level, x, y, z, w, h, d, format, type, pixels);
    if (target == TEXTURE_3D) return;
    subImage(target, level, x, y, z, w, h, d, format, type, pixels);
    rec(trace::TexSubImage3D, {target, u(level), u(x), u(y), u(z), u(w), u(h), u(d), format, type}, pixels, static_cast<std::size_t>(w) * h * d * texelBytes(format, type));
}
void APIENTRY tDeleteTextures(GLsizei n, const GLuint* names) {
    realDeleteTextures(n, names);
    for (GLsizei i = 0; i < n; ++i) {
        textures.erase(names[i]), rec(trace::DeleteTexture, {names[i]});
        for (auto& [key, name] : boundTextures)
            if (name == names[i]) name = 0;
    }
}

void APIENTRY tBindBuffer(GLenum target, GLuint name) {
    realBindBuffer(target, name);
    (target == ELEMENT_ARRAY_BUFFER ? vaos[vao].elements : boundBuffers[target]) = name;
    rec(trace::BindBuffer, {target, name});
}
void APIENTRY tBufferData(GLenum target, GLsizeiptr size, const void* data, GLenum usage) {
    realBufferData(target, size, data, usage);
    Buffer& b = buffers[bufferName(target)];
    const auto n = static_cast<std::size_t>(size);
    b.usage = usage, b.written = data != nullptr ? n : 0;
    b.bytes.assign(n, 0);
    if (data != nullptr) std::memcpy(b.bytes.data(), data, n);
    rec(trace::BufferData, {target, static_cast<std::uint32_t>(size), usage}, data, n);
}
void APIENTRY tBufferSubData(GLenum target, GLintptr offset, GLsizeiptr size, const void* data) {
    realBufferSubData(target, offset, size, data);
    Buffer& b = buffers[bufferName(target)];
    std::memcpy(b.bytes.data() + offset, data, static_cast<std::size_t>(size));
    b.written = std::max(b.written, static_cast<std::size_t>(offset + size));
    rec(trace::BufferSubData, {target, static_cast<std::uint32_t>(offset)}, data, static_cast<std::size_t>(size));
}
void APIENTRY tCopyBufferSubData(GLenum from, GLenum to, GLintptr readAt, GLintptr writeAt, GLsizeiptr size) {
    realCopyBufferSubData(from, to, readAt, writeAt, size);
    const Buffer& a = buffers[bufferName(from)];
    Buffer& b = buffers[bufferName(to)];
    std::memmove(b.bytes.data() + writeAt, a.bytes.data() + readAt, static_cast<std::size_t>(size));
    b.written = std::max(b.written, static_cast<std::size_t>(writeAt + size));
    rec(trace::CopyBuffer, {from, to, static_cast<std::uint32_t>(readAt), static_cast<std::uint32_t>(writeAt), static_cast<std::uint32_t>(size)});
}
void APIENTRY tDeleteBuffers(GLsizei n, const GLuint* names) {
    realDeleteBuffers(n, names);
    for (GLsizei i = 0; i < n; ++i) {
        buffers.erase(names[i]), rec(trace::DeleteBuffer, {names[i]});
        for (auto& [target, name] : boundBuffers)
            if (name == names[i]) name = 0;
    }
}
void APIENTRY tBindVertexArray(GLuint name) { realBindVertexArray(name), vao = name, rec(trace::BindVertexArray, {name}); }
void APIENTRY tDeleteVertexArrays(GLsizei n, const GLuint* names) {
    realDeleteVertexArrays(n, names);
    for (GLsizei i = 0; i < n; ++i) vaos.erase(names[i]), rec(trace::DeleteVertexArray, {names[i]});
}
void APIENTRY tEnableVertexAttribArray(GLuint i) { realEnableVertexAttribArray(i), vaos[vao].attributes[i].on = true, rec(trace::EnableAttribute, {i}); }
void APIENTRY tVertexAttribPointer(GLuint i, GLint size, GLenum type, GLboolean normalized, GLsizei stride, const void* offset) {
    realVertexAttribPointer(i, size, type, normalized, stride, offset);
    Attribute& a = vaos[vao].attributes[i];
    a.pointer = {i, u(size), type, normalized, u(stride), small(offset)};
    a.buffer = boundBuffers[ARRAY_BUFFER];
    rec(trace::AttributePointer, a.pointer);
}

void APIENTRY tEnable(GLenum what) { realEnable(what), enabled[what] = true, rec(trace::Enable, {what, 1}); }
void APIENTRY tDisable(GLenum what) { realDisable(what), enabled[what] = false, rec(trace::Enable, {what, 0}); }
void APIENTRY tViewport(GLint x, GLint y, GLsizei w, GLsizei h) { realViewport(x, y, w, h), setState(trace::Viewport, {u(x), u(y), u(w), u(h)}); }
void APIENTRY tScissor(GLint x, GLint y, GLsizei w, GLsizei h) { realScissor(x, y, w, h), setState(trace::Scissor, {u(x), u(y), u(w), u(h)}); }
void APIENTRY tBlendFuncSeparate(GLenum a, GLenum b, GLenum c, GLenum d) { realBlendFuncSeparate(a, b, c, d), setState(trace::BlendFunc, {a, b, c, d}); }
void APIENTRY tBlendColor(GLfloat a, GLfloat b, GLfloat c, GLfloat d) { realBlendColor(a, b, c, d), setState(trace::BlendColor, {bits(a), bits(b), bits(c), bits(d)}); }
void APIENTRY tDepthFunc(GLenum f) { realDepthFunc(f), setState(trace::DepthFunc, {f}); }
void APIENTRY tDepthMask(GLboolean on) { realDepthMask(on), setState(trace::DepthMask, {on}); }
void APIENTRY tColorMask(GLboolean a, GLboolean b, GLboolean c, GLboolean d) { realColorMask(a, b, c, d), setState(trace::ColorMask, {a, b, c, d}); }
void APIENTRY tCullFace(GLenum f) { realCullFace(f), setState(trace::CullFace, {f}); }
void APIENTRY tFrontFace(GLenum f) { realFrontFace(f), setState(trace::FrontFace, {f}); }
void APIENTRY tClearColor(GLfloat a, GLfloat b, GLfloat c, GLfloat d) { realClearColor(a, b, c, d), setState(trace::ClearColor, {bits(a), bits(b), bits(c), bits(d)}); }
void APIENTRY tClear(GLbitfield mask) {
    if ((mask & COLOR_BUFFER_BIT) != 0 && framebuffer == 0) {  // (once a frame, where it begins: client.cpp)
        if (recording && ++frames < kFrames) write(trace::Frame, {});
        else snapshot(), recording = true, frames = 0;
    }
    realClear(mask), rec(trace::Clear, {mask});
}
void APIENTRY tBindFramebuffer(GLenum target, GLuint name) { realBindFramebuffer(target, name), framebuffer = name, rec(trace::BindFramebuffer, {name}); }
void APIENTRY tDrawArrays(GLenum mode, GLint first, GLsizei count) { realDrawArrays(mode, first, count), rec(trace::DrawArrays, {mode, u(first), u(count)}); }
void APIENTRY tDrawElements(GLenum mode, GLsizei count, GLenum type, const void* offset) { realDrawElements(mode, count, type, offset), rec(trace::DrawElements, {mode, u(count), type, small(offset)}); }
void APIENTRY tDrawElementsBaseVertex(GLenum mode, GLsizei count, GLenum type, const void* offset, GLint base) {
    realDrawElementsBaseVertex(mode, count, type, offset, base), rec(trace::DrawElementsBase, {mode, u(count), type, small(offset), u(base)});
}
void APIENTRY tReadPixels(GLint x, GLint y, GLsizei w, GLsizei h, GLenum format, GLenum type, void* to) {
    realReadPixels(x, y, w, h, format, type, to);
    if (!recording) return;
    write(trace::Frame, {});
    write(trace::End, {});
    if (std::FILE* f = std::fopen(std::getenv("FALCON_GL_TRACE"), "wb")) {
        std::fwrite(out.data(), 1, out.size(), f);
        std::fclose(f);
    }
    recording = false;
}

}  // namespace

void load() {
    loadDriver();
    if (std::getenv("FALCON_GL_TRACE") == nullptr) return;
#define HOOK(name) real##name = name, name = t##name
    HOOK(ShaderSource); HOOK(AttachShader); HOOK(DeleteProgram); HOOK(UseProgram); HOOK(GetUniformLocation); HOOK(Uniform1i); HOOK(Uniform1f); HOOK(Uniform2f); HOOK(Uniform3f);
    HOOK(Uniform4f); HOOK(UniformMatrix4fv); HOOK(BindTexture); HOOK(ActiveTexture); HOOK(TexParameteri); HOOK(TexImage2D); HOOK(TexSubImage2D); HOOK(TexImage3D); HOOK(TexSubImage3D);
    HOOK(DeleteTextures); HOOK(BindBuffer); HOOK(BufferData); HOOK(BufferSubData); HOOK(CopyBufferSubData); HOOK(DeleteBuffers); HOOK(BindVertexArray); HOOK(DeleteVertexArrays);
    HOOK(EnableVertexAttribArray); HOOK(VertexAttribPointer); HOOK(Enable); HOOK(Disable); HOOK(Viewport); HOOK(Scissor); HOOK(BlendFuncSeparate); HOOK(BlendColor); HOOK(DepthFunc);
    HOOK(DepthMask); HOOK(ColorMask); HOOK(CullFace); HOOK(FrontFace); HOOK(ClearColor); HOOK(Clear); HOOK(BindFramebuffer); HOOK(DrawArrays); HOOK(DrawElements);
    HOOK(DrawElementsBaseVertex); HOOK(ReadPixels);
#undef HOOK
}

}  // namespace falcon::gl
