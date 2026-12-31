#include "rhi/gl/gl_loader.h"

namespace octa::rhi::gl {

namespace {

GLFunctions g_functions;

void *get_proc_address(const char *name)
{
    PROC p = wglGetProcAddress(name);
    // 部分驱动对不存在的函数返回 1/2/3/-1 等特殊值
    if (p && p != reinterpret_cast<PROC>(1) && p != reinterpret_cast<PROC>(2) &&
        p != reinterpret_cast<PROC>(3) && p != reinterpret_cast<PROC>(-1)) {
        return reinterpret_cast<void *>(p);
    }
    static HMODULE opengl32 = LoadLibraryW(L"opengl32.dll");
    if (!opengl32) return nullptr;
    return reinterpret_cast<void *>(GetProcAddress(opengl32, name));
}

template <typename Fn>
bool load_one(Fn &fn, const char *name, std::string &missing)
{
    fn = reinterpret_cast<Fn>(get_proc_address(name));
    if (!fn) {
        if (!missing.empty()) missing += ", ";
        missing += name;
        return false;
    }
    return true;
}

}  // namespace

GLFunctions &gl()
{
    return g_functions;
}

bool load_gl_functions(std::string &missing)
{
    missing.clear();
    bool ok = true;

#define OCTA_GL_LOAD(field, glname) ok = load_one(g_functions.field, glname, missing) && ok;
    OCTA_GL_LOAD(ClearColor, "glClearColor")
    OCTA_GL_LOAD(Clear, "glClear")
    OCTA_GL_LOAD(Viewport, "glViewport")
    OCTA_GL_LOAD(DrawArrays, "glDrawArrays")
    OCTA_GL_LOAD(DrawElements, "glDrawElements")
    OCTA_GL_LOAD(DrawArraysInstanced, "glDrawArraysInstanced")
    OCTA_GL_LOAD(DrawElementsInstanced, "glDrawElementsInstanced")
    OCTA_GL_LOAD(GetError, "glGetError")
    OCTA_GL_LOAD(GetString, "glGetString")
    OCTA_GL_LOAD(GetIntegerv, "glGetIntegerv")
    OCTA_GL_LOAD(GetFloatv, "glGetFloatv")
    OCTA_GL_LOAD(Enable, "glEnable")
    OCTA_GL_LOAD(Disable, "glDisable")
    OCTA_GL_LOAD(DepthFunc, "glDepthFunc")
    OCTA_GL_LOAD(DepthMask, "glDepthMask")
    OCTA_GL_LOAD(BlendFunc, "glBlendFunc")
    OCTA_GL_LOAD(CullFace, "glCullFace")
    OCTA_GL_LOAD(GenBuffers, "glGenBuffers")
    OCTA_GL_LOAD(BindBuffer, "glBindBuffer")
    OCTA_GL_LOAD(BufferData, "glBufferData")
    OCTA_GL_LOAD(BufferSubData, "glBufferSubData")
    OCTA_GL_LOAD(GetBufferSubData, "glGetBufferSubData")
    OCTA_GL_LOAD(DeleteBuffers, "glDeleteBuffers")
    OCTA_GL_LOAD(BindBufferBase, "glBindBufferBase")
    OCTA_GL_LOAD(TransformFeedbackVaryings, "glTransformFeedbackVaryings")
    OCTA_GL_LOAD(BeginTransformFeedback, "glBeginTransformFeedback")
    OCTA_GL_LOAD(EndTransformFeedback, "glEndTransformFeedback")
    OCTA_GL_LOAD(CreateShader, "glCreateShader")
    OCTA_GL_LOAD(ShaderSource, "glShaderSource")
    OCTA_GL_LOAD(CompileShader, "glCompileShader")
    OCTA_GL_LOAD(GetShaderiv, "glGetShaderiv")
    OCTA_GL_LOAD(GetShaderInfoLog, "glGetShaderInfoLog")
    OCTA_GL_LOAD(DeleteShader, "glDeleteShader")
    OCTA_GL_LOAD(CreateProgram, "glCreateProgram")
    OCTA_GL_LOAD(AttachShader, "glAttachShader")
    OCTA_GL_LOAD(LinkProgram, "glLinkProgram")
    OCTA_GL_LOAD(GetProgramiv, "glGetProgramiv")
    OCTA_GL_LOAD(GetProgramInfoLog, "glGetProgramInfoLog")
    OCTA_GL_LOAD(DeleteProgram, "glDeleteProgram")
    OCTA_GL_LOAD(UseProgram, "glUseProgram")
    OCTA_GL_LOAD(GenVertexArrays, "glGenVertexArrays")
    OCTA_GL_LOAD(BindVertexArray, "glBindVertexArray")
    OCTA_GL_LOAD(DeleteVertexArrays, "glDeleteVertexArrays")
    OCTA_GL_LOAD(EnableVertexAttribArray, "glEnableVertexAttribArray")
    OCTA_GL_LOAD(DisableVertexAttribArray, "glDisableVertexAttribArray")
    OCTA_GL_LOAD(VertexAttribPointer, "glVertexAttribPointer")
    OCTA_GL_LOAD(VertexAttribIPointer, "glVertexAttribIPointer")
    OCTA_GL_LOAD(VertexAttribDivisor, "glVertexAttribDivisor")
    OCTA_GL_LOAD(GenTextures, "glGenTextures")
    OCTA_GL_LOAD(BindTexture, "glBindTexture")
    OCTA_GL_LOAD(DeleteTextures, "glDeleteTextures")
    OCTA_GL_LOAD(ActiveTexture, "glActiveTexture")
    OCTA_GL_LOAD(TexImage2D, "glTexImage2D")
    OCTA_GL_LOAD(CompressedTexImage2D, "glCompressedTexImage2D")
    OCTA_GL_LOAD(TexParameteri, "glTexParameteri")
    OCTA_GL_LOAD(GenerateMipmap, "glGenerateMipmap")
    OCTA_GL_LOAD(PixelStorei, "glPixelStorei")
    OCTA_GL_LOAD(GenSamplers, "glGenSamplers")
    OCTA_GL_LOAD(BindSampler, "glBindSampler")
    OCTA_GL_LOAD(DeleteSamplers, "glDeleteSamplers")
    OCTA_GL_LOAD(SamplerParameteri, "glSamplerParameteri")
    OCTA_GL_LOAD(DrawBuffers, "glDrawBuffers")
    OCTA_GL_LOAD(ReadBuffer, "glReadBuffer")
    OCTA_GL_LOAD(GenFramebuffers, "glGenFramebuffers")
    OCTA_GL_LOAD(BindFramebuffer, "glBindFramebuffer")
    OCTA_GL_LOAD(DeleteFramebuffers, "glDeleteFramebuffers")
    OCTA_GL_LOAD(FramebufferTexture2D, "glFramebufferTexture2D")
    OCTA_GL_LOAD(CheckFramebufferStatus, "glCheckFramebufferStatus")
    OCTA_GL_LOAD(GenRenderbuffers, "glGenRenderbuffers")
    OCTA_GL_LOAD(BindRenderbuffer, "glBindRenderbuffer")
    OCTA_GL_LOAD(DeleteRenderbuffers, "glDeleteRenderbuffers")
    OCTA_GL_LOAD(RenderbufferStorage, "glRenderbufferStorage")
    OCTA_GL_LOAD(RenderbufferStorageMultisample, "glRenderbufferStorageMultisample")
    OCTA_GL_LOAD(FramebufferRenderbuffer, "glFramebufferRenderbuffer")
    OCTA_GL_LOAD(BlitFramebuffer, "glBlitFramebuffer")
    OCTA_GL_LOAD(GetUniformLocation, "glGetUniformLocation")
    OCTA_GL_LOAD(GetUniformBlockIndex, "glGetUniformBlockIndex")
    OCTA_GL_LOAD(UniformBlockBinding, "glUniformBlockBinding")
    OCTA_GL_LOAD(Uniform1i, "glUniform1i")
    OCTA_GL_LOAD(Uniform1f, "glUniform1f")
    OCTA_GL_LOAD(Uniform3f, "glUniform3f")
    OCTA_GL_LOAD(Uniform4f, "glUniform4f")
    OCTA_GL_LOAD(UniformMatrix4fv, "glUniformMatrix4fv")
    OCTA_GL_LOAD(ReadPixels, "glReadPixels")
    OCTA_GL_LOAD(Flush, "glFlush")
    OCTA_GL_LOAD(Finish, "glFinish")
    OCTA_GL_LOAD(GenQueries, "glGenQueries")
    OCTA_GL_LOAD(DeleteQueries, "glDeleteQueries")
    OCTA_GL_LOAD(BeginQuery, "glBeginQuery")
    OCTA_GL_LOAD(EndQuery, "glEndQuery")
    OCTA_GL_LOAD(GetQueryObjectuiv, "glGetQueryObjectuiv")
    OCTA_GL_LOAD(GetQueryObjectui64v, "glGetQueryObjectui64v")
#undef OCTA_GL_LOAD

    return ok;
}

}  // namespace octa::rhi::gl
