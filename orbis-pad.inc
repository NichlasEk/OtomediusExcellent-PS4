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

namespace debug_menu {
std::atomic<bool> open{false};
std::atomic<bool> show_fps{true};
std::atomic<int> dev_shield{0};      // 0=OFF, 1=NO DEATH, 2=NO HIT (Konami @ 0x8448e99c)
std::atomic<int> stage_select{0};    // 0=OFF, 1..8=ST1..ST8, 9..11=EX1..EX3 (playlist[0] @ 0x845884d0)
std::atomic<int> power_shot{0};      // 0..3 (Konami @ 0x8270722c)
std::atomic<bool> konami_debug{false}; // 0/1 (Konami @ 0x8448e9e0)
std::atomic<int> refl_mode{1};       // 0=60Hz, 1=30Hz, 2=15Hz, 3=OFF (1280x720 refl_fbo safe on real PS4)
std::atomic<bool> quad_no_depth{false};
std::atomic<bool> scene_540p{false};
std::atomic<bool> cache_small_meshes{true};
std::atomic<int> cursor{0};
std::atomic<unsigned> last_fps_x10{0};
std::atomic<unsigned> last_gl_x10{0};
std::atomic<unsigned> last_draws{0};
std::atomic<int> cam_roll_x10{0};

static constexpr int kNumItems = 10;
static u16 prev_dbg_buttons = 0;

static void sync_konami_flags() {
    auto write_img_u32 = [](u32 addr, u32 val) {
        if (contains(addr, 4, REX_IMAGE_BASE, REX_IMAGE_SIZE))
            write_word(checked(addr, 4), val);
    };
    const int ds = dev_shield.load(std::memory_order_relaxed);
    const int st = stage_select.load(std::memory_order_relaxed);
    const int ps = power_shot.load(std::memory_order_relaxed);
    const bool kd = konami_debug.load(std::memory_order_relaxed);
    if (ds >= 0) write_img_u32(0x8448e99cu, u32(ds));
    if (st > 0) write_img_u32(0x845884d0u, u32(st - 1));
    if (ps > 0) write_img_u32(0x8270722cu, u32(ps));
    write_img_u32(0x8448e9e0u, kd ? 1u : 0u);
}

static void on_pad_input(u16& buttons, i16 lx, i16 ly) {
    // Keep Konami debug flags synced every frame if active so stage transitions don't reset them.
    if (dev_shield.load(std::memory_order_relaxed) != 0 ||
        stage_select.load(std::memory_order_relaxed) != 0 ||
        power_shot.load(std::memory_order_relaxed) != 0 ||
        konami_debug.load(std::memory_order_relaxed)) {
        sync_konami_flags();
    }
    u16 nav = buttons;
    if (open.load(std::memory_order_relaxed)) {
        if (ly > 16000) nav |= 0x0001u;
        if (ly < -16000) nav |= 0x0002u;
        if (lx < -16000) nav |= 0x0004u;
        if (lx > 16000) nav |= 0x0008u;
    }
    const u16 pressed = nav & ~prev_dbg_buttons;
    const bool combo_now = (buttons & 0x00c0u) == 0x00c0u; // L3 (0x40) + R3 (0x80) = X + M on keyboard
    const bool combo_prev = (prev_dbg_buttons & 0x00c0u) == 0x00c0u;
    prev_dbg_buttons = nav;
    if (combo_now && !combo_prev) {
        const bool next = !open.load(std::memory_order_relaxed);
        open.store(next, std::memory_order_relaxed);
        trace("OTOMEDIUS DEBUG MENU %s", next ? "OPEN" : "CLOSE");
        buttons = 0;
        return;
    }
    if (!open.load(std::memory_order_relaxed)) return;
    int cur = cursor.load(std::memory_order_relaxed);
    if (pressed & 0x0001u) cur = (cur + kNumItems - 1) % kNumItems; // Up
    if (pressed & 0x0002u) cur = (cur + 1) % kNumItems;             // Down
    cursor.store(cur, std::memory_order_relaxed);
    const int delta = (pressed & 0x0008u) ? 1 : (pressed & 0x0004u) ? -1 : (pressed & 0x1000u) ? 1 : 0;
    if (delta != 0) {
        if (cur == 0) {
            int ds = (dev_shield.load(std::memory_order_relaxed) + delta + 3) % 3;
            dev_shield.store(ds, std::memory_order_relaxed);
            sync_konami_flags();
            trace("OTOMEDIUS DEV-SHIELD=%d", ds);
        } else if (cur == 1) {
            int st = (stage_select.load(std::memory_order_relaxed) + delta + 12) % 12;
            stage_select.store(st, std::memory_order_relaxed);
            if (contains(0x845884d0u, 4, REX_IMAGE_BASE, REX_IMAGE_SIZE))
                write_word(checked(0x845884d0u, 4), st > 0 ? u32(st - 1) : 0u);
            trace("OTOMEDIUS STAGE-SELECT=%d", st);
        } else if (cur == 2) {
            int ps = (power_shot.load(std::memory_order_relaxed) + delta + 4) & 3;
            power_shot.store(ps, std::memory_order_relaxed);
            if (contains(0x8270722cu, 4, REX_IMAGE_BASE, REX_IMAGE_SIZE))
                write_word(checked(0x8270722cu, 4), u32(ps));
        } else if (cur == 3) {
            bool kd = !konami_debug.load(std::memory_order_relaxed);
            konami_debug.store(kd, std::memory_order_relaxed);
            sync_konami_flags();
            trace("OTOMEDIUS KONAMI DEBUG MODE=%d", kd ? 1 : 0);
        } else if (cur == 4) {
            int rm = (refl_mode.load(std::memory_order_relaxed) + delta + 4) & 3;
            refl_mode.store(rm, std::memory_order_relaxed);
        } else if (cur == 5) {
            quad_no_depth.store(!quad_no_depth.load(std::memory_order_relaxed), std::memory_order_relaxed);
        } else if (cur == 6) {
            show_fps.store(!show_fps.load(std::memory_order_relaxed), std::memory_order_relaxed);
        } else if (cur == 7) {
            const bool low = !scene_540p.load(std::memory_order_relaxed);
            scene_540p.store(low, std::memory_order_relaxed);
            trace("OTOMEDIUS SCENE RES=%dp", low ? 540 : 720);
        } else if (cur == 8) {
            const bool cache = !cache_small_meshes.load(std::memory_order_relaxed);
            cache_small_meshes.store(cache, std::memory_order_relaxed);
            trace("OTOMEDIUS SMALL MESH CACHE=%d", int(cache));
        } else if (cur == 9) {
            open.store(false, std::memory_order_relaxed);
        }
    }
    if (pressed & 0x2000u) open.store(false, std::memory_order_relaxed); // B/Circle closes
    buttons = 0; // Consume input while debug menu is open.
}
} // namespace debug_menu

REX_EXTERN(__imp__XamInputGetState) {
    KernelLock guard;
    OrbisPadData pad{};
    const u32 output = ctx.r5.u32;
    ctx.r3.u64 = read_pad(ctx.r3.u32, ctx.r4.u32, pad) ? 0 : rex::kernel::X_ERROR_DEVICE_NOT_CONNECTED;
    if (ctx.r3.u64) return;
    auto state = encode_pad(pad);
    {
        u16 btns = state.buttons;
        debug_menu::on_pad_input(btns, state.thumb_lx, state.thumb_ly);
        state.buttons = btns;
    }
    // Optional deterministic menu autopilot for unfocused benchmark runs (only active if /otosave/.autopad exists).
    static int autopad_checked = 0;
    if (!autopad_checked) {
        FILE* f = std::fopen("/otosave/.autopad", "rb");
        autopad_checked = f ? 1 : -1;
        if (f) std::fclose(f);
    }
    if (autopad_checked > 0 && !state.buttons) {
        if (debug_menu::dev_shield.load(std::memory_order_relaxed) != 2) {
            debug_menu::dev_shield.store(2, std::memory_order_relaxed);
            debug_menu::sync_konami_flags();
        }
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
