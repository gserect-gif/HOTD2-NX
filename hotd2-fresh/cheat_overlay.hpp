#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <vector>
#include "cheats.hpp"

namespace cheat_overlay {
constexpr unsigned Width=512, Height=384;
// Original compact bitmap lettering, drawn only while the menu is visible.
constexpr std::array<std::array<std::uint8_t,7>,26> Letters{{
    {14,17,17,31,17,17,17},{30,17,17,30,17,17,30},{14,17,16,16,16,17,14},
    {30,17,17,17,17,17,30},{31,16,16,30,16,16,31},{31,16,16,30,16,16,16},
    {14,17,16,23,17,17,15},{17,17,17,31,17,17,17},{14,4,4,4,4,4,14},
    {7,2,2,2,2,18,12},{17,18,20,24,20,18,17},{16,16,16,16,16,16,31},
    {17,27,21,21,17,17,17},{17,25,21,19,17,17,17},{14,17,17,17,17,17,14},
    {30,17,17,30,16,16,16},{14,17,17,17,21,18,13},{30,17,17,30,20,18,17},
    {15,16,16,14,1,1,30},{31,4,4,4,4,4,4},{17,17,17,17,17,17,14},
    {17,17,17,17,17,10,4},{17,17,17,21,21,21,10},{17,17,10,4,10,17,17},
    {17,17,10,4,4,4,4},{31,1,2,4,8,16,31}
}};
constexpr std::uint32_t Gold=0xff6ed8ff, White=0xfff4f4f4, Muted=0xff96919a;

inline void rect(std::vector<std::uint32_t>& pixels,unsigned x,unsigned y,unsigned w,unsigned h,std::uint32_t color){
    for(unsigned row=y;row<std::min(y+h,Height);++row){
        auto* start=pixels.data()+(Height-row-1)*Width;
        std::fill(start+std::min(x,Width),start+std::min(x+w,Width),color);
    }
}
inline void label(std::vector<std::uint32_t>& pixels,unsigned x,unsigned y,const char* message,unsigned size,std::uint32_t color){
    for(const char* c=message;*c;++c,x+=6*size){
        if(*c<'A'||*c>'Z')continue;
        const auto& glyph=Letters[*c-'A'];
        for(unsigned row=0;row<7;++row)
            for(unsigned col=0;col<5;++col)
                if(glyph[row]&(1u<<(4-col)))rect(pixels,x+col*size,y+row*size,size,size,color);
    }
}
inline void paint(std::vector<std::uint32_t>& pixels,unsigned state){
    pixels.assign(Width*Height,0xff19141c);
    rect(pixels,0,0,Width,3,Gold);rect(pixels,0,Height-3,Width,3,Gold);
    rect(pixels,0,0,3,Height,Gold);rect(pixels,Width-3,0,3,Height,Gold);
    label(pixels,20,17,"CHEATS",3,Gold);
    rect(pixels,16,46,480,1,0xff69616d);
    const auto selected=(state&cheats::SelectionMask)>>cheats::SelectionShift;
    for(unsigned index=0;index<cheats::Count;++index){
        const unsigned y=56+index*29;
        if(index==selected){
            rect(pixels,12,y-5,488,25,0xff41334b);
            rect(pixels,12,y-5,3,25,Gold);
        }
        const bool available=(cheats::Available&(1u<<index))!=0;
        label(pixels,24,y,cheats::Labels[index],2,available||index==cheats::Reset?White:Muted);
        if(index==cheats::Reset)continue;
        label(pixels,402,y,available?((state&(1u<<index))?"ON":"OFF"):"LOCKED",2,available?((state&(1u<<index))?Gold:White):Muted);
    }
    rect(pixels,16,319,480,1,0xff69616d);
    label(pixels,20,330,"STICK SELECT  SHOOT TOGGLE  RELOAD CLOSE",2,White);
    label(pixels,20,355,"CHEATED SAVES BLOCKED UNTIL RESTART",2,Gold);
}
}
