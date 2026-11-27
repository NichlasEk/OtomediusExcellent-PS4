namespace {
int pad_handle = -1;
bool pad_initialized;
bool pad_connected;
u32 pad_packet;
rex::xam::X_INPUT_GAMEPAD last_pad{};

bool read_pad(u32 user, u32 flags, OrbisPadData& state) {
    using namespace rex::xam;
    if ((user & 0xff) == 0xff || (flags & kXInputFlagAnyUser)) user = 0;
    if (user || ((flags & kXInputFlagAnyDevice) && !(flags & kXInputFlagGamepad))) return false;
    if (!pad_initialized) {
        const int result = sceUserServiceInitialize(nullptr);
        if (result < 0 && static_cast<u32>(result) != ORBIS_USER_SERVICE_ERROR_ALREADY_INITIALIZED)
            return false;
        if (scePadInit() < 0) return false;
        pad_initialized = true;
    }
    if (pad_handle <= 0) {
        int user_id;
        if (sceUserServiceGetInitialUser(&user_id) < 0) return false;
        pad_handle = scePadOpen(user_id, ORBIS_PAD_PORT_TYPE_STANDARD, 0, nullptr);
        if (static_cast<u32>(pad_handle) == ORBIS_PAD_ERROR_ALREADY_OPENED)
            pad_handle = scePadGetHandle(user_id, ORBIS_PAD_PORT_TYPE_STANDARD, 0);
        if (pad_handle <= 0) return false;
        trace("OTOMEDIUS PAD OPEN handle=%d", pad_handle);
    }
    const int result = scePadReadState(pad_handle, &state);
    if (result < 0 || !state.connected) {
        pad_connected = false;
        return false;
    }
    return true;
}

i16 pad_axis(u8 raw, bool invert) {
    const int delta = invert ? 128 - raw : raw - 128;
    const int positive_span = invert ? 128 : 127;
    const int negative_span = invert ? 127 : 128;
    return static_cast<i16>(delta >= 0 ? delta * 32767 / positive_span :
                                        delta * 32768 / negative_span);
}

rex::xam::X_INPUT_GAMEPAD encode_pad(const OrbisPadData& state) {
    constexpr u32 orbis_buttons[]{
        ORBIS_PAD_BUTTON_UP, ORBIS_PAD_BUTTON_DOWN, ORBIS_PAD_BUTTON_LEFT, ORBIS_PAD_BUTTON_RIGHT,
        ORBIS_PAD_BUTTON_OPTIONS, ORBIS_PAD_BUTTON_TOUCH_PAD, ORBIS_PAD_BUTTON_L3, ORBIS_PAD_BUTTON_R3,
        ORBIS_PAD_BUTTON_L1, ORBIS_PAD_BUTTON_R1, ORBIS_PAD_BUTTON_CROSS, ORBIS_PAD_BUTTON_CIRCLE,
        ORBIS_PAD_BUTTON_SQUARE, ORBIS_PAD_BUTTON_TRIANGLE,
    };
    constexpr u16 xbox_buttons[]{
        1, 2, 4, 8, 0x10, 0x20, 0x40, 0x80, 0x100, 0x200, 0x1000, 0x2000, 0x4000, 0x8000,
    };
    u16 buttons = 0;
    for (unsigned i = 0; i < sizeof(orbis_buttons) / sizeof(*orbis_buttons); ++i)
        if (state.buttons & orbis_buttons[i]) buttons |= xbox_buttons[i];
    return {buttons, state.analogButtons.l2, state.analogButtons.r2,
            pad_axis(state.leftStick.x, false), pad_axis(state.leftStick.y, true),
            pad_axis(state.rightStick.x, false), pad_axis(state.rightStick.y, true)};
}
} // namespace

extern "C" u32 otomedius_video_frame_count();

REX_EXTERN(__imp__XamInputGetState) {
    KernelLock guard;
    OrbisPadData pad{};
    const u32 output = ctx.r5.u32;
    ctx.r3.u64 = read_pad(ctx.r3.u32, ctx.r4.u32, pad) ? 0 : rex::kernel::X_ERROR_DEVICE_NOT_CONNECTED;
    if (ctx.r3.u64) return;
    auto state = encode_pad(pad);
    // Optional deterministic menu autopilot for unfocused benchmark runs (only active if /otosave/.autopad exists).
    static int autopad_checked = 0;
    if (!autopad_checked) {
        FILE* f = std::fopen("/otosave/.autopad", "rb");
        autopad_checked = f ? 1 : -1;
        if (f) std::fclose(f);
    }
    if (autopad_checked > 0 && !state.buttons) {
        const u32 f = otomedius_video_frame_count();
        if (f >= 120 && f < 720 && (f % 30) < 4) state.buttons = 0x0010;      // Start
        else if (f >= 740 && f < 2400 && (f % 30) < 4) state.buttons = 0x1000; // A
    }
    if (!pad_connected || std::memcmp(&last_pad, &state, sizeof(state))) {
        ++pad_packet;
        if (!pad_connected || last_pad.buttons != state.buttons) {
            trace("OTOMEDIUS PAD STATE PASS packet=%u buttons=%04x", pad_packet, u16(state.buttons));
        }
        last_pad = state;
        pad_connected = true;
    }
    if (output) {
        const rex::xam::X_INPUT_STATE result{pad_packet, state};
        std::memcpy(checked(output, sizeof(result)), &result, sizeof(result));
    }
}

REX_EXTERN(__imp__XamInputGetCapabilities) {
    KernelLock guard;
    const u32 output = ctx.r5.u32;
    if (!output) {
        ctx.r3.u64 = rex::kernel::X_ERROR_BAD_ARGUMENTS;
        return;
    }
    OrbisPadData pad{};
    ctx.r3.u64 = read_pad(ctx.r3.u32, ctx.r4.u32, pad) ? 0 : rex::kernel::X_ERROR_DEVICE_NOT_CONNECTED;
    if (ctx.r3.u64) return;
    const rex::xam::X_INPUT_CAPABILITIES caps{1, 1, 0,
        {0xf3ff, 255, 255, -256, -256, -256, -256}, {0xff00, 0xff00}};
    std::memcpy(checked(output, sizeof(caps)), &caps, sizeof(caps));
}

REX_EXTERN(__imp__XamInputSetState) {
    KernelLock guard;
    const u32 input = ctx.r5.u32;
    if (!input) {
        ctx.r3.u64 = rex::kernel::X_ERROR_BAD_ARGUMENTS;
        return;
    }
    OrbisPadData pad{};
    ctx.r3.u64 = rex::kernel::X_ERROR_DEVICE_NOT_CONNECTED;
    if (!read_pad(ctx.r3.u32, 0, pad)) return;
    const u8* state = checked(input, 4);
    const OrbisPadVibeParam vibration{state[0], state[2]};
    if (scePadSetVibration(pad_handle, &vibration) >= 0) ctx.r3.u64 = 0;
}


REX_EXTERN(__imp__XamUserGetDeviceContext) {
    const u32 user = ctx.r3.u32;
    write_word(checked(ctx.r5.u32, 4), 0);
    ctx.r3.u64 = !user || (user & 0xff) == 0xff ? 0 : rex::kernel::X_E_DEVICE_NOT_CONNECTED;
}

REX_EXTERN(__imp__XamUserCheckPrivilege) {
    const u32 user = ctx.r3.u32;
    if (!user || user == 0xff) {
        write_word(checked(ctx.r5.u32, 4), 0);
        ctx.r3.u64 = 0;
    } else {
        ctx.r3.u64 = user < 4 ? rex::kernel::X_ERROR_NO_SUCH_USER : rex::kernel::X_ERROR_INVALID_PARAMETER;
    }
    reached("XamUserCheckPrivilege", ctx);
}
