#pragma once

#include <cstdint>
#include <cstring>
#include "dream/runtime/maple/maple.h"

namespace touch {
constexpr std::uint32_t Valid=1u<<31;
constexpr std::uint64_t viewport(unsigned x,unsigned y,unsigned width,unsigned height){
    return std::uint64_t(x)|(std::uint64_t(y)<<16)|(std::uint64_t(width)<<32)|(std::uint64_t(height)<<48);
}
template<class T> inline T read(const std::uint8_t* ram,unsigned address){
    T value;std::memcpy(&value,ram+address,sizeof value);return value;
}
template<class T> inline void write(std::uint8_t* ram,unsigned address,T value){
    std::memcpy(ram+address,&value,sizeof value);
}
inline bool apply(std::uint8_t* ram,std::uint32_t tap,std::uint64_t view,dream::maple::ControllerState& controller){
    if(!(tap&Valid))return false;
    const unsigned x=tap&0xffff,y=(tap>>16)&0x7fff;
    const unsigned left=view&0xffff,top=(view>>16)&0xffff,width=(view>>32)&0xffff,height=view>>48;
    if(!width||!height||x<left||x>=left+width||y<top||y>=top+height)return false;
    // The original player's shot routine at 0x0c025e98 requires this
    // gameplay-ready flag. The status and controller fields exclude menus,
    // unjoined players, gun calibration and other non-playing states.
    const auto mode=read<std::uint32_t>(ram,0x278660);
    const auto flags=read<std::uint32_t>(ram,0x278698);
    if((mode!=6&&mode!=12)||read<std::uint16_t>(ram,0x27a5ca)!=5||
       read<std::uint16_t>(ram,0x27a5ce)==0||ram[0x27a5c8+293]!=0||
       read<std::uint32_t>(ram,0x27a850)==0||(flags&0x34)||
       (flags&8&&ram[0x2786d0]==4)||read<std::int16_t>(ram,0x4c07bc)>0)
        return false;
    // The stick integration at 0x0c01db82 writes these exact coordinates
    // and clamps them to [-320,320] and [-240,240]. Y increases upwards.
    constexpr unsigned Sight=0x27b77c;
    const float sx=(float(x-left)+0.5f)*640.0f/width-320.0f;
    const float sy=240.0f-(float(y-top)+0.5f)*480.0f/height;
    write(ram,Sight+8,sx);write(ram,Sight+12,sy);
    write(ram,Sight+4,static_cast<std::int16_t>(sx));
    write(ram,Sight+6,static_cast<std::int16_t>(sy));
    // Keep the original shot/reload/hit routines and supply a regular
    // A press. Suppress motion only for the tap's input frame.
    controller.buttons&=~dream::maple::kA;
    controller.buttons|=dream::maple::kUp|dream::maple::kDown|dream::maple::kLeft|dream::maple::kRight;
    controller.joy_x=controller.joy_y=0x80;
    controller.ltrigger=0;
    return true;
}
}
