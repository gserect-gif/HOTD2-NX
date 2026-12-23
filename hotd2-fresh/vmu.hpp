#pragma once

#include <cstdio>
#include <cstring>
#include <filesystem>
#include <memory>
#include <string>
#include <switch.h>
#include "dream/runtime/maple/maple.h"

// The guest uses its original Maple save/load functions. Keep the complete
// virtual card in RAM so an SD write is not required for every Maple packet.
class PersistentVmu final : public dream::maple::Device {
public:
    explicit PersistentVmu(FILE* log) : log_(log) {
        if (loadValid(primary_,card_)) {
            primaryValid_ = true;
            report("VMU loaded");
        } else {
            if (loadValid(temp_,card_)) {
                report("VMU recovered from interrupted write");
            } else if (loadValid(backup_,card_)) {
                report("VMU recovered from backup");
            } else {
                card_.format();
                report("VMU formatted");
            }
            dirty_ = true;
        }
        card_.set_deferred_save(true);
        dream::maple::MemoryCard backup;
        const bool backupValid=loadValid(backup_,backup);
        if(!backupValid)preserveCorrupt(backup_);
        flush();
        if(primaryValid_){
            if(!loadValid(backup_,backup))refreshBackup();
        }
    }

    ~PersistentVmu() override { flush(); }

    std::uint32_t functions() const noexcept override { return card_.functions(); }

    dream::maple::Reply handle(std::uint8_t command, const std::uint32_t* args,
                               std::size_t nwords, dream::maple::Payload& out) override {
        const auto before = card_.block_writes;
        const auto reply = card_.handle(command, args, nwords, out);
        if (!isolated_ && card_.block_writes != before) {
            dirty_ = true;
            lastWrite_ = armGetSystemTick();
            const auto request = __builtin_bswap32(args[1]);
            const auto block = request & 0xffff;
            const auto phase = (request >> 16) & 0xff;
            phases_[block] |= 1u << phase;
            if (phases_[block] == 15) phases_[block] = 0;
        }
        return reply;
    }

    void update() {
        if (dirty_ && armTicksToNs(armGetSystemTick() - lastWrite_) >= 1000000000ull)
            flush();
    }

    // Isolate every subsequent guest save after cheats have been applied.
    // This includes records written after the cheat menu has been disabled.
    bool protectProgress() {
        if (isolated_) return true;
        flush();
        if (dirty_) return false;
        isolated_ = true;
        report("VMU isolated for cheated session");
        return true;
    }

private:
    static bool loadValid(const std::string& path,dream::maple::MemoryCard& card) {
        return card.load(path)==dream::maple::CardStatus::Ok&&validImage(card);
    }

    static bool validImage(const dream::maple::MemoryCard& card) {
        if (!card.formatted())
            return false;
        const auto& bytes = card.image();
        const auto u16=[](const std::uint8_t* p){
            return unsigned(p[0])|(unsigned(p[1])<<8);
        };
        const auto* root = bytes.data() + 255 * 512 + 0x40;
        if(u16(root)!=255||u16(root+4)!=255||u16(root+6)!=254||
           u16(root+8)!=1||u16(root+10)!=253||u16(root+12)!=13)return false;
        const auto* fat=bytes.data()+254*512;
        if(u16(fat+254*2)!=0xfffa||u16(fat+255*2)!=0xfffa)return false;
        for(unsigned block=241;block<=253;++block){
            if(u16(fat+block*2)!=(block==241?0xfffa: block-1))return false;
        }
        // Check the original HOTD2 VMS package, including its standard
        // CRC16. A correct blank card has no directory entry yet.
        for(unsigned block=241;block<=253;++block){
            for(unsigned offset=0;offset<512;offset+=32){
                const auto* entry=bytes.data()+block*512+offset;
                if(!entry[0]||std::memcmp(entry+4,"HOD2DC_U.SYS",12)!=0)continue;
                const unsigned blocks=u16(entry+24);
                if(entry[0]!=0x33||!blocks||blocks>200||u16(entry+26)!=0)return false;
                std::array<bool,200> used{};
                std::vector<std::uint8_t> package;
                package.reserve(blocks*512);
                unsigned next=u16(entry+2);
                for(unsigned i=0;i<blocks;++i){
                    if(next>=200||used[next])return false;
                    used[next]=true;
                    package.insert(package.end(),bytes.begin()+next*512,bytes.begin()+(next+1)*512);
                    next=u16(fat+next*2);
                }
                if(next!=0xfffa)return false;
                const auto* header=package.data();
                const unsigned icons=u16(header+64),eye=u16(header+68);
                constexpr std::array<unsigned,4> eyeBytes{0,8064,4544,2048};
                if(icons>3||eye>=eyeBytes.size())return false;
                const unsigned dataBytes=unsigned(header[72])|(unsigned(header[73])<<8)|
                    (unsigned(header[74])<<16)|(unsigned(header[75])<<24);
                const std::size_t length=128+icons*512+eyeBytes[eye]+std::size_t(dataBytes);
                if(length>package.size())return false;
                const auto expected=u16(header+70);
                package[70]=package[71]=0;
                unsigned crc=0;
                for(std::size_t i=0;i<length;++i){
                    crc^=unsigned(package[i])<<8;
                    for(unsigned bit=0;bit<8;++bit)crc=((crc<<1)^((crc&0x8000)?0x1021:0))&0xffff;
                }
                if(crc!=expected)return false;
            }
        }
        return true;
    }

    bool writeImage(const std::string& path) {
        FILE* file = std::fopen(path.c_str(), "wb");
        if (!file) return false;
        const auto& bytes = card_.image();
        const bool written = std::fwrite(bytes.data(), 1, bytes.size(), file) == bytes.size();
        const bool flushed = std::fflush(file) == 0;
        return std::fclose(file) == 0 && written && flushed;
    }

    bool preserveCorrupt(const std::string& path) {
        std::error_code error;
        if (!std::filesystem::exists(path, error)) return !error;
        for (unsigned index = 0; index < 1000; ++index) {
            const auto name = path + ".corrupt" + std::to_string(index);
            if (std::filesystem::exists(name, error)) continue;
            if (error) return false;
            std::filesystem::rename(path, name, error);
            return !error;
        }
        return false;
    }

    void refreshBackup(){
        const std::string staging=backup_+".tmp";
        if(!writeImage(staging)){report("VMU backup write failed");return;}
        std::error_code error;
        std::filesystem::remove(backup_,error);
        if(!error)std::filesystem::rename(staging,backup_,error);
        if(error)report("VMU backup replacement failed");
    }

    void flush() {
        if (!dirty_ || isolated_) return;
        for (auto phases : phases_) if (phases) return;
        lastWrite_ = armGetSystemTick();
        if (!validImage(card_)) {
            report("VMU save waiting for a complete valid image");
            return;
        }
        if (!writeImage(temp_)) {
            report("VMU write failed");
            return;
        }
        std::error_code error;
        if (primaryValid_) {
            // A complete replacement exists before rotating the previous image.
            std::filesystem::remove(backup_, error);
            if (!error) std::filesystem::rename(primary_, backup_, error);
            if (error) {
                report("VMU backup rotation failed");
                return;
            }
            primaryValid_ = false;
        } else if (!preserveCorrupt(primary_)) {
            report("VMU could not preserve damaged image");
            return;
        }
        std::filesystem::rename(temp_, primary_, error);
        if (error) {
            report("VMU replacement failed");
            return;
        }
        primaryValid_ = true;
        dirty_ = false;
        refreshBackup();
        report("VMU saved");
    }

    void report(const char* message) const {
        if (log_) {
            std::fprintf(log_, "%s\n", message);
            std::fflush(log_);
        }
    }

    FILE* log_;
    dream::maple::MemoryCard card_;
    std::array<std::uint8_t, dream::maple::MemoryCard::kBlocks> phases_{};
    const std::string primary_ = "sdmc:/switch/Hotd2/hotd2.vmu";
    const std::string backup_ = primary_ + ".bak";
    const std::string temp_ = primary_ + ".tmp";
    bool primaryValid_ = false;
    bool dirty_ = false;
    bool isolated_ = false;
    std::uint64_t lastWrite_ = 0;
};
