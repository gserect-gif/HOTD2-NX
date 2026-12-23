#pragma once

#include <cstdint>
#include <cstring>
#include "dream/runtime/mem/dc_memory.h"

namespace dream::gen {

// The Switch executable always runs translated functions on DcMemory.
// Keep the common RAM access inline and retain the runtime's normal
// virtual bus path for devices, VRAM, sound RAM and diagnostic writes.
inline __attribute__((always_inline)) bool native_ram_address(std::uint32_t address) noexcept {
    return address<0xe0000000u&&(address&0x1c000000u)==0x0c000000u;
}

template<typename T>
inline __attribute__((always_inline)) T native_read(Memory& memory,std::uint32_t address){
    const auto offset=address&(mem::DcMemory::kRamSize-1);
    if(native_ram_address(address)&&offset<=mem::DcMemory::kRamSize-sizeof(T)){
        auto& dc=static_cast<mem::DcMemory&>(memory);
        T value;
        std::memcpy(&value,dc.ram()+offset,sizeof(T));
        return value;
    }
    if constexpr(sizeof(T)==1)return memory.read8(address);
    else if constexpr(sizeof(T)==2)return memory.read16(address);
    else if constexpr(sizeof(T)==4)return memory.read32(address);
    else return memory.read64(address);
}

template<typename T>
inline __attribute__((always_inline)) void native_write(Memory& memory,std::uint32_t address,T value){
    const auto offset=address&(mem::DcMemory::kRamSize-1);
    if(native_ram_address(address)&&offset<=mem::DcMemory::kRamSize-sizeof(T)){
        auto& dc=static_cast<mem::DcMemory&>(memory);
        if(!dc.journaling&&!dc.tracing_writes()){
            std::memcpy(dc.ram()+offset,&value,sizeof(T));
            return;
        }
    }
    if constexpr(sizeof(T)==1)memory.write8(address,value);
    else if constexpr(sizeof(T)==2)memory.write16(address,value);
    else if constexpr(sizeof(T)==4)memory.write32(address,value);
    else memory.write64(address,value);
}

} // namespace dream::gen
