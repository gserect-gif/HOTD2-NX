#include "renderer.hpp"
#include "cheat_overlay.hpp"
#include "touch.hpp"
#include <switch.h>
#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <stdexcept>
#include <string>
#include <cstddef>
#include <cstdio>

#include "dream/render/background.h"
#include "dream/render/framebuffer.h"
#include "dream/render/fog.h"
#include "dream/render/tsp.h"

namespace {
using namespace dream::render;
constexpr const char* VertexShader = R"(#version 300 es
precision highp float;
layout(location=0) in vec3 position;
layout(location=1) in vec2 uv;
layout(location=2) in vec4 base;
layout(location=3) in vec4 offsetColor;
uniform vec2 size;
out vec4 color; out vec4 offsetValue; out vec3 texcoord; out vec2 guestPosition;
flat out vec4 flatColor; flat out vec4 flatOffset;
void main(){
  float q=max(position.z,0.00000001);
  color=base*q; offsetValue=offsetColor*q; texcoord=vec3(uv*q,q); guestPosition=position.xy;
  flatColor=base;flatOffset=offsetColor;
  gl_Position=vec4(position.x*2.0/size.x-1.0,1.0-position.y*2.0/size.y,0.0,1.0);
})";
constexpr const char* FragmentShader = R"(#version 300 es
precision highp float; precision highp int;
in vec4 color; in vec4 offsetValue; in vec3 texcoord; in vec2 guestPosition;
flat in vec4 flatColor; flat in vec4 flatOffset;
uniform sampler2D image; uniform int mode; uniform float alphaRef; uniform vec4 clip;
uniform int clipMode; uniform vec4 fogColor; uniform vec4 fogVertex; uniform float fogDensity;
uniform vec4 clampMin; uniform vec4 clampMax;
uniform vec4 fogTable[64]; out vec4 outputColor;
float fogFactor(float q){float z=clamp(q*fogDensity,1.0,255.9999);float e=floor(log2(z));float m=z*16.0/exp2(e)-16.0;int i=clamp(int(floor(m)+e*16.0),0,127);vec4 t=fogTable[i/2];vec2 v=(i&1)==0?t.xy:t.zw;return mix(v.x,v.y,fract(m));}
void main(){
  if(clipMode>=2){bool within=all(greaterThanEqual(guestPosition,clip.xy))&&all(lessThan(guestPosition,clip.zw));if(within!=(clipMode==2))discard;}
  float q=max(texcoord.z,0.00000001);vec4 b=color/q;vec4 off=offsetValue/q;
  if((mode&1024)==0){b=flatColor;off=flatOffset;}
  if((mode&64)==0)b.a=1.0;vec4 c=b;
  if((mode&4)!=0){vec4 t=texture(image,texcoord.xy/q);if((mode&8)!=0)t.a=1.0;int s=mode&3;
    if(s==0)c=t;else if(s==1)c=vec4(t.rgb*b.rgb,t.a);else if(s==2)c=vec4(mix(b.rgb,t.rgb,t.a),b.a);else c=t*b;}
  if((mode&16)!=0)c.rgb+=off.rgb;
  if((mode&512)!=0)c=min(clampMax,max(clampMin,c));
  int f=(mode>>7)&3;if(f==0)c.rgb=mix(c.rgb,fogColor.rgb,fogFactor(q));else if(f==1&&(mode&16)!=0)c.rgb=mix(c.rgb,fogVertex.rgb,off.a);else if(f==3)c=vec4(fogColor.rgb,fogFactor(q));
  if((mode&32)!=0&&c.a<alphaRef)discard;
  outputColor=clamp(c,0.0,1.0);gl_FragDepth=clamp(log2(1.0+100000.0*q)/34.0,0.0,1.0);
})";
constexpr const char* PresentVertex = R"(#version 300 es
precision highp float;
out vec2 uv;
void main(){
  vec2 p=vec2(float((gl_VertexID<<1)&2),float(gl_VertexID&2));
  uv=p;gl_Position=vec4(p*2.0-1.0,0.0,1.0);
})";
constexpr const char* PresentFragment = R"(#version 300 es
precision mediump float;
uniform sampler2D frameImage;in vec2 uv;out vec4 color;
void main(){color=vec4(texture(frameImage,uv).rgb,1.0);}
)";

GLuint shader(GLenum type, const char* text) {
    GLuint id=glCreateShader(type); glShaderSource(id,1,&text,nullptr); glCompileShader(id);
    GLint ok=0;glGetShaderiv(id,GL_COMPILE_STATUS,&ok);
    if(!ok){std::array<char,1024> detail{};glGetShaderInfoLog(id,detail.size(),nullptr,detail.data());glDeleteShader(id);throw std::runtime_error(detail.data());}
    return id;
}
GLuint makeProgram(const char* vertex,const char* fragment){
    auto vs=shader(GL_VERTEX_SHADER,vertex),fs=shader(GL_FRAGMENT_SHADER,fragment);
    auto result=glCreateProgram();glAttachShader(result,vs);glAttachShader(result,fs);glLinkProgram(result);glDeleteShader(vs);glDeleteShader(fs);
    GLint linked=0;glGetProgramiv(result,GL_LINK_STATUS,&linked);if(!linked){std::array<char,1024> detail{};glGetProgramInfoLog(result,detail.size(),nullptr,detail.data());glDeleteProgram(result);throw std::runtime_error(detail.data());}return result;
}
std::array<float,4> unpack(std::uint32_t rgba) {
    return {float(rgba&255)/255,float((rgba>>8)&255)/255,float((rgba>>16)&255)/255,float(rgba>>24)/255};
}
std::uint32_t bgra(std::uint32_t argb) { return (argb&0xff00ff00u)|((argb&255)<<16)|((argb>>16)&255); }
bool sameMaterial(const Polygon& a,const Polygon& b){
    return a.pcw==b.pcw&&a.isp==b.isp&&a.tsp==b.tsp&&a.tcw==b.tcw&&a.tile_clip==b.tile_clip&&
           a.clip_x0==b.clip_x0&&a.clip_y0==b.clip_y0&&a.clip_x1==b.clip_x1&&a.clip_y1==b.clip_y1;
}
constexpr GLenum DepthFunctions[]={GL_NEVER,GL_LESS,GL_EQUAL,GL_LEQUAL,GL_GREATER,GL_NOTEQUAL,GL_GEQUAL,GL_ALWAYS};
constexpr GLenum SourceBlend[]={GL_ZERO,GL_ONE,GL_DST_COLOR,GL_ONE_MINUS_DST_COLOR,GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_DST_ALPHA,GL_ONE_MINUS_DST_ALPHA};
constexpr GLenum DestinationBlend[]={GL_ZERO,GL_ONE,GL_SRC_COLOR,GL_ONE_MINUS_SRC_COLOR,GL_SRC_ALPHA,GL_ONE_MINUS_SRC_ALPHA,GL_DST_ALPHA,GL_ONE_MINUS_DST_ALPHA};
}

Renderer::Renderer() {
    NWindow* window=nwindowGetDefault();
    if(!window||R_FAILED(nwindowSetDimensions(window,1280,720)))
        throw std::runtime_error("Cannot configure the Switch display window");
    display_=eglGetDisplay(EGL_DEFAULT_DISPLAY);
    if(display_==EGL_NO_DISPLAY||!eglInitialize(display_,nullptr,nullptr)||!eglBindAPI(EGL_OPENGL_ES_API))throw std::runtime_error("EGL initialization failed");
    const EGLint config[]={EGL_SURFACE_TYPE,EGL_WINDOW_BIT,EGL_RENDERABLE_TYPE,0x0040,EGL_RED_SIZE,8,EGL_GREEN_SIZE,8,EGL_BLUE_SIZE,8,EGL_ALPHA_SIZE,8,EGL_NONE};
    EGLConfig chosen{};EGLint count=0;
    if(!eglChooseConfig(display_,config,&chosen,1,&count)||!count)throw std::runtime_error("No OpenGL ES 3 configuration");
    surface_=eglCreateWindowSurface(display_,chosen,window,nullptr);
    const EGLint attrs[]={EGL_CONTEXT_CLIENT_VERSION,3,EGL_NONE};
    context_=eglCreateContext(display_,chosen,EGL_NO_CONTEXT,attrs);
    if(surface_==EGL_NO_SURFACE||context_==EGL_NO_CONTEXT||!eglMakeCurrent(display_,surface_,surface_,context_))throw std::runtime_error("Cannot create the Switch GPU context");
    eglSwapInterval(display_,0);
    program_=makeProgram(VertexShader,FragmentShader);
    presentProgram_=makeProgram(PresentVertex,PresentFragment);
    glUseProgram(presentProgram_);glUniform1i(glGetUniformLocation(presentProgram_,"frameImage"),0);glGenVertexArrays(1,&presentVao_);
    glUseProgram(program_);glUniform1i(glGetUniformLocation(program_,"image"),0);
    mode_=glGetUniformLocation(program_,"mode");alpha_=glGetUniformLocation(program_,"alphaRef");clip_=glGetUniformLocation(program_,"clip");clipMode_=glGetUniformLocation(program_,"clipMode");size_=glGetUniformLocation(program_,"size");
    fogColor_=glGetUniformLocation(program_,"fogColor");fogVertex_=glGetUniformLocation(program_,"fogVertex");fogDensity_=glGetUniformLocation(program_,"fogDensity");fogTable_=glGetUniformLocation(program_,"fogTable[0]");
    clampMin_=glGetUniformLocation(program_,"clampMin");clampMax_=glGetUniformLocation(program_,"clampMax");
    glGenVertexArrays(1,&vao_);glBindVertexArray(vao_);glGenBuffers(1,&vertices_);glBindBuffer(GL_ARRAY_BUFFER,vertices_);
    glEnableVertexAttribArray(0);glVertexAttribPointer(0,3,GL_FLOAT,GL_FALSE,sizeof(GpuVertex),(void*)offsetof(GpuVertex,x));
    glEnableVertexAttribArray(1);glVertexAttribPointer(1,2,GL_FLOAT,GL_FALSE,sizeof(GpuVertex),(void*)offsetof(GpuVertex,u));
    glEnableVertexAttribArray(2);glVertexAttribPointer(2,4,GL_UNSIGNED_BYTE,GL_TRUE,sizeof(GpuVertex),(void*)offsetof(GpuVertex,base));
    glEnableVertexAttribArray(3);glVertexAttribPointer(3,4,GL_UNSIGNED_BYTE,GL_TRUE,sizeof(GpuVertex),(void*)offsetof(GpuVertex,offset));
    glGenBuffers(1,&indices_);glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,indices_);
    glGenFramebuffers(1,&fbo_);glGenTextures(1,&color_);glGenRenderbuffers(1,&depth_);target(640,480);
    glClearColor(0,0,0,1);glClearDepthf(0);glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);
}
Renderer::~Renderer() {
    if(context_!=EGL_NO_CONTEXT&&menuTexture_)glDeleteTextures(1,&menuTexture_);
    if(context_!=EGL_NO_CONTEXT){for(auto& [key,t]:textures_)glDeleteTextures(1,&t.id);for(auto s:samplers_)if(s)glDeleteSamplers(1,&s);glDeleteRenderbuffers(1,&depth_);glDeleteTextures(1,&color_);glDeleteFramebuffers(1,&fbo_);glDeleteBuffers(1,&indices_);glDeleteBuffers(1,&vertices_);glDeleteVertexArrays(1,&vao_);glDeleteVertexArrays(1,&presentVao_);glDeleteProgram(program_);glDeleteProgram(presentProgram_);eglMakeCurrent(display_,EGL_NO_SURFACE,EGL_NO_SURFACE,EGL_NO_CONTEXT);eglDestroyContext(display_,context_);}
    if(surface_!=EGL_NO_SURFACE)eglDestroySurface(display_,surface_);if(display_!=EGL_NO_DISPLAY)eglTerminate(display_);
}
void Renderer::target(unsigned w,unsigned h) {
    if(w==width_&&h==height_)return;if(!w||!h||w>1024||h>1024)throw std::runtime_error("Invalid frame size");width_=w;height_=h;
    glBindFramebuffer(GL_FRAMEBUFFER,fbo_);glBindTexture(GL_TEXTURE_2D,color_);glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,w,h,0,GL_RGBA,GL_UNSIGNED_BYTE,nullptr);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_LINEAR);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_LINEAR);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
    glFramebufferTexture2D(GL_FRAMEBUFFER,GL_COLOR_ATTACHMENT0,GL_TEXTURE_2D,color_,0);glBindRenderbuffer(GL_RENDERBUFFER,depth_);glRenderbufferStorage(GL_RENDERBUFFER,GL_DEPTH_COMPONENT24,w,h);glFramebufferRenderbuffer(GL_FRAMEBUFFER,GL_DEPTH_ATTACHMENT,GL_RENDERBUFFER,depth_);
    if(glCheckFramebufferStatus(GL_FRAMEBUFFER)!=GL_FRAMEBUFFER_COMPLETE)throw std::runtime_error("GPU framebuffer incomplete");
}

GLuint Renderer::texture(const Polygon& p,const std::uint8_t* vram,const std::uint32_t* palette,unsigned stride,const std::uint64_t* pages,std::uint64_t epoch) {
    TextureInfo info;if(!describe_texture(p.tcw,p.tsp,stride,info))return 0;
    const auto key=(std::uint64_t(p.tcw)<<32)|(std::uint64_t(info.stride?stride:0)<<8)|(p.tsp&0x3f);auto& t=textures_[key];
    if(t.last!=frame_||!t.id){
        const auto count=info.size_bytes();const bool bounded=count&&std::uint64_t(info.address)+count<=0x800000;
        std::uint64_t paletteHash=0;
        if(info.indexed()){
            unsigned count=info.format==PixelFormat::Palette4?16:256;
            for(unsigned i=info.palette_base;i<info.palette_base+count;++i)paletteHash=(paletteHash^palette[i])*1099511628211ULL;
        }
        bool dirty=!t.id||!bounded||t.bytes.size()!=count||t.palette!=paletteHash;
        if(!dirty){
            // Most surfaces use persistent textures. Inspect their dirty
            // pages before comparing the full texture contents.
            const unsigned pageSize=dream::mem::DcMemory::kVramPageSize;
            for(unsigned i=info.address/pageSize;i<=(info.address+count-1)/pageSize;++i){
                if(pages[i]>t.checkedEpoch){dirty=std::memcmp(t.bytes.data(),vram+info.address,count)!=0;break;}
            }
        }
        if(dirty){
            if(!decode_texture(info,vram,0x800000,palette,pixels_))return 0;
            if(!t.id){glGenTextures(1,&t.id);glBindTexture(GL_TEXTURE_2D,t.id);glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,info.width,info.height,0,GL_RGBA,GL_UNSIGNED_BYTE,pixels_.data());}
            else {glBindTexture(GL_TEXTURE_2D,t.id);glTexSubImage2D(GL_TEXTURE_2D,0,0,0,info.width,info.height,GL_RGBA,GL_UNSIGNED_BYTE,pixels_.data());}
            if(bounded)t.bytes.assign(vram+info.address,vram+info.address+count);t.palette=paletteHash;
        }
        t.checkedEpoch=epoch;
        t.last=frame_;
    }
    return t.id;
}

GLuint Renderer::sampler(std::uint32_t tsp){
    auto& id=samplers_[tsp_sampler_key(tsp)];if(id)return id;glGenSamplers(1,&id);
    const GLint filter=tsp_filter_mode(tsp)?GL_LINEAR:GL_NEAREST;
    glSamplerParameteri(id,GL_TEXTURE_MIN_FILTER,filter);glSamplerParameteri(id,GL_TEXTURE_MAG_FILTER,filter);
    glSamplerParameteri(id,GL_TEXTURE_WRAP_S,tsp_clamp_u(tsp)?GL_CLAMP_TO_EDGE:tsp_flip_u(tsp)?GL_MIRRORED_REPEAT:GL_REPEAT);
    glSamplerParameteri(id,GL_TEXTURE_WRAP_T,tsp_clamp_v(tsp)?GL_CLAMP_TO_EDGE:tsp_flip_v(tsp)?GL_MIRRORED_REPEAT:GL_REPEAT);return id;
}

void Renderer::render(const std::uint32_t* regs,std::uint8_t* vram,const std::vector<std::uint32_t>& words,const std::uint64_t* pageEpochs,std::uint64_t epoch) {
    ++frame_;decoder_.reset();decoder_.feed_stream(words.data(),words.size());auto& frame=decoder_.frame();
    add_background(frame,regs,vram,0x800000);
    FramebufferInfo fb;describe_write_framebuffer(regs,640,480,fb);target(fb.width?fb.width:640,fb.height?fb.height:480);
    glBindFramebuffer(GL_FRAMEBUFFER,fbo_);glViewport(0,0,width_,height_);glDepthMask(GL_TRUE);glClearColor(0,0,0,1);glClearDepthf(0);glClear(GL_COLOR_BUFFER_BIT|GL_DEPTH_BUFFER_BIT);glEnable(GL_DEPTH_TEST);glFrontFace(GL_CCW);glUseProgram(program_);glUniform2f(size_,width_,height_);glUniform1f(alpha_,(regs[0x11c/4]&255)/255.f);
    FogSettings fog;describe_fog(regs,fog);const auto a=unpack(fog.table_colour),b=unpack(fog.vertex_colour);glUniform4fv(fogColor_,1,a.data());glUniform4fv(fogVertex_,1,b.data());glUniform1f(fogDensity_,fog.density);
    const auto lo=unpack(bgra(fog.clamp_min)),hi=unpack(bgra(fog.clamp_max));glUniform4fv(clampMin_,1,lo.data());glUniform4fv(clampMax_,1,hi.data());
    float table[256];for(unsigned i=0;i<128;++i){table[i*2]=float(fog.factor[i])/255.f;table[i*2+1]=float(fog.delta[i])/255.f;}glUniform4fv(fogTable_,64,table);
    gpu_.clear();gpu_.reserve(frame.vertices.size());for(const auto& v:frame.vertices)gpu_.push_back({v.x,v.y,v.z,v.u,v.v,bgra(v.base),bgra(v.offset)});
    glBindVertexArray(vao_);glBindBuffer(GL_ARRAY_BUFFER,vertices_);glBufferData(GL_ARRAY_BUFFER,gpu_.size()*sizeof(GpuVertex),gpu_.data(),GL_STREAM_DRAW);
    std::uint32_t palette[1024];unpack_palette(regs+0x1000/4,static_cast<PaletteFormat>(regs[0x108/4]&3),palette);
    const bool regionType2=(regs[0x7c/4]&(1u<<21))!=0;
    std::uint32_t firstRegion=0;
    const auto regionAddress=dream::mem::DcMemory::vram_map32(regs[0x2c/4]&0x7ffffc);
    std::memcpy(&firstRegion,vram+regionAddress,4);
    const bool autoSort=regionType2?!(firstRegion&(1u<<29)):!(regs[0x98/4]&1);
    const unsigned stride=(regs[0xe4/4]&31)*32;
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER,indices_);glEnable(GL_PRIMITIVE_RESTART_FIXED_INDEX);
    for(auto type:{ListType::Opaque,ListType::PunchThrough,ListType::Translucent}){
        auto& list=frame.lists[static_cast<unsigned>(type)];const bool blend=type==ListType::Translucent;
        if(blend&&autoSort){
            // PowerVR uses per-pixel sorting. Sort whole strips by nearest
            // depth as a practical approximation on the Switch GPU.
            sorted_.clear();sorted_.reserve(list.size());
            for(const auto& p:list){float nearest=0;for(unsigned i=0;i<p.count;++i)nearest=std::max(nearest,frame.vertices[p.first+i].z);sorted_.emplace_back(nearest,p);}
            std::stable_sort(sorted_.begin(),sorted_.end(),[](const auto& a,const auto& b){return a.first<b.first;});
            for(unsigned i=0;i<list.size();++i)list[i]=sorted_[i].second;
        }
        // Adjacent strips sharing all GPU state can be submitted together.
        // Primitive restart preserves each strip's winding and ordering.
        auto& draws=draws_;auto& indexData=indexData_;draws.clear();indexData.clear();
        draws.reserve(list.size());indexData.reserve(frame.vertices.size()+list.size());
        for(std::size_t first=0;first<list.size();){
            const auto& p=list[first];
            if(p.count<3){++first;continue;}
            std::size_t last=first+1;
            while(last<list.size()&&list[last].count>=3&&sameMaterial(p,list[last]))++last;
            if(last==first+1)draws.push_back({&p,p.first,p.count,false});
            else {
                const auto offset=indexData.size();
                for(std::size_t i=first;i<last;++i){
                    if(i!=first)indexData.push_back(0xffffffffu);
                    for(unsigned v=0;v<list[i].count;++v)indexData.push_back(list[i].first+v);
                }
                draws.push_back({&p,offset,static_cast<unsigned>(indexData.size()-offset),true});
            }
            first=last;
        }
        if(draws.empty())continue;
        if(!indexData.empty())glBufferData(GL_ELEMENT_ARRAY_BUFFER,indexData.size()*sizeof(std::uint32_t),indexData.data(),GL_STREAM_DRAW);
        if(blend){glEnable(GL_BLEND);glBlendEquation(GL_FUNC_ADD);}else glDisable(GL_BLEND);
        int lastDepth=-1,lastWrite=-1,lastCull=-1,lastBlend=-1,lastMode=-1,lastClipMode=-1;
        std::array<unsigned,4> lastClip={~0u,~0u,~0u,~0u};GLuint lastTexture=0,lastSampler=0;
        for(const auto& draw:draws){const auto& p=*draw.p;const int depth=(blend&&autoSort)?6:(p.isp>>29)&7;const int write=!(blend&&autoSort)&&!(p.isp&(1u<<26));
            if(depth!=lastDepth){glDepthFunc(DepthFunctions[depth]);lastDepth=depth;}
            if(write!=lastWrite){glDepthMask(write);lastWrite=write;}
            const int cull=(p.isp>>27)&3;
            if(cull!=lastCull){if(cull>=2){glEnable(GL_CULL_FACE);glCullFace(cull==2?GL_FRONT:GL_BACK);}else glDisable(GL_CULL_FACE);lastCull=cull;}
            const int blendMode=(p.tsp>>26)&63;
            if(blend&&blendMode!=lastBlend){glBlendFunc(SourceBlend[tsp_src_instr(p.tsp)],DestinationBlend[tsp_dst_instr(p.tsp)]);lastBlend=blendMode;}
            int mode=0;if(p.pcw&8){auto id=texture(p,vram,palette,stride,pageEpochs,epoch);if(!id)continue;if(id!=lastTexture){glBindTexture(GL_TEXTURE_2D,id);lastTexture=id;}auto s=sampler(p.tsp);if(s!=lastSampler){glBindSampler(0,s);lastSampler=s;}mode=4|tsp_shading_instruction(p.tsp);if(tsp_ignore_texture_alpha(p.tsp))mode|=8;}
            if(p.pcw&4)mode|=16;if(type==ListType::PunchThrough)mode|=32;if(tsp_use_alpha(p.tsp))mode|=64;mode|=tsp_fog_control(p.tsp)<<7;
            if(tsp_colour_clamp(p.tsp))mode|=512;if(p.pcw&2)mode|=1024;
            if(mode!=lastMode){glUniform1i(mode_,mode);lastMode=mode;}
            if(p.tile_clip!=lastClipMode){glUniform1i(clipMode_,p.tile_clip);lastClipMode=p.tile_clip;}
            const std::array<unsigned,4> clip={p.clip_x0,p.clip_y0,p.clip_x1,p.clip_y1};
            if(clip!=lastClip){glUniform4f(clip_,clip[0],clip[1],clip[2],clip[3]);lastClip=clip;}
            if(draw.indexed)glDrawElements(GL_TRIANGLE_STRIP,draw.count,GL_UNSIGNED_INT,reinterpret_cast<void*>(draw.offset*sizeof(std::uint32_t)));
            else glDrawArrays(GL_TRIANGLE_STRIP,draw.offset,draw.count);
        }
    }
    glDisable(GL_PRIMITIVE_RESTART_FIXED_INDEX);glDepthMask(GL_TRUE);glDisable(GL_BLEND);glDisable(GL_CULL_FACE);
    // Only render-to-texture needs a GPU readback. The normal display goes
    // straight from its GPU target to the Switch window.
    if(fb.texture&&fb.enabled){pixels_.resize(width_*height_);glReadPixels(0,0,width_,height_,GL_RGBA,GL_UNSIGNED_BYTE,pixels_.data());for(unsigned y=0;y<height_/2;++y)std::swap_ranges(pixels_.begin()+y*width_,pixels_.begin()+(y+1)*width_,pixels_.begin()+(height_-1-y)*width_);encode_framebuffer(fb,pixels_.data(),width_,height_,vram,0x800000);}
    if(frame_%120==0)for(auto it=textures_.begin();it!=textures_.end();){if(frame_-it->second.last>240){glDeleteTextures(1,&it->second.id);it=textures_.erase(it);}else ++it;}
}

bool Renderer::present(const std::uint32_t* regs,std::uint8_t* vram,unsigned menu) {
    if(frame_==0&&regs&&vram){FramebufferInfo fb;if(!describe_framebuffer(regs,fb)||!fb.enabled)return false;if(decode_framebuffer(fb,vram,0x800000,pixels_)){target(fb.width,fb.height);for(unsigned y=0;y<height_/2;++y)std::swap_ranges(pixels_.begin()+y*width_,pixels_.begin()+(y+1)*width_,pixels_.begin()+(height_-1-y)*width_);glBindTexture(GL_TEXTURE_2D,color_);glTexSubImage2D(GL_TEXTURE_2D,0,0,0,width_,height_,GL_RGBA,GL_UNSIGNED_BYTE,pixels_.data());}}
    if(frame_!=0&&shown_==frame_&&shownMenu_==menu)return false;
    const bool menuChanged=shownMenu_!=menu;
    shown_=frame_;shownMenu_=menu;
    // libnx owns the native window dimensions. Mesa may report zero for the
    // EGL surface until it has acquired its first display buffer.
    u32 nativeWidth=1280,nativeHeight=720;
    if(R_FAILED(nwindowGetDimensions(nwindowGetDefault(),&nativeWidth,&nativeHeight))||!nativeWidth||!nativeHeight){nativeWidth=1280;nativeHeight=720;}
    const EGLint w=static_cast<EGLint>(nativeWidth),h=static_cast<EGLint>(nativeHeight);
    const float scale=std::min(float(w)/width_,float(h)/height_);const int dw=int(width_*scale),dh=int(height_*scale),x=(w-dw)/2,y=(h-dh)/2;
    touchViewport_=touch::viewport(unsigned(x*1280/w),unsigned((h-y-dh)*720/h),unsigned(dw*1280/w),unsigned(dh*720/h));
    glBindFramebuffer(GL_FRAMEBUFFER,0);glViewport(0,0,w,h);glDisable(GL_SCISSOR_TEST);glDisable(GL_DEPTH_TEST);glDisable(GL_BLEND);glDisable(GL_CULL_FACE);glColorMask(GL_TRUE,GL_TRUE,GL_TRUE,GL_TRUE);glClearColor(0,0,0,1);glClear(GL_COLOR_BUFFER_BIT);
    glViewport(x,y,dw,dh);glUseProgram(presentProgram_);glBindVertexArray(presentVao_);glActiveTexture(GL_TEXTURE0);glBindSampler(0,0);glBindTexture(GL_TEXTURE_2D,color_);glDrawArrays(GL_TRIANGLES,0,3);
    if(menu&cheats::Open){
        if(!menuTexture_){
            glGenTextures(1,&menuTexture_);
            glBindTexture(GL_TEXTURE_2D,menuTexture_);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MIN_FILTER,GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_MAG_FILTER,GL_NEAREST);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_S,GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D,GL_TEXTURE_WRAP_T,GL_CLAMP_TO_EDGE);
        }
        glBindTexture(GL_TEXTURE_2D,menuTexture_);
        if(menuChanged){
            cheat_overlay::paint(menuPixels_,menu);
            glTexImage2D(GL_TEXTURE_2D,0,GL_RGBA8,cheat_overlay::Width,cheat_overlay::Height,0,GL_RGBA,GL_UNSIGNED_BYTE,menuPixels_.data());
        }
        const int mw=dw*4/5,mh=dh*9/10;
        glViewport(x+(dw-mw)/2,y+(dh-mh)/2,mw,mh);
        glDrawArrays(GL_TRIANGLES,0,3);
    }
    if(!eglSwapBuffers(display_,surface_))throw std::runtime_error("Switch display swap failed");
    if(frame_&&frame_%300==0){const auto error=glGetError();if(error!=GL_NO_ERROR)lastError_=error;}
    return true;
}
