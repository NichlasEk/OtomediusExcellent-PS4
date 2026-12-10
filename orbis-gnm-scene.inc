#ifdef OTOMEDIUS_GNM
// Hardware-accelerated OpenGNM/GLES2 stage 3D mesh, scene resolve, and HUD sprite path.
// Reuses the existing gl_bridge/Vulkan-PS4/OpenGNM stack to move pixel shading, rasterization,
// depth testing, blending, and texture sampling off the CPU onto the PS4 GPU.
#include "orbis-gnm-vs.inc"
#include "orbis-debug-menu.inc"

extern "C" void* ps4glAllocDirectStaticVBO(GLuint vbo, size_t bytes, uint64_t* out_epoch);
extern "C" void ps4glBindInterleavedFloat4VBO(GLuint vbo, unsigned n_attribs);
extern "C" int ps4glProgramIsContiguousFloat4(GLuint prog_name, unsigned n_attribs);
extern "C" uint64_t ps4glVboPoolEpoch(void);

namespace gnm_scene {

static bool initialized = false;
static bool scene_540p_this_frame = false;
static GLuint scene_fbo = 0;
static GLuint scene_color_tex = 0;
static GLuint refl_fbo = 0;
static GLuint refl_color_tex = 0;
static GLuint zero_tex = 0;
static GLuint black_opaque_tex = 0;
static GLuint mesh_vbo = 0;
static GLuint direct_vbo = 0;
static GLuint mesh_ibo = 0;
static GLuint quad_ibo = 0;
static constexpr unsigned kQuadBatchVertices = 16384;
static GLuint sprite_vbo = 0;
static GLuint sprite_ibo = 0;

static GLuint prog_depth = 0;
static GLuint prog_diffuse = 0;
static GLuint prog_uber = 0;
static GLuint prog_uber_norm = 0;
static GLuint prog_uber_simple = 0;
static GLuint prog_uber_tiny = 0;
static GLuint prog_uber_static = 0;
static GLuint prog_uber_simple_static = 0;
static GLuint prog_uber_norm_static = 0;
static GLint palette_locations[2]{-1, -1};
static GLuint prog_uber_skin = 0;
static GLuint prog_uber_simple_skin = 0;
static GLuint prog_env = 0;
static GLuint prog_water = 0;
static GLuint prog_water_static = 0;
static GLuint prog_unlit = 0;
static GLuint prog_parallax = 0;
static GLuint prog_sprite = 0;
static GLuint prog_movie = 0;
static GLuint movie_tex[3]{};
static u32 movie_w[3]{}, movie_h[3]{};

// Cached uniform locations (avoids ~500 glGetUniformLocation string lookups per frame).
static GLint u_depth_c0 = -1;
static GLint u_diff_tint = -1, u_diff_params = -1;
static GLint u_uber_bools = -1, u_uber_c0 = -1, u_uber_c2 = -1, u_uber_c3 = -1;
static GLint u_uber_c4567 = -1, u_uber_c8a = -1, u_uber_c254 = -1, u_uber_c255 = -1;
static GLint u_ubern_bools = -1, u_ubern_c0 = -1, u_ubern_c2 = -1, u_ubern_c3 = -1;
static GLint u_ubern_c4567 = -1, u_ubern_c8a = -1, u_ubern_c254 = -1, u_ubern_c255 = -1;
static GLint u_ubern_l8 = -1, u_ubern_l9 = -1, u_ubern_l10 = -1, u_ubern_l11 = -1, u_ubern_uvoff = -1;
static GLint u_ubers_bools = -1, u_ubers_c0 = -1, u_ubers_c2 = -1, u_ubers_c3 = -1;
static GLint u_ubers_c4567 = -1, u_ubers_c8a = -1, u_ubers_c254 = -1, u_ubers_c255 = -1;
static GLint u_ubert_bools = -1, u_ubert_c2 = -1, u_ubert_c3 = -1;
static GLint u_ubert_c4567 = -1, u_ubert_c8a = -1, u_ubert_c254 = -1;
static GLint u_ust_m0 = -1, u_ust_m1 = -1, u_ust_m2 = -1;
static GLint u_ust_mvp0 = -1, u_ust_mvp1 = -1, u_ust_mvp2 = -1, u_ust_mvp3 = -1;
static GLint u_ust_eye = -1, u_ust_uv_fog = -1, u_ust_fog_y = -1;
static GLint u_ust_hemi_dir = -1, u_ust_hemi_c0 = -1, u_ust_hemi_cd = -1;
static GLint u_ust_vcol_add = -1, u_ust_rim_col = -1;
static GLint u_ust_ld0 = -1, u_ust_lc0 = -1, u_ust_ls0 = -1;
static GLint u_ust_ld1 = -1, u_ust_lc1 = -1, u_ust_ls1 = -1;
static GLint u_ust_bools = -1, u_ust_c2 = -1, u_ust_c3 = -1;
static GLint u_ust_c4567 = -1, u_ust_c8a = -1, u_ust_c254 = -1;
struct StaticUberSimpleLocs {
    GLint m0, m1, m2, mvp0, mvp1, mvp2, mvp3;
    GLint eye, uv_fog, fog_y, hemi_dir, hemi_c0, hemi_cd, vcol_add, rim_col;
    GLint ld0, lc0, ls0, ld1, lc1, ls1;
    GLint bools, c0, c2, c3, c4567, c8a, c254, c255;
};
static StaticUberSimpleLocs u_uss{};
struct StaticUberNormLocs {
    GLint m0, m1, m2, mvp0, mvp1, mvp2, mvp3;
    GLint eye, uv_fog, fog_y, hemi_dir, hemi_c0, hemi_cd, vcol_add, rim_col;
    GLint nm_l1, nm_l2;
    GLint bools, c0, c2, c3, c4567, c8a, c254, c255;
    GLint l8, l9, l10, l11, uvoff;
};
static StaticUberNormLocs u_uns{};
struct SkinUberLocs {
    GLint vp0, vp1, vp2, vp3;
    GLint eye, uv_fog, fog_y, hemi_dir, hemi_c0, hemi_cd, vcol_add, rim_col;
    GLint ld0, lc0, ls0, ld1, lc1, ls1;
    GLint bools, c0, c2, c3, c4567, c8a, c254, c255;
};
static SkinUberLocs u_usk{}, u_usk_s{};
static GLint u_env_c0 = -1, u_env_c1 = -1, u_env_c2345 = -1, u_env_c6a = -1, u_env_c254 = -1, u_env_c255 = -1;
static GLint u_water_c0 = -1, u_water_c1 = -1, u_water_c234 = -1, u_water_c255 = -1;
static GLint u_ws_m0 = -1, u_ws_m1 = -1, u_ws_m2 = -1;
static GLint u_ws_vp0 = -1, u_ws_vp1 = -1, u_ws_vp2 = -1, u_ws_vp3 = -1;
static GLint u_ws_t = -1, u_ws_b = -1, u_ws_n = -1, u_ws_eye = -1;
static GLint u_ws_uv = -1, u_ws_fog = -1, u_ws_uvscale = -1;
static GLint u_ws_c0 = -1, u_ws_c1 = -1, u_ws_c234 = -1, u_ws_c255 = -1;
static GLint u_unlit_c0 = -1, u_unlit_c12 = -1, u_unlit_c3a = -1;
static GLint u_plx_c0 = -1, u_plx_c1 = -1, u_plx_c234 = -1, u_plx_c255 = -1;
static GLint u_sprite_alpha = -1;
static GLint u_movie_c0 = -1, u_movie_c1 = -1, u_movie_c2 = -1;

// Per-frame state tracking for seamless transition between CPU menus and GPU Stage 1.
static bool scene_cleared_this_frame = false;
bool scene_drawn_this_frame = false;
static bool scene_presented_this_frame = false;
static bool had_scene_prev_frame = false;
static bool refl_cleared_this_frame = false;
bool refl_drawn_this_frame = false;
bool refl_resolved_this_frame = false;
static unsigned refl_frame_counter = 0;
static bool active_is_refl = false;
bool presenting_on_gpu = false;
u32 scene_resolved_addr = 0;
u32 refl_resolved_addr = 0;
static unsigned gpu_mesh_draws = 0;

// Depth-pass draw batcher (defers all z_write==0 toon-outline draws into 1 GL draw per frame, with per-vertex color).
static float depth_batch_vtx[32768 * 8];
static u16 depth_batch_idx[65536];
static unsigned depth_batch_verts = 0;
static unsigned depth_batch_indices = 0;
static u32 depth_batch_state[4]{}; // depthcontrol, mode_cntl, color_mask, blend0

// Multi-bucket uber-tiny draw batcher (batches opaque prog_uber_tiny draws by texture/state across the frame,
// baking c3/c4[3]/c7[0] per-vertex so material tints never break batching).
static constexpr unsigned kUberBuckets = 32;
static constexpr unsigned kUberBucketMaxVerts = 4096;
static constexpr unsigned kUberBucketMaxIdx = 12288;
struct UberBucket {
    GLuint tex0{};
    u32 state[5]{}; // depthcontrol, mode_cntl, color_mask, blend0, uber_bools
    float uni[24]{}; // bools(4), c2(4), c3(1,1,1,1), c4567(1,0,c6,1), c8a(4), c254(4)
    unsigned verts{};
    unsigned indices{};
    float vtx[kUberBucketMaxVerts * 16];
    u16 idx[kUberBucketMaxIdx];
};
static UberBucket uber_buckets[kUberBuckets]{};

// Multi-bucket uber-norm draw batcher (batches opaque prog_uber_norm draws by textures/state/uniforms).
static constexpr unsigned kUberNormBuckets = 32;
static constexpr unsigned kUberNormMaxVerts = 4096;
static constexpr unsigned kUberNormMaxIdx = 12288;
struct UberNormBucket {
    GLuint tex[4]{};
    u32 state[5]{}; // depthcontrol, mode_cntl, color_mask, blend0, uber_bools
    float uni[52]{}; // bools, c0, c2, c3, c4567, c8a, c254, c255, l8, l9, l10, l11, uvoff (13 * 4)
    unsigned verts{};
    unsigned indices{};
    float vtx[kUberNormMaxVerts * 24];
    u16 idx[kUberNormMaxIdx];
};
static UberNormBucket uber_norm_buckets[kUberNormBuckets]{};

// Multi-bucket uber-simple draw batcher (batches opaque prog_uber_simple draws by textures/state/uniforms).
static constexpr unsigned kUberSimpleBuckets = 16;
static constexpr unsigned kUberSimpleMaxVerts = 4096;
static constexpr unsigned kUberSimpleMaxIdx = 12288;
struct UberSimpleBucket {
    GLuint tex[3]{}; // tex0, tex1, tex5
    u32 state[5]{};
    float uni[32]{}; // bools, c0, c2, c3, c4567, c8a, c254, c255 (8 * 4)
    unsigned verts{};
    unsigned indices{};
    float vtx[kUberSimpleMaxVerts * 28]; // 7 vec4s per vertex
    u16 idx[kUberSimpleMaxIdx];
};
static UberSimpleBucket uber_simple_buckets[kUberSimpleBuckets]{};

// Multi-bucket diffuse/color draw batcher (batches stage_diffuse / stage_color by texture/state).
static constexpr unsigned kDiffBuckets = 16;
static constexpr unsigned kDiffBucketMaxVerts = 4096;
static constexpr unsigned kDiffBucketMaxIdx = 12288;
struct DiffBucket {
    GLuint tex0{};
    u32 state[4]{}; // depthcontrol, mode_cntl, color_mask, blend0
    float params[4]{}; // 1.0, atest, aref, untextured
    unsigned verts{};
    unsigned indices{};
    float vtx[kDiffBucketMaxVerts * 12];
    u16 idx[kDiffBucketMaxIdx];
};
static DiffBucket diff_buckets[kDiffBuckets]{};
static bool uber_pending = false;
static bool diffuse_pending = false;

static void flush_depth_batch();
static void flush_uber_batch();
static void flush_diff_batch();
static void flush_quad_batch();

struct TexCacheEntry {
    rex::xenos::TextureFetch desc{};
    u64 hash{};
    u64 last_used{};
    u32 bytes{};
    GLuint gl_tex{};
    bool valid{};
};
static constexpr unsigned kTexCacheSets = 256;
static constexpr unsigned kTexCacheWays = 8;
static constexpr unsigned kTexCacheSlots = kTexCacheSets * kTexCacheWays;
static TexCacheEntry tex_cache[kTexCacheSlots]{};
static u64 tex_cache_tick = 0;

struct StaticMeshEntry {
    u32 vf0_addr{};
    u32 vf1_addr{};
    u32 idx_addr{};
    u32 count{};
    u32 indx_offset{};
    u32 fmt_swap{};
    u64 hash{};
    u64 last_used{};
    GLuint vbo{};
    GLuint ibo{};
    unsigned n_verts{};
    unsigned n_indices{};
    float bmin[3]{};
    float bmax[3]{};
    bool valid{};
};
static constexpr unsigned kStaticMeshSets = 256;
static constexpr unsigned kStaticMeshWays = 8;
static constexpr unsigned kStaticMeshSlots = kStaticMeshSets * kStaticMeshWays;
static StaticMeshEntry static_mesh_cache[kStaticMeshSlots]{};
static u64 static_mesh_tick = 0;

static inline unsigned static_mesh_set(u64 h, u32 idx_addr) {
    u64 x = h ^ (u64(idx_addr) * 0x9e3779b97f4a7c15ull);
    x ^= x >> 33;
    x *= 0xff51afd7ed558ccdull;
    x ^= x >> 33;
    return unsigned(x & (kStaticMeshSets - 1u)) * kStaticMeshWays;
}

struct FrameProf {
    bool checked = false;
    bool enabled = false;
    unsigned frames = 0;
    u64 window_start_us = 0;
    unsigned hud_frames = 0;
    unsigned hud_draws = 0;
    u64 hud_start_us = 0;
    u64 mesh_us = 0;
    u64 vs_native_us = 0;
    u64 vs_interp_us = 0;
    u64 gl_draw_us = 0;
    u64 gl_dyn_us = 0;
    u64 gl_st_us = 0;
    u64 gl_sk_us = 0;
    u64 dyn_vbytes = 0;
    u64 dyn_ibytes = 0;
    unsigned sm_hits = 0;
    unsigned sm_misses = 0;
    u64 last_pool_epoch = 0;
    u64 tex_us = 0;
    u64 sprite_us = 0;
    u64 present_us = 0;
    u64 quad_us = 0;
    u64 swap_us = 0;
    u64 ring_us = 0;
    u64 wait_us = 0;
    u64 idle_us = 0;
    u64 irq_us = 0;
    std::atomic<u64> sleep_us{0};
    u64 vs2_us = 0;
    u64 imload_us = 0;
    u64 sq_us = 0;
    u64 clr_us = 0;
    unsigned draws = 0;
    unsigned draws_static = 0;
    unsigned draws_bucket = 0;
    unsigned draws_direct = 0;
    unsigned dr_u0 = 0, dr_u1 = 0, dr_tr = 0, dr_ot = 0;
    unsigned mesh_draws = 0;
    unsigned quad_draws = 0;
    unsigned quad_verts = 0;
    u64 last_quad_vs = 0;
    unsigned interp_draws = 0;
    unsigned interp_verts = 0;
    unsigned native_verts = 0;
    u64 top_interp_vs = 0;
    u64 top_interp_ps = 0;
    unsigned top_interp_verts = 0;
    struct VsStat { u64 hash; u64 ps; u64 us; u32 draws; u32 verts; u8 mode; };
    static constexpr unsigned kMaxVsStats = 32;
    VsStat vs_stats[kMaxVsStats]{};
    unsigned vs_stat_count = 0;
    // Breakdown of why NativeVS::Uber missed static_uber_ok (draws + verts per reason).
    u32 ub_d[5]{}, ub_v[5]{}; // 0=skin, 1=small, 2=nm, 3=lights, 4=pack0
    void add_vs_stat(u64 h, u64 ps, u8 mode, u64 us, u32 verts) {
        for (unsigned i = 0; i < vs_stat_count; ++i) {
            if (vs_stats[i].hash == h && vs_stats[i].mode == mode) {
                vs_stats[i].us += us;
                ++vs_stats[i].draws;
                vs_stats[i].verts += verts;
                return;
            }
        }
        if (vs_stat_count < kMaxVsStats) {
            vs_stats[vs_stat_count++] = {h, ps, us, 1u, verts, mode};
        }
    }
    unsigned gpu_model_draws = 0, topology_hits = 0;
    struct WaitSample {
        unsigned packets{}, retries{};
        u64 blocked_us{}, longest_us{}, present_interval_us{};
        u32 address{}, info{}, reference{}, mask{};
    };
    WaitSample current_wait{};
    void record_wait(u64 elapsed, unsigned retries, u32 address, u32 info, u32 reference, u32 mask, bool present_interval) {
        wait_us += elapsed;
        ++current_wait.packets;
        current_wait.retries += retries;
        if (!retries) return;
        current_wait.blocked_us += elapsed;
        if (present_interval) current_wait.present_interval_us += elapsed;
        if (elapsed <= current_wait.longest_us) return;
        current_wait.longest_us = elapsed;
        current_wait.address = address;
        current_wait.info = info;
        current_wait.reference = reference;
        current_wait.mask = mask;
    }
    // Associated by scene timestamp: deferred flips can complete after this CPU submission.
    struct SwapSample {
        u64 scene_us{}, begin_us{}, end_us{}, displayed_us{}, displayed_count{};
        unsigned frame{};
    };
    SwapSample last_swap{};
    u64 reflection_start_us{}, reflection_pass_us{};
    u64 queue_empty_us{}, queue_wake_us{}, static_water_draw_us{};
    u64 branch_overlap_us{};
    unsigned branch_invalid{};
    struct TextureMissTime {
        u64 decode{}, upload{}, longest{};
        unsigned misses{}, width{}, height{}, format{};
    };
    TextureMissTime texture_misses{};
    struct ProducerTime {
        u64 fence, wait, sleep, critical, mmio;
    };
    ProducerTime last_producer{}, window_producer{};
    struct FrameSample {
        u64 clock, wait, vs1, vs2, gl, texture, quad;
        unsigned quad_calls, draws, gpu_models;
        WaitSample waits{};
        SwapSample swap{};
        u64 reflection_us{}, queue_empty_us{}, queue_wake_us{}, static_water_draw_us{};
        ProducerTime producer{};
        TextureMissTime textures{};
        u64 branch_overlap_us{};
        unsigned branch_invalid{};
        u64 effect_samples[std::size(effect_probes)]{};
    };
    FrameSample samples[60]{}, previous{};
    int log_fd = -1;
    u64 scene_timestamp = 0;
    void sample_frame() {
        const FrameSample cur{sceKernelGetProcessTime(), wait_us, vs_native_us, vs2_us,
                              gl_draw_us, tex_us, quad_us, quad_draws, draws, gpu_model_draws};
        const ProducerTime producer{
            main_fence_sleep_us.load(std::memory_order_relaxed), main_wait_us.load(std::memory_order_relaxed),
            main_sleep_us.load(std::memory_order_relaxed), main_cs_wait_us.load(std::memory_order_relaxed),
            main_mmio_us.load(std::memory_order_relaxed)};
        samples[frames] = {cur.clock, cur.wait - previous.wait, cur.vs1 - previous.vs1,
                           cur.vs2 - previous.vs2, cur.gl - previous.gl,
                           cur.texture - previous.texture, cur.quad - previous.quad,
                           cur.quad_calls - previous.quad_calls, cur.draws - previous.draws, cur.gpu_models - previous.gpu_models, current_wait, last_swap, reflection_pass_us,
                           queue_empty_us, queue_wake_us, static_water_draw_us,
                           {producer.fence - last_producer.fence, producer.wait - last_producer.wait,
                            producer.sleep - last_producer.sleep, producer.critical - last_producer.critical,
                            producer.mmio - last_producer.mmio}, texture_misses, branch_overlap_us, branch_invalid};
        for (size_t i = 0; i < std::size(effect_probes); ++i)
            samples[frames].effect_samples[i] = effect_probes[i].measured.exchange(0, std::memory_order_relaxed);
        branch_overlap_us = 0;
        branch_invalid = 0;
        texture_misses = {};
        last_producer = producer;
        queue_empty_us = queue_wake_us = static_water_draw_us = 0;
        reflection_pass_us = 0;
        last_swap = {};
        current_wait = {};
        previous = cur;
        scene_timestamp = cur.clock;
    }
    void write_samples() {
        static char block[65536];
        size_t used = 0;
        for (unsigned i = 0; i < frames; ++i) {
            const auto& s = samples[i];
            const int n = std::snprintf(block + used, sizeof(block) - used,
                "%llu,%llu,%llu,%llu,%llu,%llu,%llu,%u,%u,%u,%u,%u,%llu,%llu,%u,%u,%u,%u,%llu,%llu,%llu,%llu,%llu,%llu,%u,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%llu,%u,%u,%u,%u,%llu,%u",
                (unsigned long long)s.clock, (unsigned long long)s.wait,
                (unsigned long long)s.vs1, (unsigned long long)s.vs2,
                (unsigned long long)s.gl, (unsigned long long)s.texture,
                (unsigned long long)s.quad, s.quad_calls, s.draws, s.gpu_models,
                s.waits.packets, s.waits.retries, (unsigned long long)s.waits.blocked_us,
                (unsigned long long)s.waits.longest_us, s.waits.address, s.waits.info,
                s.waits.reference, s.waits.mask, (unsigned long long)s.waits.present_interval_us,
                (unsigned long long)s.swap.scene_us, (unsigned long long)s.swap.begin_us,
                (unsigned long long)s.swap.end_us, (unsigned long long)s.swap.displayed_us,
                (unsigned long long)s.swap.displayed_count, s.swap.frame, (unsigned long long)s.reflection_us,
                (unsigned long long)s.queue_empty_us, (unsigned long long)s.queue_wake_us,
                (unsigned long long)s.static_water_draw_us, (unsigned long long)s.producer.fence,
                (unsigned long long)s.producer.wait, (unsigned long long)s.producer.sleep,
                (unsigned long long)s.producer.critical, (unsigned long long)s.producer.mmio,
                (unsigned long long)s.textures.decode, (unsigned long long)s.textures.upload,
                (unsigned long long)s.textures.longest, s.textures.misses, s.textures.width,
                s.textures.height, s.textures.format, (unsigned long long)s.branch_overlap_us, s.branch_invalid);
            if (n <= 0 || size_t(n) >= sizeof(block) - used) break;
            used += size_t(n);
            for (u64 sample : s.effect_samples) {
                const int length = std::snprintf(block + used, sizeof(block) - used, ",%u,%u",
                                                 u32(sample >> 32), u32(sample));
                if (length <= 0 || size_t(length) >= sizeof(block) - used) stop("effect profile row overflow");
                used += size_t(length);
            }
            block[used++] = '\n';
        }
        size_t pos = 0;
        while (pos < used) {
            auto n = sceKernelWrite(log_fd, block + pos, used - pos);
            if (n <= 0) { sceKernelClose(log_fd); log_fd = -1; break; }
            pos += size_t(n);
        }
        previous = {};
    }
    void init_once() {
        if (checked) return;
        checked = true;
        char path[128];
        std::snprintf(path, sizeof(path), "%s/.prof", resolve_storage_root());
        const int fd = sceKernelOpen(path, O_RDONLY, 0);
        if (fd >= 0) {
            sceKernelClose(fd);
            enabled = true;
            branch_profile_enabled.store(true, std::memory_order_relaxed);
            std::snprintf(path, sizeof(path), "%s/.scene-profile.csv", resolve_storage_root());
            log_fd = sceKernelOpen(path, O_WRONLY | O_CREAT | O_TRUNC, 0666);
            if (log_fd >= 0) {
                static constexpr char header[] = "scene_time_us,ring_wait_us,vertex1_us,vertex2_us,gl_draw_us,texture_us,quad_us,quad_calls,draws,gpu_model_draws,wait_packets,wait_retries,blocked_wait_us,longest_wait_us,wait_addr,wait_info,wait_ref,wait_mask,present_interval_wait_us,prev_swap_scene_us,prev_swap_begin_us,prev_swap_end_us,displayed_time_us,displayed_count,prev_swap_frame,reflection_pass_us,queue_empty_us,queue_wake_us,static_water_draw_us,main_fence_sleep_us,main_wait_us,main_sleep_us,main_cs_wait_us,main_mmio_us,texture_decode_us,texture_upload_us,longest_texture_miss_us,texture_misses,miss_width,miss_height,miss_format,queue_empty_main_82286390_us,queue_empty_main_invalid,effect_setup_samples,effect_setup_sample_us,effect_enqueue_samples,effect_enqueue_sample_us,effect_parameters_samples,effect_parameters_sample_us,effect_transform_samples,effect_transform_sample_us,effect_signal_samples,effect_signal_sample_us\n";
                if (sceKernelWrite(log_fd, header, sizeof(header) - 1) != sizeof(header) - 1) {
                    sceKernelClose(log_fd);
                    log_fd = -1;
                }
            }
            window_start_us = sceKernelGetProcessTime();
        }
    }
    void on_hud_frame() {
        // Always update the L3+R3 HUD FPS & draw counter on every frame (even in menus and without /otosave/.prof).
        if (!hud_start_us) hud_start_us = sceKernelGetProcessTime();
        if (++hud_frames >= 30) {
            const u64 now = sceKernelGetProcessTime();
            const double dt_ms = double(now - hud_start_us) / 1000.0;
            const double fps = dt_ms > 0.0 ? (30000.0 / dt_ms) : 0.0;
            debug_menu::last_fps_x10.store(unsigned(fps * 10.0 + 0.5), std::memory_order_relaxed);
            debug_menu::last_draws.store(unsigned((hud_draws + 15u) / 30u), std::memory_order_relaxed);
            hud_frames = 0;
            hud_draws = 0;
            hud_start_us = now;
        }
    }
    void on_present() {
        if (!enabled) return;
        if (log_fd >= 0) sample_frame();
        if (++frames < 60) return;
        if (log_fd >= 0) write_samples();
        const u64 now = sceKernelGetProcessTime();
        const double dt_ms = double(now - window_start_us) / 1000.0;
        const double fps = dt_ms > 0.0 ? (60000.0 / dt_ms) : 0.0;
        const double inv = 1.0 / (60.0 * 1000.0);
        debug_menu::last_fps_x10.store(unsigned(fps * 10.0 + 0.5), std::memory_order_relaxed);
        debug_menu::last_gl_x10.store(unsigned(gl_draw_us * inv * 10.0 + 0.5), std::memory_order_relaxed);
        debug_menu::last_draws.store(unsigned(draws / 60u), std::memory_order_relaxed);
        const u64 slp = guest_sleep_us.exchange(0, std::memory_order_relaxed);
        const u64 mw = main_wait_us.load(std::memory_order_relaxed) - window_producer.wait;
        const u64 mslp = main_sleep_us.load(std::memory_order_relaxed) - window_producer.sleep;
        const u64 mcsw = main_cs_wait_us.load(std::memory_order_relaxed) - window_producer.critical;
        const u64 mmmio_c = main_mmio_calls.exchange(0, std::memory_order_relaxed);
        const u64 mmmio_u = main_mmio_us.load(std::memory_order_relaxed) - window_producer.mmio;
        window_producer.wait += mw;
        window_producer.sleep += mslp;
        window_producer.critical += mcsw;
        window_producer.mmio += mmmio_u;
        const u64 mcs = main_cs_calls.exchange(0, std::memory_order_relaxed);
        const u64 mimp = main_imp_calls.exchange(0, std::memory_order_relaxed);
        const unsigned nslots = std::min(main_imp_slot_count.load(std::memory_order_relaxed), kMaxMainImpSlots);
        const char* top_n[4]{"-", "-", "-", "-"};
        u32 top_c[4]{0, 0, 0, 0};
        for (unsigned i = 0; i < nslots; ++i) {
            const u32 c = main_imp_slots[i].count.exchange(0, std::memory_order_relaxed);
            if (!c || !main_imp_slots[i].name) continue;
            for (unsigned j = 0; j < 4; ++j) {
                if (c > top_c[j]) {
                    for (unsigned k = 3; k > j; --k) { top_c[k] = top_c[k - 1]; top_n[k] = top_n[k - 1]; }
                    top_c[j] = c; top_n[j] = main_imp_slots[i].name;
                    break;
                }
            }
        }
        trace("OTOMEDIUS PROF fps=%.1f frame=%.2fms ring=%.2f idle=%.2f mw=%.2f cs=%.0f imp=%.0f wait=%.2f vs1=%.2f vs2=%.2f gl=%.2f(dyn=%.2f,st=%.2f,sk=%.2f) dyn=%.0f+%.0fKB sm=%.0f/%.0f ep=%llu tex=%.2f quad=%.2f draws=%.1f(st=%.0f,bk=%.0f,dr=%.0f,q=%.0f) topology=%.1f/%.1f",
              fps, dt_ms / 60.0, ring_us * inv, idle_us * inv, mw * inv, mcs / 60.0, mimp / 60.0, wait_us * inv,
              vs_native_us * inv, vs2_us * inv, gl_draw_us * inv, gl_dyn_us * inv, gl_st_us * inv, gl_sk_us * inv,
              dyn_vbytes / (60.0 * 1024.0), dyn_ibytes / (60.0 * 1024.0),
              sm_hits / 60.0, sm_misses / 60.0,
              static_cast<unsigned long long>(ps4glVboPoolEpoch()), tex_us * inv,
              quad_us * inv, draws / 60.0,
              draws_static / 60.0, draws_bucket / 60.0, draws_direct / 60.0, quad_draws / 60.0, topology_hits / 60.0, gpu_model_draws / 60.0);
        trace("OTOMEDIUS MAIN slp=%.2f csw=%.2f mmio=%.0f(%.2f) pres=%.2f clr=%.2f sq=%.2f top=%s:%.0f,%s:%.0f,%s:%.0f,%s:%.0f",
              mslp * inv, mcsw * inv, mmmio_c / 60.0, mmmio_u * inv,
              present_us * inv, clr_us * inv, sq_us * inv,
              top_n[0], top_c[0] / 60.0, top_n[1], top_c[1] / 60.0,
              top_n[2], top_c[2] / 60.0, top_n[3], top_c[3] / 60.0);
        if (vs_stat_count) {
            for (unsigned i = 0; i < vs_stat_count; ++i)
                for (unsigned j = i + 1; j < vs_stat_count; ++j)
                    if (vs_stats[j].us > vs_stats[i].us) std::swap(vs_stats[i], vs_stats[j]);
            const unsigned nshow = std::min(vs_stat_count, 4u);
            char vbuf[512]; int vpos = 0;
            for (unsigned i = 0; i < nshow; ++i) {
                const auto& s = vs_stats[i];
                vpos += std::snprintf(vbuf + vpos, sizeof(vbuf) - size_t(vpos),
                                      "%s%016llx(m=%u,d=%.1f,v=%.0f,%.2fms)",
                                      i ? " " : "", (unsigned long long)s.hash, unsigned(s.mode),
                                      s.draws / 60.0, s.verts / 60.0, s.us * inv);
            }
            trace("OTOMEDIUS VS_TOP interp=%.2fms %s", vs_interp_us * inv, vbuf);
            if (ub_d[0] || ub_d[1] || ub_d[2] || ub_d[3] || ub_d[4]) {
                trace("OTOMEDIUS UBER_MISS skin=%.1f(%.0fv) small=%.1f(%.0fv) nm=%.1f(%.0fv) lgt=%.1f(%.0fv) p0=%.1f(%.0fv)",
                      ub_d[0]/60.0, ub_v[0]/60.0, ub_d[1]/60.0, ub_v[1]/60.0,
                      ub_d[2]/60.0, ub_v[2]/60.0, ub_d[3]/60.0, ub_v[3]/60.0,
                      ub_d[4]/60.0, ub_v[4]/60.0);
                std::memset(ub_d, 0, sizeof(ub_d));
                std::memset(ub_v, 0, sizeof(ub_v));
            }
            vs_stat_count = 0;
        }
        topology_hits = gpu_model_draws = 0;
        frames = 0;
        window_start_us = now;
        mesh_us = vs_native_us = vs_interp_us = vs2_us = gl_draw_us = gl_dyn_us = gl_st_us = gl_sk_us = dyn_vbytes = dyn_ibytes = tex_us = sprite_us = present_us = quad_us = swap_us = ring_us = 0;
        wait_us = idle_us = irq_us = imload_us = sq_us = clr_us = 0;
        draws = draws_static = draws_bucket = draws_direct = dr_u0 = dr_u1 = dr_tr = dr_ot = mesh_draws = quad_draws = quad_verts = interp_draws = interp_verts = native_verts = sm_hits = sm_misses = 0;
        top_interp_vs = top_interp_ps = last_quad_vs = 0;
        top_interp_verts = 0;
    }
};
static FrameProf prof{};
bool prof_is_enabled() { return prof.enabled; }
void prof_record_swap(u64 start, u64 end, unsigned frame) {
    prof.swap_us += end - start;
    if (prof.log_fd < 0 || !prof.scene_timestamp) return;
    OrbisVideoOutFlipStatus status{};
    const int port = main_video_port.load();
    if (port >= 0 && sceVideoOutGetFlipStatus(port, &status) < 0) status = {};
    prof.last_swap = {prof.scene_timestamp, start, end, status.ptime, status.num, frame};
    prof.scene_timestamp = 0;
}
void prof_add_idle_us(u64 us) { prof.idle_us += us; }
void prof_add_irq_us(u64 us) { prof.irq_us += us; }
void prof_add_sleep_us(u64 us) { prof.sleep_us.fetch_add(us, std::memory_order_relaxed); }
static u32 rgba_upload_buf[2048 * 2048];

static u64 fast_hash_bytes(const u8* data, u32 len) {
    // Sample up to 64 evenly-spaced 64-bit words plus length so static 1024x1024
    // textures validate in ~200 ns instead of memcmp'ing 1 MiB per draw.
    u64 h = 14695981039346656037ull ^ len;
    if (!data || !len) return h;
    const u32 step = std::max(8u, (len / 64u) & ~7u);
    for (u32 off = 0; off + 8 <= len; off += step) {
        u64 w;
        std::memcpy(&w, data + off, 8);
        h ^= w;
        h *= 1099511628211ull;
    }
    u64 tail = 0;
    const u32 rem = std::min(len, 8u);
    std::memcpy(&tail, data + len - rem, rem);
    h ^= tail;
    h *= 1099511628211ull;
    return h;
}

static GLuint compile_program(const char* vs_src, const char* fs_src,
                              const char* const* attribs, unsigned num_attribs) {
    GLuint prog = glCreateProgram();
    const char* srcs[2]{vs_src, fs_src};
    for (unsigned i = 0; i < 2; ++i) {
        GLuint sh = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(sh, 1, &srcs[i], nullptr);
        glCompileShader(sh);
        GLint ok = 0;
        glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
        if (!ok) {
            char info[512]{};
            GLsizei len = 0;
            glGetShaderInfoLog(sh, sizeof(info) - 1, &len, info);
            trace("OTOMEDIUS GNM SHADER LOG (%s): %s", i ? "FS" : "VS", info);
            stop(i ? "GNM scene FS compile failed" : "GNM scene VS compile failed");
        }
        glAttachShader(prog, sh);
        glDeleteShader(sh);
    }
    for (unsigned i = 0; i < num_attribs; ++i)
        glBindAttribLocation(prog, i, attribs[i]);
    glLinkProgram(prog);
    GLint ok = 0;
    glGetProgramiv(prog, GL_LINK_STATUS, &ok);
    if (!ok) stop("GNM scene program link failed");
    return prog;
}

// Use constant uniform offsets for every leaf. The PS4 shader backend previously
// faulted on a vertex shader with a dynamically indexed bone uniform array.
static GLuint compile_skin_program(const char* body, const char* fragment,
                                   const char* const* attributes, unsigned count) {
    std::string vertex = R"glsl(#version 100
attribute vec4 a_weight;
attribute vec4 a_bone;
uniform vec4 bank[120];
#define BONE(i) r0=bank[3*(i)]; r1=bank[3*(i)+1]; r2=bank[3*(i)+2];
#define PAIR(i) if(id<float((i)+1)){BONE(i)}else{BONE((i)+1)}
#define FOUR(i) if(id<float((i)+2)){PAIR(i)}else{PAIR((i)+2)}
#define EIGHT(i) if(id<float((i)+4)){FOUR(i)}else{FOUR((i)+4)}
void boneRows(float id, out vec4 r0, out vec4 r1, out vec4 r2) {
    if (id < 16.0) {
        if (id < 8.0) { EIGHT(0) } else { EIGHT(8) }
    } else if (id < 32.0) {
        if (id < 24.0) { EIGHT(16) } else { EIGHT(24) }
    } else { EIGHT(32) }
}
void addBone(float id, float weight, inout vec4 m0, inout vec4 m1, inout vec4 m2) {
    if (weight != 0.0) {
        vec4 r0,r1,r2;
        boneRows(id,r0,r1,r2);
        m0+=r0*weight; m1+=r1*weight; m2+=r2*weight;
    }
}
void blendedRows(out vec4 m0, out vec4 m1, out vec4 m2) {
    boneRows(a_bone.x,m0,m1,m2);
    m0*=a_weight.x; m1*=a_weight.x; m2*=a_weight.x;
    addBone(a_bone.y,a_weight.y,m0,m1,m2);
    addBone(a_bone.z,a_weight.z,m0,m1,m2);
    addBone(a_bone.w,a_weight.w,m0,m1,m2);
}
)glsl";
    vertex += body;
    return compile_program(vertex.c_str(), fragment, attributes, count);
}

static void ensure_init() {
    if (initialized) return;
    if (!scanout.frame && !scanout.program) open_scanout(1280, 720);

    glGenTextures(1, &scene_color_tex);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, scene_color_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1280, 720, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenFramebuffers(1, &scene_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, scene_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, scene_color_tex, 0);
    auto attach_ds = reinterpret_cast<void (*)()>(cordial_gl_proc("ps4glFramebufferDepthStencil"));
    if (!attach_ds) stop("missing ps4glFramebufferDepthStencil");
    attach_ds();

    glGenTextures(1, &refl_color_tex);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, refl_color_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    // Match scene_fbo (1280x720) so PS4 GNM viewport/scissor never shrinks to 320x180
    // across render-pass transitions on real hardware (water shader samples u_tex5 in [0,1] UV).
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1280, 720, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);

    glGenFramebuffers(1, &refl_fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, refl_fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, refl_color_tex, 0);
    attach_ds();
    glBindFramebuffer(GL_FRAMEBUFFER, 0);

    glGenTextures(1, &zero_tex);
    glBindTexture(GL_TEXTURE_2D, zero_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    const u32 zero_px = 0;
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &zero_px);

    glGenTextures(1, &black_opaque_tex);
    glBindTexture(GL_TEXTURE_2D, black_opaque_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    const u32 black_opaque_px = 0xff000000u;
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, &black_opaque_px);

    glGenBuffers(1, &mesh_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, mesh_vbo);
    glBufferData(GL_ARRAY_BUFFER, 32768 * 14 * 4 * sizeof(float), nullptr, GL_DYNAMIC_DRAW);
    glGenBuffers(1, &direct_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, direct_vbo);
    glBufferData(GL_ARRAY_BUFFER, 64, nullptr, GL_STATIC_DRAW);
    glGenBuffers(1, &mesh_ibo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, mesh_ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, 65536 * sizeof(u16), nullptr, GL_DYNAMIC_DRAW);
    // Every four consecutive effect vertices form the same two triangles.
    static u16 quad_indices[kQuadBatchVertices / 4 * 6];
    for (unsigned v = 0, i = 0; v < kQuadBatchVertices; v += 4) {
        quad_indices[i++] = u16(v);     quad_indices[i++] = u16(v + 1);
        quad_indices[i++] = u16(v + 2); quad_indices[i++] = u16(v);
        quad_indices[i++] = u16(v + 2); quad_indices[i++] = u16(v + 3);
    }
    glGenBuffers(1, &quad_ibo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, quad_ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, sizeof(quad_indices), quad_indices, GL_STATIC_DRAW);
    glGenBuffers(1, &sprite_vbo);
    glBindBuffer(GL_ARRAY_BUFFER, sprite_vbo);
    glBufferData(GL_ARRAY_BUFFER, 8192 * 8 * sizeof(float), nullptr, GL_DYNAMIC_DRAW);
    glGenBuffers(1, &sprite_ibo);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sprite_ibo);
    glBufferData(GL_ELEMENT_ARRAY_BUFFER, 12288 * sizeof(u16), nullptr, GL_DYNAMIC_DRAW);

    // 1. Depth pre-pass / toon outline (7e5b32412ea3cd1b) — per-vertex color allows 1 batch for all outlines!
    {
        const char* attribs[]{"a_pos", "a_col"};
        prog_depth = compile_program(
            "#version 100\n"
            "attribute vec4 a_pos; attribute vec4 a_col;\n"
            "varying vec4 v_col;\n"
            "void main(){ v_col = a_col; gl_Position = vec4(a_pos.x, a_pos.y, a_pos.w - 2.0*a_pos.z, a_pos.w); }\n",
            "#version 100\n"
            "precision highp float;\n"
            "varying vec4 v_col;\n"
            "void main(){ gl_FragColor = v_col; }\n",
            attribs, 2);
    }

    // 2. Stage diffuse (ea58fc1478f6e859)
    {
        const char* attribs[]{"a_pos", "a_v0", "a_v1"};
        prog_diffuse = compile_program(
            "#version 100\n"
            "attribute vec4 a_pos; attribute vec4 a_v0; attribute vec4 a_v1;\n"
            "varying vec4 v_v0; varying vec4 v_v1;\n"
            "void main(){ v_v0 = a_v0; v_v1 = a_v1; gl_Position = vec4(a_pos.x, a_pos.y, a_pos.w - 2.0*a_pos.z, a_pos.w); }\n",
            "#version 100\n"
            "precision highp float;\n"
            "varying vec4 v_v0; varying vec4 v_v1;\n"
            "uniform sampler2D u_tex0;\n"
            "uniform vec4 u_tint; uniform vec4 u_params;\n" // x=opacity, y=atest, z=aref, w=untextured
            "void main(){\n"
            "  vec4 texel = u_params.w > 0.5 ? vec4(1.0) : texture2D(u_tex0, v_v0.xy);\n"
            "  vec4 out_c = (texel * u_tint) * v_v1 * u_params.x;\n"
            "  if (u_params.y > 0.5 && out_c.a < u_params.z) discard;\n"
            "  gl_FragColor = clamp(out_c, 0.0, 1.0);\n"
            "}\n",
            attribs, 3);
        glUseProgram(prog_diffuse);
        glUniform1i(glGetUniformLocation(prog_diffuse, "u_tex0"), 0);
    }

    // 3. Stage uber (fae4b99e277848de)
    {
        const char* attribs[]{
            "a_pos", "a_v0", "a_v1", "a_v2", "a_v3", "a_v4", "a_v5",
            "a_v6", "a_v7", "a_v8", "a_v9", "a_v10", "a_v11", "a_v12"
        };
        prog_uber = compile_program(
            "#version 100\n"
            "attribute vec4 a_pos;\n"
            "attribute vec4 a_v0; attribute vec4 a_v1; attribute vec4 a_v2; attribute vec4 a_v3;\n"
            "attribute vec4 a_v4; attribute vec4 a_v5; attribute vec4 a_v6; attribute vec4 a_v7;\n"
            "attribute vec4 a_v8; attribute vec4 a_v9; attribute vec4 a_v10; attribute vec4 a_v11; attribute vec4 a_v12;\n"
            "varying vec4 v0; varying vec4 v1; varying vec4 v2; varying vec4 v3;\n"
            "varying vec4 v4; varying vec4 v5; varying vec4 v6; varying vec4 v7;\n"
            "varying vec4 v8; varying vec4 v9; varying vec4 v10; varying vec4 v11; varying vec4 v12;\n"
            "void main(){\n"
            "  v0=a_v0; v1=a_v1; v2=a_v2; v3=a_v3; v4=a_v4; v5=a_v5; v6=a_v6;\n"
            "  v7=a_v7; v8=a_v8; v9=a_v9; v10=a_v10; v11=a_v11; v12=a_v12;\n"
            "  gl_Position = vec4(a_pos.x, a_pos.y, a_pos.w - 2.0*a_pos.z, a_pos.w);\n"
            "}\n",
            "#version 100\n"
            "precision highp float;\n"
            "varying vec4 v0; varying vec4 v1; varying vec4 v2; varying vec4 v3;\n"
            "varying vec4 v4; varying vec4 v5; varying vec4 v6; varying vec4 v7;\n"
            "varying vec4 v8; varying vec4 v9; varying vec4 v10; varying vec4 v11; varying vec4 v12;\n"
            "uniform sampler2D u_tex0; uniform sampler2D u_tex1; uniform sampler2D u_tex2; uniform sampler2D u_tex5;\n"
            "uniform vec4 u_bools;\n"
            "uniform vec4 u_c0; uniform vec4 u_c2; uniform vec4 u_c3; uniform vec4 u_c4567;\n"
            "uniform vec4 u_c8a; uniform vec4 u_c254; uniform vec4 u_c255;\n"
            "void main(){\n"
            "  vec4 r0=v0, r6=v6, r7=v7, r8=v8, r9=v9, r10=v10;\n"
            "  r0.z = r6.w * u_c4567.x;\n"
            "  if (u_bools.y > 0.5) {\n"
            "    vec2 nxy = texture2D(u_tex2, v1.xy).xy * u_c254.w + u_c255.z;\n"
            "    float nz = sqrt(clamp(u_c254.y - dot(nxy, nxy), 0.0, 1.0));\n"
            "    vec3 N = vec3(nxy, nz);\n"
            "    vec3 H1 = normalize(v3.xyz + v2.xyz);\n"
            "    vec3 H2 = normalize(v4.xyz + v2.xyz);\n"
            "    float nl1 = max(dot(N, v3.xyz), u_c254.z);\n"
            "    float nl2 = max(dot(N, v4.xyz), u_c254.z);\n"
            "    float nh1 = max(dot(N, H1), u_c254.z);\n"
            "    float nh2 = max(dot(N, H2), u_c254.z);\n"
            "    r8.xyz = nl1 * r8.xyz + nl2 * r9.xyz;\n"
            "    float s1 = nh1 > 0.0 ? pow(nh1, u_c4567.y) : 0.0;\n"
            "    float s2 = nh2 > 0.0 ? pow(nh2, u_c4567.y) : 0.0;\n"
            "    r10.xyz = s1 * r10.xyz + s2 * v11.xyz;\n"
            "    r6.xyz = N;\n"
            "  }\n"
            "  if (u_bools.x > 0.5) {\n"
            "    vec4 dif = texture2D(u_tex0, r0.xy);\n"
            "    r7.xyz *= dif.xyz;\n"
            "    r8.xyz *= dif.xyz;\n"
            "    r0.z *= dif.w;\n"
            "  }\n"
            "  if (u_bools.z > 0.5) {\n"
            "    r10.xyz *= texture2D(u_tex1, r0.xy).xyz;\n"
            "  }\n"
            "  vec3 col = r7.xyz + v12.xyz + r8.xyz + r10.xyz;\n"
            "  if (u_bools.w > 0.5 && u_c254.z != u_c8a.x) {\n"
            "    vec2 euv = r6.xy * u_c255.xy + v5.xy;\n"
            "    col += (texture2D(u_tex5, euv).xyz * 2.0) * u_c0.y;\n"
            "  }\n"
            "  vec3 lit = (u_c4567.w * u_c3.xyz) * col - u_c2.xyz;\n"
            "  vec3 out_rgb = lit * r7.w + u_c2.xyz;\n"
            "  if (u_c254.z != u_c4567.z) out_rgb *= u_c254.x;\n"
            "  float out_a = u_c3.w * r0.z;\n"
            "  if (u_c8a.y > 0.5) {\n"
            "    if (u_c8a.w < 5.5 && out_a <= u_c8a.z) discard;\n"
            "    if (u_c8a.w >= 5.5 && out_a < u_c8a.z) discard;\n"
            "  }\n"
            "  gl_FragColor = clamp(vec4(out_rgb, out_a), 0.0, 1.0);\n"
            "}\n",
            attribs, 14);
        glUseProgram(prog_uber);
        glUniform1i(glGetUniformLocation(prog_uber, "u_tex0"), 0);
        glUniform1i(glGetUniformLocation(prog_uber, "u_tex1"), 1);
        glUniform1i(glGetUniformLocation(prog_uber, "u_tex2"), 2);
        glUniform1i(glGetUniformLocation(prog_uber, "u_tex5"), 3);
    }

    // 3a2. Stage uber compact normal-mapped (6 vec4s = 96 B/vert; VS computes euv from a_pos, FS computes uv1 via u_uvoff!)
    {
        const char* attribs[]{"a_pos", "a_v2a", "a_v3f", "a_v4u", "a_v7v", "a_v12"};
        prog_uber_norm = compile_program(
            "#version 100\n"
            "attribute vec4 a_pos; attribute vec4 a_v2a; attribute vec4 a_v3f;\n"
            "attribute vec4 a_v4u; attribute vec4 a_v7v; attribute vec4 a_v12;\n"
            "varying vec4 v_v2a; varying vec4 v_v3f; varying vec4 v_v4u;\n"
            "varying vec4 v_v7v; varying vec4 v_v12; varying vec2 v_euv;\n"
            "void main(){\n"
            "  v_v2a=a_v2a; v_v3f=a_v3f; v_v4u=a_v4u; v_v7v=a_v7v; v_v12=a_v12;\n"
            "  float iw = 1.0 / a_pos.w;\n"
            "  v_euv = vec2(a_pos.x * 0.5 * iw + 0.5, 0.5 - a_pos.y * 0.5 * iw);\n"
            "  gl_Position = vec4(a_pos.x, a_pos.y, a_pos.w - 2.0*a_pos.z, a_pos.w);\n"
            "}\n",
            "#version 100\n"
            "precision highp float;\n"
            "varying vec4 v_v2a; varying vec4 v_v3f; varying vec4 v_v4u;\n"
            "varying vec4 v_v7v; varying vec4 v_v12; varying vec2 v_euv;\n"
            "uniform sampler2D u_tex0; uniform sampler2D u_tex1; uniform sampler2D u_tex2; uniform sampler2D u_tex5;\n"
            "uniform vec4 u_bools;\n"
            "uniform vec4 u_c0; uniform vec4 u_c2; uniform vec4 u_c3; uniform vec4 u_c4567;\n"
            "uniform vec4 u_c8a; uniform vec4 u_c254; uniform vec4 u_c255;\n"
            "uniform vec4 u_l8; uniform vec4 u_l9; uniform vec4 u_l10; uniform vec4 u_l11; uniform vec4 u_uvoff;\n"
            "void main(){\n"
            "  vec2 uv0 = vec2(v_v4u.w, v_v7v.w);\n"
            "  float a_val = v_v2a.w * u_c4567.x;\n"
            "  vec2 nxy = texture2D(u_tex2, uv0 + u_uvoff.xy).xy * u_c254.w + u_c255.z;\n"
            "  float nz = sqrt(clamp(u_c254.y - dot(nxy, nxy), 0.0, 1.0));\n"
            "  vec3 N = vec3(nxy, nz);\n"
            "  vec3 H1 = normalize(v_v3f.xyz + v_v2a.xyz);\n"
            "  vec3 H2 = normalize(v_v4u.xyz + v_v2a.xyz);\n"
            "  float nl1 = max(dot(N, v_v3f.xyz), u_c254.z);\n"
            "  float nl2 = max(dot(N, v_v4u.xyz), u_c254.z);\n"
            "  float nh1 = max(dot(N, H1), u_c254.z);\n"
            "  float nh2 = max(dot(N, H2), u_c254.z);\n"
            "  vec3 r8 = nl1 * u_l8.xyz + nl2 * u_l9.xyz;\n"
            "  float s1 = nh1 > 0.0 ? pow(nh1, u_c4567.y) : 0.0;\n"
            "  float s2 = nh2 > 0.0 ? pow(nh2, u_c4567.y) : 0.0;\n"
            "  vec3 r10 = s1 * u_l10.xyz + s2 * u_l11.xyz;\n"
            "  vec3 r7 = v_v7v.xyz;\n"
            "  if (u_bools.x > 0.5) {\n"
            "    vec4 dif = texture2D(u_tex0, uv0);\n"
            "    r7 *= dif.xyz;\n"
            "    r8 *= dif.xyz;\n"
            "    a_val *= dif.w;\n"
            "  }\n"
            "  if (u_bools.z > 0.5) {\n"
            "    r10 *= texture2D(u_tex1, uv0).xyz;\n"
            "  }\n"
            "  vec3 col = r7 + v_v12.xyz + r8 + r10;\n"
            "  if (u_bools.w > 0.5 && u_c254.z != u_c8a.x) {\n"
            "    vec2 euv = N.xy * u_c255.xy + v_euv;\n"
            "    col += (texture2D(u_tex5, euv).xyz * 2.0) * u_c0.y;\n"
            "  }\n"
            "  vec3 lit = (u_c4567.w * u_c3.xyz) * col - u_c2.xyz;\n"
            "  vec3 out_rgb = lit * v_v3f.w + u_c2.xyz;\n"
            "  if (u_c254.z != u_c4567.z) out_rgb *= u_c254.x;\n"
            "  float out_a = u_c3.w * a_val;\n"
            "  if (u_c8a.y > 0.5) {\n"
            "    if (u_c8a.w < 5.5 && out_a <= u_c8a.z) discard;\n"
            "    if (u_c8a.w >= 5.5 && out_a < u_c8a.z) discard;\n"
            "  }\n"
            "  gl_FragColor = clamp(vec4(out_rgb, out_a), 0.0, 1.0);\n"
            "}\n",
            attribs, 6);
        glUseProgram(prog_uber_norm);
        glUniform1i(glGetUniformLocation(prog_uber_norm, "u_tex0"), 0);
        glUniform1i(glGetUniformLocation(prog_uber_norm, "u_tex1"), 1);
        glUniform1i(glGetUniformLocation(prog_uber_norm, "u_tex2"), 2);
        glUniform1i(glGetUniformLocation(prog_uber_norm, "u_tex5"), 3);
    }

    // 3b. Stage uber compact (when normal map bool bit 1 is off: 7 vec4s instead of 14 = 2x less vertex bandwidth)
    {
        const char* attribs[]{"a_pos", "a_uv", "a_v6", "a_v7", "a_v8", "a_v10", "a_v12"};
        prog_uber_simple = compile_program(
            "#version 100\n"
            "attribute vec4 a_pos; attribute vec4 a_uv; attribute vec4 a_v6;\n"
            "attribute vec4 a_v7; attribute vec4 a_v8; attribute vec4 a_v10; attribute vec4 a_v12;\n"
            "varying vec4 v_uv; varying vec4 v6; varying vec4 v7;\n"
            "varying vec4 v8; varying vec4 v10; varying vec4 v12;\n"
            "void main(){\n"
            "  v_uv=a_uv; v6=a_v6; v7=a_v7; v8=a_v8; v10=a_v10; v12=a_v12;\n"
            "  gl_Position = vec4(a_pos.x, a_pos.y, a_pos.w - 2.0*a_pos.z, a_pos.w);\n"
            "}\n",
            "#version 100\n"
            "precision highp float;\n"
            "varying vec4 v_uv; varying vec4 v6; varying vec4 v7;\n"
            "varying vec4 v8; varying vec4 v10; varying vec4 v12;\n"
            "uniform sampler2D u_tex0; uniform sampler2D u_tex1; uniform sampler2D u_tex5;\n"
            "uniform vec4 u_bools;\n"
            "uniform vec4 u_c0; uniform vec4 u_c2; uniform vec4 u_c3; uniform vec4 u_c4567;\n"
            "uniform vec4 u_c8a; uniform vec4 u_c254; uniform vec4 u_c255;\n"
            "void main(){\n"
            "  vec4 r7=v7, r8=v8, r10=v10;\n"
            "  float a_val = v6.w * u_c4567.x;\n"
            "  if (u_bools.x > 0.5) {\n"
            "    vec4 dif = texture2D(u_tex0, v_uv.xy);\n"
            "    r7.xyz *= dif.xyz;\n"
            "    r8.xyz *= dif.xyz;\n"
            "    a_val *= dif.w;\n"
            "  }\n"
            "  if (u_bools.z > 0.5) {\n"
            "    r10.xyz *= texture2D(u_tex1, v_uv.xy).xyz;\n"
            "  }\n"
            "  vec3 col = r7.xyz + v12.xyz + r8.xyz + r10.xyz;\n"
            "  if (u_bools.w > 0.5 && u_c254.z != u_c8a.x) {\n"
            "    vec2 euv = v6.xy * u_c255.xy + v_uv.zw;\n"
            "    col += (texture2D(u_tex5, euv).xyz * 2.0) * u_c0.y;\n"
            "  }\n"
            "  vec3 lit = (u_c4567.w * u_c3.xyz) * col - u_c2.xyz;\n"
            "  vec3 out_rgb = lit * r7.w + u_c2.xyz;\n"
            "  if (u_c254.z != u_c4567.z) out_rgb *= u_c254.x;\n"
            "  float out_a = u_c3.w * a_val;\n"
            "  if (u_c8a.y > 0.5) {\n"
            "    if (u_c8a.w < 5.5 && out_a <= u_c8a.z) discard;\n"
            "    if (u_c8a.w >= 5.5 && out_a < u_c8a.z) discard;\n"
            "  }\n"
            "  gl_FragColor = clamp(vec4(out_rgb, out_a), 0.0, 1.0);\n"
            "}\n",
            attribs, 7);
        glUseProgram(prog_uber_simple);
        glUniform1i(glGetUniformLocation(prog_uber_simple, "u_tex0"), 0);
        glUniform1i(glGetUniformLocation(prog_uber_simple, "u_tex1"), 1);
        glUniform1i(glGetUniformLocation(prog_uber_simple, "u_tex5"), 3);
    }

    // 3c. Stage uber tiny (no normal/spec/env maps: 4 vec4s = 64 bytes/vert = 3.5x less vertex bandwidth!)
    {
        const char* attribs[]{"a_pos", "a_uv", "a_lit", "a_add"};
        prog_uber_tiny = compile_program(
            "#version 100\n"
            "attribute vec4 a_pos; attribute vec4 a_uv; attribute vec4 a_lit; attribute vec4 a_add;\n"
            "varying vec4 v_uv; varying vec4 v_lit; varying vec4 v_add;\n"
            "void main(){\n"
            "  v_uv=a_uv; v_lit=a_lit; v_add=a_add;\n"
            "  gl_Position = vec4(a_pos.x, a_pos.y, a_pos.w - 2.0*a_pos.z, a_pos.w);\n"
            "}\n",
            "#version 100\n"
            "precision highp float;\n"
            "varying vec4 v_uv; varying vec4 v_lit; varying vec4 v_add;\n"
            "uniform sampler2D u_tex0;\n"
            "uniform vec4 u_bools; uniform vec4 u_c2; uniform vec4 u_c3;\n"
            "uniform vec4 u_c4567; uniform vec4 u_c8a; uniform vec4 u_c254;\n"
            "void main(){\n"
            "  vec3 lit_c = v_lit.xyz;\n"
            "  float a_val = v_uv.z * u_c4567.x;\n"
            "  if (u_bools.x > 0.5) {\n"
            "    vec4 dif = texture2D(u_tex0, v_uv.xy);\n"
            "    lit_c *= dif.xyz;\n"
            "    a_val *= dif.w;\n"
            "  }\n"
            "  vec3 col = lit_c + v_add.xyz;\n"
            "  vec3 lit = (u_c4567.w * u_c3.xyz) * col - u_c2.xyz;\n"
            "  vec3 out_rgb = lit * v_uv.w + u_c2.xyz;\n"
            "  if (u_c254.z != u_c4567.z) out_rgb *= u_c254.x;\n"
            "  float out_a = u_c3.w * a_val;\n"
            "  if (u_c8a.y > 0.5) {\n"
            "    if (u_c8a.w < 5.5 && out_a <= u_c8a.z) discard;\n"
            "    if (u_c8a.w >= 5.5 && out_a < u_c8a.z) discard;\n"
            "  }\n"
            "  gl_FragColor = clamp(vec4(out_rgb, out_a), 0.0, 1.0);\n"
            "}\n",
            attribs, 4);
        glUseProgram(prog_uber_tiny);
        glUniform1i(glGetUniformLocation(prog_uber_tiny, "u_tex0"), 0);
    }

    // 3d. GPU-side static uber-tiny (transforms, lights & shades static city/stage meshes on GPU!)
    {
        const char* attribs[]{"a_pos_u", "a_nrm_v", "a_col"};
        prog_uber_static = compile_program(
            "#version 100\n"
            "attribute vec4 a_pos_u; attribute vec4 a_nrm_v; attribute vec4 a_col;\n"
            "varying vec4 v_uv; varying vec4 v_lit; varying vec4 v_add;\n"
            "uniform vec4 u_m0; uniform vec4 u_m1; uniform vec4 u_m2;\n"
            "uniform vec4 u_mvp0; uniform vec4 u_mvp1; uniform vec4 u_mvp2; uniform vec4 u_mvp3;\n"
            "uniform vec4 u_eye; uniform vec4 u_uv_fog; uniform vec4 u_fog_y;\n"
            "uniform vec4 u_hemi_dir; uniform vec4 u_hemi_c0; uniform vec4 u_hemi_cd;\n"
            "uniform vec4 u_vcol_add; uniform vec4 u_rim_col;\n"
            "uniform vec4 u_ld0; uniform vec4 u_lc0; uniform vec4 u_ls0;\n"
            "uniform vec4 u_ld1; uniform vec4 u_lc1; uniform vec4 u_ls1;\n"
            "void main(){\n"
            "  vec4 p = vec4(a_pos_u.xyz, 1.0);\n"
            "  vec3 wpos = vec3(dot(u_m0, p), dot(u_m1, p), dot(u_m2, p));\n"
            "  vec4 op = vec4(dot(u_mvp0, p), dot(u_mvp1, p), dot(u_mvp2, p), dot(u_mvp3, p));\n"
            "  vec3 wn = normalize(vec3(dot(u_m0.xyz, a_nrm_v.xyz), dot(u_m1.xyz, a_nrm_v.xyz), dot(u_m2.xyz, a_nrm_v.xyz)));\n"
            "  vec3 V = normalize(u_eye.xyz - wpos);\n"
            "  vec3 amb = vec3(0.0);\n"
            "  if (u_fog_y.w > 0.5) {\n"
            "    float h = (-dot(wn, u_hemi_dir.xyz)) * u_hemi_dir.w + u_hemi_dir.w;\n"
            "    amb = (a_col.rgb + u_vcol_add.xyz) * (u_hemi_cd.xyz * h + u_hemi_c0.xyz);\n"
            "  }\n"
            "  float fog = 1.0;\n"
            "  if (u_eye.w > 0.5) {\n"
            "    float f0 = u_fog_y.z - clamp(op.z * u_uv_fog.w + u_uv_fog.z, 0.0, 1.0);\n"
            "    float f1 = u_fog_y.z - clamp(wpos.y * u_fog_y.y + u_fog_y.x, 0.0, 1.0);\n"
            "    fog = min(f0, f1);\n"
            "  }\n"
            "  vec3 rim = vec3(0.0);\n"
            "  if (u_hemi_cd.w > 0.5) {\n"
            "    float nv = abs(dot(V, wn));\n"
            "    rim = (u_vcol_add.w * (u_fog_y.z - nv)) * u_rim_col.xyz;\n"
            "  }\n"
            "  float ndl0 = max(-dot(wn, u_ld0.xyz), 0.0);\n"
            "  float ndl1 = max(-dot(wn, u_ld1.xyz), 0.0);\n"
            "  vec3 dif = u_lc0.xyz * ndl0 + u_lc1.xyz * ndl1;\n"
            "  vec3 spc = vec3(0.0);\n"
            "  if (u_rim_col.w > 0.5) {\n"
            "    if (u_ls0.w > 0.5) {\n"
            "      float ndh0 = max(dot(wn, normalize(V - u_ld0.xyz)), 0.0);\n"
            "      if (ndh0 > 0.0) spc += u_ls0.xyz * pow(ndh0, u_hemi_c0.w);\n"
            "    }\n"
            "    if (u_ls1.w > 0.5) {\n"
            "      float ndh1 = max(dot(wn, normalize(V - u_ld1.xyz)), 0.0);\n"
            "      if (ndh1 > 0.0) spc += u_ls1.xyz * pow(ndh1, u_hemi_c0.w);\n"
            "    }\n"
            "  }\n"
            "  v_uv = vec4(a_pos_u.w + u_uv_fog.x, a_nrm_v.w + u_uv_fog.y, a_col.a, fog);\n"
            "  v_lit = vec4(amb + dif, 0.0);\n"
            "  v_add = vec4(rim + spc, 0.0);\n"
            "  gl_Position = vec4(op.x, op.y, op.w - 2.0 * op.z, op.w);\n"
            "}\n",
            "#version 100\n"
            "precision highp float;\n"
            "varying vec4 v_uv; varying vec4 v_lit; varying vec4 v_add;\n"
            "uniform sampler2D u_tex0;\n"
            "uniform vec4 u_bools; uniform vec4 u_c2; uniform vec4 u_c3;\n"
            "uniform vec4 u_c4567; uniform vec4 u_c8a; uniform vec4 u_c254;\n"
            "void main(){\n"
            "  vec3 lit_c = v_lit.xyz;\n"
            "  float a_val = v_uv.z * u_c4567.x;\n"
            "  if (u_bools.x > 0.5) {\n"
            "    vec4 dif = texture2D(u_tex0, v_uv.xy);\n"
            "    lit_c *= dif.xyz;\n"
            "    a_val *= dif.w;\n"
            "  }\n"
            "  vec3 col = lit_c + v_add.xyz;\n"
            "  vec3 lit = (u_c4567.w * u_c3.xyz) * col - u_c2.xyz;\n"
            "  vec3 out_rgb = lit * v_uv.w + u_c2.xyz;\n"
            "  if (u_c254.z != u_c4567.z) out_rgb *= u_c254.x;\n"
            "  float out_a = u_c3.w * a_val;\n"
            "  if (u_c8a.y > 0.5) {\n"
            "    if (u_c8a.w < 5.5 && out_a <= u_c8a.z) discard;\n"
            "    if (u_c8a.w >= 5.5 && out_a < u_c8a.z) discard;\n"
            "  }\n"
            "  gl_FragColor = clamp(vec4(out_rgb, out_a), 0.0, 1.0);\n"
            "}\n",
            attribs, 3);
        glUseProgram(prog_uber_static);
        glUniform1i(glGetUniformLocation(prog_uber_static, "u_tex0"), 0);
    }

    // 3e. GPU-side static uber-simple (uber_pack==1: spec + env maps, reuses 12-float VBO)
    {
        const char* attribs[]{"a_pos_u", "a_nrm_v", "a_col"};
        prog_uber_simple_static = compile_program(
            "#version 100\n"
            "attribute vec4 a_pos_u; attribute vec4 a_nrm_v; attribute vec4 a_col;\n"
            "varying vec4 v_uv; varying vec4 v6; varying vec4 v7;\n"
            "varying vec4 v8; varying vec4 v10; varying vec4 v12;\n"
            "uniform vec4 u_m0; uniform vec4 u_m1; uniform vec4 u_m2;\n"
            "uniform vec4 u_mvp0; uniform vec4 u_mvp1; uniform vec4 u_mvp2; uniform vec4 u_mvp3;\n"
            "uniform vec4 u_eye; uniform vec4 u_uv_fog; uniform vec4 u_fog_y;\n"
            "uniform vec4 u_hemi_dir; uniform vec4 u_hemi_c0; uniform vec4 u_hemi_cd;\n"
            "uniform vec4 u_vcol_add; uniform vec4 u_rim_col;\n"
            "uniform vec4 u_ld0; uniform vec4 u_lc0; uniform vec4 u_ls0;\n"
            "uniform vec4 u_ld1; uniform vec4 u_lc1; uniform vec4 u_ls1;\n"
            "void main(){\n"
            "  vec4 p = vec4(a_pos_u.xyz, 1.0);\n"
            "  vec3 wpos = vec3(dot(u_m0, p), dot(u_m1, p), dot(u_m2, p));\n"
            "  vec4 op = vec4(dot(u_mvp0, p), dot(u_mvp1, p), dot(u_mvp2, p), dot(u_mvp3, p));\n"
            "  vec3 wn = normalize(vec3(dot(u_m0.xyz, a_nrm_v.xyz), dot(u_m1.xyz, a_nrm_v.xyz), dot(u_m2.xyz, a_nrm_v.xyz)));\n"
            "  vec3 V = normalize(u_eye.xyz - wpos);\n"
            "  vec3 amb = vec3(0.0);\n"
            "  if (u_fog_y.w > 0.5) {\n"
            "    float h = (-dot(wn, u_hemi_dir.xyz)) * u_hemi_dir.w + u_hemi_dir.w;\n"
            "    amb = (a_col.rgb + u_vcol_add.xyz) * (u_hemi_cd.xyz * h + u_hemi_c0.xyz);\n"
            "  }\n"
            "  float fog = 1.0;\n"
            "  if (u_eye.w > 0.5) {\n"
            "    float f0 = u_fog_y.z - clamp(op.z * u_uv_fog.w + u_uv_fog.z, 0.0, 1.0);\n"
            "    float f1 = u_fog_y.z - clamp(wpos.y * u_fog_y.y + u_fog_y.x, 0.0, 1.0);\n"
            "    fog = min(f0, f1);\n"
            "  }\n"
            "  vec3 rim = vec3(0.0);\n"
            "  if (u_hemi_cd.w > 0.5) {\n"
            "    float nv = abs(dot(V, wn));\n"
            "    rim = (u_vcol_add.w * (u_fog_y.z - nv)) * u_rim_col.xyz;\n"
            "  }\n"
            "  float ndl0 = max(-dot(wn, u_ld0.xyz), 0.0);\n"
            "  float ndl1 = max(-dot(wn, u_ld1.xyz), 0.0);\n"
            "  vec3 dif = u_lc0.xyz * ndl0 + u_lc1.xyz * ndl1;\n"
            "  vec3 spc = vec3(0.0);\n"
            "  if (u_rim_col.w > 0.5) {\n"
            "    if (u_ls0.w > 0.5) {\n"
            "      float ndh0 = max(dot(wn, normalize(V - u_ld0.xyz)), 0.0);\n"
            "      if (ndh0 > 0.0) spc += u_ls0.xyz * pow(ndh0, u_hemi_c0.w);\n"
            "    }\n"
            "    if (u_ls1.w > 0.5) {\n"
            "      float ndh1 = max(dot(wn, normalize(V - u_ld1.xyz)), 0.0);\n"
            "      if (ndh1 > 0.0) spc += u_ls1.xyz * pow(ndh1, u_hemi_c0.w);\n"
            "    }\n"
            "  }\n"
            "  float iw = 1.0 / op.w;\n"
            "  v_uv = vec4(a_pos_u.w + u_uv_fog.x, a_nrm_v.w + u_uv_fog.y, op.x * 0.5 * iw + 0.5, 0.5 - op.y * 0.5 * iw);\n"
            "  v6 = vec4(wn, a_col.a);\n"
            "  v7 = vec4(amb, fog);\n"
            "  v8 = vec4(dif, 0.0);\n"
            "  v10 = vec4(spc, 0.0);\n"
            "  v12 = vec4(rim, 0.0);\n"
            "  gl_Position = vec4(op.x, op.y, op.w - 2.0 * op.z, op.w);\n"
            "}\n",
            "#version 100\n"
            "precision highp float;\n"
            "varying vec4 v_uv; varying vec4 v6; varying vec4 v7;\n"
            "varying vec4 v8; varying vec4 v10; varying vec4 v12;\n"
            "uniform sampler2D u_tex0; uniform sampler2D u_tex1; uniform sampler2D u_tex5;\n"
            "uniform vec4 u_bools;\n"
            "uniform vec4 u_c0; uniform vec4 u_c2; uniform vec4 u_c3; uniform vec4 u_c4567;\n"
            "uniform vec4 u_c8a; uniform vec4 u_c254; uniform vec4 u_c255;\n"
            "void main(){\n"
            "  vec4 r7=v7, r8=v8, r10=v10;\n"
            "  float a_val = v6.w * u_c4567.x;\n"
            "  if (u_bools.x > 0.5) {\n"
            "    vec4 dif = texture2D(u_tex0, v_uv.xy);\n"
            "    r7.xyz *= dif.xyz;\n"
            "    r8.xyz *= dif.xyz;\n"
            "    a_val *= dif.w;\n"
            "  }\n"
            "  if (u_bools.z > 0.5) {\n"
            "    r10.xyz *= texture2D(u_tex1, v_uv.xy).xyz;\n"
            "  }\n"
            "  vec3 col = r7.xyz + v12.xyz + r8.xyz + r10.xyz;\n"
            "  if (u_bools.w > 0.5 && u_c254.z != u_c8a.x) {\n"
            "    vec2 euv = v6.xy * u_c255.xy + v_uv.zw;\n"
            "    col += (texture2D(u_tex5, euv).xyz * 2.0) * u_c0.y;\n"
            "  }\n"
            "  vec3 lit = (u_c4567.w * u_c3.xyz) * col - u_c2.xyz;\n"
            "  vec3 out_rgb = lit * r7.w + u_c2.xyz;\n"
            "  if (u_c254.z != u_c4567.z) out_rgb *= u_c254.x;\n"
            "  float out_a = u_c3.w * a_val;\n"
            "  if (u_c8a.y > 0.5) {\n"
            "    if (u_c8a.w < 5.5 && out_a <= u_c8a.z) discard;\n"
            "    if (u_c8a.w >= 5.5 && out_a < u_c8a.z) discard;\n"
            "  }\n"
            "  gl_FragColor = clamp(vec4(out_rgb, out_a), 0.0, 1.0);\n"
            "}\n",
            attribs, 3);
        glUseProgram(prog_uber_simple_static);
        glUniform1i(glGetUniformLocation(prog_uber_simple_static, "u_tex0"), 0);
        glUniform1i(glGetUniformLocation(prog_uber_simple_static, "u_tex1"), 1);
        glUniform1i(glGetUniformLocation(prog_uber_simple_static, "u_tex5"), 3);
    }

    // 3f. GPU-side static uber-norm (uber_pack==3: normal-mapped static buildings 100% on PS4 GPU!)
    {
        const char* attribs[]{"a_pos_u", "a_nrm_v", "a_col", "a_tan", "a_bin"};
        prog_uber_norm_static = compile_program(
            "#version 100\n"
            "attribute vec4 a_pos_u; attribute vec4 a_nrm_v; attribute vec4 a_col;\n"
            "attribute vec4 a_tan; attribute vec4 a_bin;\n"
            "varying vec4 v_v2a; varying vec4 v_v3f; varying vec4 v_v4u;\n"
            "varying vec4 v_v7v; varying vec4 v_v12; varying vec2 v_euv;\n"
            "uniform vec4 u_m0; uniform vec4 u_m1; uniform vec4 u_m2;\n"
            "uniform vec4 u_mvp0; uniform vec4 u_mvp1; uniform vec4 u_mvp2; uniform vec4 u_mvp3;\n"
            "uniform vec4 u_eye; uniform vec4 u_uv_fog; uniform vec4 u_fog_y;\n"
            "uniform vec4 u_hemi_dir; uniform vec4 u_hemi_c0; uniform vec4 u_hemi_cd;\n"
            "uniform vec4 u_vcol_add; uniform vec4 u_rim_col;\n"
            "uniform vec4 u_nm_l1; uniform vec4 u_nm_l2;\n"
            "vec3 to_ts(vec3 v, vec3 T, vec3 B, vec3 N){\n"
            "  return normalize(vec3(dot(v, T), dot(v, B), dot(v, N)));\n"
            "}\n"
            "void main(){\n"
            "  vec4 p = vec4(a_pos_u.xyz, 1.0);\n"
            "  vec3 wpos = vec3(dot(u_m0, p), dot(u_m1, p), dot(u_m2, p));\n"
            "  vec4 op = vec4(dot(u_mvp0, p), dot(u_mvp1, p), dot(u_mvp2, p), dot(u_mvp3, p));\n"
            "  vec3 wn = normalize(vec3(dot(u_m0.xyz, a_nrm_v.xyz), dot(u_m1.xyz, a_nrm_v.xyz), dot(u_m2.xyz, a_nrm_v.xyz)));\n"
            "  vec3 T = vec3(dot(u_m0.xyz, a_tan.xyz), dot(u_m1.xyz, a_tan.xyz), dot(u_m2.xyz, a_tan.xyz));\n"
            "  vec3 B = vec3(dot(u_m0.xyz, a_bin.xyz), dot(u_m1.xyz, a_bin.xyz), dot(u_m2.xyz, a_bin.xyz));\n"
            "  vec3 V = normalize(u_eye.xyz - wpos);\n"
            "  vec3 amb = vec3(0.0);\n"
            "  if (u_fog_y.w > 0.5) {\n"
            "    float h = (-dot(wn, u_hemi_dir.xyz)) * u_hemi_dir.w + u_hemi_dir.w;\n"
            "    amb = (a_col.rgb + u_vcol_add.xyz) * (u_hemi_cd.xyz * h + u_hemi_c0.xyz);\n"
            "  }\n"
            "  float fog = 1.0;\n"
            "  if (u_eye.w > 0.5) {\n"
            "    float f0 = u_fog_y.z - clamp(op.z * u_uv_fog.w + u_uv_fog.z, 0.0, 1.0);\n"
            "    float f1 = u_fog_y.z - clamp(wpos.y * u_fog_y.y + u_fog_y.x, 0.0, 1.0);\n"
            "    fog = min(f0, f1);\n"
            "  }\n"
            "  vec3 rim = vec3(0.0);\n"
            "  if (u_hemi_cd.w > 0.5) {\n"
            "    float nv = abs(dot(V, wn));\n"
            "    rim = (u_vcol_add.w * (u_fog_y.z - nv)) * u_rim_col.xyz;\n"
            "  }\n"
            "  v_v2a = vec4(to_ts(V, T, B, wn), a_col.a);\n"
            "  v_v3f = vec4(to_ts(-u_nm_l1.xyz, T, B, wn), fog);\n"
            "  v_v4u = vec4(to_ts(-u_nm_l2.xyz, T, B, wn), a_pos_u.w + u_uv_fog.x);\n"
            "  v_v7v = vec4(amb, a_nrm_v.w + u_uv_fog.y);\n"
            "  v_v12 = vec4(rim, 0.0);\n"
            "  float iw = 1.0 / op.w;\n"
            "  v_euv = vec2(op.x * 0.5 * iw + 0.5, 0.5 - op.y * 0.5 * iw);\n"
            "  gl_Position = vec4(op.x, op.y, op.w - 2.0 * op.z, op.w);\n"
            "}\n",
            "#version 100\n"
            "precision highp float;\n"
            "varying vec4 v_v2a; varying vec4 v_v3f; varying vec4 v_v4u;\n"
            "varying vec4 v_v7v; varying vec4 v_v12; varying vec2 v_euv;\n"
            "uniform sampler2D u_tex0; uniform sampler2D u_tex1; uniform sampler2D u_tex2; uniform sampler2D u_tex5;\n"
            "uniform vec4 u_bools;\n"
            "uniform vec4 u_c0; uniform vec4 u_c2; uniform vec4 u_c3; uniform vec4 u_c4567;\n"
            "uniform vec4 u_c8a; uniform vec4 u_c254; uniform vec4 u_c255;\n"
            "uniform vec4 u_l8; uniform vec4 u_l9; uniform vec4 u_l10; uniform vec4 u_l11; uniform vec4 u_uvoff;\n"
            "void main(){\n"
            "  vec2 uv0 = vec2(v_v4u.w, v_v7v.w);\n"
            "  float a_val = v_v2a.w * u_c4567.x;\n"
            "  vec2 nxy = texture2D(u_tex2, uv0 + u_uvoff.xy).xy * u_c254.w + u_c255.z;\n"
            "  float nz = sqrt(clamp(u_c254.y - dot(nxy, nxy), 0.0, 1.0));\n"
            "  vec3 N = vec3(nxy, nz);\n"
            "  vec3 H1 = normalize(v_v3f.xyz + v_v2a.xyz);\n"
            "  vec3 H2 = normalize(v_v4u.xyz + v_v2a.xyz);\n"
            "  float nl1 = max(dot(N, v_v3f.xyz), u_c254.z);\n"
            "  float nl2 = max(dot(N, v_v4u.xyz), u_c254.z);\n"
            "  float nh1 = max(dot(N, H1), u_c254.z);\n"
            "  float nh2 = max(dot(N, H2), u_c254.z);\n"
            "  vec3 r8 = nl1 * u_l8.xyz + nl2 * u_l9.xyz;\n"
            "  float s1 = nh1 > 0.0 ? pow(nh1, u_c4567.y) : 0.0;\n"
            "  float s2 = nh2 > 0.0 ? pow(nh2, u_c4567.y) : 0.0;\n"
            "  vec3 r10 = s1 * u_l10.xyz + s2 * u_l11.xyz;\n"
            "  vec3 r7 = v_v7v.xyz;\n"
            "  if (u_bools.x > 0.5) {\n"
            "    vec4 dif = texture2D(u_tex0, uv0);\n"
            "    r7 *= dif.xyz;\n"
            "    r8 *= dif.xyz;\n"
            "    a_val *= dif.w;\n"
            "  }\n"
            "  if (u_bools.z > 0.5) {\n"
            "    r10 *= texture2D(u_tex1, uv0).xyz;\n"
            "  }\n"
            "  vec3 col = r7 + v_v12.xyz + r8 + r10;\n"
            "  if (u_bools.w > 0.5 && u_c254.z != u_c8a.x) {\n"
            "    vec2 euv = N.xy * u_c255.xy + v_euv;\n"
            "    col += (texture2D(u_tex5, euv).xyz * 2.0) * u_c0.y;\n"
            "  }\n"
            "  vec3 lit = (u_c4567.w * u_c3.xyz) * col - u_c2.xyz;\n"
            "  vec3 out_rgb = lit * v_v3f.w + u_c2.xyz;\n"
            "  if (u_c254.z != u_c4567.z) out_rgb *= u_c254.x;\n"
            "  float out_a = u_c3.w * a_val;\n"
            "  if (u_c8a.y > 0.5) {\n"
            "    if (u_c8a.w < 5.5 && out_a <= u_c8a.z) discard;\n"
            "    if (u_c8a.w >= 5.5 && out_a < u_c8a.z) discard;\n"
            "  }\n"
            "  gl_FragColor = clamp(vec4(out_rgb, out_a), 0.0, 1.0);\n"
            "}\n",
            attribs, 5);
        glUseProgram(prog_uber_norm_static);
        glUniform1i(glGetUniformLocation(prog_uber_norm_static, "u_tex0"), 0);
        glUniform1i(glGetUniformLocation(prog_uber_norm_static, "u_tex1"), 1);
        glUniform1i(glGetUniformLocation(prog_uber_norm_static, "u_tex2"), 2);
        glUniform1i(glGetUniformLocation(prog_uber_norm_static, "u_tex5"), 3);
    }

    // 3g. Animated uber-tiny; per-vertex weights and indices address a draw-local bone palette.
    {
        const char* attribs[]{"a_pos_u", "a_nrm_v", "a_col", "a_weight", "a_bone"};
        prog_uber_skin = compile_skin_program(
            "attribute vec4 a_pos_u; attribute vec4 a_nrm_v; attribute vec4 a_col;\n"
            "varying vec4 v_uv; varying vec4 v_lit; varying vec4 v_add;\n"
            "uniform vec4 u_vp0; uniform vec4 u_vp1; uniform vec4 u_vp2; uniform vec4 u_vp3;\n"
            "uniform vec4 u_eye; uniform vec4 u_uv_fog; uniform vec4 u_fog_y;\n"
            "uniform vec4 u_hemi_dir; uniform vec4 u_hemi_c0; uniform vec4 u_hemi_cd;\n"
            "uniform vec4 u_vcol_add; uniform vec4 u_rim_col;\n"
            "uniform vec4 u_ld0; uniform vec4 u_lc0; uniform vec4 u_ls0;\n"
            "uniform vec4 u_ld1; uniform vec4 u_lc1; uniform vec4 u_ls1;\n"
            "void main(){\n"
            "  vec4 m0,m1,m2; blendedRows(m0,m1,m2);\n"
            "  vec4 p = vec4(a_pos_u.xyz, 1.0);\n"
            "  vec3 wpos = vec3(dot(m0, p), dot(m1, p), dot(m2, p));\n"
            "  vec4 wp = vec4(wpos, 1.0);\n"
            "  vec4 op = vec4(dot(u_vp0, wp), dot(u_vp1, wp), dot(u_vp2, wp), dot(u_vp3, wp));\n"
            "  vec3 wn = normalize(vec3(dot(m0.xyz, a_nrm_v.xyz), dot(m1.xyz, a_nrm_v.xyz), dot(m2.xyz, a_nrm_v.xyz)));\n"
            "  vec3 V = normalize(u_eye.xyz - wpos);\n"
            "  vec3 amb = vec3(0.0);\n"
            "  if (u_fog_y.w > 0.5) {\n"
            "    float h = (-dot(wn, u_hemi_dir.xyz)) * u_hemi_dir.w + u_hemi_dir.w;\n"
            "    amb = (a_col.rgb + u_vcol_add.xyz) * (u_hemi_cd.xyz * h + u_hemi_c0.xyz);\n"
            "  }\n"
            "  float fog = 1.0;\n"
            "  if (u_eye.w > 0.5) {\n"
            "    float f0 = u_fog_y.z - clamp(op.z * u_uv_fog.w + u_uv_fog.z, 0.0, 1.0);\n"
            "    float f1 = u_fog_y.z - clamp(wpos.y * u_fog_y.y + u_fog_y.x, 0.0, 1.0);\n"
            "    fog = min(f0, f1);\n"
            "  }\n"
            "  vec3 rim = vec3(0.0);\n"
            "  if (u_hemi_cd.w > 0.5) {\n"
            "    float nv = abs(dot(V, wn));\n"
            "    rim = (u_vcol_add.w * (u_fog_y.z - nv)) * u_rim_col.xyz;\n"
            "  }\n"
            "  float ndl0 = max(-dot(wn, u_ld0.xyz), 0.0);\n"
            "  float ndl1 = max(-dot(wn, u_ld1.xyz), 0.0);\n"
            "  vec3 dif = u_lc0.xyz * ndl0 + u_lc1.xyz * ndl1;\n"
            "  vec3 spc = vec3(0.0);\n"
            "  if (u_rim_col.w > 0.5) {\n"
            "    if (u_ls0.w > 0.5) {\n"
            "      float ndh0 = max(dot(wn, normalize(V - u_ld0.xyz)), 0.0);\n"
            "      if (ndh0 > 0.0) spc += u_ls0.xyz * pow(ndh0, u_hemi_c0.w);\n"
            "    }\n"
            "    if (u_ls1.w > 0.5) {\n"
            "      float ndh1 = max(dot(wn, normalize(V - u_ld1.xyz)), 0.0);\n"
            "      if (ndh1 > 0.0) spc += u_ls1.xyz * pow(ndh1, u_hemi_c0.w);\n"
            "    }\n"
            "  }\n"
            "  v_uv = vec4(a_pos_u.w + u_uv_fog.x, a_nrm_v.w + u_uv_fog.y, a_col.a, fog);\n"
            "  v_lit = vec4(amb + dif, 0.0);\n"
            "  v_add = vec4(rim + spc, 0.0);\n"
            "  gl_Position = vec4(op.x, op.y, op.w - 2.0 * op.z, op.w);\n"
            "}\n",
            "#version 100\n"
            "precision highp float;\n"
            "varying vec4 v_uv; varying vec4 v_lit; varying vec4 v_add;\n"
            "uniform sampler2D u_tex0;\n"
            "uniform vec4 u_bools; uniform vec4 u_c2; uniform vec4 u_c3;\n"
            "uniform vec4 u_c4567; uniform vec4 u_c8a; uniform vec4 u_c254;\n"
            "void main(){\n"
            "  vec3 lit_c = v_lit.xyz;\n"
            "  float a_val = v_uv.z * u_c4567.x;\n"
            "  if (u_bools.x > 0.5) {\n"
            "    vec4 dif = texture2D(u_tex0, v_uv.xy);\n"
            "    lit_c *= dif.xyz;\n"
            "    a_val *= dif.w;\n"
            "  }\n"
            "  vec3 col = lit_c + v_add.xyz;\n"
            "  vec3 lit = (u_c4567.w * u_c3.xyz) * col - u_c2.xyz;\n"
            "  vec3 out_rgb = lit * v_uv.w + u_c2.xyz;\n"
            "  if (u_c254.z != u_c4567.z) out_rgb *= u_c254.x;\n"
            "  float out_a = u_c3.w * a_val;\n"
            "  if (u_c8a.y > 0.5) {\n"
            "    if (u_c8a.w < 5.5 && out_a <= u_c8a.z) discard;\n"
            "    if (u_c8a.w >= 5.5 && out_a < u_c8a.z) discard;\n"
            "  }\n"
            "  gl_FragColor = clamp(vec4(out_rgb, out_a), 0.0, 1.0);\n"
            "}\n",
            attribs, 5);
        glUseProgram(prog_uber_skin);
        glUniform1i(glGetUniformLocation(prog_uber_skin, "u_tex0"), 0);
    }

    // 3h. Animated uber-simple with specular and environment maps.
    {
        const char* attribs[]{"a_pos_u", "a_nrm_v", "a_col", "a_weight", "a_bone"};
        prog_uber_simple_skin = compile_skin_program(
            "attribute vec4 a_pos_u; attribute vec4 a_nrm_v; attribute vec4 a_col;\n"
            "varying vec4 v_uv; varying vec4 v6; varying vec4 v7;\n"
            "varying vec4 v8; varying vec4 v10; varying vec4 v12;\n"
            "uniform vec4 u_vp0; uniform vec4 u_vp1; uniform vec4 u_vp2; uniform vec4 u_vp3;\n"
            "uniform vec4 u_eye; uniform vec4 u_uv_fog; uniform vec4 u_fog_y;\n"
            "uniform vec4 u_hemi_dir; uniform vec4 u_hemi_c0; uniform vec4 u_hemi_cd;\n"
            "uniform vec4 u_vcol_add; uniform vec4 u_rim_col;\n"
            "uniform vec4 u_ld0; uniform vec4 u_lc0; uniform vec4 u_ls0;\n"
            "uniform vec4 u_ld1; uniform vec4 u_lc1; uniform vec4 u_ls1;\n"
            "void main(){\n"
            "  vec4 m0,m1,m2; blendedRows(m0,m1,m2);\n"
            "  vec4 p = vec4(a_pos_u.xyz, 1.0);\n"
            "  vec3 wpos = vec3(dot(m0, p), dot(m1, p), dot(m2, p));\n"
            "  vec4 wp = vec4(wpos, 1.0);\n"
            "  vec4 op = vec4(dot(u_vp0, wp), dot(u_vp1, wp), dot(u_vp2, wp), dot(u_vp3, wp));\n"
            "  vec3 wn = normalize(vec3(dot(m0.xyz, a_nrm_v.xyz), dot(m1.xyz, a_nrm_v.xyz), dot(m2.xyz, a_nrm_v.xyz)));\n"
            "  vec3 V = normalize(u_eye.xyz - wpos);\n"
            "  vec3 amb = vec3(0.0);\n"
            "  if (u_fog_y.w > 0.5) {\n"
            "    float h = (-dot(wn, u_hemi_dir.xyz)) * u_hemi_dir.w + u_hemi_dir.w;\n"
            "    amb = (a_col.rgb + u_vcol_add.xyz) * (u_hemi_cd.xyz * h + u_hemi_c0.xyz);\n"
            "  }\n"
            "  float fog = 1.0;\n"
            "  if (u_eye.w > 0.5) {\n"
            "    float f0 = u_fog_y.z - clamp(op.z * u_uv_fog.w + u_uv_fog.z, 0.0, 1.0);\n"
            "    float f1 = u_fog_y.z - clamp(wpos.y * u_fog_y.y + u_fog_y.x, 0.0, 1.0);\n"
            "    fog = min(f0, f1);\n"
            "  }\n"
            "  vec3 rim = vec3(0.0);\n"
            "  if (u_hemi_cd.w > 0.5) {\n"
            "    float nv = abs(dot(V, wn));\n"
            "    rim = (u_vcol_add.w * (u_fog_y.z - nv)) * u_rim_col.xyz;\n"
            "  }\n"
            "  float ndl0 = max(-dot(wn, u_ld0.xyz), 0.0);\n"
            "  float ndl1 = max(-dot(wn, u_ld1.xyz), 0.0);\n"
            "  vec3 dif = u_lc0.xyz * ndl0 + u_lc1.xyz * ndl1;\n"
            "  vec3 spc = vec3(0.0);\n"
            "  if (u_rim_col.w > 0.5) {\n"
            "    if (u_ls0.w > 0.5) {\n"
            "      float ndh0 = max(dot(wn, normalize(V - u_ld0.xyz)), 0.0);\n"
            "      if (ndh0 > 0.0) spc += u_ls0.xyz * pow(ndh0, u_hemi_c0.w);\n"
            "    }\n"
            "    if (u_ls1.w > 0.5) {\n"
            "      float ndh1 = max(dot(wn, normalize(V - u_ld1.xyz)), 0.0);\n"
            "      if (ndh1 > 0.0) spc += u_ls1.xyz * pow(ndh1, u_hemi_c0.w);\n"
            "    }\n"
            "  }\n"
            "  float iw = 1.0 / op.w;\n"
            "  v_uv = vec4(a_pos_u.w + u_uv_fog.x, a_nrm_v.w + u_uv_fog.y, op.x * 0.5 * iw + 0.5, 0.5 - op.y * 0.5 * iw);\n"
            "  v6 = vec4(wn, a_col.a);\n"
            "  v7 = vec4(amb, fog);\n"
            "  v8 = vec4(dif, 0.0);\n"
            "  v10 = vec4(spc, 0.0);\n"
            "  v12 = vec4(rim, 0.0);\n"
            "  gl_Position = vec4(op.x, op.y, op.w - 2.0 * op.z, op.w);\n"
            "}\n",
            "#version 100\n"
            "precision highp float;\n"
            "varying vec4 v_uv; varying vec4 v6; varying vec4 v7;\n"
            "varying vec4 v8; varying vec4 v10; varying vec4 v12;\n"
            "uniform sampler2D u_tex0; uniform sampler2D u_tex1; uniform sampler2D u_tex5;\n"
            "uniform vec4 u_bools;\n"
            "uniform vec4 u_c0; uniform vec4 u_c2; uniform vec4 u_c3; uniform vec4 u_c4567;\n"
            "uniform vec4 u_c8a; uniform vec4 u_c254; uniform vec4 u_c255;\n"
            "void main(){\n"
            "  vec4 r7=v7, r8=v8, r10=v10;\n"
            "  float a_val = v6.w * u_c4567.x;\n"
            "  if (u_bools.x > 0.5) {\n"
            "    vec4 dif = texture2D(u_tex0, v_uv.xy);\n"
            "    r7.xyz *= dif.xyz;\n"
            "    r8.xyz *= dif.xyz;\n"
            "    a_val *= dif.w;\n"
            "  }\n"
            "  if (u_bools.z > 0.5) {\n"
            "    r10.xyz *= texture2D(u_tex1, v_uv.xy).xyz;\n"
            "  }\n"
            "  vec3 col = r7.xyz + v12.xyz + r8.xyz + r10.xyz;\n"
            "  if (u_bools.w > 0.5 && u_c254.z != u_c8a.x) {\n"
            "    vec2 euv = v6.xy * u_c255.xy + v_uv.zw;\n"
            "    col += (texture2D(u_tex5, euv).xyz * 2.0) * u_c0.y;\n"
            "  }\n"
            "  vec3 lit = (u_c4567.w * u_c3.xyz) * col - u_c2.xyz;\n"
            "  vec3 out_rgb = lit * r7.w + u_c2.xyz;\n"
            "  if (u_c254.z != u_c4567.z) out_rgb *= u_c254.x;\n"
            "  float out_a = u_c3.w * a_val;\n"
            "  if (u_c8a.y > 0.5) {\n"
            "    if (u_c8a.w < 5.5 && out_a <= u_c8a.z) discard;\n"
            "    if (u_c8a.w >= 5.5 && out_a < u_c8a.z) discard;\n"
            "  }\n"
            "  gl_FragColor = clamp(vec4(out_rgb, out_a), 0.0, 1.0);\n"
            "}\n",
            attribs, 5);
        glUseProgram(prog_uber_simple_skin);
        glUniform1i(glGetUniformLocation(prog_uber_simple_skin, "u_tex0"), 0);
        glUniform1i(glGetUniformLocation(prog_uber_simple_skin, "u_tex1"), 1);
        glUniform1i(glGetUniformLocation(prog_uber_simple_skin, "u_tex5"), 3);
    }

    // 4. Stage environment (fb09318d7970ff0e) — compact 4 vec4s (64 B/vert instead of 112 B/vert)
    {
        const char* attribs[]{"a_pos", "a_uv01", "a_uv23", "a_uv4f"};
        prog_env = compile_program(
            "#version 100\n"
            "attribute vec4 a_pos; attribute vec4 a_uv01; attribute vec4 a_uv23; attribute vec4 a_uv4f;\n"
            "varying vec4 v_uv01; varying vec4 v_uv23; varying vec4 v_uv4f;\n"
            "void main(){\n"
            "  v_uv01=a_uv01; v_uv23=a_uv23; v_uv4f=a_uv4f;\n"
            "  gl_Position = vec4(a_pos.x, a_pos.y, a_pos.w - 2.0*a_pos.z, a_pos.w);\n"
            "}\n",
            "#version 100\n"
            "precision highp float;\n"
            "varying vec4 v_uv01; varying vec4 v_uv23; varying vec4 v_uv4f;\n"
            "uniform sampler2D u_tex0; uniform sampler2D u_tex1; uniform sampler2D u_tex2; uniform sampler2D u_tex5;\n"
            "uniform vec4 u_c0; uniform vec4 u_c1; uniform vec4 u_c2345; uniform vec4 u_c6a; uniform vec4 u_c254; uniform vec4 u_c255;\n"
            "void main(){\n"
            "  float h = texture2D(u_tex0, v_uv01.xy).w;\n"
            "  vec2 uv0 = v_uv01.xy + (v_uv4f.xy * u_c6a.x) * h;\n"
            "  vec4 r6 = texture2D(u_tex2, v_uv01.zw);\n"
            "  vec3 r4t = texture2D(u_tex0, uv0).xyz;\n"
            "  vec4 r7 = texture2D(u_tex5, v_uv23.zw);\n"
            "  float ao = texture2D(u_tex1, v_uv23.xy).w;\n"
            "  vec3 base = mix(r4t, r6.xyz, r6.w) * u_c255.x + r7.xyz * r7.w + vec3((u_c254.z - ao) * u_c2345.y);\n"
            "  vec3 lit = (u_c1.xyz * u_c2345.w) * base - u_c0.xyz;\n"
            "  vec3 out_rgb = lit * v_uv4f.w + u_c0.xyz;\n"
            "  if (u_c254.y != u_c2345.z) out_rgb *= u_c254.x;\n"
            "  float out_a = u_c1.w * u_c2345.x;\n"
            "  if (u_c6a.y > 0.5 && out_a < u_c6a.z) discard;\n"
            "  gl_FragColor = clamp(vec4(out_rgb, out_a), 0.0, 1.0);\n"
            "}\n",
            attribs, 4);
        glUseProgram(prog_env);
        glUniform1i(glGetUniformLocation(prog_env, "u_tex0"), 0);
        glUniform1i(glGetUniformLocation(prog_env, "u_tex1"), 1);
        glUniform1i(glGetUniformLocation(prog_env, "u_tex2"), 2);
        glUniform1i(glGetUniformLocation(prog_env, "u_tex5"), 3);
    }

    // 4b. Ocean / Water Reflection Shader (ps=1cf05f8c67e69ce9 + vs=2cfee0e29cc382f0, exact 1:1)
    {
        const char* attribs[]{"a_pos", "a_uv01", "a_view", "a_refl"};
        prog_water = compile_program(
            "#version 100\n"
            "attribute vec4 a_pos;\n"
            "attribute vec4 a_uv01;\n"
            "attribute vec4 a_view;\n"
            "attribute vec4 a_refl;\n"
            "varying vec4 v_uv01;\n"
            "varying vec4 v_view;\n"
            "varying vec4 v_refl;\n"
            "void main(){\n"
            "  gl_Position = vec4(a_pos.x, a_pos.y, a_pos.w - 2.0*a_pos.z, a_pos.w);\n"
            "  v_uv01 = a_uv01;\n"
            "  v_view = a_view;\n"
            "  v_refl = a_refl;\n"
            "}\n",
            "#version 100\n"
            "precision highp float;\n"
            "uniform sampler2D u_tex1;\n"
            "uniform sampler2D u_tex2;\n"
            "uniform sampler2D u_tex5;\n"
            "uniform vec4 u_c0;\n"
            "uniform vec4 u_c1;\n"
            "uniform vec4 u_c234;\n"
            "uniform vec4 u_c255;\n"
            "varying vec4 v_uv01;\n"
            "varying vec4 v_view;\n"
            "varying vec4 v_refl;\n"
            "void main(){\n"
            "  vec2 n1_xy = texture2D(u_tex2, v_uv01.xy).rg * 2.0 - 1.0;\n"
            "  vec2 n2_xy = texture2D(u_tex1, v_uv01.zw).rg * 2.0 - 1.0;\n"
            "  float n1_z = sqrt(clamp(1.0 - dot(n1_xy, n1_xy), 0.0, 1.0));\n"
            "  float n2_z = sqrt(clamp(1.0 - dot(n2_xy, n2_xy), 0.0, 1.0));\n"
            "  vec3 N = normalize(mix(vec3(n1_xy, n1_z), vec3(n2_xy, n2_z), 0.5));\n"
            "  vec2 uv_r = v_refl.xy + N.xy * u_c255.xy;\n"
            "  if (u_c234.w > 0.5) uv_r.y = 1.0 - uv_r.y;\n"
            "  vec3 refl = texture2D(u_tex5, clamp(uv_r, 0.0, 1.0)).rgb * 2.0;\n"
            "  vec3 V = normalize(v_view.xyz);\n"
            "  float fresnel = 1.0 - dot(N, V);\n"
            "  float k = fresnel * fresnel * u_c234.z;\n"
            "  vec3 rgb = k * refl + u_c1.rgb;\n"
            "  float alpha = (k * (1.0 - u_c1.a) + u_c1.a) * v_refl.z;\n"
            "  vec3 col = mix(u_c0.rgb, rgb * u_c234.y, v_view.w);\n"
            "  if (u_c234.x != 0.0) col *= 0.5;\n"
            "  gl_FragColor = clamp(vec4(col, alpha), 0.0, 1.0);\n"
            "}\n",
            attribs, 4);
        glUseProgram(prog_water);
        glUniform1i(glGetUniformLocation(prog_water, "u_tex1"), 0);
        glUniform1i(glGetUniformLocation(prog_water, "u_tex2"), 1);
        glUniform1i(glGetUniformLocation(prog_water, "u_tex5"), 2);
    }

    // 4b-static. GPU-side static Ocean / Water Shader (18,144-index ocean 100% on PS4 GPU!)
    {
        const char* attribs[]{"a_pos_a"};
        prog_water_static = compile_program(
            "#version 100\n"
            "attribute vec4 a_pos_a;\n"
            "uniform vec4 u_m0; uniform vec4 u_m1; uniform vec4 u_m2;\n"
            "uniform vec4 u_vp0; uniform vec4 u_vp1; uniform vec4 u_vp2; uniform vec4 u_vp3;\n"
            "uniform vec4 u_t; uniform vec4 u_b; uniform vec4 u_n; uniform vec4 u_eye;\n"
            "uniform vec4 u_uv; uniform vec4 u_fog; uniform vec4 u_uvscale;\n"
            "varying vec4 v_uv01; varying vec4 v_view; varying vec4 v_refl;\n"
            "void main(){\n"
            "  vec4 lp = vec4(a_pos_a.xyz, 1.0);\n"
            "  vec4 wp = vec4(dot(u_m0, lp), dot(u_m1, lp), dot(u_m2, lp), 1.0);\n"
            "  vec4 cp = vec4(dot(u_vp0, wp), dot(u_vp1, wp), dot(u_vp2, wp), dot(u_vp3, wp));\n"
            "  gl_Position = vec4(cp.x, cp.y, cp.w - 2.0 * cp.z, cp.w);\n"
            "  v_uv01 = vec4(wp.x * u_uvscale.x + u_uv.x, wp.z * u_uvscale.x + u_uv.y,\n"
            "                wp.x * u_uvscale.y + u_uv.z, wp.z * u_uvscale.y + u_uv.w);\n"
            "  vec3 V = normalize(u_eye.xyz - wp.xyz);\n"
            "  float fog = 1.0;\n"
            "  if (u_eye.w != 0.0) {\n"
            "    float f0 = 1.0 - clamp(cp.z * u_fog.y + u_fog.x, 0.0, 1.0);\n"
            "    float f1 = 1.0 - clamp(wp.y * u_fog.w + u_fog.z, 0.0, 1.0);\n"
            "    fog = min(f0, f1);\n"
            "  }\n"
            "  v_view = vec4(dot(V, u_t.xyz), dot(V, u_b.xyz), dot(V, u_n.xyz), fog);\n"
            "  float icw = abs(cp.w) > 1e-6 ? (1.0 / cp.w) : 0.0;\n"
            "  v_refl = vec4(cp.x * 0.5 * icw + 0.5, 1.0 - (cp.y * 0.5 * icw + 0.5), a_pos_a.w, 1.0);\n"
            "}\n",
            "#version 100\n"
            "precision highp float;\n"
            "uniform sampler2D u_tex1;\n"
            "uniform sampler2D u_tex2;\n"
            "uniform sampler2D u_tex5;\n"
            "uniform vec4 u_c0;\n"
            "uniform vec4 u_c1;\n"
            "uniform vec4 u_c234;\n"
            "uniform vec4 u_c255;\n"
            "varying vec4 v_uv01;\n"
            "varying vec4 v_view;\n"
            "varying vec4 v_refl;\n"
            "void main(){\n"
            "  vec2 n1_xy = texture2D(u_tex2, v_uv01.xy).rg * 2.0 - 1.0;\n"
            "  vec2 n2_xy = texture2D(u_tex1, v_uv01.zw).rg * 2.0 - 1.0;\n"
            "  float n1_z = sqrt(clamp(1.0 - dot(n1_xy, n1_xy), 0.0, 1.0));\n"
            "  float n2_z = sqrt(clamp(1.0 - dot(n2_xy, n2_xy), 0.0, 1.0));\n"
            "  vec3 N = normalize(mix(vec3(n1_xy, n1_z), vec3(n2_xy, n2_z), 0.5));\n"
            "  vec2 uv_r = v_refl.xy + N.xy * u_c255.xy;\n"
            "  if (u_c234.w > 0.5) uv_r.y = 1.0 - uv_r.y;\n"
            "  vec3 refl = texture2D(u_tex5, clamp(uv_r, 0.0, 1.0)).rgb * 2.0;\n"
            "  vec3 V = normalize(v_view.xyz);\n"
            "  float fresnel = 1.0 - dot(N, V);\n"
            "  float k = fresnel * fresnel * u_c234.z;\n"
            "  vec3 rgb = k * refl + u_c1.rgb;\n"
            "  float alpha = (k * (1.0 - u_c1.a) + u_c1.a) * v_refl.z;\n"
            "  vec3 col = mix(u_c0.rgb, rgb * u_c234.y, v_view.w);\n"
            "  if (u_c234.x != 0.0) col *= 0.5;\n"
            "  gl_FragColor = clamp(vec4(col, alpha), 0.0, 1.0);\n"
            "}\n",
            attribs, 1);
        glUseProgram(prog_water_static);
        glUniform1i(glGetUniformLocation(prog_water_static, "u_tex1"), 0);
        glUniform1i(glGetUniformLocation(prog_water_static, "u_tex2"), 1);
        glUniform1i(glGetUniformLocation(prog_water_static, "u_tex5"), 2);
    }

    // 4c. Unlit Fogged Cloud / Sky / Effect Shader (ps=7df5254ff3b3012f + vs=91402b0b65013b9d, exact 1:1)
    {
        const char* attribs[]{"a_pos", "a_v0", "a_v1"};
        prog_unlit = compile_program(
            "#version 100\n"
            "attribute vec4 a_pos; attribute vec4 a_v0; attribute vec4 a_v1;\n"
            "varying vec4 v_v0; varying vec4 v_v1;\n"
            "void main(){\n"
            "  v_v0 = a_v0; v_v1 = a_v1;\n"
            "  gl_Position = vec4(a_pos.x, a_pos.y, a_pos.w - 2.0*a_pos.z, a_pos.w);\n"
            "}\n",
            "#version 100\n"
            "precision highp float;\n"
            "varying vec4 v_v0; varying vec4 v_v1;\n"
            "uniform sampler2D u_tex0;\n"
            "uniform vec4 u_c0;\n"
            "uniform vec4 u_c12;\n"
            "uniform vec4 u_c3a;\n"
            "void main(){\n"
            "  vec4 t = texture2D(u_tex0, v_v0.xy) * u_c12;\n"
            "  float alpha = t.a * v_v1.a;\n"
            "  if (u_c3a.y > 0.5 && alpha < u_c3a.z) discard;\n"
            "  vec3 col = mix(u_c0.rgb, t.rgb * v_v1.rgb, v_v0.z);\n"
            "  if (u_c3a.x != 0.0) col *= 0.5;\n"
            "  gl_FragColor = clamp(vec4(col, alpha), 0.0, 1.0);\n"
            "}\n",
            attribs, 3);
        glUseProgram(prog_unlit);
        glUniform1i(glGetUniformLocation(prog_unlit, "u_tex0"), 0);
    }

    // 4d. Parallax Cloud / Sky / Building Shader (ps=e0431ef410324219 + vs=b94771958ceb468f, exact 1:1)
    {
        const char* attribs[]{"a_pos", "a_uv01", "a_uv34", "a_fog"};
        prog_parallax = compile_program(
            "#version 100\n"
            "attribute vec4 a_pos; attribute vec4 a_uv01; attribute vec4 a_uv34; attribute vec4 a_fog;\n"
            "varying vec4 v_uv01; varying vec4 v_uv34; varying vec4 v_fog;\n"
            "void main(){\n"
            "  v_uv01 = a_uv01; v_uv34 = a_uv34; v_fog = a_fog;\n"
            "  gl_Position = vec4(a_pos.x, a_pos.y, a_pos.w - 2.0*a_pos.z, a_pos.w);\n"
            "}\n",
            "#version 100\n"
            "precision highp float;\n"
            "varying vec4 v_uv01; varying vec4 v_uv34; varying vec4 v_fog;\n"
            "uniform sampler2D u_tex0;\n"
            "uniform sampler2D u_tex2;\n"
            "uniform sampler2D u_tex5;\n"
            "uniform vec4 u_c0;\n"
            "uniform vec4 u_c1;\n"
            "uniform vec4 u_c234;\n"
            "uniform vec4 u_c255;\n"
            "void main(){\n"
            "  float h = texture2D(u_tex0, v_uv01.xy).a;\n"
            "  vec2 uv0 = v_uv01.xy + (v_uv34.zw * u_c234.w) * h;\n"
            "  vec4 t2 = texture2D(u_tex2, v_uv01.zw);\n"
            "  vec3 t0 = texture2D(u_tex0, uv0).rgb;\n"
            "  vec4 t5 = texture2D(u_tex5, v_uv34.xy);\n"
            "  vec3 base = mix(t0, t2.rgb, t2.a);\n"
            "  vec3 rgb = (base * u_c255.w + t5.rgb * t5.a) * (u_c1.rgb * u_c234.z);\n"
            "  vec3 col = mix(u_c0.rgb, rgb, v_fog.w);\n"
            "  if (u_c234.y != 0.0) col *= u_c255.x;\n"
            "  float alpha = u_c234.x * u_c1.a;\n"
            "  gl_FragColor = clamp(vec4(col, alpha), 0.0, 1.0);\n"
            "}\n",
            attribs, 4);
        glUseProgram(prog_parallax);
        glUniform1i(glGetUniformLocation(prog_parallax, "u_tex0"), 0);
        glUniform1i(glGetUniformLocation(prog_parallax, "u_tex2"), 1);
        glUniform1i(glGetUniformLocation(prog_parallax, "u_tex5"), 2);
    }

    // 5. 2D HUD Sprite (53b38b50a59b6c3c)
    {
        const char* attribs[]{"a_pos", "a_col", "a_uv"};
        prog_sprite = compile_program(
            "#version 100\n"
            "attribute vec2 a_pos; attribute vec4 a_col; attribute vec2 a_uv;\n"
            "varying vec4 v_col; varying vec2 v_uv;\n"
            "void main(){\n"
            "  v_col = a_col; v_uv = a_uv;\n"
            "  gl_Position = vec4(a_pos.x / 640.0 - 1.0, 1.0 - a_pos.y / 360.0, 0.0, 1.0);\n"
            "}\n",
            "#version 100\n"
            "precision highp float;\n"
            "varying vec4 v_col; varying vec2 v_uv;\n"
            "uniform sampler2D u_tex0; uniform vec4 u_alpha;\n" // x=atest, y=aref, z=use_tex
            "void main(){\n"
            "  vec4 c = u_alpha.z > 0.5 ? texture2D(u_tex0, v_uv) * v_col : v_col;\n"
            "  if (u_alpha.x > 0.5 && c.a < u_alpha.y) discard;\n"
            "  gl_FragColor = c;\n"
            "}\n",
            attribs, 3);
        glUseProgram(prog_sprite);
        glUniform1i(glGetUniformLocation(prog_sprite, "u_tex0"), 0);
    }

    // 6. YUV->RGB movie quad shader (c1849d826b3bdeb5)
    {
        const char* attribs[]{"a_pos", "a_uv"};
        prog_movie = compile_program(
            "#version 100\n"
            "attribute vec2 a_pos; attribute vec2 a_uv;\n"
            "varying vec2 v_uv;\n"
            "void main(){\n"
            "  v_uv = a_uv;\n"
            "  gl_Position = vec4(a_pos.x / 640.0 - 1.0, 1.0 - a_pos.y / 360.0, 0.0, 1.0);\n"
            "}\n",
            "#version 100\n"
            "precision highp float;\n"
            "varying vec2 v_uv;\n"
            "uniform sampler2D u_tex_y; uniform sampler2D u_tex_u; uniform sampler2D u_tex_v;\n"
            "uniform vec4 u_c0; uniform vec4 u_c1; uniform vec4 u_c2;\n"
            "void main(){\n"
            "  float y = texture2D(u_tex_y, v_uv).r * u_c1.x;\n"
            "  float u = texture2D(u_tex_u, v_uv).r;\n"
            "  float v = texture2D(u_tex_v, v_uv).r;\n"
            "  float r = clamp(y + u_c0.x + v * u_c1.y, 0.0, 1.0);\n"
            "  float g = clamp(y + u_c0.z + u * u_c2.x + v * u_c2.y + u_c1.w + u_c0.w, 0.0, 1.0);\n"
            "  float b = clamp(y + u_c0.y + u * u_c1.z, 0.0, 1.0);\n"
            "  gl_FragColor = vec4(r, g, b, 1.0);\n"
            "}\n",
            attribs, 2);
        glUseProgram(prog_movie);
        glUniform1i(glGetUniformLocation(prog_movie, "u_tex_y"), 0);
        glUniform1i(glGetUniformLocation(prog_movie, "u_tex_u"), 1);
        glUniform1i(glGetUniformLocation(prog_movie, "u_tex_v"), 2);
    }

    u_depth_c0 = glGetUniformLocation(prog_depth, "u_c0");
    u_diff_tint = glGetUniformLocation(prog_diffuse, "u_tint");
    u_diff_params = glGetUniformLocation(prog_diffuse, "u_params");
    u_uber_bools = glGetUniformLocation(prog_uber, "u_bools");
    u_uber_c0 = glGetUniformLocation(prog_uber, "u_c0");
    u_uber_c2 = glGetUniformLocation(prog_uber, "u_c2");
    u_uber_c3 = glGetUniformLocation(prog_uber, "u_c3");
    u_uber_c4567 = glGetUniformLocation(prog_uber, "u_c4567");
    u_uber_c8a = glGetUniformLocation(prog_uber, "u_c8a");
    u_uber_c254 = glGetUniformLocation(prog_uber, "u_c254");
    u_uber_c255 = glGetUniformLocation(prog_uber, "u_c255");
    u_ubern_bools = glGetUniformLocation(prog_uber_norm, "u_bools");
    u_ubern_c0 = glGetUniformLocation(prog_uber_norm, "u_c0");
    u_ubern_c2 = glGetUniformLocation(prog_uber_norm, "u_c2");
    u_ubern_c3 = glGetUniformLocation(prog_uber_norm, "u_c3");
    u_ubern_c4567 = glGetUniformLocation(prog_uber_norm, "u_c4567");
    u_ubern_c8a = glGetUniformLocation(prog_uber_norm, "u_c8a");
    u_ubern_c254 = glGetUniformLocation(prog_uber_norm, "u_c254");
    u_ubern_c255 = glGetUniformLocation(prog_uber_norm, "u_c255");
    u_ubern_l8 = glGetUniformLocation(prog_uber_norm, "u_l8");
    u_ubern_l9 = glGetUniformLocation(prog_uber_norm, "u_l9");
    u_ubern_l10 = glGetUniformLocation(prog_uber_norm, "u_l10");
    u_ubern_l11 = glGetUniformLocation(prog_uber_norm, "u_l11");
    u_ubern_uvoff = glGetUniformLocation(prog_uber_norm, "u_uvoff");
    u_ubers_bools = glGetUniformLocation(prog_uber_simple, "u_bools");
    u_ubers_c0 = glGetUniformLocation(prog_uber_simple, "u_c0");
    u_ubers_c2 = glGetUniformLocation(prog_uber_simple, "u_c2");
    u_ubers_c3 = glGetUniformLocation(prog_uber_simple, "u_c3");
    u_ubers_c4567 = glGetUniformLocation(prog_uber_simple, "u_c4567");
    u_ubers_c8a = glGetUniformLocation(prog_uber_simple, "u_c8a");
    u_ubers_c254 = glGetUniformLocation(prog_uber_simple, "u_c254");
    u_ubers_c255 = glGetUniformLocation(prog_uber_simple, "u_c255");
    u_ubert_bools = glGetUniformLocation(prog_uber_tiny, "u_bools");
    u_ubert_c2 = glGetUniformLocation(prog_uber_tiny, "u_c2");
    u_ubert_c3 = glGetUniformLocation(prog_uber_tiny, "u_c3");
    u_ubert_c4567 = glGetUniformLocation(prog_uber_tiny, "u_c4567");
    u_ubert_c8a = glGetUniformLocation(prog_uber_tiny, "u_c8a");
    u_ubert_c254 = glGetUniformLocation(prog_uber_tiny, "u_c254");
    u_ust_m0 = glGetUniformLocation(prog_uber_static, "u_m0");
    u_ust_m1 = glGetUniformLocation(prog_uber_static, "u_m1");
    u_ust_m2 = glGetUniformLocation(prog_uber_static, "u_m2");
    u_ust_mvp0 = glGetUniformLocation(prog_uber_static, "u_mvp0");
    u_ust_mvp1 = glGetUniformLocation(prog_uber_static, "u_mvp1");
    u_ust_mvp2 = glGetUniformLocation(prog_uber_static, "u_mvp2");
    u_ust_mvp3 = glGetUniformLocation(prog_uber_static, "u_mvp3");
    u_ust_eye = glGetUniformLocation(prog_uber_static, "u_eye");
    u_ust_uv_fog = glGetUniformLocation(prog_uber_static, "u_uv_fog");
    u_ust_fog_y = glGetUniformLocation(prog_uber_static, "u_fog_y");
    u_ust_hemi_dir = glGetUniformLocation(prog_uber_static, "u_hemi_dir");
    u_ust_hemi_c0 = glGetUniformLocation(prog_uber_static, "u_hemi_c0");
    u_ust_hemi_cd = glGetUniformLocation(prog_uber_static, "u_hemi_cd");
    u_ust_vcol_add = glGetUniformLocation(prog_uber_static, "u_vcol_add");
    u_ust_rim_col = glGetUniformLocation(prog_uber_static, "u_rim_col");
    u_ust_ld0 = glGetUniformLocation(prog_uber_static, "u_ld0");
    u_ust_lc0 = glGetUniformLocation(prog_uber_static, "u_lc0");
    u_ust_ls0 = glGetUniformLocation(prog_uber_static, "u_ls0");
    u_ust_ld1 = glGetUniformLocation(prog_uber_static, "u_ld1");
    u_ust_lc1 = glGetUniformLocation(prog_uber_static, "u_lc1");
    u_ust_ls1 = glGetUniformLocation(prog_uber_static, "u_ls1");
    u_ust_bools = glGetUniformLocation(prog_uber_static, "u_bools");
    u_ust_c2 = glGetUniformLocation(prog_uber_static, "u_c2");
    u_ust_c3 = glGetUniformLocation(prog_uber_static, "u_c3");
    u_ust_c4567 = glGetUniformLocation(prog_uber_static, "u_c4567");
    u_ust_c8a = glGetUniformLocation(prog_uber_static, "u_c8a");
    u_ust_c254 = glGetUniformLocation(prog_uber_static, "u_c254");
    u_uss.m0 = glGetUniformLocation(prog_uber_simple_static, "u_m0");
    u_uss.m1 = glGetUniformLocation(prog_uber_simple_static, "u_m1");
    u_uss.m2 = glGetUniformLocation(prog_uber_simple_static, "u_m2");
    u_uss.mvp0 = glGetUniformLocation(prog_uber_simple_static, "u_mvp0");
    u_uss.mvp1 = glGetUniformLocation(prog_uber_simple_static, "u_mvp1");
    u_uss.mvp2 = glGetUniformLocation(prog_uber_simple_static, "u_mvp2");
    u_uss.mvp3 = glGetUniformLocation(prog_uber_simple_static, "u_mvp3");
    u_uss.eye = glGetUniformLocation(prog_uber_simple_static, "u_eye");
    u_uss.uv_fog = glGetUniformLocation(prog_uber_simple_static, "u_uv_fog");
    u_uss.fog_y = glGetUniformLocation(prog_uber_simple_static, "u_fog_y");
    u_uss.hemi_dir = glGetUniformLocation(prog_uber_simple_static, "u_hemi_dir");
    u_uss.hemi_c0 = glGetUniformLocation(prog_uber_simple_static, "u_hemi_c0");
    u_uss.hemi_cd = glGetUniformLocation(prog_uber_simple_static, "u_hemi_cd");
    u_uss.vcol_add = glGetUniformLocation(prog_uber_simple_static, "u_vcol_add");
    u_uss.rim_col = glGetUniformLocation(prog_uber_simple_static, "u_rim_col");
    u_uss.ld0 = glGetUniformLocation(prog_uber_simple_static, "u_ld0");
    u_uss.lc0 = glGetUniformLocation(prog_uber_simple_static, "u_lc0");
    u_uss.ls0 = glGetUniformLocation(prog_uber_simple_static, "u_ls0");
    u_uss.ld1 = glGetUniformLocation(prog_uber_simple_static, "u_ld1");
    u_uss.lc1 = glGetUniformLocation(prog_uber_simple_static, "u_lc1");
    u_uss.ls1 = glGetUniformLocation(prog_uber_simple_static, "u_ls1");
    u_uss.bools = glGetUniformLocation(prog_uber_simple_static, "u_bools");
    u_uss.c0 = glGetUniformLocation(prog_uber_simple_static, "u_c0");
    u_uss.c2 = glGetUniformLocation(prog_uber_simple_static, "u_c2");
    u_uss.c3 = glGetUniformLocation(prog_uber_simple_static, "u_c3");
    u_uss.c4567 = glGetUniformLocation(prog_uber_simple_static, "u_c4567");
    u_uss.c8a = glGetUniformLocation(prog_uber_simple_static, "u_c8a");
    u_uss.c254 = glGetUniformLocation(prog_uber_simple_static, "u_c254");
    u_uss.c255 = glGetUniformLocation(prog_uber_simple_static, "u_c255");
    u_uns.m0 = glGetUniformLocation(prog_uber_norm_static, "u_m0");
    u_uns.m1 = glGetUniformLocation(prog_uber_norm_static, "u_m1");
    u_uns.m2 = glGetUniformLocation(prog_uber_norm_static, "u_m2");
    u_uns.mvp0 = glGetUniformLocation(prog_uber_norm_static, "u_mvp0");
    u_uns.mvp1 = glGetUniformLocation(prog_uber_norm_static, "u_mvp1");
    u_uns.mvp2 = glGetUniformLocation(prog_uber_norm_static, "u_mvp2");
    u_uns.mvp3 = glGetUniformLocation(prog_uber_norm_static, "u_mvp3");
    u_uns.eye = glGetUniformLocation(prog_uber_norm_static, "u_eye");
    u_uns.uv_fog = glGetUniformLocation(prog_uber_norm_static, "u_uv_fog");
    u_uns.fog_y = glGetUniformLocation(prog_uber_norm_static, "u_fog_y");
    u_uns.hemi_dir = glGetUniformLocation(prog_uber_norm_static, "u_hemi_dir");
    u_uns.hemi_c0 = glGetUniformLocation(prog_uber_norm_static, "u_hemi_c0");
    u_uns.hemi_cd = glGetUniformLocation(prog_uber_norm_static, "u_hemi_cd");
    u_uns.vcol_add = glGetUniformLocation(prog_uber_norm_static, "u_vcol_add");
    u_uns.rim_col = glGetUniformLocation(prog_uber_norm_static, "u_rim_col");
    u_uns.nm_l1 = glGetUniformLocation(prog_uber_norm_static, "u_nm_l1");
    u_uns.nm_l2 = glGetUniformLocation(prog_uber_norm_static, "u_nm_l2");
    u_uns.bools = glGetUniformLocation(prog_uber_norm_static, "u_bools");
    u_uns.c0 = glGetUniformLocation(prog_uber_norm_static, "u_c0");
    u_uns.c2 = glGetUniformLocation(prog_uber_norm_static, "u_c2");
    u_uns.c3 = glGetUniformLocation(prog_uber_norm_static, "u_c3");
    u_uns.c4567 = glGetUniformLocation(prog_uber_norm_static, "u_c4567");
    u_uns.c8a = glGetUniformLocation(prog_uber_norm_static, "u_c8a");
    u_uns.c254 = glGetUniformLocation(prog_uber_norm_static, "u_c254");
    u_uns.c255 = glGetUniformLocation(prog_uber_norm_static, "u_c255");
    u_uns.l8 = glGetUniformLocation(prog_uber_norm_static, "u_l8");
    u_uns.l9 = glGetUniformLocation(prog_uber_norm_static, "u_l9");
    u_uns.l10 = glGetUniformLocation(prog_uber_norm_static, "u_l10");
    u_uns.l11 = glGetUniformLocation(prog_uber_norm_static, "u_l11");
    u_uns.uvoff = glGetUniformLocation(prog_uber_norm_static, "u_uvoff");
    auto init_skin_locs = [](GLuint p, SkinUberLocs& u) {
        u.vp0 = glGetUniformLocation(p, "u_vp0");
        u.vp1 = glGetUniformLocation(p, "u_vp1");
        u.vp2 = glGetUniformLocation(p, "u_vp2");
        u.vp3 = glGetUniformLocation(p, "u_vp3");
        u.eye = glGetUniformLocation(p, "u_eye");
        u.uv_fog = glGetUniformLocation(p, "u_uv_fog");
        u.fog_y = glGetUniformLocation(p, "u_fog_y");
        u.hemi_dir = glGetUniformLocation(p, "u_hemi_dir");
        u.hemi_c0 = glGetUniformLocation(p, "u_hemi_c0");
        u.hemi_cd = glGetUniformLocation(p, "u_hemi_cd");
        u.vcol_add = glGetUniformLocation(p, "u_vcol_add");
        u.rim_col = glGetUniformLocation(p, "u_rim_col");
        u.ld0 = glGetUniformLocation(p, "u_ld0");
        u.lc0 = glGetUniformLocation(p, "u_lc0");
        u.ls0 = glGetUniformLocation(p, "u_ls0");
        u.ld1 = glGetUniformLocation(p, "u_ld1");
        u.lc1 = glGetUniformLocation(p, "u_lc1");
        u.ls1 = glGetUniformLocation(p, "u_ls1");
        u.bools = glGetUniformLocation(p, "u_bools");
        u.c0 = glGetUniformLocation(p, "u_c0");
        u.c2 = glGetUniformLocation(p, "u_c2");
        u.c3 = glGetUniformLocation(p, "u_c3");
        u.c4567 = glGetUniformLocation(p, "u_c4567");
        u.c8a = glGetUniformLocation(p, "u_c8a");
        u.c254 = glGetUniformLocation(p, "u_c254");
        u.c255 = glGetUniformLocation(p, "u_c255");
    };
    palette_locations[0] = glGetUniformLocation(prog_uber_skin, "bank");
    palette_locations[1] = glGetUniformLocation(prog_uber_simple_skin, "bank");
    init_skin_locs(prog_uber_skin, u_usk);
    init_skin_locs(prog_uber_simple_skin, u_usk_s);
    u_env_c0 = glGetUniformLocation(prog_env, "u_c0");
    u_env_c1 = glGetUniformLocation(prog_env, "u_c1");
    u_env_c2345 = glGetUniformLocation(prog_env, "u_c2345");
    u_env_c6a = glGetUniformLocation(prog_env, "u_c6a");
    u_env_c254 = glGetUniformLocation(prog_env, "u_c254");
    u_env_c255 = glGetUniformLocation(prog_env, "u_c255");
    u_water_c0 = glGetUniformLocation(prog_water, "u_c0");
    u_water_c1 = glGetUniformLocation(prog_water, "u_c1");
    u_water_c234 = glGetUniformLocation(prog_water, "u_c234");
    u_water_c255 = glGetUniformLocation(prog_water, "u_c255");
    u_ws_m0 = glGetUniformLocation(prog_water_static, "u_m0");
    u_ws_m1 = glGetUniformLocation(prog_water_static, "u_m1");
    u_ws_m2 = glGetUniformLocation(prog_water_static, "u_m2");
    u_ws_vp0 = glGetUniformLocation(prog_water_static, "u_vp0");
    u_ws_vp1 = glGetUniformLocation(prog_water_static, "u_vp1");
    u_ws_vp2 = glGetUniformLocation(prog_water_static, "u_vp2");
    u_ws_vp3 = glGetUniformLocation(prog_water_static, "u_vp3");
    u_ws_t = glGetUniformLocation(prog_water_static, "u_t");
    u_ws_b = glGetUniformLocation(prog_water_static, "u_b");
    u_ws_n = glGetUniformLocation(prog_water_static, "u_n");
    u_ws_eye = glGetUniformLocation(prog_water_static, "u_eye");
    u_ws_uv = glGetUniformLocation(prog_water_static, "u_uv");
    u_ws_fog = glGetUniformLocation(prog_water_static, "u_fog");
    u_ws_uvscale = glGetUniformLocation(prog_water_static, "u_uvscale");
    u_ws_c0 = glGetUniformLocation(prog_water_static, "u_c0");
    u_ws_c1 = glGetUniformLocation(prog_water_static, "u_c1");
    u_ws_c234 = glGetUniformLocation(prog_water_static, "u_c234");
    u_ws_c255 = glGetUniformLocation(prog_water_static, "u_c255");
    u_unlit_c0 = glGetUniformLocation(prog_unlit, "u_c0");
    u_unlit_c12 = glGetUniformLocation(prog_unlit, "u_c12");
    u_unlit_c3a = glGetUniformLocation(prog_unlit, "u_c3a");
    u_plx_c0 = glGetUniformLocation(prog_parallax, "u_c0");
    u_plx_c1 = glGetUniformLocation(prog_parallax, "u_c1");
    u_plx_c234 = glGetUniformLocation(prog_parallax, "u_c234");
    u_plx_c255 = glGetUniformLocation(prog_parallax, "u_c255");
    u_sprite_alpha = glGetUniformLocation(prog_sprite, "u_alpha");
    u_movie_c0 = glGetUniformLocation(prog_movie, "u_c0");
    u_movie_c1 = glGetUniformLocation(prog_movie, "u_c1");
    u_movie_c2 = glGetUniformLocation(prog_movie, "u_c2");

    initialized = true;
    trace("OTOMEDIUS GNM SCENE INIT PASS ubert=%u locs=%d,%d,%d,%d contig=%d",
          prog_uber_tiny,
          glGetAttribLocation(prog_uber_tiny, "a_pos"),
          glGetAttribLocation(prog_uber_tiny, "a_uv"),
          glGetAttribLocation(prog_uber_tiny, "a_lit"),
          glGetAttribLocation(prog_uber_tiny, "a_add"),
          ps4glProgramIsContiguousFloat4(prog_uber_tiny, 4));
}

// The ring thread and its workers process disjoint ranges of the current draw or texture.
struct RenderWorkerPool {
    static constexpr unsigned kWorkers = 3;
    pthread_mutex_t mu = PTHREAD_MUTEX_INITIALIZER;
    pthread_cond_t cv = PTHREAD_COND_INITIALIZER;
    unsigned active_workers = 0;
    bool started = false;
    std::atomic<unsigned> gen{0};
    std::atomic<unsigned> done{0};
    const void* job = nullptr;
    void (*run_range)(const void*, unsigned, unsigned) = nullptr;
    unsigned count = 0;

    static void* entry(void* arg) {
        auto* pair = static_cast<std::pair<RenderWorkerPool*, unsigned>*>(arg);
        RenderWorkerPool& self = *pair->first;
        const unsigned id = pair->second;
        unsigned seen = 0;
        for (;;) {
            pthread_mutex_lock(&self.mu);
            while (self.gen.load(std::memory_order_acquire) == seen)
                pthread_cond_wait(&self.cv, &self.mu);
            seen = self.gen.load(std::memory_order_acquire);
            pthread_mutex_unlock(&self.mu);

            const unsigned lanes = self.active_workers + 1;
            self.run_range(self.job, self.count * id / lanes, self.count * (id + 1) / lanes);
            self.done.fetch_add(1, std::memory_order_release);
        }
        return nullptr;
    }

    template<class Task>
    void run(unsigned n, bool parallel, const Task& task) {
        if (!parallel) {
            task(0, n);
            return;
        }
        if (!started) {
            started = true;
            static std::pair<RenderWorkerPool*, unsigned> args[kWorkers];
            for (unsigned i = 0; i < kWorkers; ++i) {
                pthread_t thread;
                args[i] = {this, i};
                pthread_attr_t attr;
                pthread_attr_init(&attr);
                pthread_attr_setstacksize(&attr, 512u << 10);
                const int rc = pthread_create(&thread, &attr, entry, &args[i]);
                pthread_attr_destroy(&attr);
                if (rc != 0) break;
                pthread_detach(thread);
                ++active_workers;
            }
        }
        job = &task;
        count = n;
        run_range = [](const void* context, unsigned first, unsigned end) {
            (*static_cast<const Task*>(context))(first, end);
        };
        done.store(0, std::memory_order_relaxed);
        pthread_mutex_lock(&mu);
        gen.fetch_add(1, std::memory_order_release);
        pthread_cond_broadcast(&cv);
        pthread_mutex_unlock(&mu);

        task(n * active_workers / (active_workers + 1), n);
        while (done.load(std::memory_order_acquire) < active_workers) {
#if defined(__x86_64__)
            __builtin_ia32_pause();
#endif
        }
    }
};
static RenderWorkerPool render_workers{};

static void shade_uber_vertices(const gnm_vs::NativeVSUber& shader, const u32* ids,
                                float* dst, unsigned stride, unsigned count, int pack) {
    render_workers.run(count, count >= 192u, [&](unsigned first, unsigned end) {
        for (unsigned i = first; i < end; ++i)
            shader.eval(ids[i], dst + size_t(i) * stride, pack);
    });
}

struct FrameTexCacheEntry {
    decltype(register_file.GetTextureFetch(0)) desc{};
    GLuint gl_tex = 0;
    u32 gen = 0;
    u8 allow_invalid = 0;
};
constexpr unsigned kFrameTexSets = 64;
constexpr unsigned kFrameTexWays = 4;
static FrameTexCacheEntry frame_tex_cache[kFrameTexSets * kFrameTexWays]{};
static u32 frame_tex_gen = 1;
static u8 frame_tex_rr[kFrameTexSets]{};

static GLuint bind_xenos_texture(unsigned xenos_slot, unsigned gl_unit, bool allow_invalid, bool bind_now = true) {
    using namespace rex::xenos;
    const u64 t0 = prof.enabled ? sceKernelGetProcessTime() : 0;
    const auto tf_raw = register_file.GetTextureFetch(xenos_slot);
    if (refl_resolved_addr && !active_is_refl) {
        if (tf_raw.base_address && (tf_raw.base_address << 12) == refl_resolved_addr) {
            if (bind_now) {
                glActiveTexture(GL_TEXTURE0 + gl_unit);
                glBindTexture(GL_TEXTURE_2D, refl_color_tex);
            }
            if (prof.enabled) prof.tex_us += sceKernelGetProcessTime() - t0;
            return refl_color_tex;
        }
    }
    const u32 tf_addr = tf_raw.base_address << 12;
    const bool can_frame_cache = tf_raw.base_address != 0 &&
                                 tf_addr != scene_resolved_addr &&
                                 tf_addr != refl_resolved_addr;
    const unsigned fset = ((tf_raw.base_address * 2654435761u) ^ (unsigned(tf_raw.format) << 3) ^ unsigned(allow_invalid)) & (kFrameTexSets - 1u);
    if (can_frame_cache) {
        FrameTexCacheEntry* base_e = &frame_tex_cache[fset * kFrameTexWays];
        for (unsigned k = 0; k < kFrameTexWays; ++k) {
            if (base_e[k].gen == frame_tex_gen && base_e[k].allow_invalid == u8(allow_invalid) &&
                std::memcmp(&base_e[k].desc, &tf_raw, sizeof(tf_raw)) == 0) {
                const GLuint tex = base_e[k].gl_tex;
                if (bind_now) {
                    glActiveTexture(GL_TEXTURE0 + gl_unit);
                    glBindTexture(GL_TEXTURE_2D, tex);
                }
                if (prof.enabled) prof.tex_us += sceKernelGetProcessTime() - t0;
                return tex;
            }
        }
    }
    TextureSampler sampler;
    if (!sampler.bind(xenos_slot, allow_invalid) || !sampler.bytes ||
        !sampler.width || !sampler.height ||
        sampler.width * sampler.height > 2048u * 2048u) {
        const auto tf = register_file.GetTextureFetch(xenos_slot);
        if (tf.type == FetchConstantType::kTexture) {
            static u64 seen_rej[16];
            static unsigned seen_rej_n = 0;
            const u64 key = (u64(tf.base_address) << 24) | (u64(unsigned(tf.format)) << 16) |
                            (u64(unsigned(tf.dimension)) << 8) | xenos_slot;
            bool dup = false;
            for (unsigned i = 0; i < seen_rej_n; ++i) if (seen_rej[i] == key) { dup = true; break; }
            if (!dup && seen_rej_n < 16) {
                seen_rej[seen_rej_n++] = key;
                trace("OTOMEDIUS TEX REJECT slot=%u fmt=%u dim=%u size=%ux%u stacked=%u clamp=%u,%u filt=%u,%u exp=%d sign=%u%u%u%u addr=%08x",
                      xenos_slot, unsigned(tf.format), unsigned(tf.dimension),
                      unsigned(tf.size_2d.width + 1), unsigned(tf.size_2d.height + 1),
                      unsigned(tf.stacked), unsigned(tf.clamp_x), unsigned(tf.clamp_y),
                      unsigned(tf.mag_filter), unsigned(tf.min_filter), int(tf.exp_adjust),
                      unsigned(tf.sign_x), unsigned(tf.sign_y), unsigned(tf.sign_z), unsigned(tf.sign_w),
                      tf.base_address << 12);
            }
        }
        if (bind_now) {
            glActiveTexture(GL_TEXTURE0 + gl_unit);
            glBindTexture(GL_TEXTURE_2D, zero_tex);
        }
        if (prof.enabled) prof.tex_us += sceKernelGetProcessTime() - t0;
        return zero_tex;
    }
    const u64 h = fast_hash_bytes(sampler.bytes, sampler.storage_bytes);
    // 8-way set-associative LRU lookup across 256 sets (2048 total slots).
    const unsigned set_base = unsigned((h ^ (u64(sampler.fetch.base_address) << 7)) & (kTexCacheSets - 1u)) * kTexCacheWays;
    const u64 tick = ++tex_cache_tick;
    GLuint tex = 0;
    for (unsigned k = 0; k < kTexCacheWays; ++k) {
        auto& e = tex_cache[set_base + k];
        if (e.valid && e.hash == h && e.bytes == sampler.storage_bytes &&
            !std::memcmp(&e.desc, &sampler.fetch, sizeof(e.desc))) {
            e.last_used = tick;
            tex = e.gl_tex;
            break;
        }
    }
    if (!tex) {
        unsigned victim = set_base;
        u64 oldest = UINT64_MAX;
        for (unsigned k = 0; k < kTexCacheWays; ++k) {
            const auto& cand = tex_cache[set_base + k];
            if (!cand.valid) { victim = set_base + k; break; }
            if (cand.last_used < oldest) { oldest = cand.last_used; victim = set_base + k; }
        }
        auto& e = tex_cache[victim];
        if (!e.gl_tex) glGenTextures(1, &e.gl_tex);
        tex = e.gl_tex;
        e.desc = sampler.fetch;
        e.hash = h;
        e.last_used = tick;
        e.bytes = sampler.storage_bytes;
        e.valid = true;
        const unsigned step_x = sampler.width > 2048u ? ((sampler.width + 2047u) / 2048u) : 1u;
        const unsigned step_y = sampler.height > 2048u ? ((sampler.height + 2047u) / 2048u) : 1u;
        const unsigned up_w = sampler.width / step_x;
        const unsigned up_h = sampler.height / step_y;
        const unsigned sw0 = (sampler.fetch.swizzle >> 0) & 7u;
        const unsigned sw1 = (sampler.fetch.swizzle >> 3) & 7u;
        const unsigned sw2 = (sampler.fetch.swizzle >> 6) & 7u;
        const unsigned sw3 = (sampler.fetch.swizzle >> 9) & 7u;
        const bool identity_rgba = (sw0 == 0 && sw1 == 1 && sw2 == 2 && sw3 == 3);
        const bool is_gpu_bc = (step_x == 1u && step_y == 1u &&
                                (sampler.fetch.format == TextureFormat::k_DXT1 ||
                                 sampler.fetch.format == TextureFormat::k_DXT4_5) &&
                                up_w >= 16u && up_h >= 16u && (up_w & 3u) == 0 && (up_h & 3u) == 0 &&
                                identity_rgba);
        const u64 decode_start = prof.enabled ? sceKernelGetProcessTime() : 0;
        if (is_gpu_bc) {
            const bool is_dxt1 = (sampler.fetch.format == TextureFormat::k_DXT1);
            const unsigned bw = up_w >> 2, bh = up_h >> 2;
            const unsigned words_per_blk = is_dxt1 ? 2u : 4u;
            const bool tiled = sampler.fetch.tiled;
            const Endian end = sampler.fetch.endianness;
            for (unsigned by = 0; by < bh; ++by) {
                u32* dst_row = rgba_upload_buf + size_t(by) * bw * words_per_blk;
                for (unsigned bx = 0; bx < bw; ++bx) {
                    const unsigned obx = sampler.origin_x + bx, oby = sampler.origin_y + by;
                    const unsigned off = tiled ? scanout_tile_offset(obx, oby, sampler.pitch, sampler.log_bytes)
                                               : ((oby * sampler.pitch + obx) << sampler.log_bytes);
                    const u8* blk = sampler.bytes + off;
                    u32* dst = dst_row + size_t(bx) * words_per_blk;
                    for (unsigned w = 0; w < words_per_blk; ++w) {
                        u32 raw;
                        std::memcpy(&raw, blk + w * 4, 4);
                        dst[w] = GPUSwap(raw, end);
                    }
                }
            }
        } else if (step_x == 1u && step_y == 1u) {
            // A compressed row contains a whole row of 4x4 blocks. Keeping each
            // block on one worker also handles partial blocks at the image edges.
            const unsigned rows = (sampler.height + sampler.block_size - 1u) / sampler.block_size;
            render_workers.run(rows, up_w * up_h >= 256u * 256u, [&](unsigned first, unsigned end) {
                sampler.decode_rgba8_rows(rgba_upload_buf, first, end);
            });
        } else if (step_x == 2 && step_y == 1 && !(sampler.width & 1u) &&
                   sampler.fetch.format == TextureFormat::k_DXT4_5) {
            const unsigned block_rows = (sampler.height + 3) / 4;
            render_workers.run(block_rows, up_w * up_h >= 256u * 256u, [&](unsigned first, unsigned end) {
                sampler.decode_rgba8_rows<true>(rgba_upload_buf, first, end);
            });
        } else {
            const float inv_n = 1.f / float(step_x * step_y);
            render_workers.run(up_h, up_w * up_h >= 256u * 256u, [&](unsigned first, unsigned end) {
                for (unsigned y = first; y < end; ++y) {
                    for (unsigned x = 0; x < up_w; ++x) {
                        Sample4 px{0.f, 0.f, 0.f, 0.f};
                        for (unsigned dy = 0; dy < step_y; ++dy)
                            for (unsigned dx = 0; dx < step_x; ++dx)
                                px += sampler.texel(int(x * step_x + dx), int(y * step_y + dy));
                        px *= inv_n;
                        const u32 r = u32(std::clamp(px[0], 0.f, 1.f) * 255.f + 0.5f);
                        const u32 g = u32(std::clamp(px[1], 0.f, 1.f) * 255.f + 0.5f);
                        const u32 b = u32(std::clamp(px[2], 0.f, 1.f) * 255.f + 0.5f);
                        const u32 a = u32(std::clamp(px[3], 0.f, 1.f) * 255.f + 0.5f);
                        rgba_upload_buf[y * up_w + x] = r | (g << 8) | (b << 16) | (a << 24);
                    }
                }
            });
        }
        const u64 upload_start = prof.enabled ? sceKernelGetProcessTime() : 0;
        glActiveTexture(GL_TEXTURE0 + gl_unit);
        glBindTexture(GL_TEXTURE_2D, tex);
        const GLint mag_f = sampler.fetch.mag_filter == TextureFilter::kPoint ? GL_NEAREST : GL_LINEAR;
        const GLint min_f = sampler.fetch.min_filter == TextureFilter::kPoint ? GL_NEAREST : GL_LINEAR;
        auto map_wrap = [](ClampMode m) -> GLint {
            if (m == ClampMode::kRepeat) return GL_REPEAT;
            if (m == ClampMode::kMirroredRepeat) return GL_MIRRORED_REPEAT;
            return GL_CLAMP_TO_EDGE;
        };
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, min_f);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, mag_f);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, map_wrap(sampler.fetch.clamp_x));
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, map_wrap(sampler.fetch.clamp_y));
        if (is_gpu_bc) {
            const bool is_dxt1 = (sampler.fetch.format == TextureFormat::k_DXT1);
            const GLsizei bc_bytes = GLsizei(size_t(up_w >> 2) * (up_h >> 2) * (is_dxt1 ? 8u : 16u));
            glCompressedTexImage2D(GL_TEXTURE_2D, 0, is_dxt1 ? 0x83f1u : 0x83f3u,
                                   GLsizei(up_w), GLsizei(up_h), 0, bc_bytes, rgba_upload_buf);
            static unsigned bc_logs = 0;
            if (++bc_logs <= 8)
                trace("OTOMEDIUS GPU BC #%u fmt=%s size=%ux%u bytes=%d tiled=%u",
                      bc_logs, is_dxt1 ? "BC1" : "BC3", up_w, up_h, int(bc_bytes), unsigned(sampler.fetch.tiled));
        } else {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, up_w, up_h, 0,
                         GL_RGBA, GL_UNSIGNED_BYTE, rgba_upload_buf);
        }
        if (prof.enabled) {
            const u64 end = sceKernelGetProcessTime();
            auto& sample = prof.texture_misses;
            sample.decode += upload_start - decode_start;
            sample.upload += end - upload_start;
            ++sample.misses;
            if (end - t0 > sample.longest) {
                sample.longest = end - t0;
                sample.width = sampler.width;
                sample.height = sampler.height;
                sample.format = unsigned(sampler.fetch.format);
            }
        }
    } else if (bind_now) {
        glActiveTexture(GL_TEXTURE0 + gl_unit);
        glBindTexture(GL_TEXTURE_2D, tex);
    }
    if (can_frame_cache && tex) {
        const unsigned way = frame_tex_rr[fset]++ & (kFrameTexWays - 1u);
        auto& fe = frame_tex_cache[fset * kFrameTexWays + way];
        fe.desc = tf_raw;
        fe.gl_tex = tex;
        fe.gen = frame_tex_gen;
        fe.allow_invalid = u8(allow_invalid);
    }
    if (prof.enabled) prof.tex_us += sceKernelGetProcessTime() - t0;
    return tex;
}

static GLenum map_compare(unsigned fn) {
    switch (fn & 7u) {
    case 0: return GL_NEVER;
    case 1: return GL_LESS;
    case 2: return GL_EQUAL;
    case 3: return GL_LEQUAL;
    case 4: return GL_GREATER;
    case 5: return GL_NOTEQUAL;
    case 6: return GL_GEQUAL;
    default: return GL_ALWAYS;
    }
}

static void load_ps_const(unsigned i, float* dst, unsigned n = 4) {
    const auto range = xenos_reg<rex::xenos::reg::SQ_PS_CONST>();
    std::fill_n(dst, n, 0.f);
    if (i <= range.size && range.base + i < 512)
        std::memcpy(dst, xenos_registers + unsigned(rex::xenos::Register::SHADER_CONSTANT_000_X) +
                    4 * (range.base + i), n * sizeof(float));
}

static GLenum map_blend_factor(unsigned f) {
    switch (f & 31u) {
    case 0:  return GL_ZERO;
    case 1:  return GL_ONE;
    case 4:  return GL_SRC_COLOR;
    case 5:  return GL_ONE_MINUS_SRC_COLOR;
    case 6:  return GL_SRC_ALPHA;
    case 7:  return GL_ONE_MINUS_SRC_ALPHA;
    case 8:  return GL_DST_COLOR;
    case 9:  return GL_ONE_MINUS_DST_COLOR;
    case 10: return GL_DST_ALPHA;
    case 11: return GL_ONE_MINUS_DST_ALPHA;
    case 12: return GL_CONSTANT_COLOR;
    case 13: return GL_ONE_MINUS_CONSTANT_COLOR;
    case 14: return GL_CONSTANT_ALPHA;
    case 15: return GL_ONE_MINUS_CONSTANT_ALPHA;
    case 16: return GL_SRC_ALPHA_SATURATE;
    default: return GL_ONE;
    }
}

static GLenum map_blend_eq(unsigned op) {
    switch (op & 7u) {
    case 1:  return GL_FUNC_SUBTRACT;
    case 2:  return GL_FUNC_REVERSE_SUBTRACT;
    default: return GL_FUNC_ADD;
    }
}

static void apply_xenos_blend(u32 blend0) {
    const unsigned c_src = blend0 & 31u;
    const unsigned c_op  = (blend0 >> 5) & 7u;
    const unsigned c_dst = (blend0 >> 8) & 31u;
    const unsigned a_src = (blend0 >> 16) & 31u;
    const unsigned a_op  = (blend0 >> 21) & 7u;
    const unsigned a_dst = (blend0 >> 24) & 31u;
    if (blend0 == 0u || (c_src == 1u && c_dst == 0u && c_op == 0u && a_src == 1u && a_dst == 0u && a_op == 0u)) {
        glDisable(GL_BLEND);
    } else {
        glEnable(GL_BLEND);
        glBlendFuncSeparate(map_blend_factor(c_src), map_blend_factor(c_dst),
                            map_blend_factor(a_src), map_blend_factor(a_dst));
        glBlendEquationSeparate(map_blend_eq(c_op), map_blend_eq(a_op));
    }
}

float scene_clear_rgb[3]{0.f, 0.f, 0.f};
float refl_clear_rgb[3]{0.f, 0.f, 0.f};

static int cached_fbo = -1; // -1=unknown, 0=screen, 1=scene_fbo, 2=refl_fbo
static GLuint cached_prog = 0;
static bool mesh_state_valid = false;
static u32 cached_mesh_state[4]{}; // depth, mode, mask, blend0

template <unsigned N>
struct Uniform4Cache {
    float val[N][4]{};
    u64 valid_mask = 0;
    inline void set(unsigned idx, GLint loc, const float* v) {
        const u64 bit = 1ull << idx;
        if ((valid_mask & bit) && std::memcmp(val[idx], v, 16) == 0) return;
        std::memcpy(val[idx], v, 16);
        valid_mask |= bit;
        glUniform4fv(loc, 1, v);
    }
};
static Uniform4Cache<32> uc_ust{}, uc_uss{}, uc_uns{}, uc_usk{}, uc_usk_s{};

static inline void use_prog_cached(GLuint p) {
    if (cached_prog != p) {
        cached_prog = p;
        glUseProgram(p);
    }
}

static void invalidate_gl_state() {
    cached_fbo = -1;
    cached_prog = 0;
    mesh_state_valid = false;
}

static void begin_scene_if_needed() {
    ensure_init();
    if (scene_presented_this_frame) {
        if (cached_fbo != 0) {
            int gw = 1280, gh = 720;
            cordial_gl_geometry(&gw, &gh);
            glBindFramebuffer(GL_FRAMEBUFFER, 0);
            glViewport(0, 0, gw, gh);
            glDisable(GL_SCISSOR_TEST);
            cached_fbo = 0;
            mesh_state_valid = false;
        }
        static unsigned post_logs = 0;
        if (++post_logs <= 3) trace("OTOMEDIUS POST-PRESENT DRAW #%u routed to FBO 0", post_logs);
        return;
    }
    if (active_is_refl) {
        if (cached_fbo != 2) {
            glBindFramebuffer(GL_FRAMEBUFFER, refl_fbo);
            glViewport(0, 0, 1280, 720);
            glDisable(GL_SCISSOR_TEST);
            cached_fbo = 2;
        }
        if (!refl_cleared_this_frame) {
            glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
            glDepthMask(GL_TRUE);
            glClearColor(refl_clear_rgb[0], refl_clear_rgb[1], refl_clear_rgb[2], 1.0f);
            auto clear_depth = reinterpret_cast<void (*)(double)>(cordial_gl_proc("glClearDepth"));
            if (clear_depth) clear_depth(0.0); // Reverse-Z clear
            glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
            refl_cleared_this_frame = true;
            mesh_state_valid = false;
        }
        refl_drawn_this_frame = true;
        return;
    }
    if (cached_fbo != 1) {
        glBindFramebuffer(GL_FRAMEBUFFER, scene_fbo);
        glViewport(0, 0, scene_540p_this_frame ? 960 : 1280, scene_540p_this_frame ? 540 : 720);
        glDisable(GL_SCISSOR_TEST);
        cached_fbo = 1;
    }
    if (!scene_cleared_this_frame) {
        glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
        glDepthMask(GL_TRUE);
        glClearColor(scene_clear_rgb[0], scene_clear_rgb[1], scene_clear_rgb[2], 1.0f);
        auto clear_depth = reinterpret_cast<void (*)(double)>(cordial_gl_proc("glClearDepth"));
        if (clear_depth) clear_depth(0.0); // Reverse-Z clear
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        scene_cleared_this_frame = true;
        mesh_state_valid = false;
    }
    scene_drawn_this_frame = true;
}

static void apply_mesh_state() {
    using namespace rex::xenos;
    const u32 depth_u32 = xenos_registers[unsigned(Register::RB_DEPTHCONTROL)];
    const u32 mode_u32 = xenos_registers[unsigned(Register::PA_SU_SC_MODE_CNTL)];
    const u32 mask = xenos_registers[unsigned(Register::RB_COLOR_MASK)];
    const u32 blend0 = xenos_registers[unsigned(Register::RB_BLENDCONTROL0)];
    if (mesh_state_valid &&
        cached_mesh_state[0] == depth_u32 && cached_mesh_state[1] == mode_u32 &&
        cached_mesh_state[2] == mask && cached_mesh_state[3] == blend0) {
        return;
    }
    const bool full = !mesh_state_valid;
    if (full || cached_mesh_state[2] != mask)
        glColorMask((mask & 1) != 0, (mask & 2) != 0, (mask & 4) != 0, (mask & 8) != 0);
    if (full || cached_mesh_state[0] != depth_u32) {
        const auto depth = xenos_reg<reg::RB_DEPTHCONTROL>();
        if (depth.z_enable) {
            glEnable(GL_DEPTH_TEST);
            glDepthFunc(map_compare(unsigned(depth.zfunc)));
            glDepthMask(depth.z_write_enable ? GL_TRUE : GL_FALSE);
        } else {
            glDisable(GL_DEPTH_TEST);
            glDepthMask(GL_FALSE);
        }
    }
    if (full) glDisable(GL_STENCIL_TEST);
    if (full || cached_mesh_state[3] != blend0)
        apply_xenos_blend(blend0);
    if (full || cached_mesh_state[1] != mode_u32) {
        const auto mode = xenos_reg<reg::PA_SU_SC_MODE_CNTL>();
        if (mode.cull_front && mode.cull_back) {
            glEnable(GL_CULL_FACE);
            glCullFace(GL_FRONT_AND_BACK);
        } else if (mode.cull_front || mode.cull_back) {
            glEnable(GL_CULL_FACE);
            glFrontFace(mode.face ? GL_CW : GL_CCW);
            glCullFace(mode.cull_front ? GL_FRONT : GL_BACK);
        } else {
            glDisable(GL_CULL_FACE);
        }
    }
    cached_mesh_state[0] = depth_u32;
    cached_mesh_state[1] = mode_u32;
    cached_mesh_state[2] = mask;
    cached_mesh_state[3] = blend0;
    mesh_state_valid = true;
}

static void draw_interleaved_f4(GLuint prog, const float* vtx, unsigned n_verts, unsigned n_attribs,
                                const u16* idx, unsigned n_indices, GLuint static_ibo = 0) {
    const u64 t0 = prof.enabled ? sceKernelGetProcessTime() : 0;
    const size_t vbytes = size_t(n_verts) * n_attribs * 16u;
    void* direct = ps4glProgramIsContiguousFloat4(prog, n_attribs)
                       ? ps4glAllocDirectStaticVBO(direct_vbo, vbytes, nullptr)
                       : nullptr;
    if (direct) {
        auto* dst64 = static_cast<u64*>(direct);
        const auto* src64 = reinterpret_cast<const u64*>(vtx);
        const size_t n_u64 = vbytes >> 3;
        for (size_t i = 0; i < n_u64; ++i) dst64[i] = src64[i];
        if (vbytes & 7u) std::memcpy(dst64 + n_u64, src64 + n_u64, vbytes & 7u);
        ps4glBindInterleavedFloat4VBO(direct_vbo, n_attribs);
    } else {
        glBindBuffer(GL_ARRAY_BUFFER, mesh_vbo);
        glBufferSubData(GL_ARRAY_BUFFER, 0, GLsizeiptr(vbytes), vtx);
        const GLsizei stride = GLsizei(n_attribs * 16u);
        for (unsigned a = 0; a < n_attribs; ++a) {
            glEnableVertexAttribArray(a);
            glVertexAttribPointer(a, 4, GL_FLOAT, GL_FALSE, stride,
                                  reinterpret_cast<const void*>(uintptr_t(a * 16u)));
        }
        for (unsigned a = n_attribs; a < 14u; ++a) glDisableVertexAttribArray(a);
    }
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, static_ibo ? static_ibo : mesh_ibo);
    if (!static_ibo) glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0, GLsizeiptr(n_indices * sizeof(u16)), idx);
    glDrawElements(GL_TRIANGLES, GLsizei(n_indices), GL_UNSIGNED_SHORT, nullptr);
    cached_prog = 0;
    mesh_state_valid = false;
    ++prof.hud_draws;
    if (prof.enabled) {
        const u64 dt = sceKernelGetProcessTime() - t0;
        prof.gl_draw_us += dt;
        prof.gl_dyn_us += dt;
        prof.dyn_vbytes += vbytes;
        if (!static_ibo) prof.dyn_ibytes += size_t(n_indices) * sizeof(u16);
        ++prof.draws;
    }
}

static void flush_depth_batch() {
    if (!depth_batch_indices) return;
    using namespace rex::xenos;
    begin_scene_if_needed();
    reg::RB_DEPTHCONTROL depth{}; depth.value = depth_batch_state[0];
    reg::PA_SU_SC_MODE_CNTL mode{}; mode.value = depth_batch_state[1];
    const u32 mask = depth_batch_state[2];
    const u32 blend0 = depth_batch_state[3];
    glColorMask((mask & 1) != 0, (mask & 2) != 0, (mask & 4) != 0, (mask & 8) != 0);
    if (depth.z_enable) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(map_compare(unsigned(depth.zfunc)));
        glDepthMask(depth.z_write_enable ? GL_TRUE : GL_FALSE);
    } else {
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
    }
    glDisable(GL_STENCIL_TEST);
    if (mode.cull_front && mode.cull_back) {
        glEnable(GL_CULL_FACE); glCullFace(GL_FRONT_AND_BACK);
    } else if (mode.cull_front || mode.cull_back) {
        glEnable(GL_CULL_FACE);
        glFrontFace(mode.face ? GL_CW : GL_CCW);
        glCullFace(mode.cull_front ? GL_FRONT : GL_BACK);
    } else {
        glDisable(GL_CULL_FACE);
    }
    apply_xenos_blend(blend0);

    glUseProgram(prog_depth);
    draw_interleaved_f4(prog_depth, depth_batch_vtx, depth_batch_verts, 2u, depth_batch_idx, depth_batch_indices);
    depth_batch_verts = 0;
    depth_batch_indices = 0;
}

static void flush_one_uber_bucket(UberBucket& ub) {
    if (!ub.indices) return;
    using namespace rex::xenos;
    begin_scene_if_needed();
    reg::RB_DEPTHCONTROL depth{}; depth.value = ub.state[0];
    reg::PA_SU_SC_MODE_CNTL mode{}; mode.value = ub.state[1];
    const u32 mask = ub.state[2];
    const u32 blend0 = ub.state[3];
    glColorMask((mask & 1) != 0, (mask & 2) != 0, (mask & 4) != 0, (mask & 8) != 0);
    if (depth.z_enable) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(map_compare(unsigned(depth.zfunc)));
        glDepthMask(depth.z_write_enable ? GL_TRUE : GL_FALSE);
    } else {
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
    }
    glDisable(GL_STENCIL_TEST);
    if (mode.cull_front && mode.cull_back) {
        glEnable(GL_CULL_FACE); glCullFace(GL_FRONT_AND_BACK);
    } else if (mode.cull_front || mode.cull_back) {
        glEnable(GL_CULL_FACE);
        glFrontFace(mode.face ? GL_CW : GL_CCW);
        glCullFace(mode.cull_front ? GL_FRONT : GL_BACK);
    } else {
        glDisable(GL_CULL_FACE);
    }
    apply_xenos_blend(blend0);

    glUseProgram(prog_uber_tiny);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, ub.tex0);
    glUniform4fv(u_ubert_bools, 1, ub.uni + 0);
    glUniform4fv(u_ubert_c2,    1, ub.uni + 4);
    glUniform4fv(u_ubert_c3,    1, ub.uni + 8);
    glUniform4fv(u_ubert_c4567, 1, ub.uni + 12);
    glUniform4fv(u_ubert_c8a,   1, ub.uni + 16);
    glUniform4fv(u_ubert_c254,  1, ub.uni + 20);
    draw_interleaved_f4(prog_uber_tiny, ub.vtx, ub.verts, 4u, ub.idx, ub.indices);
    if (prof.enabled) ++prof.draws_bucket;
    ub.verts = 0;
    ub.indices = 0;
}

static void flush_one_uber_norm_bucket(UberNormBucket& ub) {
    if (!ub.indices) return;
    using namespace rex::xenos;
    begin_scene_if_needed();
    reg::RB_DEPTHCONTROL depth{}; depth.value = ub.state[0];
    reg::PA_SU_SC_MODE_CNTL mode{}; mode.value = ub.state[1];
    const u32 mask = ub.state[2];
    const u32 blend0 = ub.state[3];
    glColorMask((mask & 1) != 0, (mask & 2) != 0, (mask & 4) != 0, (mask & 8) != 0);
    if (depth.z_enable) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(map_compare(unsigned(depth.zfunc)));
        glDepthMask(depth.z_write_enable ? GL_TRUE : GL_FALSE);
    } else {
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
    }
    glDisable(GL_STENCIL_TEST);
    if (mode.cull_front && mode.cull_back) {
        glEnable(GL_CULL_FACE); glCullFace(GL_FRONT_AND_BACK);
    } else if (mode.cull_front || mode.cull_back) {
        glEnable(GL_CULL_FACE);
        glFrontFace(mode.face ? GL_CW : GL_CCW);
        glCullFace(mode.cull_front ? GL_FRONT : GL_BACK);
    } else {
        glDisable(GL_CULL_FACE);
    }
    apply_xenos_blend(blend0);

    glUseProgram(prog_uber_norm);
    for (unsigned u = 0; u < 4; ++u) {
        glActiveTexture(GL_TEXTURE0 + u);
        glBindTexture(GL_TEXTURE_2D, ub.tex[u]);
    }
    glUniform4fv(u_ubern_bools, 1, ub.uni + 0);
    glUniform4fv(u_ubern_c0,    1, ub.uni + 4);
    glUniform4fv(u_ubern_c2,    1, ub.uni + 8);
    glUniform4fv(u_ubern_c3,    1, ub.uni + 12);
    glUniform4fv(u_ubern_c4567, 1, ub.uni + 16);
    glUniform4fv(u_ubern_c8a,   1, ub.uni + 20);
    glUniform4fv(u_ubern_c254,  1, ub.uni + 24);
    glUniform4fv(u_ubern_c255,  1, ub.uni + 28);
    glUniform4fv(u_ubern_l8,    1, ub.uni + 32);
    glUniform4fv(u_ubern_l9,    1, ub.uni + 36);
    glUniform4fv(u_ubern_l10,   1, ub.uni + 40);
    glUniform4fv(u_ubern_l11,   1, ub.uni + 44);
    glUniform4fv(u_ubern_uvoff, 1, ub.uni + 48);
    draw_interleaved_f4(prog_uber_norm, ub.vtx, ub.verts, 6u, ub.idx, ub.indices);
    if (prof.enabled) ++prof.draws_bucket;
    ub.verts = 0;
    ub.indices = 0;
}

static void flush_one_uber_simple_bucket(UberSimpleBucket& ub) {
    if (!ub.indices) return;
    using namespace rex::xenos;
    begin_scene_if_needed();
    reg::RB_DEPTHCONTROL depth{}; depth.value = ub.state[0];
    reg::PA_SU_SC_MODE_CNTL mode{}; mode.value = ub.state[1];
    const u32 mask = ub.state[2];
    const u32 blend0 = ub.state[3];
    glColorMask((mask & 1) != 0, (mask & 2) != 0, (mask & 4) != 0, (mask & 8) != 0);
    if (depth.z_enable) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(map_compare(unsigned(depth.zfunc)));
        glDepthMask(depth.z_write_enable ? GL_TRUE : GL_FALSE);
    } else {
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
    }
    glDisable(GL_STENCIL_TEST);
    if (mode.cull_front && mode.cull_back) {
        glEnable(GL_CULL_FACE); glCullFace(GL_FRONT_AND_BACK);
    } else if (mode.cull_front || mode.cull_back) {
        glEnable(GL_CULL_FACE);
        glFrontFace(mode.face ? GL_CW : GL_CCW);
        glCullFace(mode.cull_front ? GL_FRONT : GL_BACK);
    } else {
        glDisable(GL_CULL_FACE);
    }
    apply_xenos_blend(blend0);

    glUseProgram(prog_uber_simple);
    glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, ub.tex[0]);
    glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, ub.tex[1]);
    glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_2D, ub.tex[2]);
    glUniform4fv(u_ubers_bools, 1, ub.uni + 0);
    glUniform4fv(u_ubers_c0,    1, ub.uni + 4);
    glUniform4fv(u_ubers_c2,    1, ub.uni + 8);
    glUniform4fv(u_ubers_c3,    1, ub.uni + 12);
    glUniform4fv(u_ubers_c4567, 1, ub.uni + 16);
    glUniform4fv(u_ubers_c8a,   1, ub.uni + 20);
    glUniform4fv(u_ubers_c254,  1, ub.uni + 24);
    glUniform4fv(u_ubers_c255,  1, ub.uni + 28);
    draw_interleaved_f4(prog_uber_simple, ub.vtx, ub.verts, 7u, ub.idx, ub.indices);
    if (prof.enabled) ++prof.draws_bucket;
    ub.verts = 0;
    ub.indices = 0;
}

static void flush_uber_batch() {
    if (!uber_pending) return;
    uber_pending = false;
    for (auto& ub : uber_buckets)
        if (ub.indices) flush_one_uber_bucket(ub);
    for (auto& ub : uber_norm_buckets)
        if (ub.indices) flush_one_uber_norm_bucket(ub);
    for (auto& ub : uber_simple_buckets)
        if (ub.indices) flush_one_uber_simple_bucket(ub);
}

static void flush_one_diff_bucket(DiffBucket& db) {
    if (!db.indices) return;
    using namespace rex::xenos;
    begin_scene_if_needed();
    reg::RB_DEPTHCONTROL depth{}; depth.value = db.state[0];
    reg::PA_SU_SC_MODE_CNTL mode{}; mode.value = db.state[1];
    const u32 mask = db.state[2];
    const u32 blend0 = db.state[3];
    glColorMask((mask & 1) != 0, (mask & 2) != 0, (mask & 4) != 0, (mask & 8) != 0);
    if (depth.z_enable) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(map_compare(unsigned(depth.zfunc)));
        glDepthMask(depth.z_write_enable ? GL_TRUE : GL_FALSE);
    } else {
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
    }
    glDisable(GL_STENCIL_TEST);
    if (mode.cull_front && mode.cull_back) {
        glEnable(GL_CULL_FACE); glCullFace(GL_FRONT_AND_BACK);
    } else if (mode.cull_front || mode.cull_back) {
        glEnable(GL_CULL_FACE);
        glFrontFace(mode.face ? GL_CW : GL_CCW);
        glCullFace(mode.cull_front ? GL_FRONT : GL_BACK);
    } else {
        glDisable(GL_CULL_FACE);
    }
    apply_xenos_blend(blend0);

    glUseProgram(prog_diffuse);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, db.tex0);
    static constexpr float kOne[4]{1.f, 1.f, 1.f, 1.f};
    glUniform4fv(u_diff_tint, 1, kOne);
    glUniform4fv(u_diff_params, 1, db.params);
    draw_interleaved_f4(prog_diffuse, db.vtx, db.verts, 3u, db.idx, db.indices);
    db.verts = 0;
    db.indices = 0;
}

static void flush_diff_batch() {
    if (!diffuse_pending) return;
    diffuse_pending = false;
    for (auto& db : diff_buckets)
        if (db.indices) flush_one_diff_bucket(db);
}

static void set_reflection_active(bool active) {
    if (active_is_refl == active) return;
    if (prof.enabled) {
        const u64 now = sceKernelGetProcessTime();
        if (active) prof.reflection_start_us = now;
        else prof.reflection_pass_us += now - prof.reflection_start_us;
    }
    active_is_refl = active;
}

void flush_refl_if_active() {
    if (!active_is_refl) return;
    flush_uber_batch();
    flush_diff_batch();
    flush_depth_batch();
    flush_quad_batch();
    set_reflection_active(false);
}

static bool draw_mesh_gpu(u32 address, u32 count, rex::xenos::IndexFormat format,
                          rex::xenos::reg::VGT_DMA_SIZE dma, unsigned& visible,
                          bool stage_diffuse, bool stage_depth, bool stage_uber, bool stage_env,
                          bool stage_color = false, bool stage_water = false, bool stage_unlit = false,
                          bool stage_parallax = false) {
    using namespace rex::xenos;
    // Route first 320x180 reflection pass to refl_fbo (rate controlled by debug_menu::refl_mode);
    // skip later 320x180 bloom passes, other offscreen targets, and Tile 1.
    const u32 color_base = xenos_reg<reg::RB_COLOR_INFO>().color_base;
    const u32 surf_pitch = xenos_reg<reg::RB_SURFACE_INFO>().surface_pitch;
    const int rm = debug_menu::refl_mode.load(std::memory_order_relaxed);
    const bool refl_due = (rm == 0) ? true : (rm == 1) ? ((refl_frame_counter & 1u) == 0u) :
                          (rm == 2) ? ((refl_frame_counter & 3u) == 0u) : false;
    const bool is_refl = (color_base == 0 && surf_pitch == 320u && !refl_resolved_this_frame &&
                          (refl_due || (rm != 3 && !refl_resolved_addr)));
    if (!is_refl && (color_base != 0 || surf_pitch < 1280u)) {
        visible = 0;
        return true;
    }
    if (is_refl) {
        const bool z_wr = xenos_reg<reg::RB_DEPTHCONTROL>().z_write_enable;
        if (stage_depth || stage_water ||
            (!stage_unlit && !stage_parallax && !stage_env && (!z_wr || count < 600u))) {
            visible = 0;
            return true;
        }
    }
    if (is_refl != active_is_refl) {
        flush_uber_batch();
        flush_diff_batch();
        flush_depth_batch();
        flush_quad_batch();
        set_reflection_active(is_refl);
    }
    const auto win_off = xenos_reg<reg::PA_SC_WINDOW_OFFSET>();
    if (win_off.window_y_offset < 0) {
        visible = count / 3;
        return true;
    }
    flush_quad_batch();

    const u64 prof_t0 = prof.enabled ? sceKernelGetProcessTime() : 0;
    if (prof.enabled) ++prof.mesh_draws;
    const unsigned width = format == IndexFormat::kInt32 ? 4 : 2;
    if (!count || count % 3 || count > dma.num_words) return false;
    const unsigned bytes = ((address & 3) + count * width + 3) & ~3u;
    const auto* indices = gpu_memory(address & ~3u, bytes);
    if (!indices) return false;

    const u64 vs_hash = xenos_shaders[0].hash;
    const bool is_particle_ps = xenos_shaders[1].hash == 0xdd43f200c67b6563ull;
    gnm_vs::NativeVSDepth nvs_depth{};
    gnm_vs::NativeVSColor nvs_color{};
    gnm_vs::NativeVSUber  nvs_uber{};
    gnm_vs::NativeVSEnv   nvs_env{};
    gnm_vs::NativeVSCity1 nvs_city1{};
    gnm_vs::NativeVSCity2 nvs_city2{};
    gnm_vs::NativeVS59dc  nvs_59dc{};
    enum class NativeVS { None, Depth, Color, Uber, Env, City1, City2, Particle } native_vs = NativeVS::None;
    if (vs_hash == 0x8a1c9e502f5da0e5ull && stage_depth && nvs_depth.init()) native_vs = NativeVS::Depth;
    else if ((vs_hash == 0x2f27433c74ff92aaull || vs_hash == 0x50f856c61cce2fc8ull) && (stage_color || stage_diffuse) && nvs_color.init(true)) native_vs = NativeVS::Color;
    else if (vs_hash == 0x91402b0b65013b9dull && (stage_diffuse || stage_unlit) && nvs_color.init(false)) native_vs = NativeVS::Color;
    else if (vs_hash == 0x9ad1b357a2eba08full && stage_uber && nvs_uber.init()) native_vs = NativeVS::Uber;
    else if (vs_hash == 0x1639c29e6440a3d3ull && stage_env && nvs_env.init()) native_vs = NativeVS::Env;
    else if (vs_hash == 0x2cfee0e29cc382f0ull && stage_water && nvs_city1.init()) native_vs = NativeVS::City1;
    else if (vs_hash == 0xb94771958ceb468full && stage_parallax && nvs_city2.init()) native_vs = NativeVS::City2;
    else if (vs_hash == 0x59dc7cd9c0bf8d9full && is_particle_ps && nvs_59dc.init()) native_vs = NativeVS::Particle;
    {
        static unsigned logged_mask = 0;
        const unsigned bit = 1u << unsigned(native_vs);
        if (native_vs != NativeVS::None && !(logged_mask & bit)) {
            logged_mask |= bit;
            trace("OTOMEDIUS NATIVE VS ACTIVE mode=%u vs=%016llx ps=%016llx",
                  unsigned(native_vs), static_cast<unsigned long long>(vs_hash),
                  static_cast<unsigned long long>(xenos_shaders[1].hash));
        }
    }

    static u32 program[65536];
    std::optional<rex::gpu::ShaderInterpreter> vs_interp;
    if (native_vs == NativeVS::None) {
        for (u32 w = 0; w < xenos_shaders[0].words; ++w)
            program[w] = read_word(xenos_shaders[0].data() + 4 * w);
        vs_interp.emplace(register_file, [](u32 a, u32 n) -> const u8* { return gpu_memory(a, n); });
        vs_interp->SetShader(ShaderType::kVertex, program);
        vs_interp->SetTextureRead(read_mesh_texture);
    }

    const u32 uber_bools = stage_uber ? xenos_registers[unsigned(Register::SHADER_CONSTANT_BOOL_128_159)] : 0u;
    const int uber_pack = !stage_uber ? 0
        : !(uber_bools & (2u | 4u | 8u)) ? 2
        : !(uber_bools & 2u) ? 1
        : (native_vs == NativeVS::Uber && nvs_uber.nm_const_lights) ? 3
        : 0;

    // Fast GPU-side static ocean mesh path (18,144-index ocean 100% on PS4 GPU, 0 ms CPU VS!).
    if (native_vs == NativeVS::City1 && stage_water && count <= 65536) {
        const auto vf0_desc = register_file.GetVertexFetch(95u);
        const u32 vf0_addr = vf0_desc.address * 4u;
        const u32 indx_offset = xenos_registers[unsigned(Register::VGT_INDX_OFFSET)];
        const u32 fmt_swap = (unsigned(format) << 4) | unsigned(dma.swap_mode) | 0x8000u;
        const u64 mhash = fast_hash_bytes(indices, std::min(bytes, 128u)) ^
                          (u64(vf0_addr) * 1099511628211ull) ^ (u64(address) << 17) ^ 0x5741544552ull;
        const unsigned set_base = static_mesh_set(mhash, address);
        const u64 tick = ++static_mesh_tick;
        StaticMeshEntry* entry = nullptr;
        for (unsigned k = 0; k < kStaticMeshWays; ++k) {
            auto& e = static_mesh_cache[set_base + k];
            if (e.valid && e.vf0_addr == vf0_addr && e.idx_addr == address && e.count == count &&
                e.indx_offset == indx_offset && e.fmt_swap == fmt_swap && e.hash == mhash) {
                e.last_used = tick;
                entry = &e;
                break;
            }
        }
        if (!entry) {
            ensure_init();
            unsigned victim = set_base;
            u64 oldest = UINT64_MAX;
            for (unsigned k = 0; k < kStaticMeshWays; ++k) {
                const auto& cand = static_mesh_cache[set_base + k];
                if (!cand.valid) { victim = set_base + k; break; }
                if (cand.last_used < oldest) { oldest = cand.last_used; victim = set_base + k; }
            }
            entry = &static_mesh_cache[victim];
            static float ws_vtx[32768 * 4];
            static u16 ws_idx[65536];
            constexpr unsigned kWsMap = 4096;
            static u32 ws_vid[kWsMap], ws_gen[kWsMap];
            static u16 ws_vidx[kWsMap];
            static u32 cur_ws_gen = 0;
            if (++cur_ws_gen == 0) { std::fill_n(ws_gen, kWsMap, 0u); cur_ws_gen = 1; }
            unsigned nv = 0;
            float bmin[3]{1e30f, 1e30f, 1e30f}, bmax[3]{-1e30f, -1e30f, -1e30f};
            bool ok = true;
            for (unsigned i = 0; i < count; ++i) {
                const unsigned offset = (address & 3) + i * width;
                u32 raw;
                std::memcpy(&raw, indices + (offset & ~3u), 4);
                u32 id = GPUSwap(raw, dma.swap_mode);
                if (width == 2) id = (id >> (8 * (offset & 2))) & 65535;
                const u32 vid = (id + indx_offset) & 0xffffffu;
                const unsigned slot = vid & (kWsMap - 1);
                u16 vidx = 0;
                if (ws_gen[slot] == cur_ws_gen && ws_vid[slot] == vid) {
                    vidx = ws_vidx[slot];
                } else {
                    if (nv >= 32768) { ok = false; break; }
                    vidx = u16(nv++);
                    const u32 off0 = vid * 8u;
                    const float px = std::bit_cast<float>(nvs_city1.vf0.load(off0 + 0));
                    const float py = std::bit_cast<float>(nvs_city1.vf0.load(off0 + 1));
                    const float pz = std::bit_cast<float>(nvs_city1.vf0.load(off0 + 2));
                    float col[4];
                    gnm_vs::unpack_u8_8_8_8_norm_bgra(nvs_city1.vf0.load(off0 + 6), col);
                    float* d = ws_vtx + size_t(vidx) * 4u;
                    d[0] = px; d[1] = py; d[2] = pz; d[3] = col[3];
                    bmin[0] = std::min(bmin[0], px); bmax[0] = std::max(bmax[0], px);
                    bmin[1] = std::min(bmin[1], py); bmax[1] = std::max(bmax[1], py);
                    bmin[2] = std::min(bmin[2], pz); bmax[2] = std::max(bmax[2], pz);
                    ws_gen[slot] = cur_ws_gen; ws_vid[slot] = vid; ws_vidx[slot] = vidx;
                }
                ws_idx[i] = vidx;
            }
            if (ok && nv > 0) {
                if (!entry->vbo) glGenBuffers(1, &entry->vbo);
                if (!entry->ibo) glGenBuffers(1, &entry->ibo);
                glBindBuffer(GL_ARRAY_BUFFER, entry->vbo);
                glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(size_t(nv) * 4u * sizeof(float)), ws_vtx, GL_STATIC_DRAW);
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, entry->ibo);
                glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(size_t(count) * sizeof(u16)), ws_idx, GL_STATIC_DRAW);
                entry->vf0_addr = vf0_addr; entry->idx_addr = address; entry->count = count;
                entry->indx_offset = indx_offset; entry->fmt_swap = fmt_swap; entry->hash = mhash;
                entry->last_used = tick; entry->n_verts = nv; entry->n_indices = count;
                std::memcpy(entry->bmin, bmin, 12); std::memcpy(entry->bmax, bmax, 12);
                entry->valid = true;
            } else {
                entry = nullptr;
            }
        }
        if (entry) {
            flush_uber_batch(); flush_diff_batch(); flush_depth_batch();
            const u64 gl0 = prof.enabled ? sceKernelGetProcessTime() : 0;
            begin_scene_if_needed();
            apply_mesh_state();
            use_prog_cached(prog_water_static);
            bind_xenos_texture(1, 0, true);
            bind_xenos_texture(2, 1, true);
            const GLuint tex5 = bind_xenos_texture(5, 2, true);
            glUniform4fv(u_ws_m0, 1, nvs_city1.c4);
            glUniform4fv(u_ws_m1, 1, nvs_city1.c5);
            glUniform4fv(u_ws_m2, 1, nvs_city1.c6);
            glUniform4fv(u_ws_vp0, 1, nvs_city1.c0);
            glUniform4fv(u_ws_vp1, 1, nvs_city1.c1);
            glUniform4fv(u_ws_vp2, 1, nvs_city1.c2);
            glUniform4fv(u_ws_vp3, 1, nvs_city1.c3);
            const float tv[4]{nvs_city1.t_axis[0], nvs_city1.t_axis[1], nvs_city1.t_axis[2], 0.f};
            const float bv[4]{nvs_city1.b_axis[0], nvs_city1.b_axis[1], nvs_city1.b_axis[2], 0.f};
            const float nv4[4]{nvs_city1.n_axis[0], nvs_city1.n_axis[1], nvs_city1.n_axis[2], 0.f};
            const float ev[4]{nvs_city1.c8[0], nvs_city1.c8[1], nvs_city1.c8[2], nvs_city1.c13[0]};
            const float uvv[4]{nvs_city1.c10[0], nvs_city1.c10[1], nvs_city1.c9[0], nvs_city1.c9[1]};
            const float fgv[4]{nvs_city1.c11[0], nvs_city1.c11[1], nvs_city1.c12[0], nvs_city1.c12[1]};
            const float scv[4]{nvs_city1.c14[2], nvs_city1.c14[3], 0.f, 0.f};
            glUniform4fv(u_ws_t, 1, tv); glUniform4fv(u_ws_b, 1, bv); glUniform4fv(u_ws_n, 1, nv4);
            glUniform4fv(u_ws_eye, 1, ev); glUniform4fv(u_ws_uv, 1, uvv);
            glUniform4fv(u_ws_fog, 1, fgv); glUniform4fv(u_ws_uvscale, 1, scv);
            float c0[4], c1[4], c2[4], c3[4], c4[4], c255[4];
            load_ps_const(0, c0); load_ps_const(1, c1); load_ps_const(2, c2);
            load_ps_const(3, c3); load_ps_const(4, c4); load_ps_const(255, c255);
            if (c255[0] == 0.f && c255[1] == 0.f) { c255[0] = 0.125f; c255[1] = 0.00625f; c255[2] = 0.5f; c255[3] = -1.f; }
            const float c234[4]{c2[0], c3[0], c4[0], tex5 == refl_color_tex ? 1.f : 0.f};
            glUniform4fv(u_ws_c0, 1, c0); glUniform4fv(u_ws_c1, 1, c1);
            glUniform4fv(u_ws_c234, 1, c234); glUniform4fv(u_ws_c255, 1, c255);
            ps4glBindInterleavedFloat4VBO(entry->vbo, 1u);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, entry->ibo);
            glDrawElements(GL_TRIANGLES, GLsizei(entry->n_indices), GL_UNSIGNED_SHORT, nullptr);
            {
                static int ws_logged = 0;
                const int rb = (tex5 == refl_color_tex) ? 1 : 0;
                if (ws_logged < 2 && (ws_logged == 0 || rb == 1)) {
                    ++ws_logged;
                    trace("OTOMEDIUS WATER STATIC refl_bound=%d refl_addr=%08x count=%u c1=%.2f,%.2f,%.2f,%.2f c234=%.2f,%.2f,%.2f",
                          rb, refl_resolved_addr, count, c1[0], c1[1], c1[2], c1[3], c2[0], c3[0], c4[0]);
                }
            }
            ++prof.hud_draws;
            if (prof.enabled) {
                const u64 elapsed = sceKernelGetProcessTime() - gl0;
                prof.gl_draw_us += elapsed;
                prof.static_water_draw_us += elapsed;
                ++prof.draws;
                ++prof.draws_static;
            }
            visible = entry->n_indices / 3;
            return true;
        }
    }

    // Fast GPU-side static mesh path for static uber meshes (uber_pack 1, 2, 3): caches decoded
    // vertices in GL_STATIC_DRAW VBO/IBO, does 30ns AABB cull, and shades 100% on PS4 GPU.
    // Smaller meshes stay in buckets so draw count stays low.
    const bool cache_small = count >= 72 && xenos_reg<reg::RB_DEPTHCONTROL>().z_write_enable &&
                             ::debug_menu::cache_small_meshes.load(std::memory_order_relaxed);
    const bool static_uber_ok = native_vs == NativeVS::Uber && nvs_uber.static_mesh && count <= 65536 && (
        (uber_pack == 2 && !nvs_uber.normal_map_branch && nvs_uber.i1_count == 0 && nvs_uber.i0_count <= 2 && (count >= 600 || cache_small)) ||
        (uber_pack == 1 && !nvs_uber.normal_map_branch && nvs_uber.i1_count == 0 && nvs_uber.i0_count <= 2 && (count >= 300 || cache_small)) ||
        (uber_pack == 3 && nvs_uber.normal_map_branch && nvs_uber.nm_const_lights && (count >= 300 || cache_small)));
    if (static_uber_ok) {
        const bool need_tb = (uber_pack == 3);
        const auto vf0_desc = register_file.GetVertexFetch(95u);
        const u32 vf0_addr = vf0_desc.address * 4u;
        const u32 vf1_addr = need_tb ? (register_file.GetVertexFetch(94u).address * 4u) : 0u;
        const u32 indx_offset = xenos_registers[unsigned(Register::VGT_INDX_OFFSET)];
        const u32 fmt_swap = (unsigned(format) << 4) | unsigned(dma.swap_mode) | (need_tb ? 0x4000u : 0u);
        const u64 mhash = fast_hash_bytes(indices, std::min(bytes, 128u)) ^
                          (u64(vf0_addr) * 1099511628211ull) ^ (u64(vf1_addr) * 1469598103934665603ull) ^
                          (u64(address) << 17) ^ (need_tb ? 0x4e4f524dull : 0ull);
        const unsigned set_base = static_mesh_set(mhash, address);
        const u64 tick = ++static_mesh_tick;
        StaticMeshEntry* entry = nullptr;
        for (unsigned k = 0; k < kStaticMeshWays; ++k) {
            auto& e = static_mesh_cache[set_base + k];
            if (e.valid && e.vf0_addr == vf0_addr && e.vf1_addr == vf1_addr && e.idx_addr == address &&
                e.count == count && e.indx_offset == indx_offset && e.fmt_swap == fmt_swap && e.hash == mhash) {
                e.last_used = tick;
                entry = &e;
                if (prof.enabled) ++prof.sm_hits;
                break;
            }
        }
        if (!entry) {
            if (prof.enabled) ++prof.sm_misses;
            ensure_init();
            unsigned victim = set_base;
            u64 oldest = UINT64_MAX;
            for (unsigned k = 0; k < kStaticMeshWays; ++k) {
                const auto& cand = static_mesh_cache[set_base + k];
                if (!cand.valid) { victim = set_base + k; break; }
                if (cand.last_used < oldest) { oldest = cand.last_used; victim = set_base + k; }
            }
            entry = &static_mesh_cache[victim];
            static float sm_vtx[32768 * 20];
            static u16 sm_idx[65536];
            constexpr unsigned kSmMap = 4096;
            static u32 sm_vid[kSmMap];
            static u32 sm_gen[kSmMap];
            static u16 sm_vidx[kSmMap];
            static u32 cur_sm_gen = 0;
            if (++cur_sm_gen == 0) { std::fill_n(sm_gen, kSmMap, 0u); cur_sm_gen = 1; }
            const unsigned vstride = need_tb ? 20u : 12u;
            unsigned nv = 0;
            float bmin[3]{1e30f, 1e30f, 1e30f}, bmax[3]{-1e30f, -1e30f, -1e30f};
            bool ok = true;
            for (unsigned i = 0; i < count; ++i) {
                const unsigned offset = (address & 3) + i * width;
                u32 raw;
                std::memcpy(&raw, indices + (offset & ~3u), 4);
                u32 id = GPUSwap(raw, dma.swap_mode);
                if (width == 2) id = (id >> (8 * (offset & 2))) & 65535;
                const u32 vid = (id + indx_offset) & 0xffffffu;
                const unsigned slot = vid & (kSmMap - 1);
                u16 vidx = 0;
                if (sm_gen[slot] == cur_sm_gen && sm_vid[slot] == vid) {
                    vidx = sm_vidx[slot];
                } else {
                    if (nv >= 32768) { ok = false; break; }
                    vidx = u16(nv++);
                    const u32 off0 = vid * 8u;
                    const float px = std::bit_cast<float>(nvs_uber.vf0.load(off0 + 0));
                    const float py = std::bit_cast<float>(nvs_uber.vf0.load(off0 + 1));
                    const float pz = std::bit_cast<float>(nvs_uber.vf0.load(off0 + 2));
                    float nrm[3], vcol[4];
                    gnm_vs::unpack_s2_10_10_10(nvs_uber.vf0.load(off0 + 5), nrm);
                    gnm_vs::unpack_u8_8_8_8_norm_bgra(nvs_uber.vf0.load(off0 + 6), vcol);
                    const u32 uv_raw = nvs_uber.vf0.load(off0 + 7);
                    const float u = rex::xenos::HalfToFloat(u16(uv_raw >> 16));
                    const float v = rex::xenos::HalfToFloat(u16(uv_raw & 0xffffu));
                    float* d = sm_vtx + size_t(vidx) * vstride;
                    d[0] = px; d[1] = py; d[2] = pz; d[3] = u;
                    d[4] = nrm[0]; d[5] = nrm[1]; d[6] = nrm[2]; d[7] = v;
                    d[8] = vcol[0]; d[9] = vcol[1]; d[10] = vcol[2]; d[11] = vcol[3];
                    if (need_tb) {
                        const u32 off1 = vid * 2u;
                        float tan_in[3], bin_in[3];
                        gnm_vs::unpack_s2_10_10_10(nvs_uber.vf1.load(off1 + 0), tan_in);
                        gnm_vs::unpack_s2_10_10_10(nvs_uber.vf1.load(off1 + 1), bin_in);
                        d[12] = tan_in[0]; d[13] = tan_in[1]; d[14] = tan_in[2]; d[15] = 0.f;
                        d[16] = bin_in[0]; d[17] = bin_in[1]; d[18] = bin_in[2]; d[19] = 0.f;
                    }
                    bmin[0] = std::min(bmin[0], px); bmax[0] = std::max(bmax[0], px);
                    bmin[1] = std::min(bmin[1], py); bmax[1] = std::max(bmax[1], py);
                    bmin[2] = std::min(bmin[2], pz); bmax[2] = std::max(bmax[2], pz);
                    sm_gen[slot] = cur_sm_gen; sm_vid[slot] = vid; sm_vidx[slot] = vidx;
                }
                sm_idx[i] = vidx;
            }
            if (ok && nv > 0) {
                if (!entry->vbo) glGenBuffers(1, &entry->vbo);
                if (!entry->ibo) glGenBuffers(1, &entry->ibo);
                glBindBuffer(GL_ARRAY_BUFFER, entry->vbo);
                glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(size_t(nv) * vstride * sizeof(float)), sm_vtx, GL_STATIC_DRAW);
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, entry->ibo);
                glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(size_t(count) * sizeof(u16)), sm_idx, GL_STATIC_DRAW);
                entry->vf0_addr = vf0_addr; entry->vf1_addr = vf1_addr; entry->idx_addr = address;
                entry->count = count; entry->indx_offset = indx_offset; entry->fmt_swap = fmt_swap;
                entry->hash = mhash; entry->last_used = tick; entry->n_verts = nv; entry->n_indices = count;
                std::memcpy(entry->bmin, bmin, 12); std::memcpy(entry->bmax, bmax, 12);
                entry->valid = true;
            } else {
                entry = nullptr;
            }
        }
        if (entry) {
            // Precompute combined 4x4 MVP = proj * (model_mat ?) * world_mat
            float wm[3][4];
            if (nvs_uber.no_model_mat) {
                std::memcpy(wm[0], nvs_uber.c4, 16);
                std::memcpy(wm[1], nvs_uber.c5, 16);
                std::memcpy(wm[2], nvs_uber.c6, 16);
            } else {
                const float* mm[3]{nvs_uber.c206, nvs_uber.c207, nvs_uber.c208};
                const float* bm[3]{nvs_uber.c4, nvs_uber.c5, nvs_uber.c6};
                for (int r = 0; r < 3; ++r) {
                    for (int c = 0; c < 4; ++c)
                        wm[r][c] = mm[r][0]*bm[0][c] + mm[r][1]*bm[1][c] + mm[r][2]*bm[2][c] + (c == 3 ? mm[r][3] : 0.f);
                }
            }
            const float* proj[4]{nvs_uber.c0, nvs_uber.c1, nvs_uber.c2, nvs_uber.c3};
            if (!is_refl) {
                const float roll_deg = std::atan2(nvs_uber.c0[1], std::hypot(nvs_uber.c0[0], nvs_uber.c0[2])) * 57.2957795f;
                ::debug_menu::cam_roll_x10.store(int(roll_deg * 10.f), std::memory_order_relaxed);
                static u32 uber_cam_log_frame = 0;
                static u32 uber_cam_log_count = 0;
                static float prev_roll_deg = 0.f;
                if (refl_frame_counter != uber_cam_log_frame && uber_cam_log_count < 400u &&
                    (std::fabs(roll_deg) > 0.15f || std::fabs(roll_deg - prev_roll_deg) > 0.10f)) {
                    uber_cam_log_frame = refl_frame_counter;
                    ++uber_cam_log_count;
                    trace("OTOMEDIUS CAM3D f=%u roll=%.3fdeg droll=%.3f vp0=%.4f,%.4f,%.4f vp1=%.4f,%.4f,%.4f",
                          refl_frame_counter, roll_deg, roll_deg - prev_roll_deg,
                          nvs_uber.c0[0], nvs_uber.c0[1], nvs_uber.c0[2],
                          nvs_uber.c1[0], nvs_uber.c1[1], nvs_uber.c1[2]);
                    prev_roll_deg = roll_deg;
                }
            }
            float mvp[4][4];
            for (int r = 0; r < 4; ++r) {
                for (int c = 0; c < 4; ++c)
                    mvp[r][c] = proj[r][0]*wm[0][c] + proj[r][1]*wm[1][c] + proj[r][2]*wm[2][c] + (c == 3 ? proj[r][3] : 0.f);
            }
            // Fast 8-corner AABB frustum cull (~30 ns)!
            const auto clip = xenos_reg<reg::PA_CL_CLIP_CNTL>();
            unsigned outside = 63u;
            for (unsigned corner = 0; corner < 8u && outside; ++corner) {
                const float x = (corner & 1u) ? entry->bmax[0] : entry->bmin[0];
                const float y = (corner & 2u) ? entry->bmax[1] : entry->bmin[1];
                const float z = (corner & 4u) ? entry->bmax[2] : entry->bmin[2];
                const float ox = mvp[0][0]*x + mvp[0][1]*y + mvp[0][2]*z + mvp[0][3];
                const float oy = mvp[1][0]*x + mvp[1][1]*y + mvp[1][2]*z + mvp[1][3];
                const float oz = mvp[2][0]*x + mvp[2][1]*y + mvp[2][2]*z + mvp[2][3];
                const float ow = mvp[3][0]*x + mvp[3][1]*y + mvp[3][2]*z + mvp[3][3];
                unsigned flags = (ox < -ow) | ((ox > ow) << 1) | ((oy < -ow) << 2) | ((oy > ow) << 3);
                if (!clip.clip_disable)
                    flags |= ((oz < (clip.dx_clip_space_def ? 0.f : -ow)) << 4) | ((oz > ow) << 5);
                outside &= flags;
            }
            if (outside) {
                visible = 0;
                return true;
            }
            // Flush opaque batches before transparent draws to preserve draw order.
            if (!xenos_reg<reg::RB_DEPTHCONTROL>().z_write_enable) {
                flush_uber_batch(); flush_diff_batch(); flush_depth_batch();
            }
            const u64 gl0 = prof.enabled ? sceKernelGetProcessTime() : 0;
            begin_scene_if_needed();
            apply_mesh_state();
            const u32 b = uber_bools;
            const float eye[4]{nvs_uber.c196[0], nvs_uber.c196[1], nvs_uber.c196[2], nvs_uber.has_fog ? 1.f : 0.f};
            const float uv_fog[4]{nvs_uber.c198[0], nvs_uber.c198[1], nvs_uber.c200[0], nvs_uber.c200[1]};
            const float fog_y[4]{nvs_uber.c201[0], nvs_uber.c201[1], nvs_uber.c255[3], nvs_uber.has_hemi ? 1.f : 0.f};
            const float hemi_dir[4]{nvs_uber.c230[0], nvs_uber.c230[1], nvs_uber.c230[2], nvs_uber.c254[2]};
            const float hemi_c0[4]{nvs_uber.c231[0], nvs_uber.c231[1], nvs_uber.c231[2], nvs_uber.c205[3]};
            const float hemi_cd[4]{nvs_uber.c232[0]-nvs_uber.c231[0], nvs_uber.c232[1]-nvs_uber.c231[1], nvs_uber.c232[2]-nvs_uber.c231[2], nvs_uber.has_rim ? 1.f : 0.f};
            const float vcol_add[4]{nvs_uber.c204[0], nvs_uber.c204[1], nvs_uber.c204[2], nvs_uber.c234[1]*nvs_uber.c234[1]*nvs_uber.c234[0]};
            const float rim_col[4]{nvs_uber.c233[0], nvs_uber.c233[1], nvs_uber.c233[2], nvs_uber.has_spec ? 1.f : 0.f};
            const auto cc = xenos_reg<reg::RB_COLORCONTROL>();
            const float aref = std::bit_cast<float>(xenos_registers[unsigned(Register::RB_ALPHA_REF)]);
            const float atest = cc.alpha_test_enable ? 1.f : 0.f;
            const float afunc = float(unsigned(cc.alpha_func));
            float c0[4], c2[4], c3[4], c4[4], c5[4], c6[4], c7[4], c8[4], c254[4], c255[4];
            load_ps_const(2, c2); load_ps_const(3, c3); load_ps_const(4, c4);
            load_ps_const(5, c5); load_ps_const(6, c6); load_ps_const(7, c7);
            load_ps_const(8, c8); load_ps_const(254, c254);
            const float c4567[4]{c4[3], c5[3], c6[0], c7[0]};
            const float c8a[4]{c8[0], atest, aref, afunc};

            if (uber_pack == 2) {
                use_prog_cached(prog_uber_static);
                if (b & 1u) bind_xenos_texture(0, 0, true);
                else { glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, zero_tex); }
                uc_ust.set(0, u_ust_m0, nvs_uber.c4);
                uc_ust.set(1, u_ust_m1, nvs_uber.c5);
                uc_ust.set(2, u_ust_m2, nvs_uber.c6);
                uc_ust.set(3, u_ust_mvp0, mvp[0]);
                uc_ust.set(4, u_ust_mvp1, mvp[1]);
                uc_ust.set(5, u_ust_mvp2, mvp[2]);
                uc_ust.set(6, u_ust_mvp3, mvp[3]);
                uc_ust.set(7, u_ust_eye, eye);
                uc_ust.set(8, u_ust_uv_fog, uv_fog);
                uc_ust.set(9, u_ust_fog_y, fog_y);
                uc_ust.set(10, u_ust_hemi_dir, hemi_dir);
                uc_ust.set(11, u_ust_hemi_c0, hemi_c0);
                uc_ust.set(12, u_ust_hemi_cd, hemi_cd);
                uc_ust.set(13, u_ust_vcol_add, vcol_add);
                uc_ust.set(14, u_ust_rim_col, rim_col);
                float ld[2][4]{}, lc[2][4]{}, ls[2][4]{};
                for (u32 it = 0; it < nvs_uber.i0_count && it < 2; ++it) {
                    const int aL = int(nvs_uber.i0_start + it * nvs_uber.i0_step);
                    const float* pld = nvs_uber.vc.c(212 + aL);
                    const float* plc = nvs_uber.vc.c(216 + aL);
                    const float* pls = nvs_uber.vc.c(220 + aL);
                    ld[it][0] = pld[0]; ld[it][1] = pld[1]; ld[it][2] = pld[2];
                    lc[it][0] = plc[0]*nvs_uber.c203[0]; lc[it][1] = plc[1]*nvs_uber.c203[1]; lc[it][2] = plc[2]*nvs_uber.c203[2];
                    const bool nz = (pls[0] != 0.f || pls[1] != 0.f || pls[2] != 0.f);
                    ls[it][0] = pls[0]*nvs_uber.c205[0]; ls[it][1] = pls[1]*nvs_uber.c205[1]; ls[it][2] = pls[2]*nvs_uber.c205[2];
                    ls[it][3] = nz ? 1.f : 0.f;
                }
                uc_ust.set(15, u_ust_ld0, ld[0]); uc_ust.set(16, u_ust_lc0, lc[0]); uc_ust.set(17, u_ust_ls0, ls[0]);
                uc_ust.set(18, u_ust_ld1, ld[1]); uc_ust.set(19, u_ust_lc1, lc[1]); uc_ust.set(20, u_ust_ls1, ls[1]);
                const float bools[4]{(b & 1u) ? 1.f : 0.f, 0.f, 0.f, 0.f};
                uc_ust.set(21, u_ust_bools, bools);
                uc_ust.set(22, u_ust_c2, c2);
                uc_ust.set(23, u_ust_c3, c3);
                uc_ust.set(24, u_ust_c4567, c4567);
                uc_ust.set(25, u_ust_c8a, c8a);
                uc_ust.set(26, u_ust_c254, c254);
            } else if (uber_pack == 1) {
                load_ps_const(0, c0); load_ps_const(255, c255);
                use_prog_cached(prog_uber_simple_static);
                if (b & 1u) bind_xenos_texture(0, 0, true);
                else { glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, zero_tex); }
                if (b & 4u) bind_xenos_texture(1, 1, true);
                else { glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, zero_tex); }
                if (b & 8u) bind_xenos_texture(5, 3, false);
                else { glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_2D, zero_tex); }
                uc_uss.set(0, u_uss.m0, nvs_uber.c4);
                uc_uss.set(1, u_uss.m1, nvs_uber.c5);
                uc_uss.set(2, u_uss.m2, nvs_uber.c6);
                uc_uss.set(3, u_uss.mvp0, mvp[0]);
                uc_uss.set(4, u_uss.mvp1, mvp[1]);
                uc_uss.set(5, u_uss.mvp2, mvp[2]);
                uc_uss.set(6, u_uss.mvp3, mvp[3]);
                uc_uss.set(7, u_uss.eye, eye);
                uc_uss.set(8, u_uss.uv_fog, uv_fog);
                uc_uss.set(9, u_uss.fog_y, fog_y);
                uc_uss.set(10, u_uss.hemi_dir, hemi_dir);
                uc_uss.set(11, u_uss.hemi_c0, hemi_c0);
                uc_uss.set(12, u_uss.hemi_cd, hemi_cd);
                uc_uss.set(13, u_uss.vcol_add, vcol_add);
                uc_uss.set(14, u_uss.rim_col, rim_col);
                float ld[2][4]{}, lc[2][4]{}, ls[2][4]{};
                for (u32 it = 0; it < nvs_uber.i0_count && it < 2; ++it) {
                    const int aL = int(nvs_uber.i0_start + it * nvs_uber.i0_step);
                    const float* pld = nvs_uber.vc.c(212 + aL);
                    const float* plc = nvs_uber.vc.c(216 + aL);
                    const float* pls = nvs_uber.vc.c(220 + aL);
                    ld[it][0] = pld[0]; ld[it][1] = pld[1]; ld[it][2] = pld[2];
                    lc[it][0] = plc[0]*nvs_uber.c203[0]; lc[it][1] = plc[1]*nvs_uber.c203[1]; lc[it][2] = plc[2]*nvs_uber.c203[2];
                    const bool nz = (pls[0] != 0.f || pls[1] != 0.f || pls[2] != 0.f);
                    ls[it][0] = pls[0]*nvs_uber.c205[0]; ls[it][1] = pls[1]*nvs_uber.c205[1]; ls[it][2] = pls[2]*nvs_uber.c205[2];
                    ls[it][3] = nz ? 1.f : 0.f;
                }
                uc_uss.set(15, u_uss.ld0, ld[0]); uc_uss.set(16, u_uss.lc0, lc[0]); uc_uss.set(17, u_uss.ls0, ls[0]);
                uc_uss.set(18, u_uss.ld1, ld[1]); uc_uss.set(19, u_uss.lc1, lc[1]); uc_uss.set(20, u_uss.ls1, ls[1]);
                const float bools[4]{(b & 1u) ? 1.f : 0.f, 0.f, (b & 4u) ? 1.f : 0.f, (b & 8u) ? 1.f : 0.f};
                uc_uss.set(21, u_uss.bools, bools);
                uc_uss.set(22, u_uss.c0, c0);
                uc_uss.set(23, u_uss.c2, c2);
                uc_uss.set(24, u_uss.c3, c3);
                uc_uss.set(25, u_uss.c4567, c4567);
                uc_uss.set(26, u_uss.c8a, c8a);
                uc_uss.set(27, u_uss.c254, c254);
                uc_uss.set(28, u_uss.c255, c255);
            } else {
                load_ps_const(0, c0); load_ps_const(255, c255);
                use_prog_cached(prog_uber_norm_static);
                if (b & 1u) bind_xenos_texture(0, 0, true);
                else { glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, zero_tex); }
                if (b & 4u) bind_xenos_texture(1, 1, true);
                else { glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, zero_tex); }
                if (b & 2u) bind_xenos_texture(2, 2, true);
                else { glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, zero_tex); }
                if (b & 8u) bind_xenos_texture(5, 3, false);
                else { glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_2D, zero_tex); }
                uc_uns.set(0, u_uns.m0, nvs_uber.c4);
                uc_uns.set(1, u_uns.m1, nvs_uber.c5);
                uc_uns.set(2, u_uns.m2, nvs_uber.c6);
                uc_uns.set(3, u_uns.mvp0, mvp[0]);
                uc_uns.set(4, u_uns.mvp1, mvp[1]);
                uc_uns.set(5, u_uns.mvp2, mvp[2]);
                uc_uns.set(6, u_uns.mvp3, mvp[3]);
                uc_uns.set(7, u_uns.eye, eye);
                uc_uns.set(8, u_uns.uv_fog, uv_fog);
                uc_uns.set(9, u_uns.fog_y, fog_y);
                uc_uns.set(10, u_uns.hemi_dir, hemi_dir);
                uc_uns.set(11, u_uns.hemi_c0, hemi_c0);
                uc_uns.set(12, u_uns.hemi_cd, hemi_cd);
                uc_uns.set(13, u_uns.vcol_add, vcol_add);
                uc_uns.set(14, u_uns.rim_col, rim_col);
                const float l1v[4]{nvs_uber.nm_l1[0], nvs_uber.nm_l1[1], nvs_uber.nm_l1[2], 0.f};
                const float l2v[4]{nvs_uber.nm_l2[0], nvs_uber.nm_l2[1], nvs_uber.nm_l2[2], 0.f};
                uc_uns.set(15, u_uns.nm_l1, l1v);
                uc_uns.set(16, u_uns.nm_l2, l2v);
                const float bools[4]{(b & 1u) ? 1.f : 0.f, (b & 2u) ? 1.f : 0.f, (b & 4u) ? 1.f : 0.f, (b & 8u) ? 1.f : 0.f};
                const float uvoff[4]{nvs_uber.c199[0] - nvs_uber.c198[0], nvs_uber.c199[1] - nvs_uber.c198[1], 0.f, 0.f};
                uc_uns.set(17, u_uns.bools, bools);
                uc_uns.set(18, u_uns.c0, c0);
                uc_uns.set(19, u_uns.c2, c2);
                uc_uns.set(20, u_uns.c3, c3);
                uc_uns.set(21, u_uns.c4567, c4567);
                uc_uns.set(22, u_uns.c8a, c8a);
                uc_uns.set(23, u_uns.c254, c254);
                uc_uns.set(24, u_uns.c255, c255);
                uc_uns.set(25, u_uns.l8, nvs_uber.nm_o8);
                uc_uns.set(26, u_uns.l9, nvs_uber.nm_o9);
                uc_uns.set(27, u_uns.l10, nvs_uber.nm_o10);
                uc_uns.set(28, u_uns.l11, nvs_uber.nm_o11);
                uc_uns.set(29, u_uns.uvoff, uvoff);
            }

            ps4glBindInterleavedFloat4VBO(entry->vbo, need_tb ? 5u : 3u);
            glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, entry->ibo);
            glDrawElements(GL_TRIANGLES, GLsizei(entry->n_indices), GL_UNSIGNED_SHORT, nullptr);
            ++prof.hud_draws;
            if (prof.enabled) {
                const u64 dt = sceKernelGetProcessTime() - gl0;
                prof.gl_draw_us += dt;
                prof.gl_st_us += dt;
                ++prof.draws;
                ++prof.draws_static;
            }
            visible = entry->n_indices / 3;
            return true;
        }
    }

    // Keep animated geometry resident while updating the live guest bone palette.
    static float gpu_vtx_buf[32768 * 14 * 4];
    static u16 gpu_idx_buf[65536];
    const bool skin_uber_ok = native_vs == NativeVS::Uber && !nvs_uber.static_mesh &&
        nvs_uber.no_model_mat && !nvs_uber.normal_map_branch &&
        nvs_uber.i1_count == 0 && nvs_uber.i0_count <= 2 &&
        nvs_uber.c254[0] == 0.f && nvs_uber.c254[2] == 0.5f && nvs_uber.c255[3] == 1.f &&
        xenos_reg<reg::RB_DEPTHCONTROL>().z_enable &&
        count >= 600 && count <= 65536 && (uber_pack == 2 || uber_pack == 1);
    if (skin_uber_ok) {
        const u32 indx_offset = xenos_registers[unsigned(Register::VGT_INDX_OFFSET)];
        constexpr unsigned kSkMap = 4096;
        static u32 sk_vid[kSkMap];
        static u32 sk_gen[kSkMap];
        static u16 sk_vidx[kSkMap];
        static u32 cur_sk_gen = 0;
        if (++cur_sk_gen == 0) { std::fill_n(sk_gen, kSkMap, 0u); cur_sk_gen = 1; }
        // Include the endian-aligned edge words when comparing guest indices.
        constexpr unsigned max_cached_indices = 12288;
        struct Topology {
            u32 address{}, count{}, offset{}, format_swap{}, verts{};
            u64 last_use{};
            GLuint ibo{};
            u8 source[max_cached_indices * 4 + 4];
            u32 vertex_ids[max_cached_indices];
            u32 first_vertex{}, span{}, mesh_endian{}, palette_size{};
            u8 bone_ids[40]{};
            GLuint vbo{};
            u32 source_vertices[8192 * 8];
        };
        static Topology topologies[16]{};
        static u64 topology_clock = 0;
        static u32 uncached_ids[32768];
        Topology* entry = nullptr;
        bool hit = false;
        const u32 format_swap = (unsigned(format) << 4) | unsigned(dma.swap_mode);
        if (count <= max_cached_indices) {
            entry = &topologies[0];
            for (auto& slot : topologies) {
                if (slot.count == count && slot.address == address && slot.offset == indx_offset &&
                    slot.format_swap == format_swap) {
                    entry = &slot;
                    hit = std::memcmp(slot.source, indices, bytes) == 0;
                    break;
                }
                if (slot.last_use < entry->last_use) entry = &slot;
            }
            entry->last_use = ++topology_clock;
        }
        u32* ids = entry ? entry->vertex_ids : uncached_ids;
        unsigned nv = hit ? entry->verts : 0;
        bool ok = true;
        if (!hit) {
            for (unsigned i = 0; i < count; ++i) {
                const unsigned offset = (address & 3) + i * width;
                u32 raw;
                std::memcpy(&raw, indices + (offset & ~3u), 4);
                u32 id = GPUSwap(raw, dma.swap_mode);
                if (width == 2) id = (id >> (8 * (offset & 2))) & 65535;
                const u32 vid = (id + indx_offset) & 0xffffffu;
                const unsigned slot = vid & (kSkMap - 1);
                if (sk_gen[slot] != cur_sk_gen || sk_vid[slot] != vid) {
                    if (nv >= 32768) { ok = false; break; }
                    sk_gen[slot] = cur_sk_gen;
                    sk_vid[slot] = vid;
                    sk_vidx[slot] = u16(nv);
                    ids[nv++] = vid;
                }
                gpu_idx_buf[i] = sk_vidx[slot];
            }
            if (entry) {
                ensure_init();
                if (!entry->ibo) glGenBuffers(1, &entry->ibo);
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, entry->ibo);
                glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(count * sizeof(u16)), gpu_idx_buf, GL_STATIC_DRAW);
                entry->count = count;
                entry->address = address;
                entry->offset = indx_offset;
                entry->format_swap = format_swap;
                entry->verts = nv;
                std::memcpy(entry->source, indices, bytes);
            }
        }
        // A cache hit requires both the complete index stream and all source vertex
        // bytes to match. Bone matrices come from live constants on every draw.
        const auto& stream = nvs_uber.vf0;
        if (entry && !hit) {
            const auto bounds = std::minmax_element(ids, ids + nv);
            entry->first_vertex = *bounds.first;
            entry->span = *bounds.second - *bounds.first + 1;
            entry->palette_size = 0;
        }
        const bool cacheable =
            entry && entry->span <= 8192 && (size_t(entry->first_vertex) + entry->span) * 8 <= stream.size_words;
        const size_t source_bytes = cacheable ? size_t(entry->span) * 32 : 0;
        const u32* source = cacheable ? stream.base_words + size_t(entry->first_vertex) * 8 : nullptr;
        bool resident = cacheable && entry->palette_size && entry->mesh_endian == u32(stream.endian) &&
                        std::memcmp(entry->source_vertices, source, source_bytes) == 0;
        constexpr unsigned max_bones = 40;
        u8 palette_bones[max_bones]{};
        u8 bone_slot[256];
        std::memset(bone_slot, 255, sizeof(bone_slot));
        unsigned bone_count = 0;
        float palette[max_bones * 3][4]{};
        for (unsigned vidx = 0; !resident && ok && vidx < nv; ++vidx) {
            const u32 vid = ids[vidx];
            const u32 off0 = vid * 8u;
            const float px = std::bit_cast<float>(nvs_uber.vf0.load(off0 + 0));
            const float py = std::bit_cast<float>(nvs_uber.vf0.load(off0 + 1));
            const float pz = std::bit_cast<float>(nvs_uber.vf0.load(off0 + 2));
            float w[3], nrm[3], vcol[4];
            int bi[4];
            gnm_vs::unpack_u2_10_10_10(nvs_uber.vf0.load(off0 + 3), w);
            gnm_vs::unpack_u8_8_8_8_int(nvs_uber.vf0.load(off0 + 4), bi);
            gnm_vs::unpack_s2_10_10_10(nvs_uber.vf0.load(off0 + 5), nrm);
            gnm_vs::unpack_u8_8_8_8_norm_bgra(nvs_uber.vf0.load(off0 + 6), vcol);
            const u32 uv_raw = nvs_uber.vf0.load(off0 + 7);
            const float u = rex::xenos::HalfToFloat(u16(uv_raw >> 16));
            const float v = rex::xenos::HalfToFloat(u16(uv_raw & 0xffffu));
            float* d = gpu_vtx_buf + size_t(vidx) * 20u;
            const float w3 = nvs_uber.c255[3] - w[0] - w[1] - w[2];
            d[12] = w[0];
            d[13] = w[1];
            d[14] = w[2];
            d[15] = w3;
            for (unsigned k = 0; k < 4; k++) {
                if (k && d[12 + k] == 0.f) {
                    d[16 + k] = 0.f;
                    continue;
                }
                u8& slot = bone_slot[bi[k]];
                if (slot == 255) {
                    if (bone_count == max_bones) {
                        ok = false;
                        break;
                    }
                    slot = u8(bone_count++);
                    palette_bones[slot] = u8(bi[k]);
                }
                d[16 + k] = float(slot);
            }
            d[0] = px;
            d[1] = py;
            d[2] = pz;
            d[3] = u;
            d[4] = nrm[0];
            d[5] = nrm[1];
            d[6] = nrm[2];
            d[7] = v;
            d[8] = vcol[0];
            d[9] = vcol[1];
            d[10] = vcol[2];
            d[11] = vcol[3];
        }
        if (cacheable && !resident && ok) {
            if (!entry->vbo)
                glGenBuffers(1, &entry->vbo);
            glBindBuffer(GL_ARRAY_BUFFER, entry->vbo);
            glBufferData(GL_ARRAY_BUFFER, size_t(nv) * 80, gpu_vtx_buf, GL_STATIC_DRAW);
            entry->mesh_endian = u32(stream.endian);
            entry->palette_size = bone_count;
            std::memcpy(entry->source_vertices, source, source_bytes);
            std::memcpy(entry->bone_ids, palette_bones, bone_count);
            resident = true;
        }
        const u8* bones = resident ? entry->bone_ids : palette_bones;
        if (resident)
            bone_count = entry->palette_size;
        for (unsigned slot = 0; slot < bone_count; slot++)
            for (int row = 0; row < 3; row++)
                std::memcpy(palette[3 * slot + row], nvs_uber.vc.c(4 + bones[slot] * nvs_uber.bone_stride + row),
                            16);
        if (ok && nv > 0) {
            if (prof.enabled)
                prof.vs_native_us += sceKernelGetProcessTime() - prof_t0;
            flush_uber_batch(); flush_diff_batch(); flush_depth_batch();
            const u64 gl0 = prof.enabled ? sceKernelGetProcessTime() : 0;
            begin_scene_if_needed();
            apply_mesh_state();
            const u32 b = uber_bools;
            const float eye[4]{nvs_uber.c196[0], nvs_uber.c196[1], nvs_uber.c196[2], nvs_uber.has_fog ? 1.f : 0.f};
            const float uv_fog[4]{nvs_uber.c198[0], nvs_uber.c198[1], nvs_uber.c200[0], nvs_uber.c200[1]};
            const float fog_y[4]{nvs_uber.c201[0], nvs_uber.c201[1], nvs_uber.c255[3], nvs_uber.has_hemi ? 1.f : 0.f};
            const float hemi_dir[4]{nvs_uber.c230[0], nvs_uber.c230[1], nvs_uber.c230[2], nvs_uber.c254[2]};
            const float hemi_c0[4]{nvs_uber.c231[0], nvs_uber.c231[1], nvs_uber.c231[2], nvs_uber.c205[3]};
            const float hemi_cd[4]{nvs_uber.c232[0]-nvs_uber.c231[0], nvs_uber.c232[1]-nvs_uber.c231[1], nvs_uber.c232[2]-nvs_uber.c231[2], nvs_uber.has_rim ? 1.f : 0.f};
            const float vcol_add[4]{nvs_uber.c204[0], nvs_uber.c204[1], nvs_uber.c204[2], nvs_uber.c234[1]*nvs_uber.c234[1]*nvs_uber.c234[0]};
            const float rim_col[4]{nvs_uber.c233[0], nvs_uber.c233[1], nvs_uber.c233[2], nvs_uber.has_spec ? 1.f : 0.f};
            float ld[2][4]{}, lc[2][4]{}, ls[2][4]{};
            for (u32 it = 0; it < nvs_uber.i0_count && it < 2; ++it) {
                const int aL = int(nvs_uber.i0_start + it * nvs_uber.i0_step);
                const float* pld = nvs_uber.vc.c(212 + aL);
                const float* plc = nvs_uber.vc.c(216 + aL);
                const float* pls = nvs_uber.vc.c(220 + aL);
                ld[it][0] = pld[0]; ld[it][1] = pld[1]; ld[it][2] = pld[2];
                lc[it][0] = plc[0]*nvs_uber.c203[0]; lc[it][1] = plc[1]*nvs_uber.c203[1]; lc[it][2] = plc[2]*nvs_uber.c203[2];
                const bool nz = (pls[0] != 0.f || pls[1] != 0.f || pls[2] != 0.f);
                ls[it][0] = pls[0]*nvs_uber.c205[0]; ls[it][1] = pls[1]*nvs_uber.c205[1]; ls[it][2] = pls[2]*nvs_uber.c205[2];
                ls[it][3] = nz ? 1.f : 0.f;
            }
            const auto cc = xenos_reg<reg::RB_COLORCONTROL>();
            const float aref = std::bit_cast<float>(xenos_registers[unsigned(Register::RB_ALPHA_REF)]);
            const float atest = cc.alpha_test_enable ? 1.f : 0.f;
            const float afunc = float(unsigned(cc.alpha_func));
            float c0[4], c2[4], c3[4], c4[4], c5[4], c6[4], c7[4], c8[4], c254[4], c255[4];
            load_ps_const(2, c2); load_ps_const(3, c3); load_ps_const(4, c4);
            load_ps_const(5, c5); load_ps_const(6, c6); load_ps_const(7, c7);
            load_ps_const(8, c8); load_ps_const(254, c254);
            const float c4567[4]{c4[3], c5[3], c6[0], c7[0]};
            const float c8a[4]{c8[0], atest, aref, afunc};
            auto& uc = (uber_pack == 2) ? uc_usk : uc_usk_s;
            const auto& u = (uber_pack == 2) ? u_usk : u_usk_s;
            use_prog_cached(uber_pack == 2 ? prog_uber_skin : prog_uber_simple_skin);
            if (b & 1u) bind_xenos_texture(0, 0, true);
            else { glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, zero_tex); }
            if (uber_pack == 1) {
                load_ps_const(0, c0); load_ps_const(255, c255);
                if (b & 4u) bind_xenos_texture(1, 1, true);
                else { glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, zero_tex); }
                if (b & 8u) bind_xenos_texture(5, 3, false);
                else { glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_2D, zero_tex); }
            }
            uc.set(0, u.vp0, nvs_uber.c0);
            uc.set(1, u.vp1, nvs_uber.c1);
            uc.set(2, u.vp2, nvs_uber.c2);
            uc.set(3, u.vp3, nvs_uber.c3);
            uc.set(4, u.eye, eye);
            uc.set(5, u.uv_fog, uv_fog);
            uc.set(6, u.fog_y, fog_y);
            uc.set(7, u.hemi_dir, hemi_dir);
            uc.set(8, u.hemi_c0, hemi_c0);
            uc.set(9, u.hemi_cd, hemi_cd);
            uc.set(10, u.vcol_add, vcol_add);
            uc.set(11, u.rim_col, rim_col);
            uc.set(12, u.ld0, ld[0]); uc.set(13, u.lc0, lc[0]); uc.set(14, u.ls0, ls[0]);
            uc.set(15, u.ld1, ld[1]); uc.set(16, u.lc1, lc[1]); uc.set(17, u.ls1, ls[1]);
            const float bools[4]{
                (b & 1u) ? 1.f : 0.f, 0.f,
                (uber_pack == 1 && (b & 4u)) ? 1.f : 0.f,
                (uber_pack == 1 && (b & 8u)) ? 1.f : 0.f,
            };
            uc.set(18, u.bools, bools);
            uc.set(19, u.c2, c2);
            uc.set(20, u.c3, c3);
            uc.set(21, u.c4567, c4567);
            uc.set(22, u.c8a, c8a);
            uc.set(23, u.c254, c254);
            if (uber_pack == 1) {
                uc.set(24, u.c0, c0);
                uc.set(25, u.c255, c255);
            }
            glUniform4fv(palette_locations[uber_pack == 2 ? 0 : 1], max_bones * 3, palette[0]);
            if (resident) {
                const u64 issue = prof.enabled ? sceKernelGetProcessTime() : 0;
                ps4glBindInterleavedFloat4VBO(entry->vbo, 5u);
                glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, entry->ibo);
                glDrawElements(GL_TRIANGLES, count, GL_UNSIGNED_SHORT, nullptr);
                ++prof.hud_draws;
                if (prof.enabled) {
                    prof.gl_draw_us += sceKernelGetProcessTime() - issue;
                    ++prof.draws;
                    ++prof.draws_static;
                }
            } else {
                draw_interleaved_f4(uber_pack == 2 ? prog_uber_skin : prog_uber_simple_skin, gpu_vtx_buf, nv, 5u,
                                    gpu_idx_buf, count, entry ? entry->ibo : 0);
            }
            if (prof.enabled) {
                prof.gl_sk_us += sceKernelGetProcessTime() - gl0;
                ++prof.gpu_model_draws;
                if (hit)
                    ++prof.topology_hits;
            }
            visible = count / 3;
            return true;
        }
    }
    const unsigned n_varyings = stage_depth ? 0u : (stage_diffuse || stage_color || stage_unlit) ? 2u : (stage_env || stage_water || stage_parallax) ? 3u : uber_pack == 2 ? 3u : uber_pack == 3 ? 5u : uber_pack == 1 ? 6u : 13u;
    const unsigned stride_floats = (1u + n_varyings) * 4u;

    // Compact unique vertices into gpu_vtx_buf and 16-bit indices into gpu_idx_buf.
    static u32 env_vids[32768];
    static u16 vis_remap[32768];
    static u32 vis_gen_arr[32768];
    static u32 cur_vis_gen = 0;
    constexpr unsigned kMapSize = 4096; // power of 2
    static u32 map_vid[kMapSize];
    static u32 map_gen[kMapSize];
    static u16 map_idx[kMapSize];
    static u8  map_flags[kMapSize];
    static u32 cur_gen = 0;
    if (++cur_gen == 0) { std::fill_n(map_gen, kMapSize, 0u); cur_gen = 1; }

    const u32 indx_offset = xenos_registers[unsigned(Register::VGT_INDX_OFFSET)];
    const auto clip = xenos_reg<reg::PA_CL_CLIP_CNTL>();
    const auto mesh_dc = xenos_reg<reg::RB_DEPTHCONTROL>();
    const bool no_z_clamp = !mesh_dc.z_enable && !mesh_dc.z_write_enable;
    // Skin once on the vertex workers. The complete shader already emits the clip
    // position; use it for rejection before submitting the surviving triangles.
    const bool shade_before_clip = native_vs == NativeVS::Uber && !nvs_uber.static_mesh;
    auto clip_flags = [&](const float* pos, float* clamped) -> int {
        for (int k = 0; k < 4; ++k) if (!std::isfinite(pos[k])) return -1;
        const float w = pos[3];
        float z = pos[2];
        if (no_z_clamp && w > 0.f && z > w * 0.9999f) {
            z = w * 0.9999f;
            if (clamped) clamped[2] = z;
        }
        int flags = (pos[0] < -w) | ((pos[0] > w) << 1) |
                    ((pos[1] < -w) << 2) | ((pos[1] > w) << 3);
        if (!clip.clip_disable)
            flags |= ((z < (clip.dx_clip_space_def ? 0.f : -w)) << 4) |
                     ((!no_z_clamp && z > w) << 5);
        return flags;
    };
    unsigned unique_count = 0;
    unsigned out_indices = 0;
    if (count > 65536) return false;

    for (unsigned i = 0; i < count; i += 3) {
        u16 tri_idx[3];
        unsigned outside = 63;
        for (unsigned corner = 0; corner < 3; ++corner) {
            const unsigned offset = (address & 3) + (i + corner) * width;
            u32 raw;
            std::memcpy(&raw, indices + (offset & ~3u), 4);
            u32 id = GPUSwap(raw, dma.swap_mode);
            if (width == 2) id = (id >> (8 * (offset & 2))) & 65535;
            const u32 vid = (id + indx_offset) & 0xffffffu;

            unsigned slot = vid & (kMapSize - 1);
            u16 vidx = 0;
            if (map_gen[slot] == cur_gen && map_vid[slot] == vid) {
                vidx = map_idx[slot];
                outside &= map_flags[slot];
            } else {
                if (unique_count >= 32768) return false;
                vidx = u16(unique_count++);
                map_gen[slot] = cur_gen;
                map_vid[slot] = vid;
                map_idx[slot] = vidx;
                if (shade_before_clip) {
                    env_vids[vidx] = vid;
                    map_flags[slot] = 0;
                    tri_idx[corner] = vidx;
                    outside = 0;
                    continue;
                }
                float* dst = gpu_vtx_buf + size_t(vidx) * stride_floats;
                if (native_vs == NativeVS::Depth) {
                    nvs_depth.eval(vid, dst);
                } else if (native_vs == NativeVS::Color) {
                    nvs_color.eval(vid, dst);
                } else if (native_vs == NativeVS::Uber) {
                    env_vids[vidx] = vid;
                    nvs_uber.eval_pos(vid, dst);
                } else if (native_vs == NativeVS::Env) {
                    env_vids[vidx] = vid;
                    nvs_env.eval_pos(vid, dst);
                } else if (native_vs == NativeVS::City1) {
                    nvs_city1.eval(vid, dst);
                } else if (native_vs == NativeVS::City2) {
                    nvs_city2.eval(vid, dst);
                } else if (native_vs == NativeVS::Particle) {
                    nvs_59dc.eval(vid, dst);
                } else {
                    MeshVertex v{};
                    vs_interp->SetExportSink(&v);
                    std::fill_n(vs_interp->GetTempRegisters(), kMaxShaderTempRegisters * 4, 0.f);
                    vs_interp->GetTempRegisters()[0] = float(vid);
                    vs_interp->Execute();
                    if (stage_env) {
                        std::memcpy(dst, v.position, 16);
                        dst[4] = v.varyings[0][0]; dst[5] = v.varyings[0][1];
                        dst[6] = v.varyings[1][0]; dst[7] = v.varyings[1][1];
                        dst[8] = v.varyings[2][0]; dst[9] = v.varyings[2][1];
                        dst[10] = v.varyings[3][0]; dst[11] = v.varyings[3][1];
                        dst[12] = v.varyings[4][0]; dst[13] = v.varyings[4][1];
                        dst[14] = v.varyings[4][2]; dst[15] = v.varyings[5][3];
                    } else {
                        std::memcpy(dst, v.position, 16);
                        if (n_varyings) std::memcpy(dst + 4, v.varyings, n_varyings * 16);
                    }
                }
                const int flags = clip_flags(dst, no_z_clamp ? dst : nullptr);
                if (flags < 0) return false;
                outside &= flags;
                map_flags[slot] = u8(flags);
            }
            tri_idx[corner] = vidx;
        }
        if (!outside) {
            gpu_idx_buf[out_indices++] = tri_idx[0];
            gpu_idx_buf[out_indices++] = tri_idx[1];
            gpu_idx_buf[out_indices++] = tri_idx[2];
            if (!shade_before_clip) ++visible;
        }
    }
    if (shade_before_clip) {
        shade_uber_vertices(nvs_uber, env_vids, gpu_vtx_buf, stride_floats, unique_count, uber_pack);

        static u8 vertex_clip_flags[32768];
        for (unsigned i = 0; i < unique_count; ++i) {
            const int flags = clip_flags(gpu_vtx_buf + size_t(i) * stride_floats, nullptr);
            if (flags < 0) return false;
            vertex_clip_flags[i] = u8(flags);
        }
        out_indices = 0;
        for (unsigned i = 0; i < count; i += 3) {
            const u16 a = gpu_idx_buf[i], b = gpu_idx_buf[i + 1], c = gpu_idx_buf[i + 2];
            if (vertex_clip_flags[a] & vertex_clip_flags[b] & vertex_clip_flags[c]) continue;
            gpu_idx_buf[out_indices++] = a;
            gpu_idx_buf[out_indices++] = b;
            gpu_idx_buf[out_indices++] = c;
        }
        visible += out_indices / 3;
    }
    if (prof.enabled) {
        const u64 dt = sceKernelGetProcessTime() - prof_t0;
        prof.add_vs_stat(vs_hash, xenos_shaders[1].hash, u8(native_vs), dt, unique_count);
        if (native_vs == NativeVS::Uber) {
            const int r = !nvs_uber.static_mesh ? 0
                : uber_pack == 0 ? 4
                : (nvs_uber.normal_map_branch && !(uber_pack == 3 && nvs_uber.nm_const_lights)) ? 2
                : (!nvs_uber.normal_map_branch && (nvs_uber.i1_count != 0 || nvs_uber.i0_count > 2)) ? 3
                : 1;
            ++prof.ub_d[r];
            prof.ub_v[r] += unique_count;
        }
        if (native_vs == NativeVS::None) {
            prof.vs_interp_us += dt;
            ++prof.interp_draws;
            prof.interp_verts += unique_count;
            if (unique_count > prof.top_interp_verts) {
                prof.top_interp_verts = unique_count;
                prof.top_interp_vs = vs_hash;
                prof.top_interp_ps = xenos_shaders[1].hash;
            }
        } else {
            prof.vs_native_us += dt;
            prof.native_verts += unique_count;
        }
    }
    if (!out_indices) return true;
    const u64 vs2_t0 = prof.enabled ? sceKernelGetProcessTime() : 0;
    if (!shade_before_clip && (native_vs == NativeVS::Env || native_vs == NativeVS::Uber)) {
        static u32 compact_vids[32768];
        unsigned compact = unique_count;
        const u32* ids = env_vids;
        if (out_indices != count) {
            if (++cur_vis_gen == 0) { std::fill_n(vis_gen_arr, 32768, 0u); cur_vis_gen = 1; }
            compact = 0;
            for (unsigned k = 0; k < out_indices; ++k) {
                const u16 old_i = gpu_idx_buf[k];
                if (vis_gen_arr[old_i] != cur_vis_gen) {
                    vis_gen_arr[old_i] = cur_vis_gen;
                    const u16 ni = u16(compact++);
                    vis_remap[old_i] = ni;
                    compact_vids[ni] = env_vids[old_i];
                }
                gpu_idx_buf[k] = vis_remap[old_i];
            }
            ids = compact_vids;
        }
        if (native_vs == NativeVS::Uber) {
            shade_uber_vertices(nvs_uber, ids, gpu_vtx_buf, stride_floats, compact, uber_pack);
        } else {
            for (unsigned i = 0; i < compact; ++i)
                nvs_env.eval(ids[i], gpu_vtx_buf + size_t(i) * stride_floats, 1);
        }
        unique_count = compact;
    } else if (unique_count > 32 && out_indices < count * 3 / 4) {
        static float compact_vtx_buf[32768 * 14 * 4];
        if (++cur_vis_gen == 0) { std::fill_n(vis_gen_arr, 32768, 0u); cur_vis_gen = 1; }
        unsigned compact = 0;
        const size_t vbytes = size_t(stride_floats) * sizeof(float);
        for (unsigned k = 0; k < out_indices; ++k) {
            const u16 old_i = gpu_idx_buf[k];
            if (vis_gen_arr[old_i] != cur_vis_gen) {
                vis_gen_arr[old_i] = cur_vis_gen;
                const u16 ni = u16(compact++);
                vis_remap[old_i] = ni;
                std::memcpy(compact_vtx_buf + size_t(ni) * stride_floats,
                            gpu_vtx_buf + size_t(old_i) * stride_floats, vbytes);
            }
            gpu_idx_buf[k] = vis_remap[old_i];
        }
        std::memcpy(gpu_vtx_buf, compact_vtx_buf, size_t(compact) * vbytes);
        unique_count = compact;
    }
    if (prof.enabled) prof.vs2_us += sceKernelGetProcessTime() - vs2_t0;

    if (stage_depth) {
        float c0[4]; load_ps_const(0, c0);
        const u32 st[4]{
            xenos_registers[unsigned(Register::RB_DEPTHCONTROL)],
            xenos_registers[unsigned(Register::PA_SU_SC_MODE_CNTL)],
            xenos_registers[unsigned(Register::RB_COLOR_MASK)],
            xenos_registers[unsigned(Register::RB_BLENDCONTROL0)],
        };
        reg::RB_DEPTHCONTROL dc{}; dc.value = st[0];
        if (dc.z_write_enable) flush_uber_batch();
        if (depth_batch_indices &&
            (depth_batch_verts + unique_count > 32768u || depth_batch_indices + out_indices > 65536u ||
             std::memcmp(depth_batch_state, st, 16) != 0)) {
            flush_uber_batch();
            flush_depth_batch();
        }
        if (!depth_batch_indices) {
            std::memcpy(depth_batch_state, st, 16);
        }
        const u16 vbase = u16(depth_batch_verts);
        float* dst = depth_batch_vtx + size_t(depth_batch_verts) * 8u;
        for (unsigned k = 0; k < unique_count; ++k) {
            std::memcpy(dst + k * 8, gpu_vtx_buf + k * 4, 16);
            std::memcpy(dst + k * 8 + 4, c0, 16);
        }
        for (unsigned k = 0; k < out_indices; ++k)
            depth_batch_idx[depth_batch_indices + k] = u16(vbase + gpu_idx_buf[k]);
        depth_batch_verts += unique_count;
        depth_batch_indices += out_indices;
        return true;
    }

    // In Otomedius, opaque & alpha-tested buildings/trees have z_write_enable=1 (even with
    // RB_BLENDCONTROL0 enabled), whereas true transparent layers (water/trails/explosions)
    // have z_write_enable=0 and must flush opaque buckets first to preserve draw order.
    const bool cur_opaque = xenos_reg<reg::RB_DEPTHCONTROL>().z_write_enable;

    if (cur_opaque && stage_uber && uber_pack == 2 && unique_count <= kUberBucketMaxVerts && out_indices <= kUberBucketMaxIdx) {
        ensure_init();
        const u32 b = uber_bools;
        const GLuint tex0 = (b & 1u) ? bind_xenos_texture(0, 0, true, false) : zero_tex;
        const auto cc = xenos_reg<reg::RB_COLORCONTROL>();
        const float aref = std::bit_cast<float>(xenos_registers[unsigned(Register::RB_ALPHA_REF)]);
        const float atest = cc.alpha_test_enable ? 1.f : 0.f;
        const float afunc = float(unsigned(cc.alpha_func));
        float c2[4], c3[4], c4[4], c5[4], c6[4], c7[4], c8[4], c254[4];
        load_ps_const(2, c2); load_ps_const(3, c3); load_ps_const(4, c4);
        load_ps_const(5, c5); load_ps_const(6, c6); load_ps_const(7, c7);
        load_ps_const(8, c8); load_ps_const(254, c254);
        const u32 st[5]{
            xenos_registers[unsigned(Register::RB_DEPTHCONTROL)],
            xenos_registers[unsigned(Register::PA_SU_SC_MODE_CNTL)],
            xenos_registers[unsigned(Register::RB_COLOR_MASK)],
            xenos_registers[unsigned(Register::RB_BLENDCONTROL0)],
            b,
        };
        // Bake c3.rgb*c7[0] into v_lit/v_add and c3.a*c4[3] into v_uv.z so material tints never break batching!
        const float sr = c7[0] * c3[0], sg = c7[0] * c3[1], sb = c7[0] * c3[2], sa = c3[3] * c4[3];
        float uni[24]{
            (b & 1u) ? 1.f : 0.f, (b & 2u) ? 1.f : 0.f, (b & 4u) ? 1.f : 0.f, (b & 8u) ? 1.f : 0.f,
            c2[0], c2[1], c2[2], c2[3],
            1.f, 1.f, 1.f, 1.f,
            1.f, c5[3], c6[0], 1.f,
            c8[0], atest, aref, afunc,
            c254[0], c254[1], c254[2], c254[3],
        };
        UberBucket* target = nullptr;
        for (auto& ub : uber_buckets) {
            if (ub.indices && ub.tex0 == tex0 &&
                std::memcmp(ub.state, st, sizeof(st)) == 0 &&
                std::memcmp(ub.uni, uni, sizeof(uni)) == 0) {
                if (ub.verts + unique_count > kUberBucketMaxVerts || ub.indices + out_indices > kUberBucketMaxIdx)
                    flush_one_uber_bucket(ub);
                target = &ub;
                break;
            }
        }
        if (!target) {
            for (auto& ub : uber_buckets) {
                if (!ub.indices) { target = &ub; break; }
            }
        }
        if (!target) {
            target = &uber_buckets[0];
            flush_one_uber_bucket(*target);
        }
        if (!target->indices) {
            target->tex0 = tex0;
            std::memcpy(target->state, st, sizeof(st));
            std::memcpy(target->uni, uni, sizeof(uni));
        }
        const u16 vbase = u16(target->verts);
        float* dst = target->vtx + size_t(target->verts) * 16u;
        for (unsigned k = 0; k < unique_count; ++k) {
            const float* src = gpu_vtx_buf + size_t(k) * 16u;
            float* d = dst + size_t(k) * 16u;
            d[0] = src[0]; d[1] = src[1]; d[2] = src[2]; d[3] = src[3];
            d[4] = src[4]; d[5] = src[5]; d[6] = src[6] * sa; d[7] = src[7];
            d[8] = src[8] * sr; d[9] = src[9] * sg; d[10] = src[10] * sb; d[11] = 0.f;
            d[12] = src[12] * sr; d[13] = src[13] * sg; d[14] = src[14] * sb; d[15] = 0.f;
        }
        for (unsigned k = 0; k < out_indices; ++k)
            target->idx[target->indices + k] = u16(vbase + gpu_idx_buf[k]);
        target->verts += unique_count;
        target->indices += out_indices;
        uber_pending = true;
        return true;
    }

    if (cur_opaque && stage_uber && uber_pack == 3 && unique_count <= kUberNormMaxVerts && out_indices <= kUberNormMaxIdx) {
        ensure_init();
        const u32 b = uber_bools;
        const GLuint tex[4]{
            (b & 1u) ? bind_xenos_texture(0, 0, true, false) : zero_tex,
            (b & 4u) ? bind_xenos_texture(1, 1, true, false) : zero_tex,
            (b & 2u) ? bind_xenos_texture(2, 2, true, false) : zero_tex,
            (b & 8u) ? bind_xenos_texture(5, 3, false, false) : zero_tex,
        };
        const auto cc = xenos_reg<reg::RB_COLORCONTROL>();
        const float aref = std::bit_cast<float>(xenos_registers[unsigned(Register::RB_ALPHA_REF)]);
        const float atest = cc.alpha_test_enable ? 1.f : 0.f;
        const float afunc = float(unsigned(cc.alpha_func));
        float c0[4], c2[4], c3[4], c4[4], c5[4], c6[4], c7[4], c8[4], c254[4], c255[4];
        load_ps_const(0, c0); load_ps_const(2, c2); load_ps_const(3, c3); load_ps_const(4, c4);
        load_ps_const(5, c5); load_ps_const(6, c6); load_ps_const(7, c7);
        load_ps_const(8, c8); load_ps_const(254, c254); load_ps_const(255, c255);
        const u32 st[5]{
            xenos_registers[unsigned(Register::RB_DEPTHCONTROL)],
            xenos_registers[unsigned(Register::PA_SU_SC_MODE_CNTL)],
            xenos_registers[unsigned(Register::RB_COLOR_MASK)],
            xenos_registers[unsigned(Register::RB_BLENDCONTROL0)],
            b,
        };
        const float uni[52]{
            (b & 1u) ? 1.f : 0.f, (b & 2u) ? 1.f : 0.f, (b & 4u) ? 1.f : 0.f, (b & 8u) ? 1.f : 0.f,
            c0[0], c0[1], c0[2], c0[3],
            c2[0], c2[1], c2[2], c2[3],
            c3[0], c3[1], c3[2], c3[3],
            c4[3], c5[3], c6[0], c7[0],
            c8[0], atest, aref, afunc,
            c254[0], c254[1], c254[2], c254[3],
            c255[0], c255[1], c255[2], c255[3],
            nvs_uber.nm_o8[0],  nvs_uber.nm_o8[1],  nvs_uber.nm_o8[2],  nvs_uber.nm_o8[3],
            nvs_uber.nm_o9[0],  nvs_uber.nm_o9[1],  nvs_uber.nm_o9[2],  nvs_uber.nm_o9[3],
            nvs_uber.nm_o10[0], nvs_uber.nm_o10[1], nvs_uber.nm_o10[2], nvs_uber.nm_o10[3],
            nvs_uber.nm_o11[0], nvs_uber.nm_o11[1], nvs_uber.nm_o11[2], nvs_uber.nm_o11[3],
            nvs_uber.c199[0] - nvs_uber.c198[0], nvs_uber.c199[1] - nvs_uber.c198[1], 0.f, 0.f,
        };
        UberNormBucket* target = nullptr;
        for (auto& ub : uber_norm_buckets) {
            if (ub.indices && std::memcmp(ub.tex, tex, sizeof(tex)) == 0 &&
                std::memcmp(ub.state, st, sizeof(st)) == 0 &&
                std::memcmp(ub.uni, uni, sizeof(uni)) == 0) {
                if (ub.verts + unique_count > kUberNormMaxVerts || ub.indices + out_indices > kUberNormMaxIdx)
                    flush_one_uber_norm_bucket(ub);
                target = &ub;
                break;
            }
        }
        if (!target) {
            for (auto& ub : uber_norm_buckets) {
                if (!ub.indices) { target = &ub; break; }
            }
        }
        if (!target) {
            target = &uber_norm_buckets[0];
            flush_one_uber_norm_bucket(*target);
        }
        if (!target->indices) {
            std::memcpy(target->tex, tex, sizeof(tex));
            std::memcpy(target->state, st, sizeof(st));
            std::memcpy(target->uni, uni, sizeof(uni));
        }
        const u16 vbase = u16(target->verts);
        std::memcpy(target->vtx + size_t(target->verts) * 24u, gpu_vtx_buf, size_t(unique_count) * 24u * sizeof(float));
        for (unsigned k = 0; k < out_indices; ++k)
            target->idx[target->indices + k] = u16(vbase + gpu_idx_buf[k]);
        target->verts += unique_count;
        target->indices += out_indices;
        uber_pending = true;
        return true;
    }

    if (cur_opaque && stage_uber && uber_pack == 1 && unique_count <= kUberSimpleMaxVerts && out_indices <= kUberSimpleMaxIdx) {
        ensure_init();
        const u32 b = uber_bools;
        const GLuint tex[3]{
            (b & 1u) ? bind_xenos_texture(0, 0, true, false) : zero_tex,
            (b & 4u) ? bind_xenos_texture(1, 1, true, false) : zero_tex,
            (b & 8u) ? bind_xenos_texture(5, 3, false, false) : zero_tex,
        };
        const auto cc = xenos_reg<reg::RB_COLORCONTROL>();
        const float aref = std::bit_cast<float>(xenos_registers[unsigned(Register::RB_ALPHA_REF)]);
        const float atest = cc.alpha_test_enable ? 1.f : 0.f;
        const float afunc = float(unsigned(cc.alpha_func));
        float c0[4], c2[4], c3[4], c4[4], c5[4], c6[4], c7[4], c8[4], c254[4], c255[4];
        load_ps_const(0, c0); load_ps_const(2, c2); load_ps_const(3, c3); load_ps_const(4, c4);
        load_ps_const(5, c5); load_ps_const(6, c6); load_ps_const(7, c7);
        load_ps_const(8, c8); load_ps_const(254, c254); load_ps_const(255, c255);
        const u32 st[5]{
            xenos_registers[unsigned(Register::RB_DEPTHCONTROL)],
            xenos_registers[unsigned(Register::PA_SU_SC_MODE_CNTL)],
            xenos_registers[unsigned(Register::RB_COLOR_MASK)],
            xenos_registers[unsigned(Register::RB_BLENDCONTROL0)],
            b,
        };
        const float uni[32]{
            (b & 1u) ? 1.f : 0.f, (b & 2u) ? 1.f : 0.f, (b & 4u) ? 1.f : 0.f, (b & 8u) ? 1.f : 0.f,
            c0[0], c0[1], c0[2], c0[3],
            c2[0], c2[1], c2[2], c2[3],
            c3[0], c3[1], c3[2], c3[3],
            c4[3], c5[3], c6[0], c7[0],
            c8[0], atest, aref, afunc,
            c254[0], c254[1], c254[2], c254[3],
            c255[0], c255[1], c255[2], c255[3],
        };
        UberSimpleBucket* target = nullptr;
        for (auto& ub : uber_simple_buckets) {
            if (ub.indices && std::memcmp(ub.tex, tex, sizeof(tex)) == 0 &&
                std::memcmp(ub.state, st, sizeof(st)) == 0 &&
                std::memcmp(ub.uni, uni, sizeof(uni)) == 0) {
                if (ub.verts + unique_count > kUberSimpleMaxVerts || ub.indices + out_indices > kUberSimpleMaxIdx)
                    flush_one_uber_simple_bucket(ub);
                target = &ub;
                break;
            }
        }
        if (!target) {
            for (auto& ub : uber_simple_buckets) {
                if (!ub.indices) { target = &ub; break; }
            }
        }
        if (!target) {
            target = &uber_simple_buckets[0];
            flush_one_uber_simple_bucket(*target);
        }
        if (!target->indices) {
            std::memcpy(target->tex, tex, sizeof(tex));
            std::memcpy(target->state, st, sizeof(st));
            std::memcpy(target->uni, uni, sizeof(uni));
        }
        const u16 vbase = u16(target->verts);
        std::memcpy(target->vtx + size_t(target->verts) * 28u, gpu_vtx_buf, size_t(unique_count) * 28u * sizeof(float));
        for (unsigned k = 0; k < out_indices; ++k)
            target->idx[target->indices + k] = u16(vbase + gpu_idx_buf[k]);
        target->verts += unique_count;
        target->indices += out_indices;
        uber_pending = true;
        return true;
    }

    if (cur_opaque && !is_particle_ps && native_vs != NativeVS::City1 && (stage_diffuse || stage_color) &&
        unique_count <= kDiffBucketMaxVerts && out_indices <= kDiffBucketMaxIdx) {
        ensure_init();
        const GLuint tex0 = stage_diffuse ? bind_xenos_texture(0, 0, true, false) : zero_tex;
        const auto cc = xenos_reg<reg::RB_COLORCONTROL>();
        const float aref = std::bit_cast<float>(xenos_registers[unsigned(Register::RB_ALPHA_REF)]);
        const float atest = cc.alpha_test_enable ? 1.f : 0.f;
        float c0[4], c2[4], c255[4];
        load_ps_const(0, c0); load_ps_const(2, c2); load_ps_const(255, c255);
        const float op = c255[0] - c2[0];
        const float sr = c0[0] * op, sg = c0[1] * op, sb = c0[2] * op, sa = c0[3] * op;
        const u32 st[4]{
            xenos_registers[unsigned(Register::RB_DEPTHCONTROL)],
            xenos_registers[unsigned(Register::PA_SU_SC_MODE_CNTL)],
            xenos_registers[unsigned(Register::RB_COLOR_MASK)],
            xenos_registers[unsigned(Register::RB_BLENDCONTROL0)],
        };
        const float params[4]{1.f, atest, aref, stage_color ? 1.f : 0.f};
        DiffBucket* target = nullptr;
        for (auto& db : diff_buckets) {
            if (db.indices && db.tex0 == tex0 &&
                std::memcmp(db.state, st, sizeof(st)) == 0 &&
                std::memcmp(db.params, params, sizeof(params)) == 0) {
                if (db.verts + unique_count > kDiffBucketMaxVerts || db.indices + out_indices > kDiffBucketMaxIdx)
                    flush_one_diff_bucket(db);
                target = &db;
                break;
            }
        }
        if (!target) {
            for (auto& db : diff_buckets) {
                if (!db.indices) { target = &db; break; }
            }
        }
        if (!target) {
            target = &diff_buckets[0];
            flush_one_diff_bucket(*target);
        }
        if (!target->indices) {
            target->tex0 = tex0;
            std::memcpy(target->state, st, sizeof(st));
            std::memcpy(target->params, params, sizeof(params));
        }
        const u16 vbase = u16(target->verts);
        float* dst = target->vtx + size_t(target->verts) * 12u;
        for (unsigned k = 0; k < unique_count; ++k) {
            const float* src = gpu_vtx_buf + size_t(k) * 12u;
            float* d = dst + size_t(k) * 12u;
            d[0] = src[0]; d[1] = src[1]; d[2] = src[2]; d[3] = src[3];
            d[4] = src[4]; d[5] = src[5]; d[6] = src[6]; d[7] = src[7];
            d[8] = src[8] * sr; d[9] = src[9] * sg; d[10] = src[10] * sb; d[11] = src[11] * sa;
        }
        for (unsigned k = 0; k < out_indices; ++k)
            target->idx[target->indices + k] = u16(vbase + gpu_idx_buf[k]);
        target->verts += unique_count;
        target->indices += out_indices;
        diffuse_pending = true;
        return true;
    }

    if (!cur_opaque || stage_water) { flush_uber_batch(); flush_diff_batch(); flush_depth_batch(); }
    else if (stage_env) flush_diff_batch();
    if (depth_batch_indices) {
        reg::RB_DEPTHCONTROL dc{}; dc.value = depth_batch_state[0];
        if (dc.z_write_enable) { flush_uber_batch(); flush_diff_batch(); flush_depth_batch(); }
    }
    begin_scene_if_needed();
    apply_mesh_state();

    const auto cc = xenos_reg<reg::RB_COLORCONTROL>();
    const float aref = std::bit_cast<float>(xenos_registers[unsigned(Register::RB_ALPHA_REF)]);
    const float atest = cc.alpha_test_enable ? 1.f : 0.f;
    const float afunc = float(unsigned(cc.alpha_func));

    GLuint prog = 0;
    if (stage_depth) {
        prog = prog_depth;
        glUseProgram(prog);
        float c0[4]; load_ps_const(0, c0);
        glUniform4fv(u_depth_c0, 1, c0);
    } else if (stage_diffuse || stage_color) {
        prog = prog_diffuse;
        glUseProgram(prog);
        if (stage_diffuse) bind_xenos_texture(0, 0, true);
        else { glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, zero_tex); }
        if (is_particle_ps) {
            static constexpr float kOne[4]{1.f, 1.f, 1.f, 1.f};
            glUniform4fv(u_diff_tint, 1, kOne);
            const float params[4]{1.f, atest, aref, 0.f};
            glUniform4fv(u_diff_params, 1, params);
        } else {
            float c0[4], c2[4], c255[4];
            load_ps_const(0, c0); load_ps_const(2, c2); load_ps_const(255, c255);
            glUniform4fv(u_diff_tint, 1, c0);
            const float params[4]{c255[0] - c2[0], atest, aref, stage_color ? 1.f : 0.f};
            glUniform4fv(u_diff_params, 1, params);
        }
    } else if (stage_uber) {
        prog = uber_pack == 2 ? prog_uber_tiny : uber_pack == 1 ? prog_uber_simple : uber_pack == 3 ? prog_uber_norm : prog_uber;
        glUseProgram(prog);
        const u32 b = uber_bools;
        if (b & 1u) bind_xenos_texture(0, 0, true); else { glActiveTexture(GL_TEXTURE0); glBindTexture(GL_TEXTURE_2D, zero_tex); }
        if (uber_pack != 2) {
            if (b & 4u) bind_xenos_texture(1, 1, true); else { glActiveTexture(GL_TEXTURE1); glBindTexture(GL_TEXTURE_2D, zero_tex); }
            if (uber_pack == 0 || uber_pack == 3) {
                if (b & 2u) bind_xenos_texture(2, 2, true); else { glActiveTexture(GL_TEXTURE2); glBindTexture(GL_TEXTURE_2D, zero_tex); }
            }
            if (b & 8u) bind_xenos_texture(5, 3, false); else { glActiveTexture(GL_TEXTURE3); glBindTexture(GL_TEXTURE_2D, zero_tex); }
        }
        const float bools[4]{(b & 1u) ? 1.f : 0.f, (b & 2u) ? 1.f : 0.f, (b & 4u) ? 1.f : 0.f, (b & 8u) ? 1.f : 0.f};
        float c0[4], c2[4], c3[4], c4[4], c5[4], c6[4], c7[4], c8[4], c254[4], c255[4];
        load_ps_const(2, c2); load_ps_const(3, c3); load_ps_const(4, c4);
        load_ps_const(5, c5); load_ps_const(6, c6); load_ps_const(7, c7);
        load_ps_const(8, c8); load_ps_const(254, c254);
        const float c4567[4]{c4[3], c5[3], c6[0], c7[0]};
        const float c8a[4]{c8[0], atest, aref, afunc};
        if (uber_pack == 2) {
            glUniform4fv(u_ubert_bools, 1, bools);
            glUniform4fv(u_ubert_c2, 1, c2);
            glUniform4fv(u_ubert_c3, 1, c3);
            glUniform4fv(u_ubert_c4567, 1, c4567);
            glUniform4fv(u_ubert_c8a, 1, c8a);
            glUniform4fv(u_ubert_c254, 1, c254);
        } else if (uber_pack == 1) {
            load_ps_const(0, c0); load_ps_const(255, c255);
            glUniform4fv(u_ubers_bools, 1, bools);
            glUniform4fv(u_ubers_c0, 1, c0);
            glUniform4fv(u_ubers_c2, 1, c2);
            glUniform4fv(u_ubers_c3, 1, c3);
            glUniform4fv(u_ubers_c4567, 1, c4567);
            glUniform4fv(u_ubers_c8a, 1, c8a);
            glUniform4fv(u_ubers_c254, 1, c254);
            glUniform4fv(u_ubers_c255, 1, c255);
        } else if (uber_pack == 3) {
            load_ps_const(0, c0); load_ps_const(255, c255);
            glUniform4fv(u_ubern_bools, 1, bools);
            glUniform4fv(u_ubern_c0, 1, c0);
            glUniform4fv(u_ubern_c2, 1, c2);
            glUniform4fv(u_ubern_c3, 1, c3);
            glUniform4fv(u_ubern_c4567, 1, c4567);
            glUniform4fv(u_ubern_c8a, 1, c8a);
            glUniform4fv(u_ubern_c254, 1, c254);
            glUniform4fv(u_ubern_c255, 1, c255);
            glUniform4fv(u_ubern_l8, 1, nvs_uber.nm_o8);
            glUniform4fv(u_ubern_l9, 1, nvs_uber.nm_o9);
            glUniform4fv(u_ubern_l10, 1, nvs_uber.nm_o10);
            glUniform4fv(u_ubern_l11, 1, nvs_uber.nm_o11);
            const float uvoff[4]{nvs_uber.c199[0] - nvs_uber.c198[0], nvs_uber.c199[1] - nvs_uber.c198[1], 0.f, 0.f};
            glUniform4fv(u_ubern_uvoff, 1, uvoff);
        } else {
            load_ps_const(0, c0); load_ps_const(255, c255);
            glUniform4fv(u_uber_bools, 1, bools);
            glUniform4fv(u_uber_c0, 1, c0);
            glUniform4fv(u_uber_c2, 1, c2);
            glUniform4fv(u_uber_c3, 1, c3);
            glUniform4fv(u_uber_c4567, 1, c4567);
            glUniform4fv(u_uber_c8a, 1, c8a);
            glUniform4fv(u_uber_c254, 1, c254);
            glUniform4fv(u_uber_c255, 1, c255);
        }
    } else if (stage_env) {
        prog = prog_env;
        glUseProgram(prog);
        bind_xenos_texture(0, 0, true);
        if (bind_xenos_texture(1, 1, true) == zero_tex) {
            glActiveTexture(GL_TEXTURE1);
            glBindTexture(GL_TEXTURE_2D, black_opaque_tex);
        }
        bind_xenos_texture(2, 2, true);
        bind_xenos_texture(5, 3, true);
        float c0[4], c1[4], c2[4], c3[4], c4[4], c5[4], c6[4], c254[4], c255[4];
        load_ps_const(0, c0); load_ps_const(1, c1); load_ps_const(2, c2);
        load_ps_const(3, c3); load_ps_const(4, c4); load_ps_const(5, c5);
        load_ps_const(6, c6); load_ps_const(254, c254); load_ps_const(255, c255);
        const float c2345[4]{c2[3], c3[3], c4[0], c5[0]};
        const float c6a[4]{c6[2], atest, aref, afunc};
        glUniform4fv(u_env_c0, 1, c0);
        glUniform4fv(u_env_c1, 1, c1);
        glUniform4fv(u_env_c2345, 1, c2345);
        glUniform4fv(u_env_c6a, 1, c6a);
        glUniform4fv(u_env_c254, 1, c254);
        glUniform4fv(u_env_c255, 1, c255);
    } else if (stage_water) {
        prog = prog_water;
        glUseProgram(prog);
        bind_xenos_texture(1, 0, true); // u_tex1 = tf1 (ripple normal map 2)
        bind_xenos_texture(2, 1, true); // u_tex2 = tf2 (ripple normal map 1)
        const GLuint tex5 = bind_xenos_texture(5, 2, true); // u_tex5 = tf5 (320x180 refl_fbo)
        float c0[4], c1[4], c2[4], c3[4], c4[4], c255[4];
        load_ps_const(0, c0); load_ps_const(1, c1); load_ps_const(2, c2);
        load_ps_const(3, c3); load_ps_const(4, c4); load_ps_const(255, c255);
        if (c255[0] == 0.f && c255[1] == 0.f) { c255[0] = 0.125f; c255[1] = 0.00625f; c255[2] = 0.5f; c255[3] = -1.f; }
        const float c234[4]{c2[0], c3[0], c4[0], tex5 == refl_color_tex ? 1.f : 0.f};
        glUniform4fv(u_water_c0, 1, c0);
        glUniform4fv(u_water_c1, 1, c1);
        glUniform4fv(u_water_c234, 1, c234);
        glUniform4fv(u_water_c255, 1, c255);
        static bool water_logged = false;
        if (!water_logged) {
            water_logged = true;
            const auto tf5 = register_file.GetTextureFetch(5);
            trace("OTOMEDIUS WATER DRAW refl_bound=%d refl_addr=%08x tf5_addr=%08x c1=%.2f,%.2f,%.2f,%.2f c234=%.2f,%.2f,%.2f",
                  tex5 == refl_color_tex ? 1 : 0, refl_resolved_addr, tf5.base_address << 12,
                  c1[0], c1[1], c1[2], c1[3], c2[0], c3[0], c4[0]);
        }
    } else if (stage_unlit) {
        prog = prog_unlit;
        glUseProgram(prog);
        bind_xenos_texture(0, 0, true);
        float c0[4], c1[4], c2[4], c3[4];
        load_ps_const(0, c0); load_ps_const(1, c1); load_ps_const(2, c2); load_ps_const(3, c3);
        const float c12[4]{c1[0] * c2[0], c1[1] * c2[1], c1[2] * c2[2], c1[3] * c2[3]};
        const float c3a[4]{c3[0], atest, aref, 0.f};
        glUniform4fv(u_unlit_c0, 1, c0);
        glUniform4fv(u_unlit_c12, 1, c12);
        glUniform4fv(u_unlit_c3a, 1, c3a);
    } else if (stage_parallax) {
        prog = prog_parallax;
        glUseProgram(prog);
        bind_xenos_texture(0, 0, true);
        bind_xenos_texture(2, 1, true);
        bind_xenos_texture(5, 2, true);
        float c0[4], c1[4], c2[4], c3[4], c4[4], c5[4], c255[4];
        load_ps_const(0, c0); load_ps_const(1, c1); load_ps_const(2, c2);
        load_ps_const(3, c3); load_ps_const(4, c4); load_ps_const(5, c5); load_ps_const(255, c255);
        if (c255[3] == 0.f) { c255[0] = 0.5f; c255[1] = 0.f; c255[2] = -1.f; c255[3] = 0.45f; }
        const float c234[4]{c2[3], c3[0], c4[0], c5[2]};
        glUniform4fv(u_plx_c0, 1, c0);
        glUniform4fv(u_plx_c1, 1, c1);
        glUniform4fv(u_plx_c234, 1, c234);
        glUniform4fv(u_plx_c255, 1, c255);
    }

    draw_interleaved_f4(prog, gpu_vtx_buf, unique_count, 1u + n_varyings, gpu_idx_buf, out_indices);
    if (prof.enabled) {
        prof.mesh_us += sceKernelGetProcessTime() - prof_t0;
        ++prof.draws_direct;
        if (!cur_opaque) ++prof.dr_tr;
        else if (stage_uber && uber_pack == 0) ++prof.dr_u0;
        else if (stage_uber && uber_pack == 1) ++prof.dr_u1;
        else ++prof.dr_ot;
    }
    if (++gpu_mesh_draws <= 3)
        trace("OTOMEDIUS GNM MESH DRAW #%u unique=%u indices=%u ps=%016llx",
              gpu_mesh_draws, unique_count, out_indices,
              static_cast<unsigned long long>(xenos_shaders[1].hash));
    return true;
}

static bool present_scene_filter_gpu(u32 tex_addr) {
    prof.init_once();
    const u64 t0 = prof.enabled ? sceKernelGetProcessTime() : 0;
    flush_uber_batch();
    flush_diff_batch();
    flush_depth_batch();
    flush_quad_batch();
    set_reflection_active(false);
    if (!scene_drawn_this_frame || !tex_addr || tex_addr != scene_resolved_addr)
        return false;
    int gw = 0, gh = 0;
    if (cordial_gl_geometry(&gw, &gh)) stop("GNM scene_filter geometry failed");
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    invalidate_gl_state();
    glViewport(0, 0, gw, gh);
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_TRUE);
    if (auto clear_depth = reinterpret_cast<void (*)(double)>(cordial_gl_proc("glClearDepth")))
        clear_depth(0.0); // Reverse-Z clear on FBO 0 so post-scene depth-tested projectiles pass GL_GEQUAL.
    glClear(GL_DEPTH_BUFFER_BIT);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    use_prog_cached(prog_sprite);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, scene_color_tex);
    const float alpha_params[4]{0.f, 0.f, 1.f, 0.f};
    glUniform4fv(u_sprite_alpha, 1, alpha_params);
    // FBO texture v=1 is top (NDC +y), v=0 is bottom (NDC -y).
    const float uv = scene_540p_this_frame ? 0.75f : 1.f;
    const float vbuf[4 * 8]{
           0.f,   0.f, 1.f, 1.f, 1.f, 1.f, 0.f, uv,
        1280.f,   0.f, 1.f, 1.f, 1.f, 1.f, uv,  uv,
           0.f, 720.f, 1.f, 1.f, 1.f, 1.f, 0.f, 0.f,
        1280.f, 720.f, 1.f, 1.f, 1.f, 1.f, uv,  0.f,
    };
    glBindBuffer(GL_ARRAY_BUFFER, sprite_vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(vbuf), vbuf);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 32, reinterpret_cast<const void*>(0));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 32, reinterpret_cast<const void*>(8));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 32, reinterpret_cast<const void*>(24));
    for (unsigned a = 3; a < 14; ++a) glDisableVertexAttribArray(a);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    presenting_on_gpu = true;
    scene_presented_this_frame = true;
    static unsigned scene_presents = 0;
    if (++scene_presents <= 3)
        trace("OTOMEDIUS GNM SCENE PRESENT #%u tex_addr=%08x", scene_presents, tex_addr);
    if (prof.enabled) {
        prof.present_us += sceKernelGetProcessTime() - t0;
        prof.on_present();
    }
    return true;
}

static bool clear_backbuffer_gpu(bool force_black = false) {
    using namespace rex::xenos;
    const auto target = xenos_reg<reg::RB_COLOR_INFO>();
    const u32 surf_pitch = xenos_reg<reg::RB_SURFACE_INFO>().surface_pitch;
    const bool is_refl = (target.color_base == 0 && surf_pitch == 320u);
    if (!is_refl && (target.color_base != 0 || surf_pitch < 1280u)) return true; // Other offscreen clears unused.
    const u64 ct0 = prof.enabled ? sceKernelGetProcessTime() : 0;
    ensure_init();
    float r = 0.f, g = 0.f, b = 0.f, a = 1.f;
    if (!force_black) {
        VertexFetch fetch{};
        std::memcpy(&fetch, xenos_registers + unsigned(Register::SHADER_CONSTANT_FETCH_00_0), sizeof(fetch));
        const u64 first = xenos_registers[unsigned(Register::VGT_INDX_OFFSET)];
        if (fetch.type == FetchConstantType::kVertex && (first + 3) * 7 <= fetch.size) {
            if (const u8* data = gpu_memory(fetch.address * 4 + first * 28, 28)) {
                auto wf = [&](unsigned c) {
                    u32 raw;
                    std::memcpy(&raw, data + c * 4, 4);
                    return std::bit_cast<float>(GPUSwap(raw, fetch.endian));
                };
                r = std::clamp(wf(3), 0.f, 1.f);
                g = std::clamp(wf(4), 0.f, 1.f);
                b = std::clamp(wf(5), 0.f, 1.f);
                a = std::clamp(wf(6), 0.f, 1.f);
            }
        }
        if (is_refl) {
            refl_clear_rgb[0] = r; refl_clear_rgb[1] = g; refl_clear_rgb[2] = b;
            return true;
        }
        scene_clear_rgb[0] = r; scene_clear_rgb[1] = g; scene_clear_rgb[2] = b;
    } else if (is_refl) {
        refl_clear_rgb[0] = refl_clear_rgb[1] = refl_clear_rgb[2] = 0.f;
        return true;
    }
    int gw = 0, gh = 0;
    cordial_gl_geometry(&gw, &gh);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    invalidate_gl_state();
    glViewport(0, 0, gw, gh);
    glDisable(GL_SCISSOR_TEST);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(r, g, b, a);
    glClear(GL_COLOR_BUFFER_BIT);
    presenting_on_gpu = true;
    if (prof.enabled) prof.clr_us += sceKernelGetProcessTime() - ct0;
    return true;
}

static bool draw_sprite_quad_gpu(u32 vertex_offset) {
    using namespace rex::xenos;
    if (xenos_reg<reg::RB_COLOR_INFO>().color_base != 0) return true; // Offscreen EDRAM target unused in GNM mode.
    const auto offset = xenos_reg<reg::PA_SC_WINDOW_OFFSET>();
    if (offset.window_y_offset < 0) return true;
    const u64 sq0 = prof.enabled ? sceKernelGetProcessTime() : 0;
    ensure_init();
    const bool to_scene = !scene_resolved_addr && (scene_drawn_this_frame || had_scene_prev_frame);
    if (!to_scene) presenting_on_gpu = true;
    VertexFetch fetch{};
    std::memcpy(&fetch, xenos_registers + unsigned(Register::SHADER_CONSTANT_FETCH_31_4), sizeof(fetch));
    const u64 first = u64(xenos_registers[unsigned(Register::VGT_INDX_OFFSET)]) + vertex_offset;
    if (fetch.type != FetchConstantType::kVertex || (first + 4) * 7 > fetch.size) return false;
    const u8* data = gpu_memory(fetch.address * 4 + first * 28, 4 * 28);
    if (!data) return false;

    const auto viewport = xenos_reg<reg::PA_CL_VTE_CNTL>();
    const bool offset_enabled = xenos_reg<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable;
    auto reg_float = [](Register reg) { return std::bit_cast<float>(xenos_registers[unsigned(reg)]); };
    const float scale_x = viewport.vport_x_scale_ena ? reg_float(Register::PA_CL_VPORT_XSCALE) : 1.f;
    const float scale_y = viewport.vport_y_scale_ena ? reg_float(Register::PA_CL_VPORT_YSCALE) : 1.f;
    const float bias_x = (viewport.vport_x_offset_ena ? reg_float(Register::PA_CL_VPORT_XOFFSET) : 0.f) +
                         (offset_enabled ? float(offset.window_x_offset) : 0.f);
    const float bias_y = (viewport.vport_y_offset_ena ? reg_float(Register::PA_CL_VPORT_YOFFSET) : 0.f) +
                         (offset_enabled ? float(offset.window_y_offset) : 0.f);

    float vbuf[4 * 8]; // x, y, r, g, b, a, u, v
    for (unsigned i = 0; i < 4; ++i) {
        auto w = [&](unsigned c) {
            u32 raw;
            std::memcpy(&raw, data + (i * 7 + c) * 4, 4);
            return GPUSwap(raw, fetch.endian);
        };
        vbuf[i * 8 + 0] = std::bit_cast<float>(w(0)) * scale_x + bias_x;
        vbuf[i * 8 + 1] = std::bit_cast<float>(w(1)) * scale_y + bias_y;
        const u32 argb = w(4);
        vbuf[i * 8 + 2] = float((argb >> 16) & 255) / 255.f;
        vbuf[i * 8 + 3] = float((argb >> 8) & 255) / 255.f;
        vbuf[i * 8 + 4] = float(argb & 255) / 255.f;
        vbuf[i * 8 + 5] = float((argb >> 24) & 255) / 255.f;
        vbuf[i * 8 + 6] = std::bit_cast<float>(w(5));
        vbuf[i * 8 + 7] = std::bit_cast<float>(w(6));
    }

    if (to_scene) {
        flush_uber_batch();
        flush_diff_batch();
        flush_depth_batch();
        set_reflection_active(false);
        begin_scene_if_needed();
    } else {
        int gw = 0, gh = 0;
        cordial_gl_geometry(&gw, &gh);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    invalidate_gl_state();
        glViewport(0, 0, gw, gh);
    }
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    apply_xenos_blend(xenos_registers[unsigned(Register::RB_BLENDCONTROL0)]);
    use_prog_cached(prog_sprite);
    const GLuint t = bind_xenos_texture(0, 0, false);
    const auto cc = xenos_reg<reg::RB_COLORCONTROL>();
    const float aref = std::bit_cast<float>(xenos_registers[unsigned(Register::RB_ALPHA_REF)]);
    const float alpha_params[4]{cc.alpha_test_enable ? 1.f : 0.f, aref, 1.f, 0.f};
    glUniform4fv(u_sprite_alpha, 1, alpha_params);

    glBindBuffer(GL_ARRAY_BUFFER, sprite_vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(vbuf), vbuf);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 32, reinterpret_cast<const void*>(0));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 32, reinterpret_cast<const void*>(8));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 32, reinterpret_cast<const void*>(24));
    for (unsigned a = 3; a < 14; ++a) glDisableVertexAttribArray(a);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    if (prof.enabled) { prof.sq_us += sceKernelGetProcessTime() - sq0; ++prof.draws; }
    return true;
}

static bool draw_indexed_sprites_gpu(u32 address, u32 count, rex::xenos::IndexFormat format,
                                     rex::xenos::reg::VGT_DMA_SIZE dma) {
    using namespace rex::xenos;
    if (xenos_reg<reg::RB_COLOR_INFO>().color_base != 0) return true; // Offscreen EDRAM target unused in GNM mode.
    const auto offset = xenos_reg<reg::PA_SC_WINDOW_OFFSET>();
    if (offset.window_y_offset < 0) return true;
    if (!count || count % 3 || count > dma.num_words) return false;
    const unsigned n_quads = count / 6;
    if (count % 6 || n_quads == 0 || n_quads > 2048) return false;
    ensure_init();
    const bool to_scene = !scene_resolved_addr && (scene_drawn_this_frame || had_scene_prev_frame);
    if (!to_scene) presenting_on_gpu = true;

    const auto viewport = xenos_reg<reg::PA_CL_VTE_CNTL>();
    const bool offset_enabled = xenos_reg<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable;
    auto reg_float = [](Register reg) { return std::bit_cast<float>(xenos_registers[unsigned(reg)]); };
    const float scale_x = viewport.vport_x_scale_ena ? reg_float(Register::PA_CL_VPORT_XSCALE) : 1.f;
    const float scale_y = viewport.vport_y_scale_ena ? reg_float(Register::PA_CL_VPORT_YSCALE) : 1.f;
    const float bias_x = (viewport.vport_x_offset_ena ? reg_float(Register::PA_CL_VPORT_XOFFSET) : 0.f) +
                         (offset_enabled ? float(offset.window_x_offset) : 0.f);
    const float bias_y = (viewport.vport_y_offset_ena ? reg_float(Register::PA_CL_VPORT_YOFFSET) : 0.f) +
                         (offset_enabled ? float(offset.window_y_offset) : 0.f);

    const u64 spr_t0 = prof.enabled ? sceKernelGetProcessTime() : 0;
    const unsigned width = format == IndexFormat::kInt32 ? 4 : 2;
    const unsigned bytes = ((address & 3) + count * width + 3) & ~3u;
    const u8* indices = gpu_memory(address & ~3u, bytes);
    if (!indices) return false;

    VertexFetch fetch{};
    std::memcpy(&fetch, xenos_registers + unsigned(Register::SHADER_CONSTANT_FETCH_31_4), sizeof(fetch));
    const u64 indx_off = xenos_registers[unsigned(Register::VGT_INDX_OFFSET)];
    if (fetch.type != FetchConstantType::kVertex) return false;

    static float batch_vbuf[8192 * 8];
    static u16 batch_ibuf[12288];
    unsigned v_out = 0, i_out = 0;

    for (unsigned q = 0; q < n_quads; ++q) {
        u32 quad[6];
        for (unsigned j = 0; j < 6; ++j) {
            const unsigned off = (address & 3) + (q * 6 + j) * width;
            u32 raw;
            std::memcpy(&raw, indices + (off & ~3u), 4);
            u32 id = GPUSwap(raw, dma.swap_mode);
            if (width == 2) id = (id >> (8 * (off & 2))) & 65535;
            quad[j] = id;
        }
        const u32 base = std::min({quad[0], quad[1], quad[2], quad[3], quad[4], quad[5]});
        const u64 first = indx_off + base;
        if ((first + 4) * 7 > fetch.size) return false;
        const u8* data = gpu_memory(fetch.address * 4 + first * 28, 4 * 28);
        if (!data) return false;
        const u16 vbase = u16(v_out);
        for (unsigned i = 0; i < 4; ++i) {
            auto w = [&](unsigned c) {
                u32 raw;
                std::memcpy(&raw, data + (i * 7 + c) * 4, 4);
                return GPUSwap(raw, fetch.endian);
            };
            float* dst = batch_vbuf + v_out * 8;
            dst[0] = std::bit_cast<float>(w(0)) * scale_x + bias_x;
            dst[1] = std::bit_cast<float>(w(1)) * scale_y + bias_y;
            const u32 argb = w(4);
            dst[2] = float((argb >> 16) & 255) / 255.f;
            dst[3] = float((argb >> 8) & 255) / 255.f;
            dst[4] = float(argb & 255) / 255.f;
            dst[5] = float((argb >> 24) & 255) / 255.f;
            dst[6] = std::bit_cast<float>(w(5));
            dst[7] = std::bit_cast<float>(w(6));
            ++v_out;
        }
        for (unsigned j = 0; j < 6; ++j)
            batch_ibuf[i_out++] = u16(vbase + std::min(quad[j] - base, 3u));
    }

    if (to_scene) {
        flush_uber_batch();
        flush_diff_batch();
        flush_depth_batch();
        set_reflection_active(false);
        begin_scene_if_needed();
    } else {
        int gw = 0, gh = 0;
        cordial_gl_geometry(&gw, &gh);
        glBindFramebuffer(GL_FRAMEBUFFER, 0);
    invalidate_gl_state();
        glViewport(0, 0, gw, gh);
    }
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    apply_xenos_blend(xenos_registers[unsigned(Register::RB_BLENDCONTROL0)]);
    use_prog_cached(prog_sprite);
    const GLuint t = bind_xenos_texture(0, 0, false);
    const auto cc = xenos_reg<reg::RB_COLORCONTROL>();
    const float aref = std::bit_cast<float>(xenos_registers[unsigned(Register::RB_ALPHA_REF)]);
    const float alpha_params[4]{cc.alpha_test_enable ? 1.f : 0.f, aref, 1.f, 0.f};
    glUniform4fv(u_sprite_alpha, 1, alpha_params);

    glBindBuffer(GL_ARRAY_BUFFER, sprite_vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, GLsizeiptr(v_out * 8 * sizeof(float)), batch_vbuf);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sprite_ibo);
    glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0, GLsizeiptr(i_out * sizeof(u16)), batch_ibuf);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 32, reinterpret_cast<const void*>(0));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 32, reinterpret_cast<const void*>(8));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 32, reinterpret_cast<const void*>(24));
    for (unsigned a = 3; a < 14; ++a) glDisableVertexAttribArray(a);
    glDrawElements(GL_TRIANGLES, GLsizei(i_out), GL_UNSIGNED_SHORT, nullptr);
    if (prof.enabled) {
        prof.sprite_us += sceKernelGetProcessTime() - spr_t0;
        ++prof.draws;
    }
    return true;
}

static bool draw_movie_gpu() {
    using namespace rex::xenos;
    if (xenos_reg<reg::RB_COLOR_INFO>().color_base != 0) return false;
    MovieSampler movie;
    if (!movie.bind() || !movie.linear_planes) return false;
    VertexFetch fetch{};
    std::memcpy(&fetch, xenos_registers + unsigned(Register::SHADER_CONSTANT_FETCH_31_4), sizeof(fetch));
    const u64 first = xenos_registers[unsigned(Register::VGT_INDX_OFFSET)];
    if (fetch.type != FetchConstantType::kVertex || (first + 6) * 5 > fetch.size) return false;
    const u8* data = gpu_memory(fetch.address * 4 + first * 20, 6 * 20);
    if (!data) return false;

    const auto viewport = xenos_reg<reg::PA_CL_VTE_CNTL>();
    const auto offset = xenos_reg<reg::PA_SC_WINDOW_OFFSET>();
    const bool offset_enabled = xenos_reg<reg::PA_SU_SC_MODE_CNTL>().vtx_window_offset_enable;
    auto reg_float = [](Register reg) { return std::bit_cast<float>(xenos_registers[unsigned(reg)]); };
    const float scale_x = viewport.vport_x_scale_ena ? reg_float(Register::PA_CL_VPORT_XSCALE) : 1.f;
    const float scale_y = viewport.vport_y_scale_ena ? reg_float(Register::PA_CL_VPORT_YSCALE) : 1.f;
    const float bias_x = (viewport.vport_x_offset_ena ? reg_float(Register::PA_CL_VPORT_XOFFSET) : 0.f) +
                         (offset_enabled ? offset.window_x_offset : 0);
    const float bias_y = (viewport.vport_y_offset_ena ? reg_float(Register::PA_CL_VPORT_YOFFSET) : 0.f) +
                         (offset_enabled ? offset.window_y_offset : 0);

    float vbuf[6 * 4];
    for (unsigned i = 0; i < 6; ++i) {
        auto w = [&](unsigned c) {
            u32 raw;
            std::memcpy(&raw, data + (i * 5 + c) * 4, 4);
            return GPUSwap(raw, fetch.endian);
        };
        vbuf[i * 4 + 0] = std::bit_cast<float>(w(0)) * scale_x + bias_x;
        vbuf[i * 4 + 1] = std::bit_cast<float>(w(1)) * scale_y + bias_y;
        vbuf[i * 4 + 2] = std::bit_cast<float>(w(3));
        vbuf[i * 4 + 3] = std::bit_cast<float>(w(4));
    }

    ensure_init();
    presenting_on_gpu = true;

    for (unsigned p = 0; p < 3; ++p) {
        const auto& pl = movie.planes[p];
        if (pl.width * pl.height > sizeof(rgba_upload_buf)) return false;
        glActiveTexture(GL_TEXTURE0 + p);
        if (!movie_tex[p]) {
            glGenTextures(1, &movie_tex[p]);
            glBindTexture(GL_TEXTURE_2D, movie_tex[p]);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        } else {
            glBindTexture(GL_TEXTURE_2D, movie_tex[p]);
        }
        const u8* src = pl.bytes;
        if (pl.pitch != pl.width) {
            auto* dst = reinterpret_cast<u8*>(rgba_upload_buf);
            for (u32 y = 0; y < pl.height; ++y)
                std::memcpy(dst + y * pl.width, pl.bytes + y * pl.pitch, pl.width);
            src = dst;
        }
        if (movie_w[p] != pl.width || movie_h[p] != pl.height) {
            glTexImage2D(GL_TEXTURE_2D, 0, GL_LUMINANCE, GLsizei(pl.width), GLsizei(pl.height),
                         0, GL_LUMINANCE, GL_UNSIGNED_BYTE, src);
            movie_w[p] = pl.width;
            movie_h[p] = pl.height;
        } else {
            glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, GLsizei(pl.width), GLsizei(pl.height),
                            GL_LUMINANCE, GL_UNSIGNED_BYTE, src);
        }
    }

    int gw = 0, gh = 0;
    cordial_gl_geometry(&gw, &gh);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    invalidate_gl_state();
    glViewport(0, 0, gw, gh);
    glDisable(GL_SCISSOR_TEST);
    glDepthMask(GL_TRUE);
    if (auto clear_depth = reinterpret_cast<void (*)(double)>(cordial_gl_proc("glClearDepth")))
        clear_depth(0.0); // Reverse-Z clear on FBO 0 so post-scene depth-tested projectiles pass GL_GEQUAL.
    glClear(GL_DEPTH_BUFFER_BIT);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    use_prog_cached(prog_movie);
    glUniform4fv(glGetUniformLocation(prog_movie, "u_c0"), 1, movie.constants[0]);
    glUniform4fv(glGetUniformLocation(prog_movie, "u_c1"), 1, movie.constants[1]);
    glUniform4fv(glGetUniformLocation(prog_movie, "u_c2"), 1, movie.constants[2]);

    glBindBuffer(GL_ARRAY_BUFFER, sprite_vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, sizeof(vbuf), vbuf);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 16, reinterpret_cast<const void*>(0));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, 16, reinterpret_cast<const void*>(8));
    for (unsigned a = 2; a < 14; ++a) glDisableVertexAttribArray(a);
    glDrawArrays(GL_TRIANGLES, 0, 6);
    return true;
}

static float quad_batch_vbuf[kQuadBatchVertices * 12]; // pos(4) + v0(4) + v1(4)
static unsigned quad_batch_verts = 0;
static GLuint quad_batch_tex = 0;
static u32 quad_batch_state[3]{}; // depthcontrol, color_mask, blend0
static float quad_batch_params[4]{};

static void flush_quad_batch() {
    if (!quad_batch_verts) return;
    using namespace rex::xenos;
    begin_scene_if_needed();
    reg::RB_DEPTHCONTROL depth{}; depth.value = quad_batch_state[0];
    const u32 mask = quad_batch_state[1];
    const u32 blend0 = quad_batch_state[2];
    glColorMask((mask & 1) != 0, (mask & 2) != 0, (mask & 4) != 0, (mask & 8) != 0);
    if (depth.z_enable && !debug_menu::quad_no_depth.load(std::memory_order_relaxed)) {
        glEnable(GL_DEPTH_TEST);
        glDepthFunc(map_compare(unsigned(depth.zfunc)));
        glDepthMask(depth.z_write_enable ? GL_TRUE : GL_FALSE);
    } else {
        glDisable(GL_DEPTH_TEST);
        glDepthMask(GL_FALSE);
    }
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    apply_xenos_blend(blend0);
    glUseProgram(prog_diffuse);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, quad_batch_tex);
    static constexpr float kOne[4]{1.f, 1.f, 1.f, 1.f};
    glUniform4fv(u_diff_tint, 1, kOne);
    glUniform4fv(u_diff_params, 1, quad_batch_params);
    draw_interleaved_f4(prog_diffuse, quad_batch_vbuf, quad_batch_verts, 3u, nullptr, (quad_batch_verts / 4) * 6, quad_ibo);
    quad_batch_verts = 0;
}

static bool draw_quad_list_gpu(u32 count) {
    using namespace rex::xenos;
    if (!count || (count & 3u) || count > 16384u) return false;
    const u32 color_base = xenos_reg<reg::RB_COLOR_INFO>().color_base;
    const u32 surf_pitch = xenos_reg<reg::RB_SURFACE_INFO>().surface_pitch;
    if (color_base != 0 || surf_pitch < 1280u) return true;
    const auto win_off = xenos_reg<reg::PA_SC_WINDOW_OFFSET>();
    if (win_off.window_y_offset < 0) return true;

    flush_refl_if_active();
    flush_uber_batch();
    flush_diff_batch();
    flush_depth_batch();
    ensure_init();
    const u64 qt0 = prof.enabled ? sceKernelGetProcessTime() : 0;

    static u32 program[65536];
    static std::optional<rex::gpu::ShaderInterpreter> cached_quad_vs;
    static u64 cached_quad_hash = 0;
    if (xenos_shaders[0].hash != 0x2e6276f399f0694full &&
        (!cached_quad_vs || cached_quad_hash != xenos_shaders[0].hash)) {
        for (u32 w = 0; w < xenos_shaders[0].words; ++w)
            program[w] = read_word(xenos_shaders[0].data() + 4 * w);
        cached_quad_vs.emplace(register_file,
                               [](u32 a, u32 n) -> const u8* { return gpu_memory(a, n); });
        cached_quad_vs->SetShader(ShaderType::kVertex, program);
        cached_quad_vs->SetTextureRead(read_mesh_texture);
        cached_quad_hash = xenos_shaders[0].hash;
    }

    const GLuint qtex = bind_xenos_texture(0, 0, true, false);
    const auto cc = xenos_reg<reg::RB_COLORCONTROL>();
    const float aref = std::bit_cast<float>(xenos_registers[unsigned(Register::RB_ALPHA_REF)]);
    const float atest = cc.alpha_test_enable ? 1.f : 0.f;
    float c0[4];
    load_ps_const(0, c0);
    const float c0_sum = std::fabs(c0[0]) + std::fabs(c0[1]) + std::fabs(c0[2]) + std::fabs(c0[3]);
    if (c0_sum < 0.0001f) { c0[0] = c0[1] = c0[2] = c0[3] = 1.f; }
    const u32 st[3]{
        xenos_registers[unsigned(Register::RB_DEPTHCONTROL)],
        xenos_registers[unsigned(Register::RB_COLOR_MASK)],
        xenos_registers[unsigned(Register::RB_BLENDCONTROL0)],
    };
    const float params[4]{1.f, atest, aref, 0.f};
    if (quad_batch_verts &&
        (quad_batch_tex != qtex || std::memcmp(quad_batch_state, st, sizeof(st)) != 0 ||
         std::memcmp(quad_batch_params, params, sizeof(params)) != 0 ||
         quad_batch_verts + count > kQuadBatchVertices)) {
        flush_quad_batch();
    }
    if (!quad_batch_verts) {
        quad_batch_tex = qtex;
        std::memcpy(quad_batch_state, st, sizeof(st));
        std::memcpy(quad_batch_params, params, sizeof(params));
    }

    const u32 indx_offset = xenos_registers[unsigned(Register::VGT_INDX_OFFSET)];
    gnm_vs::VStream qvf0{};
    if (xenos_shaders[0].hash == 0x2e6276f399f0694full && qvf0.init(0)) {
        gnm_vs::VSConsts qvc{}; qvc.init();
        const float* m0 = qvc.c(0); const float* m1 = qvc.c(1);
        const float* m2 = qvc.c(2); const float* m3 = qvc.c(3);
        for (u32 i = 0; i < count; ++i) {
            const u32 off = ((i + indx_offset) & 0xffffffu) * 5u;
            u32 rw0, rw1, rw2, rw3, rw4;
            if (qvf0.is_bswap32 && off + 5u <= qvf0.size_words) {
                const u32* p = qvf0.base_words + off;
                rw0 = __builtin_bswap32(p[0]); rw1 = __builtin_bswap32(p[1]);
                rw2 = __builtin_bswap32(p[2]); rw3 = __builtin_bswap32(p[3]);
                rw4 = __builtin_bswap32(p[4]);
            } else {
                rw0 = qvf0.load(off + 0); rw1 = qvf0.load(off + 1);
                rw2 = qvf0.load(off + 2); rw3 = qvf0.load(off + 3);
                rw4 = qvf0.load(off + 4);
            }
            const float px = std::bit_cast<float>(rw0);
            const float py = std::bit_cast<float>(rw1);
            const float pz = std::bit_cast<float>(rw2);
            float ox = m0[0]*px + m0[1]*py + m0[2]*pz + m0[3];
            float oy = m1[0]*px + m1[1]*py + m1[2]*pz + m1[3];
            float oz = m2[0]*px + m2[1]*py + m2[2]*pz + m2[3];
            float ow = m3[0]*px + m3[1]*py + m3[2]*pz + m3[3];
            if (!std::isfinite(ox) || !std::isfinite(oy) || !std::isfinite(oz) || !std::isfinite(ow)) return false;
            if (std::fabs(ow) < 1e-4f) { oz += 1600.f; ow = 1600.f; }
            float* dst = quad_batch_vbuf + (quad_batch_verts + i) * 12;
            dst[0] = ox; dst[1] = oy; dst[2] = oz; dst[3] = ow;
            dst[4] = std::bit_cast<float>(rw3); dst[5] = std::bit_cast<float>(rw4);
            dst[6] = 0.f; dst[7] = 0.f;
            dst[8] = c0[0]; dst[9] = c0[1]; dst[10] = c0[2]; dst[11] = c0[3];
        }
    } else {
        auto& vs = *cached_quad_vs;
        for (u32 i = 0; i < count; ++i) {
            MeshVertex v{};
            vs.SetExportSink(&v);
            std::fill_n(vs.GetTempRegisters(), kMaxShaderTempRegisters * 4, 0.f);
            vs.GetTempRegisters()[0] = float((i + indx_offset) & 0xffffffu);
            vs.Execute();
            for (float c : v.position) if (!std::isfinite(c)) return false;
            if (std::fabs(v.position[3]) < 1e-4f) {
                v.position[2] += 1600.f;
                v.position[3] = 1600.f;
            }
            float* dst = quad_batch_vbuf + (quad_batch_verts + i) * 12;
            std::memcpy(dst, v.position, 16);
            std::memcpy(dst + 4, v.varyings[0], 16);
            const float v1_sum = std::fabs(v.varyings[1][0]) + std::fabs(v.varyings[1][1]) +
                                 std::fabs(v.varyings[1][2]) + std::fabs(v.varyings[1][3]);
            if (v1_sum > 0.0001f) {
                dst[8]  = v.varyings[1][0] * c0[0];
                dst[9]  = v.varyings[1][1] * c0[1];
                dst[10] = v.varyings[1][2] * c0[2];
                dst[11] = v.varyings[1][3] * c0[3];
            } else {
                dst[8] = c0[0]; dst[9] = c0[1]; dst[10] = c0[2]; dst[11] = c0[3];
            }
        }
    }
    quad_batch_verts += count;
    if (prof.enabled) {
        prof.quad_us += sceKernelGetProcessTime() - qt0;
        ++prof.quad_draws;
        prof.quad_verts += count;
        prof.last_quad_vs = xenos_shaders[0].hash;
    }
    return true;
}

static bool draw_particle_strip_gpu(u32 count) {
    using namespace rex::xenos;
    if (count < 3u || count > 16384u) return false;
    const u32 color_base = xenos_reg<reg::RB_COLOR_INFO>().color_base;
    const u32 surf_pitch = xenos_reg<reg::RB_SURFACE_INFO>().surface_pitch;
    if (color_base != 0 || surf_pitch < 1280u) return true;
    const auto win_off = xenos_reg<reg::PA_SC_WINDOW_OFFSET>();
    if (win_off.window_y_offset < 0) return true;
    gnm_vs::NativeVS59dc nvs{};
    if (!nvs.init()) return false;
    flush_refl_if_active();
    flush_uber_batch();
    flush_diff_batch();
    flush_depth_batch();
    flush_quad_batch();
    ensure_init();
    static float ps_vbuf[16384 * 12];
    static u16 ps_ibuf[16384 * 3];
    const u32 indx_offset = xenos_registers[unsigned(Register::VGT_INDX_OFFSET)];
    for (u32 i = 0; i < count; ++i) {
        float* dst = ps_vbuf + i * 12u;
        nvs.eval((i + indx_offset) & 0xffffffu, dst);
        for (int k = 0; k < 4; ++k) if (!std::isfinite(dst[k])) return false;
    }
    unsigned nidx = 0;
    for (u32 i = 0; i + 2u < count; ++i) {
        if (i & 1u) {
            ps_ibuf[nidx++] = u16(i + 1u);
            ps_ibuf[nidx++] = u16(i);
            ps_ibuf[nidx++] = u16(i + 2u);
        } else {
            ps_ibuf[nidx++] = u16(i);
            ps_ibuf[nidx++] = u16(i + 1u);
            ps_ibuf[nidx++] = u16(i + 2u);
        }
    }
    begin_scene_if_needed();
    apply_mesh_state();
    glUseProgram(prog_diffuse);
    bind_xenos_texture(0, 0, true);
    const auto cc = xenos_reg<reg::RB_COLORCONTROL>();
    const float aref = std::bit_cast<float>(xenos_registers[unsigned(Register::RB_ALPHA_REF)]);
    const float atest = cc.alpha_test_enable ? 1.f : 0.f;
    static constexpr float kOne[4]{1.f, 1.f, 1.f, 1.f};
    const float params[4]{1.f, atest, aref, 0.f};
    glUniform4fv(u_diff_tint, 1, kOne);
    glUniform4fv(u_diff_params, 1, params);
    draw_interleaved_f4(prog_diffuse, ps_vbuf, count, 3u, ps_ibuf, nidx);
    return true;
}

void flush_before_present() {
    flush_uber_batch();
    flush_diff_batch();
    flush_depth_batch();
    flush_quad_batch();
    if (initialized) {
        prof.on_hud_frame();
        debug_menu_ui::render_overlay(prog_sprite, u_sprite_alpha, sprite_vbo, sprite_ibo);
        invalidate_gl_state();
    }
}

void end_frame() {
    uber_pending = false;
    diffuse_pending = false;
    depth_batch_verts = 0;
    depth_batch_indices = 0;
    quad_batch_verts = 0;
    for (auto& ub : uber_buckets) { ub.verts = 0; ub.indices = 0; }
    for (auto& ub : uber_norm_buckets) { ub.verts = 0; ub.indices = 0; }
    for (auto& ub : uber_simple_buckets) { ub.verts = 0; ub.indices = 0; }
    for (auto& db : diff_buckets) { db.verts = 0; db.indices = 0; }
    had_scene_prev_frame = (scene_resolved_addr != 0);
    scene_540p_this_frame = ::debug_menu::scene_540p.load(std::memory_order_relaxed);
    scene_cleared_this_frame = false;
    scene_drawn_this_frame = false;
    scene_presented_this_frame = false;
    refl_cleared_this_frame = false;
    refl_drawn_this_frame = false;
    refl_resolved_this_frame = false;
    ++refl_frame_counter;
    set_reflection_active(false);
    presenting_on_gpu = false;
    scene_resolved_addr = 0;
    ++frame_tex_gen;
    if (!frame_tex_gen) {
        std::memset(frame_tex_cache, 0, sizeof(frame_tex_cache));
        frame_tex_gen = 1;
    }
    invalidate_gl_state();
}

} // namespace gnm_scene
#endif
