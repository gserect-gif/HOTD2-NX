#pragma once

#include <switch.h>
#include <array>
#include <atomic>
#include <cstdint>

#include "dream/runtime/maple/maple.h"

struct PlayerInput {
    std::atomic<std::uint64_t> packed{0};
    std::atomic<std::uint16_t> edges{0};
    std::atomic<bool> centerEdge{false};

    bool connected()const noexcept;
    bool gyroActive()const noexcept;
    dream::maple::ControllerState take() noexcept;
    void disconnect() noexcept;
};

// Each HID source gets its own Dreamcast controller slot, gyro state and
// button edge queue. No input is merged between players.
class SwitchControls {
public:
    SwitchControls(std::array<PlayerInput,2>& players, std::atomic<unsigned>& menu,
                   std::atomic<std::uint32_t>& tap);
    ~SwitchControls();
    bool poll();
private:
    struct Motion {
        HidSixAxisSensorHandle handle{};
        HidNpadIdType id=HidNpadIdType_Other;
        u32 style=0;
        unsigned side=0;
        bool active=false,calibrated=false,haveSample=false,ready=false;
        u64 lastSample=0,lastTick=0,retryTick=0;
        float x=0,y=0;
        HidVector gravity{0,1,0};

        void configure(HidNpadIdType id,u32 style,u32 attributes);
        void update(bool recenter);
        void stop();
    };

    struct AimMode {
        bool gyro=false;
        u64 stickPressed=0;
    };

    void splitDetachedPair();
    void publish(unsigned player,int source);

    std::array<PlayerInput,2>& players_;
    std::atomic<unsigned>& menu_;
    std::atomic<std::uint32_t>& tap_;
    std::array<PadState,3> pads_{};
    std::array<Motion,2> motion_{};
    std::array<AimMode,2> aim_{};
    std::array<int,2> lastSource_{{-1,-1}};
    std::array<u32,2> lastStyle_{};
    HidNpadJoyHoldType previousHold_=HidNpadJoyHoldType_Vertical;
    bool restoreHold_=false,autoSplit_=false;
    HidNpadIdType splitDestination_=HidNpadIdType_No2;
    u64 lastSplitAttempt_=0,exitStart_=0;
    bool menuChord_=false,menuRelease_=false;
    int menuDirection_=0;
    bool touchHeld_=false;
};
