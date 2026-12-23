#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <cstring>

namespace cheats {
enum Option : unsigned {
    Hearts, Credits, Ammo, NoReload, OneShot, Bosses, Items, Modes, Reset, Count
};
constexpr unsigned bit(Option option) { return 1u << option; }
constexpr unsigned Available = (1u << Reset) - 1;
constexpr unsigned Open = 1u << 12;
constexpr unsigned SelectionShift = 16;
constexpr unsigned SelectionMask = 15u << SelectionShift;
constexpr unsigned Mask = (1u << Reset) - 1;
constexpr std::array<const char*,Count> Labels{
    "UNLIMITED HEARTS", "UNLIMITED CREDITS", "UNLIMITED AMMUNITION", "NO RELOAD REQUIRED",
    "ONE SHOT KILLS", "UNLOCK ALL BOSSES", "UNLOCK ALL ITEMS", "UNLOCK ALL MODES", "RESET ALL CHEATS"
};

// The USA v1.001 executable uses these player and original-mode structures.
// Addresses come from InterAct's published codes, decoded with DCCrypt's
// initial seed, and the player stride/reload setup in 0x0c0279a0.
class Gameplay {
public:
    void update(std::uint8_t* ram, unsigned mask) {
        if (!mask && !lastMask_) return;
        lastMask_=mask;
        const auto active = [&] (unsigned player) {
            const auto base = Player + player * Stride;
            return read<std::uint16_t>(ram, base + 2) == 5 &&
                   read<std::uint16_t>(ram, base + 8) > 0;
        };
        const auto mode = read<std::uint32_t>(ram, 0x278660);
        const auto original = read<std::uint32_t>(ram, 0x278690)==1;
        const bool playing = mode == 6 || mode == 12;
        for (unsigned player = 0; player < 2; ++player) {
            const auto base = Player + player * Stride;
            const auto config = Config + player * 20;
            if (playing && active(player)) {
                if (mask & bit(Hearts)) {
                    const auto maximum = read<std::uint16_t>(ram, base + 8);
                    if (maximum <= 99) write(ram, base + 6, std::max(std::uint16_t{3},maximum));
                }
                if ((mask & bit(NoReload)) || (!original && (mask & bit(Ammo)))) {
                    const auto capacity = ram[config + 8];
                    const auto rounds = read<std::uint16_t>(ram, base + 28);
                    const auto desired = std::uint16_t(capacity == 255 ? 6 : std::clamp(unsigned(capacity), 6u, 14u));
                    if (rounds < desired) write(ram, base + 28, desired);
                }
            }
            // The game's configuration byte 0xff selects its infinite clip.
            overrideField(ram, config + 8, std::uint8_t{255}, original && playing && active(player) && (mask & bit(Ammo)), ammo_[player]);
            // The original damage routine treats a negative multiplier as an
            // instant kill. Restore the previous multiplier when disabled.
            overrideField(ram, config + 12, std::uint32_t{0xbf800000}, playing && active(player) && (mask & bit(OneShot)), damage_[player]);
        }
        const auto joined=[&](unsigned player){
            const auto status=read<std::uint16_t>(ram,Player+player*Stride+2);
            return status==5||status==8;
        };
        if (playing && (mask & bit(Credits)) && (joined(0) || joined(1))) {
            const auto credits = read<std::uint32_t>(ram, 0x27a9bc);
            if (credits < 9) write(ram, 0x27a9bc, std::uint32_t{9});
            if(joined(1)&&read<std::uint32_t>(ram,0x27a9cc)!=1){
                const auto second=read<std::uint32_t>(ram,0x27a9c4);
                if(second<9)write(ram,0x27a9c4,std::uint32_t{9});
            }
        }
        // The original boot routine at 0x0c01b504 copies training, boss
        // and inventory counters from its save block into these live arrays.
        // Boss menu 0x0c42e782 admits the last two encounters when its
        // first eight entries have a nonzero completion count.
        progress(ram,0x278584,0x279bc7,8,1,(mask&(bit(Bosses)|bit(Modes)))!=0,bosses_);
        progress(ram,0x278f84,0x279bbd,10,1,(mask&bit(Modes))!=0,training_);
        // Options overlay 0x0c43347a unlocks Free Play when the three
        // authentic completion bits are set. Preserve unrelated bits.
        if(mask&bit(Modes)){
            if(!completionActive_)originalCompletion_=ram[0x279bf2]&7;
            completionActive_=true;
            ram[0x279bf2]|=7;
        }else if(completionActive_){
            ram[0x279bf2]=(ram[0x279bf2]&~7)|originalCompletion_;
            completionActive_=false;
        }
        progress(ram,Inventory,0x279bd1,33,99,(mask&bit(Items))!=0,items_);
    }

private:
    static constexpr unsigned Player = 0x27a5c8, Stride = 304;
    static constexpr unsigned Config = 0x27df88, Inventory = 0x27dfb0;
    template<class T> static T read(const std::uint8_t* ram, unsigned address) {
        T value;
        std::memcpy(&value,ram+address,sizeof value);
        return value;
    }
    template<class T> static void write(std::uint8_t* ram, unsigned address, T value) {
        std::memcpy(ram+address,&value,sizeof value);
    }
    template<class T> struct Override { T original{}; bool active=false; };
    template<class T> static void overrideField(std::uint8_t* ram, unsigned address, T value,
                                               bool enabled, Override<T>& state) {
        const auto current = read<T>(ram,address);
        if (enabled) {
            if (!state.active || current != value) state.original = current;
            state.active = true;
            write(ram,address,value);
        } else if (state.active) {
            if (current == value) write(ram,address,state.original);
            state.active = false;
        }
    }
    struct ProgressOverride {
        std::array<std::uint8_t,33> live{},saved{};
        bool active=false;
    };
    static void progress(std::uint8_t* ram,unsigned live,unsigned saved,unsigned count,
                         std::uint8_t minimum,bool enabled,ProgressOverride& state){
        if(enabled){
            if(!state.active){
                std::copy_n(ram+live,count,state.live.begin());
                std::copy_n(ram+saved,count,state.saved.begin());
                state.active=true;
            }
            for(unsigned i=0;i<count;++i){
                ram[live+i]=std::max(ram[live+i],minimum);
                ram[saved+i]=std::max(ram[saved+i],minimum);
            }
        }else if(state.active){
            std::copy_n(state.live.begin(),count,ram+live);
            std::copy_n(state.saved.begin(),count,ram+saved);
            state.active=false;
        }
    }
    std::array<Override<std::uint8_t>,2> ammo_{};
    std::array<Override<std::uint32_t>,2> damage_{};
    std::uint8_t originalCompletion_=0;
    bool completionActive_=false;
    ProgressOverride bosses_,training_,items_;
    unsigned lastMask_=0;
};
}
