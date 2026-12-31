#pragma once

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#ifndef NOMINMAX
#define NOMINMAX
#endif
#include <windows.h>

#include <GL/gl.h>
#include <GL/glext.h>

#include <string>

namespace octa::rhi::gl {

// OpenGL 3.3 Core 所需的最小函数表；由 wglGetProcAddress + opengl32 回退动态加载
struct GLFunctions {
    void(APIENTRY *ClearColor)(GLfloat, GLfloat, GLfloat, GLfloat) = nullptr;
    void(APIENTRY *Clear)(GLbitfield) = nullptr;
    void(APIENTRY *Viewport)(GLint, GLint, GLsizei, GLsizei) = nullptr;
    void(APIENTRY *DrawArrays)(GLenum, GLint, GLsizei) = nullptr;
    void(APIENTRY *DrawElements)(GLenum, GLsizei, GLenum, const void *) = nullptr;
    void(APIENTRY *DrawArraysInstanced)(GLenum, GLint, GLsizei, GLsizei) = nullptr;
    void(APIENTRY *DrawElementsInstanced)(GLenum, GLsizei, GLenum, const void *, GLsizei) = nullptr;
    GLenum(APIENTRY *GetError)() = nullptr;
    const GLubyte *(APIENTRY *GetString)(GLenum) = nullptr;
    void(APIENTRY *GetIntegerv)(GLenum, GLint *) = nullptr;
    void(APIENTRY *GetFloatv)(GLenum, GLfloat *) = nullptr;
    void(APIENTRY *Enable)(GLenum) = nullptr;
    void(APIENTRY *Disable)(GLenum) = nullptr;
    void(APIENTRY *DepthFunc)(GLenum) = nullptr;
    void(APIENTRY *DepthMask)(GLboolean) = nullptr;
    void(APIENTRY *BlendFunc)(GLenum, GLenum) = nullptr;
    void(APIENTRY *CullFace)(GLenum) = nullptr;

    void(APIENTRY *GenBuffers)(GLsizei, GLuint *) = nullptr;
    void(APIENTRY *BindBuffer)(GLenum, GLuint) = nullptr;
    void(APIENTRY *BufferData)(GLenum, GLsizeiptr, const void *, GLenum) = nullptr;
    void(APIENTRY *BufferSubData)(GLenum, GLintptr, GLsizeiptr, const void *) = nullptr;
    void(APIENTRY *GetBufferSubData)(GLenum, GLintptr, GLsizeiptr, void *) = nullptr;
    void(APIENTRY *DeleteBuffers)(GLsizei, const GLuint *) = nullptr;
    void(APIENTRY *BindBufferBase)(GLenum, GLuint, GLuint) = nullptr;
    void(APIENTRY *TransformFeedbackVaryings)(GLuint, GLsizei, const GLchar *const *, GLenum) = nullptr;
    void(APIENTRY *BeginTransformFeedback)(GLenum) = nullptr;
    void(APIENTRY *EndTransformFeedback)(void) = nullptr;

    GLuint(APIENTRY *CreateShader)(GLenum) = nullptr;
    void(APIENTRY *ShaderSource)(GLuint, GLsizei, const GLchar *const *, const GLint *) = nullptr;
    void(APIENTRY *CompileShader)(GLuint) = nullptr;
    void(APIENTRY *GetShaderiv)(GLuint, GLenum, GLint *) = nullptr;
    void(APIENTRY *GetShaderInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *) = nullptr;
    void(APIENTRY *DeleteShader)(GLuint) = nullptr;

    GLuint(APIENTRY *CreateProgram)() = nullptr;
    void(APIENTRY *AttachShader)(GLuint, GLuint) = nullptr;
    void(APIENTRY *LinkProgram)(GLuint) = nullptr;
    void(APIENTRY *GetProgramiv)(GLuint, GLenum, GLint *) = nullptr;
    void(APIENTRY *GetProgramInfoLog)(GLuint, GLsizei, GLsizei *, GLchar *) = nullptr;
    void(APIENTRY *DeleteProgram)(GLuint) = nullptr;
    void(APIENTRY *UseProgram)(GLuint) = nullptr;

    void(APIENTRY *GenVertexArrays)(GLsizei, GLuint *) = nullptr;
    void(APIENTRY *BindVertexArray)(GLuint) = nullptr;
    void(APIENTRY *DeleteVertexArrays)(GLsizei, const GLuint *) = nullptr;
    void(APIENTRY *EnableVertexAttribArray)(GLuint) = nullptr;
    void(APIENTRY *DisableVertexAttribArray)(GLuint) = nullptr;
    void(APIENTRY *VertexAttribPointer)(GLuint, GLint, GLenum, GLboolean, GLsizei, const void *) = nullptr;
    void(APIENTRY *VertexAttribIPointer)(GLuint, GLint, GLenum, GLsizei, const void *) = nullptr;
    void(APIENTRY *VertexAttribDivisor)(GLuint, GLuint) = nullptr;

    void(APIENTRY *GenTextures)(GLsizei, GLuint *) = nullptr;
    void(APIENTRY *BindTexture)(GLenum, GLuint) = nullptr;
    void(APIENTRY *DeleteTextures)(GLsizei, const GLuint *) = nullptr;
    void(APIENTRY *ActiveTexture)(GLenum) = nullptr;
    void(APIENTRY *TexImage2D)(GLenum, GLint, GLint, GLsizei, GLsizei, GLint, GLenum, GLenum, const void *) = nullptr;
    void(APIENTRY *CompressedTexImage2D)(GLenum, GLint, GLenum, GLsizei, GLsizei, GLint, GLsizei, const void *) = nullptr;
    void(APIENTRY *TexParameteri)(GLenum, GLenum, GLint) = nullptr;
    void(APIENTRY *GenerateMipmap)(GLenum) = nullptr;
    void(APIENTRY *PixelStorei)(GLenum, GLint) = nullptr;

    void(APIENTRY *GenSamplers)(GLsizei, GLuint *) = nullptr;
    void(APIENTRY *BindSampler)(GLuint, GLuint) = nullptr;
    void(APIENTRY *DeleteSamplers)(GLsizei, const GLuint *) = nullptr;
    void(APIENTRY *SamplerParameteri)(GLuint, GLenum, GLint) = nullptr;

    void(APIENTRY *DrawBuffers)(GLsizei, const GLenum *) = nullptr;
    void(APIENTRY *ReadBuffer)(GLenum) = nullptr;
    void(APIENTRY *GenFramebuffers)(GLsizei, GLuint *) = nullptr;
    void(APIENTRY *BindFramebuffer)(GLenum, GLuint) = nullptr;
    void(APIENTRY *DeleteFramebuffers)(GLsizei, const GLuint *) = nullptr;
    void(APIENTRY *FramebufferTexture2D)(GLenum, GLenum, GLenum, GLuint, GLint) = nullptr;
    GLenum(APIENTRY *CheckFramebufferStatus)(GLenum) = nullptr;
    void(APIENTRY *GenRenderbuffers)(GLsizei, GLuint *) = nullptr;
    void(APIENTRY *BindRenderbuffer)(GLenum, GLuint) = nullptr;
    void(APIENTRY *DeleteRenderbuffers)(GLsizei, const GLuint *) = nullptr;
    void(APIENTRY *RenderbufferStorage)(GLenum, GLenum, GLsizei, GLsizei) = nullptr;
    void(APIENTRY *RenderbufferStorageMultisample)(GLenum, GLsizei, GLenum, GLsizei, GLsizei) = nullptr;
    void(APIENTRY *FramebufferRenderbuffer)(GLenum, GLenum, GLenum, GLuint) = nullptr;
    void(APIENTRY *BlitFramebuffer)(GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum) = nullptr;

    GLint(APIENTRY *GetUniformLocation)(GLuint, const GLchar *) = nullptr;
    GLuint(APIENTRY *GetUniformBlockIndex)(GLuint, const GLchar *) = nullptr;
    void(APIENTRY *UniformBlockBinding)(GLuint, GLuint, GLuint) = nullptr;
    void(APIENTRY *Uniform1i)(GLint, GLint) = nullptr;
    void(APIENTRY *Uniform1f)(GLint, GLfloat) = nullptr;
    void(APIENTRY *Uniform3f)(GLint, GLfloat, GLfloat, GLfloat) = nullptr;
    void(APIENTRY *Uniform4f)(GLint, GLfloat, GLfloat, GLfloat, GLfloat) = nullptr;
    void(APIENTRY *UniformMatrix4fv)(GLint, GLsizei, GLboolean, const GLfloat *) = nullptr;
    void(APIENTRY *ReadPixels)(GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, void *) = nullptr;
    void(APIENTRY *Flush)(void) = nullptr;
    void(APIENTRY *Finish)(void) = nullptr;
    void(APIENTRY *GenQueries)(GLsizei, GLuint *) = nullptr;
    void(APIENTRY *DeleteQueries)(GLsizei, const GLuint *) = nullptr;
    void(APIENTRY *BeginQuery)(GLenum, GLuint) = nullptr;
    void(APIENTRY *EndQuery)(GLenum) = nullptr;
    void(APIENTRY *GetQueryObjectuiv)(GLuint, GLenum, GLuint *) = nullptr;
    void(APIENTRY *GetQueryObjectui64v)(GLuint, GLenum, GLuint64 *) = nullptr;
};

GLFunctions &gl();

// 成功返回 true；失败时把缺失函数名追加到 missing（逗号分隔）
bool load_gl_functions(std::string &missing);

}  // namespace octa::rhi::gl
