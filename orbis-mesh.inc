#include "orbis-mesh-raster.inc"

// A command processor executes one draw at a time. Bind each active fetch slot
// on its first use, so untaken shader branches need no texture descriptor.
struct MeshTextures {
    TextureSampler slots[32]{};
    u32 bound{};
};
static MeshTextures mesh_textures;
void read_mesh_texture(const rex::xenos::ucode::TextureFetchInstruction &instr, const float *source,
                       float *out) {
    using namespace rex::xenos;
    const unsigned slot = instr.GetFetchConstantIndex();
    auto &sampler = mesh_textures.slots[slot];
    if (!(mesh_textures.bound & (1u << slot))) {
        const bool stage_2d =
            instr.GetDimension() == FetchOpDimension::k2D &&
            (xenos_shaders[1].hash == 0xea58fc1478f6e859ull ||
             xenos_shaders[1].hash == 0xfae4b99e277848deull);
        if (!sampler.bind(slot, stage_2d))
            stop("unsupported mesh texture descriptor");
        if (stage_2d && slot == 0) sampler.prepare();
        mesh_textures.bound |= 1u << slot;
    }
    if (instr.GetOpcode() != ucode::FetchOpcode::kTextureFetch)
        stop("unsupported mesh texture instruction");
    if (!sampler.bytes)
        return;
    if (instr.GetDimension() != FetchOpDimension::k2D || instr.HasRegisterGradients() ||
        instr.IsRegisterLODUsed() ||
        (instr.HasMagFilter() && instr.GetMagFilter() != sampler.fetch.mag_filter) ||
        (instr.HasMinFilter() && instr.GetMinFilter() != sampler.fetch.min_filter))
        stop("unsupported mesh sampler state");
    const unsigned swizzle = instr.GetSrcSwizzle();
    float u = source[swizzle & 3], v = source[(swizzle >> 2) & 3];
    if (instr.HasUnnormalizedCoordinates()) {
        u /= sampler.width;
        v /= sampler.height;
    }
    const auto pixel =
        sampler.sample(u + instr.GetOffsetX() / sampler.width, v + instr.GetOffsetY() / sampler.height);
    std::memcpy(out, &pixel, sizeof(pixel));
}

#include "orbis-gnm-scene.inc"

// The stage diffuse shader uses the first two interpolators, samples texture 0,
// and modulates the two color targets with separate draw constants.
struct StageDiffusePixel {
    static constexpr unsigned varying_count = 2;
    float input[8]{};
    MeshColors* colors{};
    Sample4 tint{};
    float light{}, opacity{};
    rex::xenos::ucode::TextureFetchInstruction fetch{};

    explicit StageDiffusePixel(const u32* program) {
        std::memcpy(&fetch, program + 6, sizeof(fetch));
        const auto range = xenos_reg<rex::xenos::reg::SQ_PS_CONST>();
        const auto constant = [&](unsigned i) {
            Sample4 value{};
            if (i <= range.size && range.base + i < 512)
                std::memcpy(&value, xenos_registers + unsigned(rex::xenos::Register::SHADER_CONSTANT_000_X) +
                            4 * (range.base + i), sizeof(value));
            return value;
        };
        tint = constant(0);
        light = constant(1)[0];
        opacity = constant(255)[0] - constant(2)[0];
    }
    float* GetTempRegisters() { return input; }
    void SetExportSink(MeshColors* output) { colors = output; }
    void Execute() {
        Sample4 texel{}, vertex_color;
        read_mesh_texture(fetch, input, reinterpret_cast<float*>(&texel));
        std::memcpy(&vertex_color, input + 4, sizeof(vertex_color));
        const Sample4 shaded = texel * tint;
        const Sample4 diffuse = shaded * vertex_color;
        const Sample4 primary = diffuse * opacity;
        const Sample4 secondary = diffuse * ((shaded[3] * light) * vertex_color[3]);
        std::memcpy(colors->rgba[0], &primary, sizeof(primary));
        std::memcpy(colors->rgba[1], &secondary, sizeof(secondary));
    }
};

// Depth/shadow pre-pass shader 7e5b32412ea3cd1b exports c0 directly with no varyings.
struct StageDepthPixel {
    static constexpr unsigned varying_count = 0;
    float input[4]{};
    MeshColors* colors{};
    Sample4 constant0{};

    StageDepthPixel() {
        const auto range = xenos_reg<rex::xenos::reg::SQ_PS_CONST>();
        if (range.base < 512)
            std::memcpy(&constant0, xenos_registers + unsigned(rex::xenos::Register::SHADER_CONSTANT_000_X) +
                        4 * range.base, sizeof(constant0));
    }
    float* GetTempRegisters() { return input; }
    void SetExportSink(MeshColors* output) { colors = output; }
    void Execute() { std::memcpy(colors->rgba[0], &constant0, sizeof(constant0)); }
};

// Native implementation of stage uber pixel shader fae4b99e277848de.
struct StageUberPixel {
    static constexpr unsigned varying_count = 13;
    float input[varying_count * 4]{};
    MeshColors* colors{};
    u32 bools{};
    float c0y{}, c4w{}, c5w{}, c6x{}, c7x{}, c8x{};
    float c1[3]{}, c2[3]{}, c3[4]{}, c254[4]{}, c255[4]{};
    rex::xenos::ucode::TextureFetchInstruction fetch_tf2{}, fetch_tf0{}, fetch_tf1{}, fetch_tf4{}, fetch_tf5{};

    explicit StageUberPixel(const u32* program) {
        std::memcpy(&fetch_tf2, program + 12 * 3, sizeof(fetch_tf2));
        std::memcpy(&fetch_tf0, program + 33 * 3, sizeof(fetch_tf0));
        std::memcpy(&fetch_tf1, program + 36 * 3, sizeof(fetch_tf1));
        std::memcpy(&fetch_tf4, program + 49 * 3, sizeof(fetch_tf4));
        std::memcpy(&fetch_tf5, program + 54 * 3, sizeof(fetch_tf5));
        bools = xenos_registers[unsigned(rex::xenos::Register::SHADER_CONSTANT_BOOL_128_159)];
        const auto range = xenos_reg<rex::xenos::reg::SQ_PS_CONST>();
        auto load_c = [&](unsigned i, float* dst, unsigned n = 4) {
            if (i <= range.size && range.base + i < 512)
                std::memcpy(dst, xenos_registers + unsigned(rex::xenos::Register::SHADER_CONSTANT_000_X) +
                            4 * (range.base + i), n * sizeof(float));
        };
        float tmp[4]{};
        load_c(0, tmp); c0y = tmp[1];
        load_c(1, c1, 3);
        load_c(2, c2, 3);
        load_c(3, c3, 4);
        load_c(4, tmp); c4w = tmp[3];
        load_c(5, tmp); c5w = tmp[3];
        load_c(6, tmp); c6x = tmp[0];
        load_c(7, tmp); c7x = tmp[0];
        load_c(8, tmp); c8x = tmp[0];
        load_c(254, c254, 4);
        load_c(255, c255, 4);
    }
    float* GetTempRegisters() { return input; }
    void SetExportSink(MeshColors* output) { colors = output; }

    static inline float dmul(float a, float b) { return (a != 0.f && b != 0.f) ? a * b : 0.f; }
    static inline float dmax(float a, float b) { return std::isgreaterequal(a, b) ? a : b; }

    void Execute() {
        float r0[4], r1[4], r2[4], r3[4], r4[4], r5[4], r6[4];
        float r7[4], r8[4], r9[4], r10[4], r11[4], r12[4];
        std::memcpy(r0, input + 0, 16);
        std::memcpy(r1, input + 4, 16);
        std::memcpy(r2, input + 8, 16);
        std::memcpy(r3, input + 12, 16);
        std::memcpy(r4, input + 16, 16);
        std::memcpy(r5, input + 20, 16);
        std::memcpy(r6, input + 24, 16);
        std::memcpy(r7, input + 28, 16);
        std::memcpy(r8, input + 32, 16);
        std::memcpy(r9, input + 36, 16);
        std::memcpy(r10, input + 40, 16);
        std::memcpy(r11, input + 44, 16);
        std::memcpy(r12, input + 48, 16);

        r0[2] = dmul(r6[3], c4w);

        if (bools & 2u) {
            float t[4]{};
            read_mesh_texture(fetch_tf2, r1, t);
            r6[0] = t[0];
            r6[1] = t[1];
            const float h1x = r3[0] + r2[0], h1y = r3[1] + r2[1], h1z = r3[2] + r2[2];
            const float h2x = r4[0] + r2[0], h2y = r4[1] + r2[1], h2z = r4[2] + r2[2];
            r6[0] = dmul(r6[0], c254[3]) + c255[2];
            r6[1] = dmul(r6[1], c254[3]) + c255[2];
            r6[2] = std::clamp(dmul(r6[0], -r6[0]) + dmul(r6[1], -r6[1]) + c254[1], 0.f, 1.f);
            const float d13 = dmul(h2z, h2z) + dmul(h2x, h2x) + dmul(h2y, h2y);
            const float d1 = dmul(h1z, h1z) + dmul(h1x, h1x) + dmul(h1y, h1y);
            r8[3] = 1.f / std::sqrt(std::abs(d13));
            const float r13x = dmul(h2z, r8[3]), r13y = dmul(h2y, r8[3]), r13z = dmul(h2x, r8[3]);
            r6[3] = 1.f / std::sqrt(std::abs(d1));
            const float r14x = dmul(h1z, r6[3]), r14y = dmul(h1y, r6[3]), r14z = dmul(h1x, r6[3]);
            r6[2] = std::sqrt(r6[2]);
            const float n_l2 = dmul(r6[2], r4[2]) + dmul(r6[0], r4[0]) + dmul(r6[1], r4[1]);
            const float n_l1 = dmul(r6[2], r3[2]) + dmul(r6[0], r3[0]) + dmul(r6[1], r3[1]);
            const float n_h1 = dmul(r14x, r6[2]) + dmul(r14z, r6[0]) + dmul(r14y, r6[1]);
            const float n_h2 = dmul(r13x, r6[2]) + dmul(r13z, r6[0]) + dmul(r13y, r6[1]);
            const float m0 = dmax(n_h1, c254[2]);
            const float m1 = dmax(n_l2, c254[2]);
            const float m2 = dmax(n_l1, c254[2]);
            const float m3 = dmax(n_h2, c254[2]);
            const float log0 = std::log2(std::abs(m0));
            const float r9_0 = dmul(m1, r9[2]), r9_1 = dmul(m1, r9[1]), r9_2 = dmul(m1, r9[0]);
            const float log1 = std::log2(std::abs(m3));
            r8[0] = dmul(m2, r8[0]) + r9_2;
            r8[1] = dmul(m2, r8[1]) + r9_1;
            r8[2] = dmul(m2, r8[2]) + r9_0;
            const float p2 = dmul(log1, c5w);
            const float p1 = dmul(log0, c5w);
            const float e2 = std::exp2(p2);
            const float s2_0 = dmul(e2, r11[2]), s2_1 = dmul(e2, r11[1]), s2_2 = dmul(e2, r11[0]);
            const float e1 = std::exp2(p1);
            r6[3] = e1;
            r10[0] = dmul(e1, r10[0]) + s2_2;
            r10[1] = dmul(e1, r10[1]) + s2_1;
            r10[2] = dmul(e1, r10[2]) + s2_0;
        }

        if (bools & 1u) {
            float t[4]{};
            read_mesh_texture(fetch_tf0, r0, t);
            r7[0] = dmul(t[0], r7[0]);
            r7[1] = dmul(t[1], r7[1]);
            r7[2] = dmul(t[2], r7[2]);
            r8[0] = dmul(t[0], r8[0]);
            r8[1] = dmul(t[1], r8[1]);
            r8[2] = dmul(t[2], r8[2]);
            r0[2] = dmul(t[3], r0[2]);
        }

        if (bools & 4u) {
            float t[4]{};
            read_mesh_texture(fetch_tf1, r0, t);
            r10[0] = dmul(t[0], r10[0]);
            r10[1] = dmul(t[1], r10[1]);
            r10[2] = dmul(t[2], r10[2]);
        }

        // Accumulate ambient + emissive + diffuse + specular in reversed (z, y, x) order matching instr 38-40.
        const float sum_x = (r7[0] + r12[0]) + r8[0] + r10[0];
        const float sum_y = (r7[1] + r12[1]) + r8[1] + r10[1];
        const float sum_z = (r7[2] + r12[2]) + r8[2] + r10[2];
        r7[0] = sum_z;
        r7[1] = sum_y;
        r7[2] = sum_x;

        if (bools & 8u) {
            if (c254[2] == c8x) {
                float d = dmul(r6[2], r2[2]) + dmul(r6[0], r2[0]) + dmul(r6[1], r2[1]);
                d += d;
                const float r8x = r2[0] + c1[0], r8y = r2[1] + c1[1], r8z = r2[2] + c1[2];
                const float rx = dmul(-d, r6[2]) + r8z;
                const float ry = dmul(-d, r6[1]) + r8y;
                const float rz = dmul(-d, r6[0]) + r8x;
                // cube r6, r6.xxzy, r6.yzxx -> x=rz, y=ry, z=rx
                const float x = rz, y = ry, z = rx;
                const float xa = std::abs(x), ya = std::abs(y), za = std::abs(z);
                float ct, cs, cmaj, cface;
                if (za >= xa && za >= ya) {
                    const bool zn = std::isless(z, 0.f);
                    ct = -y; cs = zn ? -x : x; cmaj = z * 2.f; cface = zn ? 5.f : 4.f;
                } else if (ya >= xa) {
                    const bool yn = std::isless(y, 0.f);
                    ct = yn ? -z : z; cs = x; cmaj = y * 2.f; cface = yn ? 3.f : 2.f;
                } else {
                    const bool xn = std::isless(x, 0.f);
                    ct = -y; cs = xn ? z : -z; cmaj = x * 2.f; cface = xn ? 1.f : 0.f;
                }
                const float inv_maj = 1.f / std::abs(cmaj);
                float coord[4]{dmul(cs, inv_maj) + c255[3], dmul(ct, inv_maj) + c255[3], cface, 0.f};
                float t[4]{};
                read_mesh_texture(fetch_tf4, coord, t);
                const float inv_w = 1.f / t[3];
                r6[0] = dmul(inv_w, t[2]);
                r6[1] = dmul(inv_w, t[1]);
                r6[2] = dmul(inv_w, t[0]);
                r6[3] = t[3];
                r7[0] = dmul(r6[0], c0y) + r7[0];
                r7[1] = dmul(r6[1], c0y) + r7[1];
                r7[2] = dmul(r6[2], c0y) + r7[2];
            } else {
                float coord[4]{dmul(r6[0], c255[0]) + r5[0], dmul(r6[1], c255[1]) + r5[1], 0.f, 0.f};
                float t[4]{};
                read_mesh_texture(fetch_tf5, coord, t);
                r6[0] = t[2] + t[2];
                r6[1] = t[1] + t[1];
                r6[2] = t[0] + t[0];
                r7[0] = dmul(r6[0], c0y) + r7[0];
                r7[1] = dmul(r6[1], c0y) + r7[1];
                r7[2] = dmul(r6[2], c0y) + r7[2];
            }
        }

        const float s0 = std::isgreater(-std::abs(r6[0]), 0.f) ? 1.f : 0.f;
        const bool p0 = c254[2] != c6x;
        const float out_a = dmul(c3[3], r0[2]);
        const float t0 = dmul(dmul(c7x, c3[2]), r7[0]) - c2[2];
        const float t1 = dmul(dmul(c7x, c3[1]), r7[1]) - c2[1];
        const float t2 = dmul(dmul(c7x, c3[0]), r7[2]) - c2[0];
        float o0[4]{dmul(t2, r7[3]) + c2[0], dmul(t1, r7[3]) + c2[1], dmul(t0, r7[3]) + c2[2], out_a};
        float o1[4]{s0, 0.f, 0.f, 0.f};
        if (p0) {
            const float g = std::isgreater(-std::abs(o0[0]), c254[2]) ? 1.f : 0.f;
            o1[1] = o1[2] = o1[3] = g;
            o0[0] = dmul(o0[0], c254[0]);
            o0[1] = dmul(o0[1], c254[0]);
            o0[2] = dmul(o0[2], c254[0]);
        } else {
            const float f0 = dmul(t2, r7[3]) + c255[2] + c2[0];
            const float f1 = dmul(t1, r7[3]) + c255[2] + c2[1];
            const float f2 = dmul(t0, r7[3]) + c255[2] + c2[2];
            o1[0] = dmax(f0, c254[2]);
            o1[1] = dmax(f1, c254[2]);
            o1[2] = dmax(f2, c254[2]);
            o1[3] = out_a;
        }
        std::memcpy(colors->rgba[0], o0, sizeof(o0));
        std::memcpy(colors->rgba[1], o1, sizeof(o1));
        colors->rgba[2][0] = std::isgreater(-std::abs(o0[0]), 0.f) ? 1.f : 0.f;
        colors->rgba[2][1] = colors->rgba[2][2] = colors->rgba[2][3] = 0.f;
    }
};

// Native implementation of stage environment pixel shader fb09318d7970ff0e.
struct StageEnvPixel {
    static constexpr unsigned varying_count = 6;
    float input[varying_count * 4]{};
    MeshColors* colors{};
    float c0[3]{}, c1[4]{}, c2w{}, c3w{}, c4x{}, c5x{}, c6z{}, c254[4]{}, c255x{};
    rex::xenos::ucode::TextureFetchInstruction fetch4{}, fetch7{}, fetch8{}, fetch9{}, fetch10{};

    explicit StageEnvPixel(const u32* program) {
        std::memcpy(&fetch4, program + 4 * 3, sizeof(fetch4));
        std::memcpy(&fetch7, program + 7 * 3, sizeof(fetch7));
        std::memcpy(&fetch8, program + 8 * 3, sizeof(fetch8));
        std::memcpy(&fetch9, program + 9 * 3, sizeof(fetch9));
        std::memcpy(&fetch10, program + 10 * 3, sizeof(fetch10));
        const auto range = xenos_reg<rex::xenos::reg::SQ_PS_CONST>();
        auto load_c = [&](unsigned i, float* dst, unsigned n = 4) {
            if (i <= range.size && range.base + i < 512)
                std::memcpy(dst, xenos_registers + unsigned(rex::xenos::Register::SHADER_CONSTANT_000_X) +
                            4 * (range.base + i), n * sizeof(float));
        };
        float tmp[4]{};
        load_c(0, c0, 3);
        load_c(1, c1, 4);
        load_c(2, tmp); c2w = tmp[3];
        load_c(3, tmp); c3w = tmp[3];
        load_c(4, tmp); c4x = tmp[0];
        load_c(5, tmp); c5x = tmp[0];
        load_c(6, tmp); c6z = tmp[2];
        load_c(254, c254, 4);
        load_c(255, tmp); c255x = tmp[0];
    }
    float* GetTempRegisters() { return input; }
    void SetExportSink(MeshColors* output) { colors = output; }

    static inline float dmul(float a, float b) { return (a != 0.f && b != 0.f) ? a * b : 0.f; }
    static inline float dmax(float a, float b) { return std::isgreaterequal(a, b) ? a : b; }

    void Execute() {
        float r0[4], r1[4], r2[4], r3[4], r4[4], r5[4];
        std::memcpy(r0, input + 0, 16);
        std::memcpy(r1, input + 4, 16);
        std::memcpy(r2, input + 8, 16);
        std::memcpy(r3, input + 12, 16);
        std::memcpy(r4, input + 16, 16);
        std::memcpy(r5, input + 20, 16);

        float t0[4]{};
        read_mesh_texture(fetch4, r0, t0);
        r0[2] = t0[3];
        r1[2] = dmul(r4[0], c6z);
        r1[3] = dmul(r4[1], c6z);
        r0[0] = dmul(r1[2], r0[2]) + r0[0];
        r0[1] = dmul(r1[3], r0[2]) + r0[1];

        float r6[4]{}, r4t[4]{}, r7[4]{}, t1[4]{};
        read_mesh_texture(fetch7, r1, r6);
        read_mesh_texture(fetch8, r0, r4t);
        read_mesh_texture(fetch9, r3, r7);
        read_mesh_texture(fetch10, r2, t1);
        r0[0] = t1[3];

        const float g1 = std::isgreater(-std::abs(r0[0]), c254[1]) ? 1.f : 0.f;
        float o1[4]{g1, g1, g1, g1};
        const float r2_0 = dmul(c1[2], c5x), r2_1 = dmul(c1[1], c5x), r2_2 = dmul(c1[0], c5x);
        const float out_a = dmul(c1[3], c2w);
        const bool p0 = c254[1] != c4x;
        const float r3_0 = dmul(r7[3], r7[2]), r3_1 = dmul(r7[3], r7[1]), r3_2 = dmul(r7[3], r7[0]);
        const float r2_3 = c254[2] - r0[0];

        float a0 = dmul(r6[2] - r4t[2], r6[3]) + r4t[2];
        float a2 = dmul(r6[1] - r4t[1], r6[3]) + r4t[1];
        float a3 = dmul(r6[0] - r4t[0], r6[3]) + r4t[0];

        const float b0 = dmul(a0, c255x) + r3_0;
        const float b2 = dmul(a3, c255x) + r3_2;
        const float b3 = dmul(a2, c255x) + r3_1;

        const float m0 = dmul(r2_3, c3w) + b0;
        const float m2 = dmul(r2_3, c3w) + b3;
        const float m3 = dmul(r2_3, c3w) + b2;

        const float k0 = dmul(r2_2, m3) - c0[0];
        const float k2 = dmul(r2_1, m2) - c0[1];
        const float k3 = dmul(r2_0, m0) - c0[2];

        const float f0 = dmul(k0, r5[3]) + c254[3];
        const float f1 = dmul(k2, r5[3]) + c254[3];
        const float f2 = dmul(k3, r5[3]) + c254[3];

        float o0[4]{dmul(k0, r5[3]) + c0[0], dmul(k2, r5[3]) + c0[1], dmul(k3, r5[3]) + c0[2], out_a};
        if (p0) {
            o0[0] = dmul(o0[0], c254[0]);
            o0[1] = dmul(o0[1], c254[0]);
            o0[2] = dmul(o0[2], c254[0]);
        } else {
            o1[0] = dmax(f0 + c0[0], c254[1]);
            o1[1] = dmax(f1 + c0[1], c254[1]);
            o1[2] = dmax(f2 + c0[2], c254[1]);
            o1[3] = out_a;
        }
        std::memcpy(colors->rgba[0], o0, sizeof(o0));
        std::memcpy(colors->rgba[1], o1, sizeof(o1));
        colors->rgba[2][0] = std::isgreater(-std::abs(o0[0]), 0.f) ? 1.f : 0.f;
        colors->rgba[2][1] = colors->rgba[2][2] = colors->rgba[2][3] = 0.f;
    }
};

bool draw_mesh(u32 address, u32 count, rex::xenos::IndexFormat format, rex::xenos::reg::VGT_DMA_SIZE dma,
               unsigned& visible) {
    using namespace rex::xenos;
    const bool stage_diffuse = xenos_shaders[1].hash == 0xea58fc1478f6e859ull;
    const bool stage_depth = xenos_shaders[1].hash == 0x7e5b32412ea3cd1bull;
    const bool stage_uber = xenos_shaders[1].hash == 0xfae4b99e277848deull;
    const bool stage_env = xenos_shaders[1].hash == 0xfb09318d7970ff0eull;
    const bool stage_color = xenos_shaders[1].hash == 0x39f9d06bc798d164ull;
    const bool stage_water = xenos_shaders[1].hash == 0x1cf05f8c67e69ce9ull;
    const bool stage_unlit = xenos_shaders[1].hash == 0x7df5254ff3b3012full;
    const bool stage_parallax = xenos_shaders[1].hash == 0xe0431ef410324219ull;
#ifdef OTOMEDIUS_GNM
    if (stage_diffuse || stage_depth || stage_uber || stage_env || stage_color || stage_water || stage_unlit || stage_parallax)
        return gnm_scene::draw_mesh_gpu(address, count, format, dma, visible,
                                        stage_diffuse, stage_depth, stage_uber, stage_env, stage_color, stage_water, stage_unlit, stage_parallax);
    return gnm_scene::draw_mesh_gpu(address, count, format, dma, visible,
                                    true, false, false, false, false, false, false, false);
#endif
    const unsigned width = format == IndexFormat::kInt32 ? 4 : 2;
    if (!count || count % 3 || count > dma.num_words)
        return false;
    const unsigned bytes = ((address & 3) + count * width + 3) & ~3u;
    const auto *indices = gpu_memory(address & ~3u, bytes);
    if (!indices)
        return false;
    static u32 program[65536];
    for (u32 w = 0; w < xenos_shaders[0].words; ++w)
        program[w] = read_word(xenos_shaders[0].data() + 4 * w);
    rex::gpu::ShaderInterpreter vs(register_file,
                                   [](u32 a, u32 n) -> const u8 * { return gpu_memory(a, n); });
    vs.SetShader(ShaderType::kVertex, program);
    const auto clip = xenos_reg<reg::PA_CL_CLIP_CNTL>();
    mesh_textures = {};
    static u32 pixel_program[65536];
    for (u32 w = 0; w < xenos_shaders[1].words; ++w)
        pixel_program[w] = read_word(xenos_shaders[1].data() + w * 4);
    rex::gpu::ShaderInterpreter ps(register_file,
                                   [](u32 a, u32 n) -> const u8 * { return gpu_memory(a, n); });
    if (!stage_diffuse && !stage_depth && !stage_uber && !stage_env) {
        ps.SetShader(ShaderType::kPixel, pixel_program);
        ps.SetTextureRead(read_mesh_texture);
    }
    StageDiffusePixel stage_pixel(pixel_program);
    StageDepthPixel depth_pixel;
    StageUberPixel uber_pixel(pixel_program);
    StageEnvPixel env_pixel(pixel_program);
    vs.SetTextureRead(read_mesh_texture);

    constexpr unsigned kCacheSize = 512;
    static u32 cache_tag[kCacheSize];
    static MeshVertex cache_vtx[kCacheSize];
    static u8 cache_flags[kCacheSize];
    std::fill_n(cache_tag, kCacheSize, UINT32_MAX);
    const u32 indx_offset = xenos_registers[unsigned(Register::VGT_INDX_OFFSET)];

    for (unsigned i = 0; i < count; i += 3) {
        MeshVertex triangle[3];
        unsigned outside = 63;
        for (unsigned corner = 0; corner < 3; ++corner) {
            const unsigned offset = (address & 3) + (i + corner) * width;
            u32 raw;
            std::memcpy(&raw, indices + (offset & ~3u), 4);
            u32 id = GPUSwap(raw, dma.swap_mode);
            if (width == 2)
                id = (id >> (8 * (offset & 2))) & 65535;
            const u32 vid = (id + indx_offset) & 0xffffffu;
            const unsigned slot = vid & (kCacheSize - 1);
            if (cache_tag[slot] != vid) {
                auto &vertex = cache_vtx[slot];
                vs.SetExportSink(&vertex);
                std::fill_n(vs.GetTempRegisters(), kMaxShaderTempRegisters * 4, 0.f);
                vs.GetTempRegisters()[0] = float(vid);
                vs.Execute();
                const auto &p = vertex.position;
                for (float c : p)
                    if (!std::isfinite(c))
                        return false;
                unsigned flags =
                    (p[0] < -p[3]) | ((p[0] > p[3]) << 1) | ((p[1] < -p[3]) << 2) | ((p[1] > p[3]) << 3);
                if (!clip.clip_disable)
                    flags |= ((p[2] < (clip.dx_clip_space_def ? 0.f : -p[3])) << 4) | ((p[2] > p[3]) << 5);
                cache_flags[slot] = static_cast<u8>(flags);
                cache_tag[slot] = vid;
            }
            triangle[corner] = cache_vtx[slot];
            outside &= cache_flags[slot];
        }
        if (!outside) {
            const bool ok = stage_diffuse ? raster_mesh_triangle(triangle, stage_pixel)
                          : stage_depth   ? raster_mesh_triangle(triangle, depth_pixel)
                          : stage_uber    ? raster_mesh_triangle(triangle, uber_pixel)
                          : stage_env     ? raster_mesh_triangle(triangle, env_pixel)
                                          : raster_mesh_triangle(triangle, ps);
            if (!ok)
                return false;
            ++visible;
        }
    }
    static unsigned draws;
    if (++draws <= 3)
        trace("OTOMEDIUS MESH vertices=%u triangles=%u potentially_visible=%u", count, count / 3, visible);
    return true;
}

bool draw_indexed_material(u32 address, u32 count, rex::xenos::IndexFormat format,
                           rex::xenos::reg::VGT_DMA_SIZE dma) {
    struct Material { u64 vertex, pixel; bool logged; };
    static Material materials[] = {
        {0x9ad1b357a2eba08full, 0xfae4b99e277848deull, false},
        {0x2f27433c74ff92aaull, 0x39f9d06bc798d164ull, false},
        {0x8a1c9e502f5da0e5ull, 0x7e5b32412ea3cd1bull, false},
        {0x1639c29e6440a3d3ull, 0xfb09318d7970ff0eull, false},
        {0x50f856c61cce2fc8ull, 0xea58fc1478f6e859ull, false},
        {0x91402b0b65013b9dull, 0x7df5254ff3b3012full, false},
    };
    for (auto& material : materials) {
        if (material.vertex != xenos_shaders[0].hash || material.pixel != xenos_shaders[1].hash) continue;
        unsigned visible = 0;
        if (!draw_mesh(address, count, format, dma, visible)) return false;
        if (!material.logged) {
            trace("OTOMEDIUS STAGE MESH vs=%016llx ps=%016llx indices=%u triangles=%u potentially_visible=%u textures=%08x",
                  static_cast<unsigned long long>(material.vertex), static_cast<unsigned long long>(material.pixel),
                  count, count / 3, visible, mesh_textures.bound);
            material.logged = true;
        }
        return true;
    }
#ifdef OTOMEDIUS_GNM
    unsigned visible = 0;
    if (!draw_mesh(address, count, format, dma, visible)) return false;
    static u64 seen_vs[16], seen_ps[16];
    static unsigned seen_count = 0;
    bool found = false;
    for (unsigned i = 0; i < seen_count; ++i)
        if (seen_vs[i] == xenos_shaders[0].hash && seen_ps[i] == xenos_shaders[1].hash) { found = true; break; }
    if (!found && seen_count < 16) {
        seen_vs[seen_count] = xenos_shaders[0].hash;
        seen_ps[seen_count] = xenos_shaders[1].hash;
        ++seen_count;
        trace("OTOMEDIUS STAGE MESH FALLBACK vs=%016llx ps=%016llx indices=%u triangles=%u potentially_visible=%u",
              static_cast<unsigned long long>(xenos_shaders[0].hash),
              static_cast<unsigned long long>(xenos_shaders[1].hash),
              count, count / 3, visible);
    }
    return true;
#else
    return false;
#endif
}
