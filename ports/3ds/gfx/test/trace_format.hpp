// A recording of the game's OpenGL calls: made by the PC game (trace_gl.cpp), played on the 3DS (replay.cpp).
// The file: "FGT1", then records until End: u8 op, u8 how many words, the words (u32: whole numbers or floats' bits), u32 bytes, the bytes.
// Little-endian, as both ends are. It holds the player's own game data: never publish one.
#pragma once

namespace falcon::trace {

enum Op : unsigned char {
    End,
    Program,          // program; bytes: the name of its "// vk:" line, without .vert
    UniformLocation,  // program, location; bytes: the name
    UseProgram,       // program
    Uniform,          // location, how many floats (0: one whole number), then the values
    GenericTexture,   // target, name: glBindTexture
    ActiveTexture,    // unit
    TexParameter,     // target, name, value
    TexImage2D,       // target, level, inner format, w, h, format, type; bytes: the pixels, or none
    TexSubImage2D,    // target, level, x, y, w, h, format, type; bytes
    TexImage3D,       // target, level, inner format, w, h, d, format, type; bytes, or none
    TexSubImage3D,    // target, level, x, y, z, w, h, d, format, type; bytes
    DeleteTexture,    // name
    BindBuffer,       // target, name
    BufferData,       // target, size, usage; bytes, or none
    BufferSubData,    // target, offset; bytes
    CopyBuffer,       // from, to, read at, write at, size
    DeleteBuffer,     // name
    BindVertexArray,  // name
    DeleteVertexArray,
    EnableAttribute,  // index
    AttributePointer, // index, size, type, normalized, stride, offset
    Enable,           // what, on
    Viewport,         // x, y, w, h
    Scissor,          // x, y, w, h
    BlendFunc,        // four factors
    BlendColor,       // four floats
    DepthFunc,
    DepthMask,
    ColorMask,        // four
    CullFace,
    FrontFace,
    ClearColor,       // four floats
    Clear,            // mask
    BindFramebuffer,  // name
    DrawArrays,       // mode, first, count
    DrawElements,     // mode, count, type, offset
    DrawElementsBase, // mode, count, type, offset, base
    Frame,            // the frame before is finished
};

}  // namespace falcon::trace
