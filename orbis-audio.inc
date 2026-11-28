namespace {
constexpr u32 audio_handle_base = 0x41550000;
constexpr u32 audio_queue_depth = 4;
constexpr u32 audio_samples = rex::apu::kAudioChannelSamples;
constexpr u32 audio_sample_rate = rex::apu::kAudioSampleRate;

struct AudioClient {
    u32 callback;
    int port;
    bool closing;
    u32 outstanding;
    u32 queued;
    u32 next_frame;
    alignas(16) float frames[audio_queue_depth][audio_samples * 2];
};
AudioClient audio_clients[audio_clients_count];
bool audio_initialized;
u32 xma_control;
u32 xma_context_locks[10];

pthread_mutex_t audio_mutex = PTHREAD_MUTEX_INITIALIZER;
pthread_cond_t audio_cond = PTHREAD_COND_INITIALIZER;
struct AudioLock {
    AudioLock() { pthread_mutex_lock(&audio_mutex); }
    ~AudioLock() { pthread_mutex_unlock(&audio_mutex); }
    void wait() { pthread_cond_wait(&audio_cond, &audio_mutex); }
    void notify() { pthread_cond_broadcast(&audio_cond); }
};

u32* xma_control_register(u32 address) {
    constexpr u32 context_lock_base = 0x7fea1a40;
    if (address == 0x7fea1804) return &xma_control;
    const u32 index = (address - context_lock_base) / 4;
    return index < 10 && !(address & 3) ? &xma_context_locks[index] : nullptr;
}

AudioClient* audio_client(u32 handle) {
    const u32 slot = handle - audio_handle_base;
    if (slot >= audio_clients_count || !audio_clients[slot].callback ||
        audio_clients[slot].closing) return nullptr;
    return &audio_clients[slot];
}

void* run_audio(void* argument) {
    auto& client = *static_cast<AudioClient*>(argument);
    const u32 slot = &client - audio_clients;
    const u32 pcr = audio_base + slot * audio_stride;
    const u32 top = pcr + page + audio_stack;
    PPCContext ctx{};
    ctx.fpscr.InitHost();
    ctx.r13.u64 = pcr;
    ctx.vscr.nj = 1;
    unsigned frames = 0;
    bool signal_seen = false;
    alignas(16) float pcm[audio_samples * 2];
    for (;;) {
        bool request_frame;
        {
            AudioLock guard;
            while (!client.closing && !client.queued && client.outstanding == audio_queue_depth)
                guard.wait();
            if (client.closing) break;
            request_frame = client.outstanding < audio_queue_depth;
            if (request_frame) {
                ++client.outstanding;
            } else {
                std::memcpy(pcm, client.frames[client.next_frame], sizeof(pcm));
                client.next_frame = (client.next_frame + 1) % audio_queue_depth;
                --client.queued;
                --client.outstanding;
            }
        }
        if (request_frame) {
            ctx.r1.u64 = top - 0xa0;
            ctx.r3.u64 = pcr + 0x3000;
            ctx.lr = 0xbcbcbcbc;
            title_function(client.callback)(ctx, guest_base);
            continue;
        }
        const int result = sceAudioOutOutput(client.port, pcm);
        if (result < 0) {
            trace("OTOMEDIUS AUDIO output error=%08x\n", static_cast<u32>(result));
            stop("Orbis AudioOut output failed");
        }
        ++frames;
        if (frames <= 3 || !signal_seen) {
            float peak = 0;
            for (const float sample : pcm) peak = std::max(peak, std::fabs(sample));
            if (frames > 3 && peak <= 0.0001f) continue;
            signal_seen |= peak > 0.0001f;
            trace("OTOMEDIUS AUDIO PCM PASS frame=%u stereo=%u rate=%u peak=%.6f",
                          frames, audio_samples, audio_sample_rate, peak);
        }
    }
    if (sceAudioOutClose(client.port) < 0) stop("Orbis AudioOut close failed");
    AudioLock guard;
    client = {};
    return nullptr;
}
} // namespace

REX_EXTERN(__imp__XAudioRegisterRenderDriverClient) {
    using namespace rex::kernel;
    AudioLock guard;
    if (!ctx.r3.u32 || !ctx.r4.u32) {
        ctx.r3.u64 = X_E_INVALIDARG;
        return;
    }
    const u8* descriptor = checked(ctx.r3.u32, 8);
    const u32 callback = read_word(descriptor);
    if (!title_function(callback)) {
        ctx.r3.u64 = X_E_INVALIDARG;
        return;
    }
    u32 slot = 0;
    while (slot < audio_clients_count && audio_clients[slot].callback) ++slot;
    if (slot == audio_clients_count) {
        ctx.r3.u64 = X_STATUS_NO_MEMORY;
        return;
    }
    if (!audio_initialized) {
        const u32 result = sceAudioOutInit();
        if (result && result != ORBIS_AUDIO_OUT_ERROR_ALREADY_INIT) {
            trace("OTOMEDIUS AUDIO init error=%08x\n", result);
            ctx.r3.u64 = X_E_FAIL;
            return;
        }
        audio_initialized = true;
    }
    u8* output = checked(ctx.r4.u32, 4);
    const u32 pcr = audio_base + slot * audio_stride;
    if (!(audio_mapped.load() & (1u << slot))) {
        commit(pcr, page + audio_stack);
        audio_mapped |= 1u << slot;
    } else {
        std::memset(base + pcr, 0, page + audio_stack);
    }
    const u32 object = pcr + 0x1000;
    const u32 tls = pcr + 0x2000;
    write_word(base + pcr, tls);
    write_word(base + pcr + 0x34, pcr);
    write_word(base + pcr + 0x70, pcr + page + audio_stack);
    write_word(base + pcr + 0x74, pcr + page);
    write_word(base + pcr + 0x100, object);
    write_word(base + pcr + 0x110, 1);
    write_word(base + pcr + 0x2a8, pcr + 0x100);
    base[object + offsetof(X_KTHREAD, process_type)] = kXProcTypeUser;
    write_word(base + object + offsetof(X_KTHREAD, tls_address), tls);
    write_word(base + pcr + 0x3000, read_word(descriptor + 4));

    const int port = sceAudioOutOpen(ORBIS_USER_SERVICE_USER_ID_SYSTEM, ORBIS_AUDIO_OUT_PORT_TYPE_MAIN,
                                    0, audio_samples, audio_sample_rate, ORBIS_AUDIO_OUT_PARAM_FORMAT_FLOAT_STEREO);
    if (port < 0) {
        trace("OTOMEDIUS AUDIO open error=%08x\n", static_cast<u32>(port));
        ctx.r3.u64 = X_E_FAIL;
        return;
    }
    auto& client = audio_clients[slot];
    client.callback = callback;
    client.port = port;
    write_word(output, audio_handle_base + slot);
    pthread_t thread;
    {
        pthread_attr_t attr;
        pthread_attr_init(&attr);
        pthread_attr_setstacksize(&attr, 1u << 20);
        const int rc = pthread_create(&thread, &attr, run_audio, &client);
        pthread_attr_destroy(&attr);
        if (rc) {
            sceAudioOutClose(port);
            client = {};
            write_word(output, 0);
            ctx.r3.u64 = X_STATUS_NO_MEMORY;
            return;
        }
    }
    if (pthread_detach(thread)) stop("audio worker detach failed");
    trace("OTOMEDIUS AUDIO CLIENT handle=%08x callback=%08x port=%d\n",
                audio_handle_base + slot, callback, port);
    ctx.r3.u64 = 0;
    reached("XAudioRegisterRenderDriverClient", ctx);
}

REX_EXTERN(__imp__XAudioSubmitRenderDriverFrame) {
    AudioLock guard;
    auto* client = audio_client(ctx.r3.u32);
    if (!client || !ctx.r4.u32) {
        ctx.r3.u64 = rex::kernel::X_E_INVALIDARG;
        return;
    }
    if (client->queued >= client->outstanding) unbound("unexpected guest PCM submission", ctx);
    const u8* source = checked(ctx.r4.u32, rex::apu::kAudioFrameSamples * 4);
    float* output = client->frames[(client->next_frame + client->queued) % audio_queue_depth];
    for (u32 i = 0; i < audio_samples; ++i) {
        const auto sample = [&](u32 channel) {
            const float value = std::bit_cast<float>(read_word(source + (channel * audio_samples + i) * 4));
            return std::isfinite(value) ? std::clamp(value, -1.0f, 1.0f) : 0.0f;
        };
        const float center = sample(2);
        for (u32 side = 0; side < 2; ++side) {
            const float mixed = (sample(side) + 0.70710678f * (center + sample(4 + side))) * 0.58578644f;
            output[i * 2 + side] = std::clamp(mixed, -1.0f, 1.0f);
        }
    }
    ++client->queued;
    guard.notify();
    ctx.r3.u64 = 0;
    reached("XAudioSubmitRenderDriverFrame", ctx);
}

REX_EXTERN(__imp__XAudioUnregisterRenderDriverClient) {
    AudioLock guard;
    if (auto* client = audio_client(ctx.r3.u32)) {
        client->closing = true;
        guard.notify();
    }
    ctx.r3.u64 = 0;
    reached("XAudioUnregisterRenderDriverClient", ctx);
}

REX_EXTERN(__imp__XAudioGetVoiceCategoryVolume) {
    write_word(checked(ctx.r4.u32, 4), std::bit_cast<u32>(1.0f));
    ctx.r3.u64 = 0;
    reached("XAudioGetVoiceCategoryVolume", ctx);
}
