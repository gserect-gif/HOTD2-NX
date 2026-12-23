#pragma once

#include <EGL/egl.h>
#include <GLES3/gl3.h>
#include <cstdint>
#include <array>
#include <unordered_map>
#include <vector>

#include "dream/runtime/pvr/core.h"
#include "dream/render/display_list.h"
#include "dream/render/texture.h"

class Renderer {
public:
    Renderer();
    ~Renderer();
    void render(const std::uint32_t* regs, std::uint8_t* vram,
                const std::vector<std::uint32_t>& words,const std::uint64_t* pageEpochs,std::uint64_t epoch);
    bool present(const std::uint32_t* regs, std::uint8_t* vram, unsigned menu=0);
    GLenum lastError()const{return lastError_;}
    std::uint64_t touchViewport()const{return touchViewport_;}
private:
    struct Texture { GLuint id = 0; std::vector<std::uint8_t> bytes; std::uint64_t last = 0; std::uint64_t palette = 0; std::uint64_t checkedEpoch=0; };
    struct GpuVertex { float x,y,z,u,v; std::uint32_t base,offset; };
    struct Draw { const dream::render::Polygon* p; std::size_t offset; unsigned count; bool indexed; };
    GLuint texture(const dream::render::Polygon&, const std::uint8_t*, const std::uint32_t*, unsigned,const std::uint64_t*,std::uint64_t);
    GLuint sampler(std::uint32_t tsp);
    void target(unsigned, unsigned);
    EGLDisplay display_ = EGL_NO_DISPLAY;
    EGLSurface surface_ = EGL_NO_SURFACE;
    EGLContext context_ = EGL_NO_CONTEXT;
    GLuint program_ = 0, presentProgram_ = 0, presentVao_ = 0, vao_ = 0, vertices_ = 0, indices_ = 0, fbo_ = 0, color_ = 0, depth_ = 0;
    std::array<GLuint,64> samplers_{};
    GLint mode_ = -1, alpha_ = -1, clip_ = -1, clipMode_ = -1, size_ = -1;
    GLint fogColor_ = -1, fogVertex_ = -1, fogDensity_ = -1, fogTable_ = -1;
    GLint clampMin_ = -1, clampMax_ = -1;
    unsigned width_ = 0, height_ = 0;
    std::uint64_t frame_ = 0, shown_ = 0;
    GLenum lastError_=GL_NO_ERROR;
    dream::render::DisplayList decoder_;
    std::unordered_map<std::uint64_t, Texture> textures_;
    std::vector<std::uint32_t> pixels_;
    GLuint menuTexture_=0;
    unsigned shownMenu_=0;
    std::uint64_t touchViewport_=0;
    std::vector<std::uint32_t> menuPixels_;
    std::vector<GpuVertex> gpu_;
    std::vector<Draw> draws_;
    std::vector<std::uint32_t> indexData_;
    std::vector<std::pair<float,dream::render::Polygon>> sorted_;
};
