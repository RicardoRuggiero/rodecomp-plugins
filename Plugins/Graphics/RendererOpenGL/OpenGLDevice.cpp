#include "OpenGLDevice.h"
#include "NativeShaders.h"

#include <GL/gl.h>
#include <algorithm>
#include <cstring>

namespace {
  // The Windows GL import library stops at 1.1. Resolve the 4.5 entry points for this pixel format only.
  constexpr GLenum framebuffer = 0x8D40, colorAttachment = 0x8CE0, depthAttachment = 0x8D00, complete = 0x8CD5;
  constexpr GLenum depth32f = 0x8CAC, bgra = 0x80E1, streamDraw = 0x88E0, uniformBuffer = 0x8A11;
  constexpr GLenum vertexShader = 0x8B31, fragmentShader = 0x8B30, compileStatus = 0x8B81, linkStatus = 0x8B82;
  constexpr GLenum clampEdge = 0x812F, clampBorder = 0x812D, constantColor = 0x8001, inverseConstantColor = 0x8002;

  template<class T>
  T Extension(const char* name) {
    PROC proc = wglGetProcAddress(name);
    const auto value = reinterpret_cast<std::uintptr_t>(proc);
    return value <= 3 || value == ~std::uintptr_t(0) ? nullptr : reinterpret_cast<T>(proc);
  }

  GLenum Blend(UINT factor, bool source, bool textureTarget) {
    factor = OpaqueBlend(factor, textureTarget);
    if (!factor) return source ? GL_ONE : GL_ZERO;
    if (factor == D3DBLEND_BOTHSRCALPHA) return source ? GL_SRC_ALPHA : GL_ONE_MINUS_SRC_ALPHA;
    if (factor == D3DBLEND_BOTHINVSRCALPHA) return source ? GL_ONE_MINUS_SRC_ALPHA : GL_SRC_ALPHA;
    constexpr GLenum factors[] = {0, GL_ZERO, GL_ONE, GL_SRC_COLOR, GL_ONE_MINUS_SRC_COLOR, GL_SRC_ALPHA,
                                  GL_ONE_MINUS_SRC_ALPHA, GL_DST_ALPHA, GL_ONE_MINUS_DST_ALPHA, GL_DST_COLOR,
                                  GL_ONE_MINUS_DST_COLOR, GL_SRC_ALPHA_SATURATE, 0, 0, constantColor, inverseConstantColor};
    return factors[factor];
  }

  GLuint Name(const GpuResource& texture) {
    return static_cast<GLuint>(reinterpret_cast<std::uintptr_t>(texture.native));
  }

  struct OpenGLDevice final : NativeDevice {
    struct Current : QueueContext {
      bool valid;
      Current(HDC window, HGLRC context) : valid(Bind(*this, window, context)) {}

      static bool Bind(QueueContext& previous, HDC window, HGLRC context) {
        if (!context) return false;
        HGLRC gl = wglGetCurrentContext();
        if (gl == context) return true;
        previous.data[0] = wglGetCurrentDC();
        previous.data[1] = gl;
        previous.restore = [](void** data) {
          wglMakeCurrent(static_cast<HDC>(data[0]), static_cast<HGLRC>(data[1]));
        };
        return wglMakeCurrent(window, context) != FALSE;
      }
    };
    HWND window = nullptr;
    HDC dc = nullptr;
    HGLRC context = nullptr;
    BOOL (WINAPI* swapInterval)(int) = nullptr;
    int interval = -1;
    GLuint scene = 0, depth = 0, white = 0;
    GLuint sceneFbo = 0, targetFbo = 0, readFbo = 0;
    GLuint boundTarget = 0;
    GLuint vao = 0, vertices = 0, indices = 0, uniforms = 0;
    GLuint samplers[6] = {};
    UINT width = 0, height = 0;
    UINT lastKey = ~0u;

#define GL_FUNCTIONS(X) \
    X(GLuint, glCreateShader, (GLenum)) \
    X(void, glShaderSource, (GLuint, GLsizei, const char* const*, const GLint*)) \
    X(void, glCompileShader, (GLuint)) \
    X(void, glGetShaderiv, (GLuint, GLenum, GLint*)) \
    X(void, glGetShaderInfoLog, (GLuint, GLsizei, GLsizei*, char*)) \
    X(void, glDeleteShader, (GLuint)) \
    X(GLuint, glCreateProgram, ()) \
    X(void, glAttachShader, (GLuint, GLuint)) \
    X(void, glLinkProgram, (GLuint)) \
    X(void, glGetProgramiv, (GLuint, GLenum, GLint*)) \
    X(void, glGetProgramInfoLog, (GLuint, GLsizei, GLsizei*, char*)) \
    X(void, glUseProgram, (GLuint)) \
    X(void, glCreateBuffers, (GLsizei, GLuint*)) \
    X(void, glBindBufferBase, (GLenum, GLuint, GLuint)) \
    X(void, glNamedBufferData, (GLuint, std::ptrdiff_t, const void*, GLenum)) \
    X(void, glCreateVertexArrays, (GLsizei, GLuint*)) \
    X(void, glBindVertexArray, (GLuint)) \
    X(void, glVertexArrayElementBuffer, (GLuint, GLuint)) \
    X(void, glVertexArrayVertexBuffer, (GLuint, GLuint, GLuint, std::ptrdiff_t, GLsizei)) \
    X(void, glEnableVertexArrayAttrib, (GLuint, GLuint)) \
    X(void, glVertexArrayAttribBinding, (GLuint, GLuint, GLuint)) \
    X(void, glVertexArrayAttribFormat, (GLuint, GLuint, GLint, GLenum, GLboolean, GLuint)) \
    X(void, glCreateSamplers, (GLsizei, GLuint*)) \
    X(void, glSamplerParameteri, (GLuint, GLenum, GLint)) \
    X(void, glSamplerParameterfv, (GLuint, GLenum, const GLfloat*)) \
    X(void, glBindSampler, (GLuint, GLuint)) \
    X(void, glCreateTextures, (GLenum, GLsizei, GLuint*)) \
    X(void, glTextureStorage2D, (GLuint, GLsizei, GLenum, GLsizei, GLsizei)) \
    X(void, glTextureSubImage2D, (GLuint, GLint, GLint, GLint, GLsizei, GLsizei, GLenum, GLenum, const void*)) \
    X(void, glGetTextureImage, (GLuint, GLint, GLenum, GLenum, GLsizei, void*)) \
    X(void, glCopyImageSubData, (GLuint, GLenum, GLint, GLint, GLint, GLint, GLuint, GLenum, GLint, GLint, GLint, GLint, GLsizei, GLsizei, GLsizei)) \
    X(void, glBindTextureUnit, (GLuint, GLuint)) \
    X(void, glCreateFramebuffers, (GLsizei, GLuint*)) \
    X(void, glDeleteFramebuffers, (GLsizei, const GLuint*)) \
    X(void, glBindFramebuffer, (GLenum, GLuint)) \
    X(void, glNamedFramebufferTexture, (GLuint, GLenum, GLuint, GLint)) \
    X(GLenum, glCheckNamedFramebufferStatus, (GLuint, GLenum)) \
    X(void, glBlitNamedFramebuffer, (GLuint, GLuint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLint, GLbitfield, GLenum)) \
    X(void, glBlendEquation, (GLenum)) \
    X(void, glBlendColor, (GLfloat, GLfloat, GLfloat, GLfloat))
#define DECLARE_GL(result, name, args) result (APIENTRY* name) args = nullptr;
    GL_FUNCTIONS(DECLARE_GL)
#undef DECLARE_GL

    bool Load() {
      bool ok = true;
#define LOAD_GL(result, name, args) \
      name = Extension<decltype(name)>(#name); \
      if (!name) { g_host->Log("%s: OpenGL missing %s", kName, #name); ok = false; }
      GL_FUNCTIONS(LOAD_GL)
#undef LOAD_GL
#undef GL_FUNCTIONS
      return ok;
    }

    ~OpenGLDevice() override {
      // All objects are private to this unshared context, including textures still held by the game at shutdown.
      if (context) wglDeleteContext(context);
      if (dc) ReleaseDC(window, dc);
    }

    bool PixelFormat() {
      PIXELFORMATDESCRIPTOR format = {};
      format.nSize = sizeof(format);
      format.nVersion = 1;
      format.dwFlags = PFD_DRAW_TO_WINDOW | PFD_SUPPORT_OPENGL | PFD_DOUBLEBUFFER;
      format.iPixelType = PFD_TYPE_RGBA;
      format.cColorBits = 32;
      // SetPixelFormat is legal only once per HWND, including device recreation.
      int index = GetPixelFormat(dc);
      if (!index) {
        index = ChoosePixelFormat(dc, &format);
        if (!index || !SetPixelFormat(dc, index, &format)) return false;
      }
      const DWORD required = format.dwFlags;
      return DescribePixelFormat(dc, index, sizeof(format), &format) && (format.dwFlags & required) == required &&
             format.iPixelType == PFD_TYPE_RGBA;
    }

    HGLRC CreateContext() {
      Current current(dc, context);
      if (!current.valid) return nullptr;
      auto create = Extension<HGLRC (WINAPI*)(HDC, HGLRC, const int*)>("wglCreateContextAttribsARB");
      if (!create) return nullptr;
      // WGL_ARB_create_context major, minor and core profile. Avoid flushing every draw when handing the
      // context back: commands stay ordered in this same context regardless of which thread enters next.
      int attributes[] = {0x2091, 4, 0x2092, 5, 0x9126, 1, 0, 0, 0};
      auto extensions = Extension<const char* (WINAPI*)(HDC)>("wglGetExtensionsStringARB");
      const char* names = extensions ? extensions(dc) : nullptr;
      if (names && std::strstr(names, "WGL_ARB_context_flush_control")) attributes[6] = 0x2097; // RELEASE_BEHAVIOR_NONE
      return create(dc, nullptr, attributes);
    }

    HRESULT Initialize(HWND handle, UINT w, UINT h, const char*, bool) override {
      window = handle;
      dc = GetDC(window);
      if (!dc || !PixelFormat()) {
        g_host->Log("%s: OpenGL requires a double-buffered RGBA window pixel format", kName);
        return E_FAIL;
      }
      context = wglCreateContext(dc);
      HGLRC core = CreateContext();
      if (!core) {
        g_host->Log("%s: cannot create an OpenGL 4.5 core context", kName);
        return E_FAIL;
      }
      wglDeleteContext(context);
      context = core;
      Current current(dc, context);
      if (!current.valid || !Load()) return E_FAIL;
      g_host->Log("%s: OpenGL %s on %s", kName, glGetString(GL_VERSION), glGetString(GL_RENDERER));
      swapInterval = Extension<decltype(swapInterval)>("wglSwapIntervalEXT");
      if (!Program()) return E_FAIL;
      glDisable(GL_DITHER);
      glBlendColor(1, 1, 1, 1);
      glCreateFramebuffers(1, &targetFbo);
      glCreateFramebuffers(1, &readFbo);
      glCreateBuffers(1, &vertices);
      glCreateBuffers(1, &indices);
      glCreateBuffers(1, &uniforms);
      glBindBufferBase(uniformBuffer, 0, uniforms);
      glCreateVertexArrays(1, &vao);
      glBindVertexArray(vao);
      glVertexArrayElementBuffer(vao, indices);
      for (GLuint i = 0; i < 5; ++i) {
        glEnableVertexArrayAttrib(vao, i);
        glVertexArrayAttribBinding(vao, i, 0);
      }
      glVertexArrayAttribFormat(vao, 0, 4, GL_FLOAT, GL_FALSE, 0);
      glVertexArrayAttribFormat(vao, 1, 4, GL_UNSIGNED_BYTE, GL_TRUE, 16);
      glVertexArrayAttribFormat(vao, 2, 4, GL_UNSIGNED_BYTE, GL_TRUE, 20);
      glVertexArrayAttribFormat(vao, 3, 2, GL_FLOAT, GL_FALSE, 24);
      glCreateSamplers(6, samplers);
      constexpr GLint modes[] = {GL_REPEAT, clampEdge, clampBorder};
      constexpr GLfloat black[] = {0, 0, 0, 1};
      for (UINT i = 0; i < 6; ++i) {
        glSamplerParameteri(samplers[i], GL_TEXTURE_MIN_FILTER, i < 3 ? GL_NEAREST : GL_LINEAR);
        glSamplerParameteri(samplers[i], GL_TEXTURE_MAG_FILTER, i < 3 ? GL_NEAREST : GL_LINEAR);
        glSamplerParameteri(samplers[i], GL_TEXTURE_WRAP_S, modes[i % 3]);
        glSamplerParameteri(samplers[i], GL_TEXTURE_WRAP_T, modes[i % 3]);
        glSamplerParameterfv(samplers[i], GL_TEXTURE_BORDER_COLOR, black);
      }
      white = Texture(1, 1, GL_RGBA8);
      const UINT pixel = 0xFFFFFFFFu;
      glTextureSubImage2D(white, 0, 0, 0, 1, 1, bgra, GL_UNSIGNED_BYTE, &pixel);
      return Resize(w, h);
    }

    bool Attach(GLuint program, GLenum stage, const char* source) {
      GLuint shader = glCreateShader(stage);
      const char* text[] = {"#version 450 core\n", source};
      glShaderSource(shader, 2, text, nullptr);
      glCompileShader(shader);
      GLint ok = 0;
      glGetShaderiv(shader, compileStatus, &ok);
      if (ok) {
        glAttachShader(program, shader);
      } else {
        char log[2048] = {};
        glGetShaderInfoLog(shader, sizeof(log), nullptr, log);
        g_host->Log("%s: OpenGL %s shader: %s", kName, stage == vertexShader ? "vertex" : "fragment", log);
      }
      glDeleteShader(shader);
      return ok != 0;
    }

    bool Program() {
      GLuint program = glCreateProgram();
      if (!Attach(program, vertexShader, NativeVertexShader) || !Attach(program, fragmentShader, NativeFragmentShader)) return false;
      glLinkProgram(program);
      GLint ok = 0;
      glGetProgramiv(program, linkStatus, &ok);
      if (!ok) {
        char log[2048] = {};
        glGetProgramInfoLog(program, sizeof(log), nullptr, log);
        g_host->Log("%s: OpenGL program: %s", kName, log);
        return false;
      }
      glUseProgram(program);
      return true;
    }

    GLuint Texture(UINT w, UINT h, GLenum format) {
      GLuint name = 0;
      glCreateTextures(GL_TEXTURE_2D, 1, &name);
      glTextureStorage2D(name, 1, format, w, h);
      return name;
    }

    HRESULT Resize(UINT w, UINT h) override {
      Current current(dc, context);
      if (!current.valid) return E_FAIL;
      GLuint color = Texture(w, h, GL_RGBA8);
      GLuint z = Texture(w, h, depth32f);
      GLuint fbo = 0;
      glCreateFramebuffers(1, &fbo);
      glNamedFramebufferTexture(fbo, colorAttachment, color, 0);
      glNamedFramebufferTexture(fbo, depthAttachment, z, 0);
      if (glGetError() != GL_NO_ERROR || glCheckNamedFramebufferStatus(fbo, framebuffer) != complete) {
        glDeleteFramebuffers(1, &fbo);
        glDeleteTextures(1, &color);
        glDeleteTextures(1, &z);
        g_host->Log("%s: cannot allocate OpenGL scene %ux%u", kName, w, h);
        return E_FAIL;
      }
      glDeleteFramebuffers(1, &sceneFbo);
      glDeleteTextures(1, &scene);
      glDeleteTextures(1, &depth);
      sceneFbo = fbo;
      glBindFramebuffer(framebuffer, sceneFbo);
      glViewport(0, 0, w, h);
      if (boundTarget) glNamedFramebufferTexture(targetFbo, colorAttachment, 0, 0);
      boundTarget = 0;
      scene = color;
      depth = z;
      width = w;
      height = h;
      return S_OK;
    }

    void BindQueueContext(QueueContext& previous) override {
      Current::Bind(previous, dc, context);
    }

    HRESULT Present(bool uncapped) override {
      Current current(dc, context);
      RECT client;
      if (!current.valid || !GetClientRect(window, &client)) return E_FAIL;
      if (swapInterval && interval != int(!uncapped)) {
        interval = !uncapped;
        if (!swapInterval(interval)) g_host->Log("%s: OpenGL swap interval %d unavailable", kName, interval);
      }
      // Game row zero is the first texel row throughout; only the window needs the opposite orientation.
      glBlitNamedFramebuffer(sceneFbo, 0, 0, 0, width, height, 0, client.bottom, client.right, 0, GL_COLOR_BUFFER_BIT, GL_NEAREST);
      return SwapBuffers(dc) ? S_OK : E_FAIL;
    }

    bool Flush() override {
      Current current(dc, context);
      if (!current.valid) return false;
      glFinish();
      return glGetError() == GL_NO_ERROR;
    }

    bool CreateTexture(GpuResource& texture, bool) override {
      Current current(dc, context);
      if (!current.valid) return false;
      GLuint name = Texture(texture.width, texture.height, GL_RGBA8);
      if (glGetError() != GL_NO_ERROR) {
        glDeleteTextures(1, &name);
        return false;
      }
      texture.native = reinterpret_cast<void*>(static_cast<std::uintptr_t>(name));
      return true;
    }

    void ReleaseTexture(GpuResource& texture) override {
      Current current(dc, context);
      GLuint name = Name(texture);
      if (current.valid) {
        if (boundTarget == name) Target(nullptr);
        glDeleteTextures(1, &name);
      }
      texture.native = nullptr;
    }

    void UploadTexture(GpuResource& texture, const std::uint32_t* pixels, UINT pitch, UINT x, UINT y, UINT w, UINT h) override {
      Current current(dc, context);
      if (!current.valid) return;
      glPixelStorei(GL_UNPACK_ROW_LENGTH, pitch);
      glTextureSubImage2D(Name(texture), 0, x, y, w, h, bgra, GL_UNSIGNED_BYTE, pixels);
      glPixelStorei(GL_UNPACK_ROW_LENGTH, 0);
    }

    void CopyTexture(GpuResource& dst, GpuResource& src) override {
      if (!dst.native || !src.native) return;
      Current current(dc, context);
      if (!current.valid) return;
      glCopyImageSubData(Name(src), GL_TEXTURE_2D, 0, 0, 0, 0, Name(dst), GL_TEXTURE_2D, 0, 0, 0, 0,
                         std::min(src.width, dst.width), std::min(src.height, dst.height), 1);
    }

    std::vector<std::uint32_t> ReadScene() override {
      Current current(dc, context);
      if (!current.valid) return {};
      std::vector<std::uint32_t> pixels(width * height);
      glGetTextureImage(scene, 0, bgra, GL_UNSIGNED_BYTE, GLsizei(pixels.size() * sizeof(UINT)), pixels.data());
      if (glGetError() != GL_NO_ERROR) return {};
      return pixels;
    }

    void WriteScene(const std::uint32_t* pixels) override {
      Current current(dc, context);
      if (current.valid) glTextureSubImage2D(scene, 0, 0, 0, width, height, bgra, GL_UNSIGNED_BYTE, pixels);
    }

    void Blit(GpuResource& source, const RECT& from, const RECT& to) override {
      Current current(dc, context);
      if (!current.valid) return;
      glNamedFramebufferTexture(readFbo, colorAttachment, Name(source), 0);
      glBlitNamedFramebuffer(readFbo, sceneFbo, from.left, from.top, from.right, from.bottom, to.left, to.top,
                             to.right, to.bottom, GL_COLOR_BUFFER_BIT, GL_LINEAR);
      glNamedFramebufferTexture(readFbo, colorAttachment, 0, 0);
    }

    void Target(GpuResource* target) {
      GLuint name = target ? Name(*target) : 0;
      if (boundTarget == name) return;
      boundTarget = name;
      glNamedFramebufferTexture(targetFbo, colorAttachment, name, 0);
      glBindFramebuffer(framebuffer, target ? targetFbo : sceneFbo);
      glViewport(0, 0, target ? target->width : width, target ? target->height : height);
    }

    void Clear(GpuResource* target, bool color, bool clearDepth, DWORD argb) override {
      Current current(dc, context);
      if (!current.valid) return;
      Target(target);
      GLbitfield mask = 0;
      if (color) {
        glClearColor(((argb >> 16) & 255) / 255.f, ((argb >> 8) & 255) / 255.f, (argb & 255) / 255.f, (argb >> 24) / 255.f);
        mask |= GL_COLOR_BUFFER_BIT;
      }
      if (clearDepth && !target) {
        glDepthMask(GL_TRUE);
        lastKey = ~0u;
        mask |= GL_DEPTH_BUFFER_BIT;
      }
      glClear(mask);
    }

    void State(UINT key) {
      if (lastKey == key) return;
      lastKey = key;
      bool textureTarget = (key & keyTextureTarget) != 0;
      if (key & keyBlend) {
        glEnable(GL_BLEND);
        glBlendFunc(Blend((key >> keySrcShift) & 15, true, textureTarget), Blend((key >> keyDstShift) & 15, false, textureTarget));
        // D3DBLENDOP: add, subtract, reverse subtract, min, max.
        constexpr GLenum equations[] = {0x8006, 0x8006, 0x800A, 0x800B, 0x8007, 0x8008, 0x8006, 0x8006};
        glBlendEquation(equations[(key >> keyOpShift) & 7]);
      } else {
        glDisable(GL_BLEND);
      }
      if (!textureTarget && (key & keyZEnable)) {
        glEnable(GL_DEPTH_TEST);
        glDepthMask((key & keyZWrite) ? GL_TRUE : GL_FALSE);
        UINT func = (key >> keyZFuncShift) & 15;
        glDepthFunc(func ? GL_NEVER + func - 1 : GL_LEQUAL);
      } else {
        glDisable(GL_DEPTH_TEST);
      }
      UINT cull = (key >> keyCullShift) & 3;
      if (cull == D3DCULL_CW || cull == D3DCULL_CCW) {
        glEnable(GL_CULL_FACE);
        // A clockwise triangle on the game screen is CCW in the bottom-up framebuffer.
        glCullFace(cull == D3DCULL_CW ? GL_FRONT : GL_BACK);
      } else {
        glDisable(GL_CULL_FACE);
      }
      glVertexArrayAttribFormat(vao, 4, 2, GL_FLOAT, GL_FALSE, (key & keyLightmapped) ? 32 : 24);
    }

    void Sample(UINT stage, GpuResource* texture, UINT address) {
      UINT mode = address & 255;
      UINT sampler = mode == D3DTADDRESS_CLAMP ? 1 : mode == D3DTADDRESS_BORDER ? 2 : 0;
      glBindSampler(stage, samplers[sampler + ((address & 256) ? 3 : 0)]);
      glBindTextureUnit(stage, texture ? Name(*texture) : white);
    }

    void Draw(GpuResource* target, D3D_PRIMITIVE_TOPOLOGY topology, UINT count, const void* data, UINT vertexCount,
              UINT stride, const std::uint16_t* elements, std::uint32_t key, const DrawConstants& constants,
              GpuResource* texture0, GpuResource* texture1) override {
      Current current(dc, context);
      if (!current.valid) return;
      Target(target);
      State(key);
      Sample(0, texture0, constants.address[0]);
      Sample(1, texture1, constants.address[1]);
      glNamedBufferData(uniforms, sizeof(constants), &constants, streamDraw);
      glNamedBufferData(vertices, vertexCount * stride, data, streamDraw);
      glVertexArrayVertexBuffer(vao, 0, vertices, 0, stride);
      constexpr GLenum modes[] = {0, GL_POINTS, GL_LINES, GL_LINE_STRIP, GL_TRIANGLES, GL_TRIANGLE_STRIP};
      if (elements) {
        glNamedBufferData(indices, count * sizeof(*elements), elements, streamDraw);
        glDrawElements(modes[topology], count, GL_UNSIGNED_SHORT, nullptr);
      } else {
        glDrawArrays(modes[topology], 0, count);
      }
    }
  };
}

RenderDevice* CreateOpenGLDevice() {
  return WrapNativeDevice(new OpenGLDevice);
}
