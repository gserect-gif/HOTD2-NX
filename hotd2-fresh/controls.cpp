#include "controls.hpp"
#include "cheats.hpp"
#include "touch.hpp"

#include <algorithm>
#include <cmath>

namespace {
using namespace dream::maple;
constexpr std::array<HidNpadIdType,3> Ids{HidNpadIdType_No1,HidNpadIdType_No2,HidNpadIdType_Handheld};
constexpr std::uint64_t Connected=1ull<<32;
constexpr std::uint64_t GyroActive=1ull<<33;
constexpr std::uint64_t CenterHeld=1ull<<34;

u32 controllerStyle(u32 styles){
    for(u32 style:{HidNpadStyleTag_NpadHandheld,HidNpadStyleTag_NpadFullKey,HidNpadStyleTag_NpadJoyDual,HidNpadStyleTag_NpadJoyLeft,HidNpadStyleTag_NpadJoyRight})
        if(styles&style)return style;
    return 0;
}

bool isSingle(u32 style){return style==HidNpadStyleTag_NpadJoyLeft||style==HidNpadStyleTag_NpadJoyRight;}

u64 startButton(u32 style){return style==HidNpadStyleTag_NpadJoyLeft?HidNpadButton_Minus:HidNpadButton_Plus;}
u64 stickButton(u32 style){
    if(style==HidNpadStyleTag_NpadJoyLeft)return HidNpadButton_StickL;
    if(style==HidNpadStyleTag_NpadJoyRight)return HidNpadButton_StickR;
    return HidNpadButton_StickL|HidNpadButton_StickR;
}

u64 centerButton(u32 style){return stickButton(style)|(isSingle(style)?0ull:std::uint64_t(HidNpadButton_L));}

std::uint16_t wireButtons(u64 keys,u32 style){
    std::uint16_t out=0;
    const auto set=[&](u64 bits,Button button){if(keys&bits)out|=button;};
    if(style==HidNpadStyleTag_NpadJoyLeft){
        set(HidNpadButton_ZL|HidNpadButton_LeftSR,kA);
        set(HidNpadButton_L|HidNpadButton_LeftSL,kB);
    }else if(style==HidNpadStyleTag_NpadJoyRight){
        set(HidNpadButton_A|HidNpadButton_ZR|HidNpadButton_RightSR,kA);
        set(HidNpadButton_B|HidNpadButton_R|HidNpadButton_RightSL,kB);
    }else{
        set(HidNpadButton_A|HidNpadButton_ZR,kA);
        set(HidNpadButton_B|HidNpadButton_ZL,kB);
    }
    set(HidNpadButton_X,kX);set(HidNpadButton_Y,kY);set(startButton(style),kStart);
    if(style!=HidNpadStyleTag_NpadJoyRight){
        set(HidNpadButton_Up,kUp);set(HidNpadButton_Down,kDown);
        set(HidNpadButton_Left,kLeft);set(HidNpadButton_Right,kRight);
    }
    return out;
}

float manualAxis(int value){
    constexpr int DeadZone=3932;
    value=std::clamp(value,-32767,32767);
    if(std::abs(value)<=DeadZone)return 0;
    return std::copysign(float(std::abs(value)-DeadZone)/float(32767-DeadZone),float(value));
}

std::uint8_t axisByte(float value){
    return static_cast<std::uint8_t>(std::lround((std::clamp(value,-1.0f,1.0f)+1.0f)*127.5f));
}

bool normalize(HidVector& vector){
    const float length=std::sqrt(vector.x*vector.x+vector.y*vector.y+vector.z*vector.z);
    if(!std::isfinite(length)||length<0.001f)return false;
    vector.x/=length;vector.y/=length;vector.z/=length;return true;
}

float motionAxis(float velocity){
    if(!std::isfinite(velocity))return 0.0f;
    const float speed=std::max(0.0f,std::abs(velocity)-0.005f);
    const float response=speed*5.0f+0.08f*std::min(1.0f,speed/0.025f);
    return std::copysign(std::min(1.0f,response),velocity);
}
}

bool PlayerInput::connected()const noexcept{return (packed.load(std::memory_order_acquire)&Connected)!=0;}
bool PlayerInput::gyroActive()const noexcept{return (packed.load(std::memory_order_acquire)&GyroActive)!=0;}

dream::maple::ControllerState PlayerInput::take() noexcept {
    dream::maple::ControllerState state;
    const auto value=packed.load(std::memory_order_acquire);
    const auto pressed=edges.exchange(0,std::memory_order_acq_rel);
    const bool center=centerEdge.exchange(false,std::memory_order_acq_rel);
    if(value&Connected){
        state.buttons=~(std::uint16_t(value)|pressed);
        state.joy_x=static_cast<std::uint8_t>(value>>16);
        state.joy_y=static_cast<std::uint8_t>(value>>24);
        // The original game uses the Dreamcast left trigger to center its sight.
        state.ltrigger=(value&CenterHeld)||center?255:0;
    }
    return state;
}

void PlayerInput::disconnect() noexcept {
    packed.store(0,std::memory_order_release);edges.store(0,std::memory_order_release);centerEdge.store(false,std::memory_order_release);
}

void SwitchControls::Motion::stop(){
    if(active){hidResetGyroscopeZeroDriftMode(handle);hidStopSixAxisSensor(handle);}
    active=calibrated=haveSample=ready=false;
    lastSample=lastTick=retryTick=0;style=0;x=y=0;gravity={0,1,0};
}

void SwitchControls::Motion::configure(HidNpadIdType newId,u32 newStyle,u32 attributes){
    const unsigned newSide=newStyle==HidNpadStyleTag_NpadJoyDual&&(attributes&HidNpadAttribute_IsRightConnected)?1:0;
    if(id!=newId||style!=newStyle||side!=newSide){stop();id=newId;style=newStyle;side=newSide;}
    const auto now=armGetSystemTick();
    // Restart a sensor that stopped delivering new samples after a controller
    // reconnect or a change between wireless and handheld input.
    if(active&&armTicksToNs(now-lastTick)>1000000000ull){
        stop();id=newId;style=newStyle;side=newSide;
    }
    if(active||!style)return;
    if(retryTick&&armTicksToNs(now-retryTick)<1000000000ull)return;
    retryTick=now;
    HidSixAxisSensorHandle handles[2]{};
    const int count=style==HidNpadStyleTag_NpadJoyDual?2:1;
    if(R_FAILED(hidGetSixAxisSensorHandles(handles,count,id,static_cast<HidNpadStyleTag>(style))))return;
    handle=handles[side];
    if(R_FAILED(hidStartSixAxisSensor(handle)))return;
    hidSetGyroscopeZeroDriftMode(handle,HidGyroscopeZeroDriftMode_Standard);
    active=true;lastTick=now;
}

void SwitchControls::Motion::update(bool recenter){
    if(recenter){x=y=0;calibrated=ready=false;}
    if(!active)return;
    HidSixAxisSensorState sample{};
    const auto now=armGetSystemTick();
    if(!hidGetSixAxisSensorStates(handle,&sample,1)||
       (!(sample.attributes&HidSixAxisSensorAttribute_IsConnected)&&!sample.delta_time)){
        calibrated=ready=false;x=y=0;return;
    }
    if(haveSample&&sample.sampling_number==lastSample){
        if(armTicksToNs(now-lastTick)>50000000ull){ready=false;x=y=0;}
        return;
    }
    const float dt=std::clamp(float(armTicksToNs(now-lastTick))*1e-9f,0.001f,0.05f);
    lastTick=now;lastSample=sample.sampling_number;haveSample=true;
    auto acceleration=sample.acceleration;
    const float magnitude2=acceleration.x*acceleration.x+acceleration.y*acceleration.y+acceleration.z*acceleration.z;
    const bool usable=magnitude2>0.55f&&magnitude2<1.55f&&normalize(acceleration);
    if(!calibrated){
        if(usable){gravity=acceleration;calibrated=true;}
        ready=false;return;
    }
    if(usable){
        const float weight=dt/(0.20f+dt);
        gravity.x+=(acceleration.x-gravity.x)*weight;
        gravity.y+=(acceleration.y-gravity.y)*weight;
        gravity.z+=(acceleration.z-gravity.z)*weight;
        normalize(gravity);
    }
    const auto omega=sample.angular_velocity;
    // HOTD2's controller moves the sight at a speed determined by the
    // stick position. Translate angular velocity into that same input so
    // the sight stays still as soon as the player's controller stops.
    if(!std::isfinite(omega.x)||!std::isfinite(omega.y)||!std::isfinite(omega.z)){
        ready=false;x=y=0;return;
    }
    HidVector yawAxis=gravity;
    HidVector pitchAxis{1-gravity.x*gravity.x,-gravity.x*gravity.y,-gravity.x*gravity.z};
    if(style==HidNpadStyleTag_NpadHandheld){
        // Keep the handheld screen's horizontal and vertical channels independent.
        yawAxis.x=0;
        pitchAxis={1,0,0};
    }
    if(!normalize(yawAxis))yawAxis={0,1,0};
    if(!normalize(pitchAxis))pitchAxis={0,0,0};
    const float yaw=omega.x*yawAxis.x+omega.y*yawAxis.y+omega.z*yawAxis.z;
    const float pitch=omega.x*pitchAxis.x+omega.y*pitchAxis.y+omega.z*pitchAxis.z;
    const float targetX=motionAxis(yaw),targetY=motionAxis(-pitch);
    const float smoothing=dt/(0.012f+dt);
    x=targetX==0?0:x+(targetX-x)*smoothing;
    y=targetY==0?0:y+(targetY-y)*smoothing;
    ready=true;
}

SwitchControls::SwitchControls(std::array<PlayerInput,2>& players,std::atomic<unsigned>& menu,
                               std::atomic<std::uint32_t>& tap):players_(players),menu_(menu),tap_(tap){
    padConfigureInput(2,HidNpadStyleSet_NpadStandard);
    padInitialize(&pads_[0],HidNpadIdType_No1);
    padInitialize(&pads_[1],HidNpadIdType_No2);
    padInitialize(&pads_[2],HidNpadIdType_Handheld);
    restoreHold_=R_SUCCEEDED(hidGetNpadJoyHoldType(&previousHold_));
    hidSetNpadJoyHoldType(HidNpadJoyHoldType_Vertical);
    hidInitializeTouchScreen();
}

SwitchControls::~SwitchControls(){
    for(auto& motion:motion_)motion.stop();
    if(autoSplit_){
        const u32 first=controllerStyle(hidGetNpadStyleSet(HidNpadIdType_No1));
        const u32 second=controllerStyle(hidGetNpadStyleSet(splitDestination_));
        if(isSingle(first)&&isSingle(second)&&first!=second){
            hidSetNpadJoyAssignmentModeDual(HidNpadIdType_No1);
            hidSetNpadJoyAssignmentModeDual(splitDestination_);
            hidMergeSingleJoyAsDualJoy(HidNpadIdType_No1,splitDestination_);
        }else if(isSingle(first))hidSetNpadJoyAssignmentModeDual(HidNpadIdType_No1);
    }
    if(restoreHold_)hidSetNpadJoyHoldType(previousHold_);
}

void SwitchControls::splitDetachedPair(){
    if(!padIsConnected(&pads_[0])||controllerStyle(padGetStyleSet(&pads_[0]))!=HidNpadStyleTag_NpadJoyDual||padIsConnected(&pads_[1]))return;
    const auto attributes=padGetAttributes(&pads_[0]);
    const bool left=(attributes&HidNpadAttribute_IsLeftConnected)!=0;
    const bool right=(attributes&HidNpadAttribute_IsRightConnected)!=0;
    if((!left&&!right)||(attributes&(HidNpadAttribute_IsLeftWired|HidNpadAttribute_IsRightWired)))return;
    // A handheld plus a separate pair already fills both player slots.
    if(padIsConnected(&pads_[2])&&left&&right)return;
    const auto now=armGetSystemTick();
    if(lastSplitAttempt_&&armTicksToNs(now-lastSplitAttempt_)<1000000000ull)return;
    lastSplitAttempt_=now;
    bool moved=false;HidNpadIdType destination=HidNpadIdType_No2;
    const auto type=left?HidNpadJoyDeviceType_Left:HidNpadJoyDeviceType_Right;
    const auto result=hosversionAtLeast(5,0,0)?hidSetNpadJoyAssignmentModeSingleWithDestination(HidNpadIdType_No1,type,&moved,&destination):hidSetNpadJoyAssignmentModeSingle(HidNpadIdType_No1,type);
    if(R_SUCCEEDED(result)){autoSplit_=true;if(moved)splitDestination_=destination;}
}

void SwitchControls::publish(unsigned player,int source){
    if(source<0||!padIsConnected(&pads_[source])){
        players_[player].disconnect();motion_[player].stop();aim_[player]={};lastSource_[player]=-1;lastStyle_[player]=0;return;
    }
    auto& pad=pads_[source];const auto style=controllerStyle(padGetStyleSet(&pad));
    const auto keys=padGetButtons(&pad),down=padGetButtonsDown(&pad);
    const bool newSource=source!=lastSource_[player]||style!=lastStyle_[player];
    const bool single=isSingle(style);
    const bool selectable=single||style==HidNpadStyleTag_NpadHandheld;
    auto& aim=aim_[player];
    if(newSource){
        players_[player].edges.store(0,std::memory_order_release);
        players_[player].centerEdge.store(false,std::memory_order_release);
        lastSource_[player]=source;lastStyle_[player]=style;
        aim={};aim.gyro=!selectable;
    }
    const u64 centerMask=selectable?(single?0ull:u64(HidNpadButton_L)):centerButton(style);
    bool recenter=(down&centerMask)!=0;
    if(selectable){
        const u64 stick=stickButton(style);
        const auto now=armGetSystemTick();
        if(newSource||(single&&(keys&startButton(style))))aim.stickPressed=0;
        else if(down&stick)aim.stickPressed=now;
        else if(aim.stickPressed){
            if(!(keys&stick)){
                aim.gyro=!aim.gyro;
                recenter|=aim.gyro;
                aim.stickPressed=0;
            }else if(armTicksToNs(now-aim.stickPressed)>=450000000ull){
                recenter|=aim.gyro;
                aim.stickPressed=0;
            }
        }
    }
    auto& gyro=motion_[player];
    if(aim.gyro){
        gyro.configure(Ids[source],style,padGetAttributes(&pad));
        gyro.update(newSource||recenter);
    }else if(gyro.active||gyro.style)gyro.stop();
    auto stick=padGetStickPos(&pad,style==HidNpadStyleTag_NpadJoyRight?1:0);
    if(style==HidNpadStyleTag_NpadJoyDual&&!(padGetAttributes(&pad)&HidNpadAttribute_IsLeftConnected))stick=padGetStickPos(&pad,1);
    // The individual Joy-Cons are held sideways for SL/SR stick play. The HID
    // layout stays vertical so each player may also hold their Joy-Con upright.
    if(single&&!aim.gyro){
        const auto vertical=stick;
        if(style==HidNpadStyleTag_NpadJoyLeft)stick={-vertical.y,vertical.x};
        else stick={vertical.y,-vertical.x};
    }
    const bool motionReady=aim.gyro&&gyro.ready;
    const bool useStick=!selectable||!motionReady;
    const bool centerHeld=(keys&centerMask)!=0;
    const auto x=axisByte((motionReady&&!centerHeld&&!recenter?gyro.x:0)+(useStick?manualAxis(stick.x):0));
    const auto y=axisByte((motionReady&&!centerHeld&&!recenter?gyro.y:0)-(useStick?manualAxis(stick.y):0));
    players_[player].edges.fetch_or(wireButtons(down,style),std::memory_order_release);
    if(recenter)players_[player].centerEdge.store(true,std::memory_order_release);
    players_[player].packed.store(Connected|(motionReady?GyroActive:0)|(centerHeld?CenterHeld:0)|wireButtons(keys,style)|(std::uint64_t(x)<<16)|(std::uint64_t(y)<<24),std::memory_order_release);
}

bool SwitchControls::poll(){
    for(auto& pad:pads_)padUpdate(&pad);
    splitDetachedPair();
    const int first=padIsConnected(&pads_[2])?2:padIsConnected(&pads_[0])?0:-1;
    const int second=first==2?(padIsConnected(&pads_[0])?0:padIsConnected(&pads_[1])?1:-1):(padIsConnected(&pads_[1])?1:-1);
    HidTouchScreenState screen{};
    if(hidGetTouchScreenStates(&screen,1)>0){
        const bool held=screen.count>0;
        if(held&&!touchHeld_&&first==2&&!(menu_.load(std::memory_order_acquire)&cheats::Open)&&!menuRelease_){
            const auto& point=screen.touches[0];
            if(point.x<1280&&point.y<720)
                tap_.store(touch::Valid|point.x|(point.y<<16),std::memory_order_release);
        }
        touchHeld_=held;
    }
    if(first!=2)tap_.store(0,std::memory_order_release);
    if(first>=0){
        auto& pad=pads_[first];
        const auto style=controllerStyle(padGetStyleSet(&pad));
        const auto keys=padGetButtons(&pad),down=padGetButtonsDown(&pad);
        const auto chordMask=style==HidNpadStyleTag_NpadJoyLeft?u64(HidNpadButton_LeftSL|HidNpadButton_LeftSR|HidNpadButton_Minus):
            style==HidNpadStyleTag_NpadJoyRight?u64(HidNpadButton_RightSL|HidNpadButton_RightSR|HidNpadButton_Plus):
            u64(HidNpadButton_R|HidNpadButton_X);
        const bool chord=(keys&chordMask)==chordMask;
        auto menu=menu_.load(std::memory_order_acquire);
        const bool wasOpen=(menu&cheats::Open)!=0;
        if(chord&&!menuChord_){
            menu^=cheats::Open;
            menuRelease_=true;
        }
        menuChord_=chord;
        if(menu&cheats::Open){
            auto stick=padGetStickPos(&pad,style==HidNpadStyleTag_NpadJoyRight?1:0);
            if(isSingle(style))stick=style==HidNpadStyleTag_NpadJoyLeft?HidAnalogStickState{-stick.y,stick.x}:HidAnalogStickState{stick.y,-stick.x};
            const int direction=stick.y>16000? -1:stick.y<-16000?1:0;
            const auto wire=wireButtons(down,style);
            auto selected=(menu&cheats::SelectionMask)>>cheats::SelectionShift;
            if(!menuRelease_){
                if((direction==-1&&menuDirection_!=-1)||(wire&kUp)) selected=(selected+cheats::Count-1)%cheats::Count;
                if((direction==1&&menuDirection_!=1)||(wire&kDown)) selected=(selected+1)%cheats::Count;
                if(wire&kA){
                    if(selected==cheats::Reset)menu&=~cheats::Mask;
                    else if(cheats::Available&(1u<<selected))menu^=1u<<selected;
                }
                if(wire&kB){menu&=~cheats::Open;menuRelease_=true;}
            }
            menuDirection_=direction;
            menu=(menu&~cheats::SelectionMask)|(selected<<cheats::SelectionShift);
        }
        if(wasOpen&&!(menu&cheats::Open))menuRelease_=true;
        menu_.store(menu,std::memory_order_release);
        if((menu&cheats::Open)||menuRelease_){
            tap_.store(0,std::memory_order_release);
            for(unsigned player=0;player<2;++player){
                const bool attached=player==0||second>=0;
                if(attached){
                    players_[player].edges.store(0,std::memory_order_release);
                    players_[player].centerEdge.store(false,std::memory_order_release);
                    const auto gyro=players_[player].packed.load(std::memory_order_relaxed)&GyroActive;
                    players_[player].packed.store(Connected|gyro|(std::uint64_t{0x8080}<<16),std::memory_order_release);
                }else players_[player].disconnect();
            }
            if(!keys){menuRelease_=false;menuChord_=false;}
            return false;
        }
    }else{
        menu_.fetch_and(~cheats::Open,std::memory_order_release);
        menuChord_=menuRelease_=false;
    }
    publish(0,first);publish(1,second);
    if(first<0){exitStart_=0;return false;}
    auto& pad=pads_[first];const auto style=controllerStyle(padGetStyleSet(&pad));
    if(!isSingle(style)){exitStart_=0;return (padGetButtonsDown(&pad)&HidNpadButton_Minus)!=0;}
    const auto keys=padGetButtons(&pad);const auto now=armGetSystemTick();
    if((keys&startButton(style))&&(keys&stickButton(style))){
        if(!exitStart_)exitStart_=now;
        return armTicksToNs(now-exitStart_)>=1000000000ull;
    }
    exitStart_=0;return false;
}
