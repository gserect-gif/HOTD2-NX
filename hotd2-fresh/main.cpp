#include <switch.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <exception>
#include <memory>
#include <stdexcept>

#include "renderer.hpp"
#include "controls.hpp"
#include "vmu.hpp"
#include "cheats.hpp"
#include "touch.hpp"
#include "dream/runtime/aica/aica.h"
#include "dream/runtime/gdrom/disc.h"
#include "dream/runtime/hle/bios.h"
#include "dream/runtime/holly/g2dma.h"
#include "dream/runtime/holly/sysblock.h"
#include "dream/runtime/maple/maple.h"
#include "dream/runtime/sh4/dmac.h"
#include "dream/runtime/system.h"

namespace {
constexpr char Game[]="sdmc:/switch/Hotd2/game/House of the Dead 2, The (USA).gdi";
constexpr char Log[]="sdmc:/switch/Hotd2/hotd2.log";
constexpr std::uint32_t Entry=0x8c010000, BootLba=548603, BootBytes=812268;
struct ExitGame {};
struct Stereo { std::int16_t left,right; };

// Read-only clock diagnostics help distinguish slow game work from a
// different console power profile; the port never changes clock settings.
void logClockRates(FILE* log){
    if(!log)return;
    std::array<u32,3> rates{};
    if(hosversionAtLeast(8,0,0)){
        if(R_SUCCEEDED(clkrstInitialize())){
            constexpr std::array modules{PcvModuleId_CpuBus,PcvModuleId_GPU,PcvModuleId_EMC};
            for(unsigned i=0;i<modules.size();++i){
                ClkrstSession session{};
                if(R_SUCCEEDED(clkrstOpenSession(&session,modules[i],3))){
                    clkrstGetClockRate(&session,&rates[i]);
                    clkrstCloseSession(&session);
                }
            }
            clkrstExit();
        }
    }
    std::fprintf(log,"clock_hz cpu=%u gpu=%u mem=%u\n",rates[0],rates[1],rates[2]);
}

// A single-producer, single-consumer stereo queue. The AICA clock remains at
// 44.1 kHz; interpolation feeds Horizon's fixed 48 kHz output.
class Sound {
public:
    void push(std::int16_t l,std::int16_t r) {
        const auto w=write_.load(std::memory_order_relaxed);
        if(w-read_.load(std::memory_order_acquire)>=Capacity){++dropped_;return;}
        samples_[w&(Capacity-1)]={l,r};write_.store(w+1,std::memory_order_release);
    }
    std::uint64_t available() const { return write_.load(std::memory_order_acquire)-read_.load(std::memory_order_acquire); }
    bool start() {
        if(R_FAILED(audoutInitialize()))return false;initialized_=true;
        if(audoutGetSampleRate()!=48000||audoutGetChannelCount()!=2||audoutGetPcmFormat()!=PcmFormat_Int16)return false;
        for(auto& slot:slots_){slot.buffer=std::aligned_alloc(4096,4096);if(!slot.buffer)return false;slot.buffer_size=4096;slot.data_size=Frames*sizeof(Stereo);}
        return true;
    }
    void update() {
        service();
    }
    ~Sound(){
        if(initialized_){if(started_)audoutStopAudioOut();audoutExit();}
        for(auto& slot:slots_)std::free(slot.buffer);
    }
    std::uint64_t underflows()const{return underruns_.load();}
    std::uint64_t dropped()const{return dropped_.load();}
    std::uint64_t recoveries()const{return recoveries_.load();}
    std::uint64_t trimmed()const{return trimmed_.load();}
    std::uint64_t deviceErrors()const{return deviceErrors_.load();}
    unsigned tempoPermille()const{return tempoPermille_.load();}
private:
    static constexpr unsigned Capacity=16384,Frames=720;
    static constexpr unsigned StartupSamples=4410,RecoverySamples=2646,FadeSamples=192;
    static constexpr unsigned TargetSamples=2646,MaximumSamples=6615;
    static constexpr unsigned Grain=441,Search=132;
    enum class SlotState { Empty, Ready, Queued };
    void service(){
        if(!initialized_)return;
        if(started_){
            for(unsigned i=0;i<slots_.size();++i){
                AudioOutBuffer* released=nullptr;u32 count=0;
                if(R_FAILED(audoutGetReleasedAudioOutBuffer(&released,&count))){++deviceErrors_;break;}
                if(!count||!released)break;
                for(unsigned j=0;j<slots_.size();++j)if(&slots_[j]==released){slotStates_[j]=SlotState::Empty;break;}
            }
        }else if(available()<StartupSamples&&std::all_of(slotStates_.begin(),slotStates_.end(),[](auto s){return s==SlotState::Empty;}))return;
        const auto submit=[&](unsigned i){
            if(R_FAILED(audoutAppendAudioOutBuffer(&slots_[i]))){++deviceErrors_;return false;}
            slotStates_[i]=SlotState::Queued;
            return true;
        };
        // Retry a filled buffer first so a temporary output error cannot
        // reorder the audio stream or discard a chunk of it.
        for(unsigned i=0;i<slots_.size();++i)if(slotStates_[i]==SlotState::Ready&&!submit(i))return;
        for(unsigned i=0;i<slots_.size();++i){
            if(slotStates_[i]!=SlotState::Empty)continue;
            fill(slots_[i]);slotStates_[i]=SlotState::Ready;
            if(!submit(i))return;
        }
        if(!started_&&std::all_of(slotStates_.begin(),slotStates_.end(),[](auto s){return s==SlotState::Queued;})){
            if(R_SUCCEEDED(audoutStartAudioOut()))started_=true;else ++deviceErrors_;
        }
    }
    Stereo sampleAt(std::uint64_t index)const{return samples_[index&(Capacity-1)];}
    void resetStretch(){grainIndex_=Grain;tailValid_=false;}
    // Waveform-similarity overlap/add. The output remains on the AICA's
    // original pitch clock, while the input hop follows the guest speed.
    bool makeGrain(){
        const auto read=read_.load(std::memory_order_relaxed);
        const auto queued=write_.load(std::memory_order_acquire)-read;
        if(queued<2*Grain)return false;
        const unsigned hop=static_cast<unsigned>((playbackRate_*Grain+22050)/44100);
        unsigned offset=0;
        if(tailValid_&&hop!=Grain){
            const unsigned limit=static_cast<unsigned>(std::min<std::uint64_t>(Search,queued-2*Grain));
            std::uint64_t best=~std::uint64_t{0};
            for(unsigned candidate=0;candidate<=limit;candidate+=4){
                std::uint64_t score=candidate*40;
                for(unsigned i=0;i<Grain;i+=4){
                    const auto s=sampleAt(read+candidate+i);
                    score+=std::abs(int(tail_[i].left)-s.left)+std::abs(int(tail_[i].right)-s.right);
                }
                if(score<best){best=score;offset=candidate;}
            }
        }
        for(unsigned i=0;i<Grain;++i){
            const auto s=sampleAt(read+offset+i);
            if(tailValid_){
                auto mix=[&](int a,int b){return std::int16_t((a*int(Grain-i)+b*int(i))/int(Grain));};
                grain_[i]={mix(tail_[i].left,s.left),mix(tail_[i].right,s.right)};
            }else grain_[i]=s;
            tail_[i]=sampleAt(read+offset+Grain+i);
        }
        read_.store(read+hop,std::memory_order_release);grainIndex_=0;tailValid_=true;return true;
    }
    bool pop(Stereo& sample){
        if(grainIndex_==Grain&&!makeGrain())return false;
        sample=grain_[grainIndex_++];return true;
    }
    void updateTempo(){
        const auto now=armGetSystemTick();const auto written=write_.load(std::memory_order_acquire);
        if(!measurementTick_){measurementTick_=now;measurementSamples_=written;}
        const auto duration=armTicksToNs(now-measurementTick_);
        if(duration>=80000000){
            if(duration<=500000000){
                const auto measured=static_cast<int>(std::min<std::uint64_t>(60000,(written-measurementSamples_)*1000000000ull/duration));
                estimatedRate_=(estimatedRate_*2+std::clamp(measured,25000,50000))/3;
            }else estimatedRate_=44100;
            measurementTick_=now;measurementSamples_=written;
        }
        const int depth=static_cast<int>(available());
        int target=44100+std::clamp((depth-int(TargetSamples))/4,-700,700);
        if(depth<1800||estimatedRate_<43000)target=std::min(target,estimatedRate_+(depth-int(TargetSamples))*3);
        if(depth<1250)target=std::min(target,27000+std::max(0,depth-int(2*Grain))*25);
        target=std::clamp(target,27000,45000);
        if(std::abs(target-44100)<250)target=44100;
        playbackRate_+=std::clamp(target-playbackRate_,-1800,600);
        tempoPermille_.store(static_cast<unsigned>(playbackRate_*1000/44100),std::memory_order_relaxed);
    }
    static Stereo gain(Stereo s,unsigned level){return {std::int16_t(int(s.left)*int(level)/int(FadeSamples)),std::int16_t(int(s.right)*int(level)/int(FadeSamples))};}
    void fill(AudioOutBuffer& buffer){
        auto* out=static_cast<Stereo*>(buffer.buffer);
        // Catch-up bursts must not turn into permanently delayed sound.
        // Let the consumer discard old samples and crossfade into live audio.
        const auto queued=available();
        if(started_&&queued>MaximumSamples){
            const auto skip=queued-MaximumSamples;
            read_.fetch_add(skip,std::memory_order_release);trimmed_+=skip;
            crossfadeFrom_=last_;crossfade_=FadeSamples;
            haveCurrent_=haveNext_=false;phase_=0;resetStretch();
        }
        if(started_)updateTempo();
        for(unsigned i=0;i<Frames;++i){
            if(rebuffering_&&fadeOut_==0&&available()>=RecoverySamples){
                rebuffering_=false;fadeIn_=0;phase_=0;
            }
            if(!rebuffering_){
                if(!haveCurrent_)haveCurrent_=pop(current_);
                if(!haveNext_)haveNext_=pop(next_);
                if(!haveCurrent_||!haveNext_){
                    rebuffering_=true;fadeOut_=FadeSamples;haveCurrent_=haveNext_=false;resetStretch();++recoveries_;
                }
            }
            if(rebuffering_){
                if(fadeOut_)--fadeOut_;
                out[i]=gain(last_,fadeOut_);++underruns_;continue;
            }
            auto mix=[&](int a,int b){return std::int16_t(a+(static_cast<std::int64_t>(b)-a)*phase_/48000);};
            Stereo sample{mix(current_.left,next_.left),mix(current_.right,next_.right)};
            if(fadeIn_<FadeSamples)++fadeIn_;
            sample=gain(sample,fadeIn_);
            if(crossfade_){
                auto blend=[&](int a,int b){return std::int16_t((a*int(crossfade_)+b*int(FadeSamples-crossfade_))/int(FadeSamples));};
                sample={blend(crossfadeFrom_.left,sample.left),blend(crossfadeFrom_.right,sample.right)};--crossfade_;
            }
            last_=out[i]=sample;
            phase_+=44100;
            if(phase_>=48000){phase_-=48000;current_=next_;haveNext_=false;}
        }
    }
    std::array<Stereo,Capacity> samples_{};std::array<AudioOutBuffer,4> slots_{};
    std::array<SlotState,4> slotStates_{};
    std::atomic<std::uint64_t> write_{0},read_{0},dropped_{0},underruns_{0},recoveries_{0},trimmed_{0};
    std::atomic<std::uint64_t> deviceErrors_{0};
    std::atomic<unsigned> tempoPermille_{1000};
    std::array<Stereo,Grain> grain_{},tail_{};
    unsigned grainIndex_=Grain;bool tailValid_=false;
    std::uint64_t measurementTick_=0,measurementSamples_=0;int estimatedRate_=44100;

    Stereo current_{},next_{},last_{},crossfadeFrom_{};int phase_=0,playbackRate_=44100;unsigned fadeOut_=0,fadeIn_=0,crossfade_=0;
    bool haveCurrent_=false,haveNext_=false,initialized_=false,started_=false,rebuffering_=false;
};

// Keep immutable render jobs on the graphics core. Every slot retains its
// previous VRAM image and copies only pages written since that image.
class Graphics {
    static constexpr unsigned QueueSize=3;
    static constexpr unsigned VramSize=dream::mem::DcMemory::kVramSize;
    static constexpr unsigned PageSize=dream::mem::DcMemory::kVramPageSize;
    struct Job {
        bool render=false,snapshot=false;
        unsigned menu=0;
        std::uint64_t epoch=0;
        std::array<std::uint32_t,0x2000/4> regs{};
        std::array<std::uint64_t,VramSize/PageSize> pages{};
        std::vector<std::uint8_t> vram;
        std::vector<std::uint32_t> words;
    };
    struct Lock {
        Mutex& mutex;
        explicit Lock(Mutex& m):mutex(m){mutexLock(&mutex);}
        ~Lock(){mutexUnlock(&mutex);}
    };
public:
    Graphics(){
        mutexInit(&mutex_);condvarInit(&changed_);
        if(R_FAILED(threadCreate(&thread_,entry,this,nullptr,4*1024*1024,0x2b,2))){fallback_=std::make_unique<Renderer>();return;}
        if(R_FAILED(threadStart(&thread_))){threadClose(&thread_);fallback_=std::make_unique<Renderer>();return;}
        threaded_=true;
        {
            Lock lock(mutex_);
            while(!ready_&&!failure_)condvarWait(&changed_,&mutex_);
        }
        if(failure_){threadWaitForExit(&thread_);threadClose(&thread_);threaded_=false;failure_=nullptr;fallback_=std::make_unique<Renderer>();}
    }
    ~Graphics(){
        if(!threaded_)return;
        {Lock lock(mutex_);stopping_=true;condvarWakeAll(&changed_);}
        threadWaitForExit(&thread_);threadClose(&thread_);
    }
    void render(dream::pvr::Core& core,dream::mem::DcMemory& memory,const std::vector<std::uint32_t>& words){
        const bool rtt=(core.reg(0x60)&0x01000000u)!=0;
        if(fallback_){
            const auto begin=armGetSystemTick();
            fallback_->render(core.reg_block(),memory.vram(),words,memory.vram_page_epochs().data(),memory.vram_epoch());
            renderNs_+=armTicksToNs(armGetSystemTick()-begin);
            memory.begin_vram_epoch();if(rtt)memory.invalidate_vram();return;
        }
        Lock lock(mutex_);Job& job=reserve();job.render=true;job.snapshot=true;
        capture(job,core,memory);job.words=words;++renders_;enqueue();memory.begin_vram_epoch();
        if(rtt){
            while(pending_&&!failure_)condvarWait(&changed_,&mutex_);
            check();std::memcpy(memory.vram(),job.vram.data(),VramSize);memory.invalidate_vram();
        }
    }
    void present(dream::pvr::Core& core,dream::mem::DcMemory& memory,unsigned menu=0){
        if(fallback_){
            const auto begin=armGetSystemTick();if(fallback_->present(core.reg_block(),memory.vram(),menu))++presented_;
            presentNs_+=armTicksToNs(armGetSystemTick()-begin);lastError_=fallback_->lastError();return;
        }
        Lock lock(mutex_);check();
        if(renders_&&scheduledPresent_==renders_&&scheduledMenu_==menu)return;
        Job& job=reserve();job.render=false;job.snapshot=renders_==0;job.menu=menu;
        if(job.snapshot){capture(job,core,memory);memory.begin_vram_epoch();}
        scheduledPresent_=renders_;scheduledMenu_=menu;enqueue();
    }
    std::uint64_t renderMs()const{return renderNs_.load()/1000000;}
    std::uint64_t presentMs()const{return presentNs_.load()/1000000;}
    std::uint64_t presented()const{return presented_.load();}
    std::uint64_t waitMs()const{return waitNs_/1000000;}
    std::uint64_t copiedBytes()const{return copiedBytes_;}
    bool threaded()const{return threaded_;}
    GLenum lastError()const{return lastError_.load();}
    std::uint64_t touchViewport()const{return fallback_?fallback_->touchViewport():touchViewport_.load(std::memory_order_acquire);}
private:
    void check(){if(failure_)std::rethrow_exception(failure_);}
    Job& reserve(){
        const auto begin=armGetSystemTick();while(pending_==QueueSize&&!failure_)condvarWait(&changed_,&mutex_);
        waitNs_+=armTicksToNs(armGetSystemTick()-begin);check();return jobs_[tail_];
    }
    void enqueue(){tail_=(tail_+1)%QueueSize;++pending_;condvarWakeAll(&changed_);}
    void capture(Job& job,dream::pvr::Core& core,dream::mem::DcMemory& memory){
        std::memcpy(job.regs.data(),core.reg_block(),sizeof job.regs);job.epoch=memory.vram_epoch();
        const auto& pages=memory.vram_page_epochs();
        if(job.vram.empty()){
            job.vram.resize(VramSize);std::memcpy(job.vram.data(),memory.vram(),VramSize);copiedBytes_+=VramSize;
        }else{
            for(unsigned i=0;i<pages.size();){
                if(job.pages[i]==pages[i]){++i;continue;}
                const unsigned first=i;while(i<pages.size()&&job.pages[i]!=pages[i])++i;
                const auto bytes=(i-first)*PageSize;std::memcpy(job.vram.data()+first*PageSize,memory.vram()+first*PageSize,bytes);copiedBytes_+=bytes;
            }
        }
        job.pages=pages;
    }
    static void entry(void* arg){static_cast<Graphics*>(arg)->run();}
    void run(){
        try{
            Renderer renderer;
            {Lock lock(mutex_);ready_=true;condvarWakeAll(&changed_);}
            for(;;){
                Job* job=nullptr;
                {Lock lock(mutex_);while(!pending_&&!stopping_)condvarWait(&changed_,&mutex_);if(stopping_)break;job=&jobs_[head_];}
                const auto begin=armGetSystemTick();
                if(job->render){renderer.render(job->regs.data(),job->vram.data(),job->words,job->pages.data(),job->epoch);renderNs_+=armTicksToNs(armGetSystemTick()-begin);}
                else {if(renderer.present(job->snapshot?job->regs.data():nullptr,job->snapshot?job->vram.data():nullptr,job->menu))++presented_;presentNs_+=armTicksToNs(armGetSystemTick()-begin);lastError_=renderer.lastError();touchViewport_=renderer.touchViewport();}
                {Lock lock(mutex_);head_=(head_+1)%QueueSize;--pending_;condvarWakeAll(&changed_);}
            }
        }catch(...){Lock lock(mutex_);failure_=std::current_exception();condvarWakeAll(&changed_);}
    }
    std::array<Job,QueueSize> jobs_{};
    Thread thread_{};Mutex mutex_{};CondVar changed_{};
    unsigned head_=0,tail_=0,pending_=0;
    bool threaded_=false,ready_=false,stopping_=false;
    std::exception_ptr failure_;std::unique_ptr<Renderer> fallback_;
    std::uint64_t renders_=0,scheduledPresent_=0,waitNs_=0,copiedBytes_=0;
    unsigned scheduledMenu_=0;
    std::atomic<std::uint64_t> renderNs_{0},presentNs_{0},presented_{0};std::atomic<GLenum> lastError_{GL_NO_ERROR};
    std::atomic<std::uint64_t> touchViewport_{0};
};
struct Shared {
    Sound sound;
    std::atomic<bool> exit{false},finished{false};
    std::array<PlayerInput,2> players{};
    std::atomic<unsigned> cheatMenu{0};
    std::atomic<std::uint32_t> touchTap{0};
};
void load(dream::gdrom::Disc& disc,dream::mem::DcMemory& memory){std::array<std::uint8_t,2048> sector{};auto* dest=memory.ram()+0x10000;std::uint32_t crc=0xffffffff;for(unsigned pos=0;pos<BootBytes;pos+=sector.size()){if(!disc.read_user(BootLba+pos/sector.size(),sector.data()))throw std::runtime_error("Original game executable cannot be read");unsigned count=std::min<unsigned>(sector.size(),BootBytes-pos);std::memcpy(dest+pos,sector.data(),count);for(unsigned j=0;j<count;++j){crc^=sector[j];for(int b=0;b<8;++b)crc=(crc>>1)^(0xedb88320u&-(crc&1));}}if(~crc!=0x387bae6b)throw std::runtime_error("This build requires the USA V1.001 disc image");}

class Serial final:public dream::mem::MmioHandler{public:std::uint32_t read(std::uint32_t addr,unsigned)override{return (addr&0xff)==0x10?0x60:0;}void write(std::uint32_t,std::uint32_t,unsigned)override{}};
void game(void* arg){auto& shared=*static_cast<Shared*>(arg);FILE* log=std::fopen(Log,"w");if(log){std::fputs("HOTD2 1.1.0 startup\n",log);logClockRates(log);std::fflush(log);}try{
    std::string error;auto disc=dream::gdrom::open_disc(Game,error);if(!disc)throw std::runtime_error(error);
    auto instance=std::make_unique<dream::System>();auto& sys=*instance;
    dream::hle::Bios bios(sys);bios.attach_disc(disc.get());sys.install();bios.setup_boot(Entry);load(*disc,sys.memory);if(log){std::fputs("Game executable loaded\n",log);std::fflush(log);}
    dream::pvr::Core pvr(sys.sched,sys.holly,sys.spg,sys.memory);dream::sh4::Dmac dmac(sys.memory);dream::holly::SysBlock sb(dmac,sys.holly,sys.memory,pvr);dream::holly::G2Dma g2(sys.sched,sys.holly,sys.memory);
    sys.memory.map_mmio(dream::pvr::Core::kRegBase,dream::pvr::Core::kRegEnd,&pvr);sys.memory.map_mmio(dream::pvr::Core::kFifoBase,dream::pvr::Core::kFifoEnd,&pvr);
    sys.memory.map_p4(dream::sh4::Dmac::kBase,dream::sh4::Dmac::kEnd,&dmac);sys.memory.map_mmio(dream::holly::SysBlock::kBase,dream::holly::SysBlock::kEnd,&sb);sys.memory.map_mmio(dream::holly::G2Dma::kBase,dream::holly::G2Dma::kEnd,&g2);
    dream::mem::RegisterFile g1(0x005f7400,64),pdma(0x005f7c00,64),triggers(0x005f6940,8),bsc(0xff800000,20),ubc(0xff200000,9),cpg(0xffc00000,4),rtc(0xffc80000,16);dream::mem::NullRegion cache;Serial serial;
    sys.memory.map_mmio(0x005f7400,0x005f7500,&g1);sys.memory.map_mmio(0x005f7c00,0x005f7d00,&pdma);sys.memory.map_mmio(0x005f6940,0x005f6960,&triggers);sys.memory.map_p4(0xf0000000,0xf6000000,&cache);sys.memory.map_p4(0xff800000,0xff800050,&bsc);sys.memory.map_p4(0xff200000,0xff200024,&ubc);sys.memory.map_p4(0xffc00000,0xffc00010,&cpg);sys.memory.map_p4(0xffc80000,0xffc80040,&rtc);sys.memory.map_p4(0xffe80000,0xffe80028,&serial);
    dream::maple::Bus maple(sys.sched,sys.holly,sys.memory);auto pad=std::make_unique<dream::maple::Controller>();auto* first=pad.get();maple.attach(0,std::move(pad));dream::maple::Controller* second=nullptr;
    auto card=std::make_unique<PersistentVmu>(log);
    auto* vmu=card.get();
    maple.attach_expansion(0,0,std::move(card));
    cheats::Gameplay cheatGameplay;
    unsigned appliedCheats=0;
    if(shared.players[1].connected()){auto p=std::make_unique<dream::maple::Controller>();second=p.get();maple.attach(1,std::move(p));}
    sys.memory.map_mmio(dream::maple::Bus::kBase,dream::maple::Bus::kEnd,&maple);
    dream::aica::Aica aica(sys.sched,sys.holly,sys.memory);sys.memory.map_mmio(dream::aica::Aica::kRegBase,dream::aica::Aica::kRegEnd,&aica);aica.on_sample=[&](auto l,auto r){shared.sound.push(l,r);};

    Graphics renderer;if(log){std::fputs("GPU initialized\n",log);std::fflush(log);}pvr.on_render=[&](const auto& words){renderer.render(pvr,sys.memory,words);if(log&&pvr.renders==1){std::fputs("First game frame rendered\n",log);std::fflush(log);}};
    const auto started=armGetSystemTick();std::uint64_t logged=0,lastFrame=0,lateFrames=0,worstFrame=0,paceShift=0;
    sys.spg.on_vblank_out=[&]{
        if(shared.exit.load())throw ExitGame{};
        vmu->update();
        auto menu=shared.cheatMenu.load(std::memory_order_acquire);
        if(menu&cheats::Open){
            const auto pauseStart=armGetSystemTick();
            do{
                if(shared.exit.load())throw ExitGame{};
                renderer.present(pvr,sys.memory,menu);
                vmu->update();
                svcSleepThread(8000000);
                menu=shared.cheatMenu.load(std::memory_order_acquire);
            }while(menu&cheats::Open);
            paceShift+=armTicksToNs(armGetSystemTick()-pauseStart);
        }
        const auto requested=menu&cheats::Available;
        if(requested!=appliedCheats&&(!requested||vmu->protectProgress())){
            appliedCheats=requested;
            if(log)std::fprintf(log,"cheats=0x%x\n",appliedCheats);
        }
        cheatGameplay.update(sys.memory.ram(),appliedCheats);
        first->state=shared.players[0].take();const bool connected=shared.players[1].connected();
        const auto tap=shared.touchTap.exchange(0,std::memory_order_acq_rel);
        touch::apply(sys.memory.ram(),tap,renderer.touchViewport(),first->state);
        if(connected&&!second){auto p=std::make_unique<dream::maple::Controller>();second=p.get();maple.attach(1,std::move(p));if(log)std::fputs("Player 2 connected\n",log);}
        else if(!connected&&second){maple.attach(1,nullptr);second=nullptr;if(log)std::fputs("Player 2 disconnected\n",log);}
        if(second)second->state=shared.players[1].take();maple.vblank();
        renderer.present(pvr,sys.memory,menu);
        const auto guest=sys.ctx.cycles*5;
        auto elapsed=armTicksToNs(armGetSystemTick()-started);
        // Avoid replaying seconds of game time at high speed after a slow
        // scene. Keep only one frame of catch-up in the presentation clock.
        auto deadline=guest+paceShift;
        if(elapsed>deadline+50000000){paceShift+=elapsed-deadline-16666667;deadline=guest+paceShift;}
        if(deadline>elapsed){
            // When a previous stall shifted the deadline, reclaim at most two
            // milliseconds per frame while audio needs a little more reserve.
            if(paceShift&&shared.sound.available()<1800){
                const auto reclaim=std::min({paceShift,deadline-elapsed,std::uint64_t{2000000}});
                paceShift-=reclaim;deadline-=reclaim;
            }
            if(deadline>elapsed)svcSleepThread(deadline-elapsed);
        }
        elapsed=armTicksToNs(armGetSystemTick()-started);
        if(lastFrame){const auto duration=elapsed-lastFrame;worstFrame=std::max(worstFrame,duration);if(duration>20000000)++lateFrames;}
        lastFrame=elapsed;
        if(log&&sys.spg.frames()>=logged+240){
            logged=sys.spg.frames();
            std::fprintf(log,"frames=%llu guest_ms=%llu wall_ms=%llu renders=%llu presented=%llu late_frames=%llu worst_frame_ms=%llu sound_underflows=%llu sound_recoveries=%llu sound_dropped=%llu sound_queued=%llu sound_trimmed=%llu audio_errors=%llu audio_tempo_per_mille=%u render_ms=%llu present_ms=%llu interpreter_runs=%llu interpreted_ops=%llu aica_samples=%llu arm_ops=%llu graphics_threaded=%d graphics_wait_ms=%llu vram_copied_bytes=%llu p1=%d p2=%d gyro1=%d gyro2=%d gl_error=0x%x\n",
                (unsigned long long)logged,(unsigned long long)(guest/1000000),(unsigned long long)(elapsed/1000000),(unsigned long long)pvr.renders,(unsigned long long)renderer.presented(),(unsigned long long)lateFrames,(unsigned long long)(worstFrame/1000000),
                (unsigned long long)shared.sound.underflows(),(unsigned long long)shared.sound.recoveries(),(unsigned long long)shared.sound.dropped(),(unsigned long long)shared.sound.available(),(unsigned long long)shared.sound.trimmed(),(unsigned long long)shared.sound.deviceErrors(),shared.sound.tempoPermille(),
                (unsigned long long)renderer.renderMs(),(unsigned long long)renderer.presentMs(),(unsigned long long)sys.interpreter_runs,(unsigned long long)sys.interpreted_instructions,(unsigned long long)aica.samples,(unsigned long long)aica.arm.instructions,
                renderer.threaded(),(unsigned long long)renderer.waitMs(),(unsigned long long)renderer.copiedBytes(),shared.players[0].connected(),shared.players[1].connected(),shared.players[0].gyroActive(),shared.players[1].gyroActive(),renderer.lastError());
            std::fprintf(log,"aica_profile arm_idle_ops=%llu measured_samples=%llu arm_estimated_ms=%llu mixer_estimated_ms=%llu active_voices=%u\n",
                (unsigned long long)aica.arm.idle_instructions,(unsigned long long)aica.profile_samples,
                (unsigned long long)(armTicksToNs(aica.arm_profile_ticks)*127/1000000),
                (unsigned long long)(armTicksToNs(aica.mixer_profile_ticks)*127/1000000),aica.mixer.active_channels());
            if(logged%960==0)logClockRates(log);
            std::fflush(log);
        }
    };
    if(log){std::fputs("Entering game\n",log);std::fflush(log);}
    dream::sh4::run_guest(sys.ctx,sys.memory,Entry);
}catch(const ExitGame&){}catch(const std::exception& e){if(log){std::fprintf(log,"Game runtime error: %s\n",e.what());std::fflush(log);}}catch(...){if(log)std::fputs("Unknown runtime error\n",log);}if(log)std::fclose(log);shared.finished=true;}
}

int main(){
    auto shared=std::make_unique<Shared>();
    if(!shared->sound.start())return 1;
    SwitchControls controls(shared->players,shared->cheatMenu,shared->touchTap);controls.poll();
    Thread thread{};
    if(R_FAILED(threadCreate(&thread,game,shared.get(),nullptr,32*1024*1024,0x2b,1)))return 1;
    if(R_FAILED(threadStart(&thread))){threadClose(&thread);return 1;}
    while(appletMainLoop()&&!shared->finished.load()){
        if(controls.poll())break;
        shared->sound.update();svcSleepThread(4000000);
    }
    shared->exit=true;threadWaitForExit(&thread);threadClose(&thread);return 0;
}
