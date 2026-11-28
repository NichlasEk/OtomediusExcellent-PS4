// Native C++ fast-path implementations of the hottest Xenos vertex shaders in Otomedius Excellent.
// Replaces per-vertex ShaderInterpreter execution (~60-100x faster) while producing identical
// clip-space positions and interpolator varyings for the OpenGNM/GLES2 PS4 GPU pipeline.

namespace gnm_vs {

struct Vec4 {
    float x, y, z, w;
};

static inline float dmul(float a, float b) { return (a != 0.f && b != 0.f) ? a * b : 0.f; }
static inline float dmax(float a, float b) { return a >= b ? a : b; }
static inline float dmin(float a, float b) { return a <= b ? a : b; }
static inline float dsat(float a) { return a < 0.f ? 0.f : (a > 1.f ? 1.f : a); }
static inline float drsq(float a) { return 1.f / std::sqrt(std::fabs(a)); }

struct VStream {
    const u32* base_words;
    u32 size_words;
    rex::xenos::Endian endian;
    bool is_bswap32;

    bool init(unsigned vf_slot) {
        using namespace rex::xenos;
        const VertexFetch f = register_file.GetVertexFetch(95u - vf_slot);
        if (f.type != FetchConstantType::kVertex || !f.size) return false;
        const u8* mem = gpu_memory(f.address * 4, f.size * 4);
        if (!mem) return false;
        base_words = reinterpret_cast<const u32*>(mem);
        size_words = f.size;
        endian = f.endian;
        is_bswap32 = (endian == Endian::k8in32);
        return true;
    }

    inline u32 load(u32 word_idx) const {
        if (word_idx >= size_words) return 0;
        const u32 raw = base_words[word_idx];
        return is_bswap32 ? __builtin_bswap32(raw) : rex::xenos::GPUSwap(raw, endian);
    }
};

static inline void unpack_u2_10_10_10(u32 w, float out[3]) {
    out[0] = float(w & 1023u) * (1.f / 1023.f);
    out[1] = float((w >> 10) & 1023u) * (1.f / 1023.f);
    out[2] = float((w >> 20) & 1023u) * (1.f / 1023.f);
}

static inline void unpack_s2_10_10_10(u32 w, float out[3]) {
    const i32 x = i32(w << 22) >> 22;
    const i32 y = i32(w << 12) >> 22;
    const i32 z = i32(w << 2) >> 22;
    out[0] = std::max(-1.f, float(x) * (1.f / 511.f));
    out[1] = std::max(-1.f, float(y) * (1.f / 511.f));
    out[2] = std::max(-1.f, float(z) * (1.f / 511.f));
}

static inline void unpack_u8_8_8_8_int(u32 w, int out[4]) {
    out[0] = int(w & 255u);
    out[1] = int((w >> 8) & 255u);
    out[2] = int((w >> 16) & 255u);
    out[3] = int((w >> 24) & 255u);
}

static inline void unpack_u8_8_8_8_norm_bgra(u32 w, float out[4]) {
    // vfetch_mini r.zyxw: x=byte2(R), y=byte1(G), z=byte0(B), w=byte3(A)
    out[0] = float((w >> 16) & 255u) * (1.f / 255.f);
    out[1] = float((w >> 8) & 255u) * (1.f / 255.f);
    out[2] = float(w & 255u) * (1.f / 255.f);
    out[3] = float((w >> 24) & 255u) * (1.f / 255.f);
}

struct VSConsts {
    const float* base;
    unsigned limit;

    void init() {
        const auto range = xenos_reg<rex::xenos::reg::SQ_VS_CONST>();
        base = reinterpret_cast<const float*>(
            xenos_registers + unsigned(rex::xenos::Register::SHADER_CONSTANT_000_X) + 4 * range.base);
        limit = std::min<unsigned>(512u - range.base, 256u);
    }

    inline const float* c(int idx) const {
        static constexpr float zero[4]{0.f, 0.f, 0.f, 0.f};
        return (unsigned(idx) < limit) ? (base + idx * 4) : zero;
    }
};

static inline void blend_bones(const VSConsts& vc, int bone_stride, const int bi[4],
                               float w0, float w1, float w2, float w3,
                               float m0[4], float m1[4], float m2[4]) {
    const int a0 = bi[0] * bone_stride;
    const float* b0 = vc.c(4 + a0);
    const float* b1 = vc.c(5 + a0);
    const float* b2 = vc.c(6 + a0);
    if (w1 == 0.f && w2 == 0.f && w3 == 0.f) {
        if (w0 == 1.f) {
            std::memcpy(m0, b0, 16);
            std::memcpy(m1, b1, 16);
            std::memcpy(m2, b2, 16);
        } else {
            for (int k = 0; k < 4; ++k) { m0[k] = b0[k] * w0; m1[k] = b1[k] * w0; m2[k] = b2[k] * w0; }
        }
        return;
    }
    for (int k = 0; k < 4; ++k) { m0[k] = b0[k] * w0; m1[k] = b1[k] * w0; m2[k] = b2[k] * w0; }
    if (w1 != 0.f) {
        const int a1 = bi[1] * bone_stride;
        const float *p0 = vc.c(4 + a1), *p1 = vc.c(5 + a1), *p2 = vc.c(6 + a1);
        for (int k = 0; k < 4; ++k) { m0[k] += p0[k] * w1; m1[k] += p1[k] * w1; m2[k] += p2[k] * w1; }
    }
    if (w2 != 0.f) {
        const int a2 = bi[2] * bone_stride;
        const float *p0 = vc.c(4 + a2), *p1 = vc.c(5 + a2), *p2 = vc.c(6 + a2);
        for (int k = 0; k < 4; ++k) { m0[k] += p0[k] * w2; m1[k] += p1[k] * w2; m2[k] += p2[k] * w2; }
    }
    if (w3 != 0.f) {
        const int a3 = bi[3] * bone_stride;
        const float *p0 = vc.c(4 + a3), *p1 = vc.c(5 + a3), *p2 = vc.c(6 + a3);
        for (int k = 0; k < 4; ++k) { m0[k] += p0[k] * w3; m1[k] += p1[k] * w3; m2[k] += p2[k] * w3; }
    }
}

// 1. vs=8a1c9e502f5da0e5 (Stage 1 depth / toon outline prepass, 37 ucode instrs)
struct NativeVSDepth {
    VStream vf0;
    VSConsts vc;
    const float *c0, *c1, *c2, *c3, *c255;
    int bone_stride;

    bool init() {
        if (!vf0.init(0)) return false;
        vc.init();
        c0 = vc.c(0); c1 = vc.c(1); c2 = vc.c(2); c3 = vc.c(3); c255 = vc.c(255);
        bone_stride = int(std::floor(c255[3] + 0.5f));
        return true;
    }

    inline void eval(u32 vid, float* out_pos) const {
        const u32 off = vid * 8u;
        u32 rw0, rw1, rw2, rw3, rw4, rw5;
        if (vf0.is_bswap32 && off + 6u <= vf0.size_words) {
            const u32* p = vf0.base_words + off;
            rw0 = __builtin_bswap32(p[0]); rw1 = __builtin_bswap32(p[1]); rw2 = __builtin_bswap32(p[2]);
            rw3 = __builtin_bswap32(p[3]); rw4 = __builtin_bswap32(p[4]); rw5 = __builtin_bswap32(p[5]);
        } else {
            rw0 = vf0.load(off + 0); rw1 = vf0.load(off + 1); rw2 = vf0.load(off + 2);
            rw3 = vf0.load(off + 3); rw4 = vf0.load(off + 4); rw5 = vf0.load(off + 5);
        }
        const float px = std::bit_cast<float>(rw0);
        const float py = std::bit_cast<float>(rw1);
        const float pz = std::bit_cast<float>(rw2);
        float w[3];
        unpack_u2_10_10_10(rw3, w);
        int bi[4];
        unpack_u8_8_8_8_int(rw4, bi);
        float n[3];
        unpack_s2_10_10_10(rw5, n);

        // w3 = 1 - w0 - w1 - w2 (via c255.y * (1 - w0 - w1 - w2))
        const float w3 = c255[1] * (c255[1] - w[0] - w[1] - w[2]);
        float r0[4], r1[4], r2[4];
        blend_bones(vc, bone_stride, bi, w[0], w[1], w[2], w3, r0, r1, r2);

        const float sx = r0[0] * px + r0[1] * py + r0[2] * pz + r0[3];
        const float sy = r1[0] * px + r1[1] * py + r1[2] * pz + r1[3];
        const float sz = r2[0] * px + r2[1] * py + r2[2] * pz + r2[3];

        const float nx = r0[0] * n[0] + r0[1] * n[1] + r0[2] * n[2];
        const float ny = r1[0] * n[0] + r1[1] * n[1] + r1[2] * n[2];
        const float nz = r2[0] * n[0] + r2[1] * n[1] + r2[2] * n[2];
        const float inv_n = drsq(nx * nx + ny * ny + nz * nz);

        const float ox = c0[0] * sx + c0[1] * sy + c0[2] * sz + c0[3];
        const float oy = c1[0] * sx + c1[1] * sy + c1[2] * sz + c1[3];
        const float oz = c2[0] * sx + c2[1] * sy + c2[2] * sz + c2[3];
        const float ow = c3[0] * sx + c3[1] * sy + c3[2] * sz + c3[3];

        const float ext = c255[2] * ow;
        out_pos[0] = ox + (nx * inv_n) * ext;
        out_pos[1] = oy + (ny * inv_n) * ext;
        out_pos[2] = oz;
        out_pos[3] = ow;
    }
};

// 2. vs=2f27433c74ff92aa (Weapon Select 3D background/prop shader)
struct NativeVSColor {
    VStream vf0;
    VSConsts vc;
    const float *c0, *c1, *c2, *c3, *c4, *c5, *c6;
    const float *c196, *c197, *c198, *c199, *c200, *c201, *c202, *c203, *c204, *c255;
    bool static_mesh, use_model_mat, mul_c198;

    bool init(bool multiply_c198 = true) {
        if (!vf0.init(0)) return false;
        vc.init();
        c0 = vc.c(0); c1 = vc.c(1); c2 = vc.c(2); c3 = vc.c(3);
        c4 = vc.c(4); c5 = vc.c(5); c6 = vc.c(6);
        c196 = vc.c(196); c197 = vc.c(197); c198 = vc.c(198);
        c199 = vc.c(199); c200 = vc.c(200); c201 = vc.c(201); c202 = vc.c(202);
        c203 = vc.c(203); c204 = vc.c(204);
        c255 = vc.c(255);
        static_mesh = (c255[1] == c196[0]);
        mul_c198 = multiply_c198;
        use_model_mat = mul_c198 ? (c255[1] == c202[0]) : (c255[1] == c204[0]);
        return true;
    }

    inline void eval(u32 vid, float* out, int pack_mode = 0) const {
        const u32 off = vid * 8u;
        const float px = std::bit_cast<float>(vf0.load(off + 0));
        const float py = std::bit_cast<float>(vf0.load(off + 1));
        const float pz = std::bit_cast<float>(vf0.load(off + 2));
        float col[4];
        unpack_u8_8_8_8_norm_bgra(vf0.load(off + 6), col);
        const u32 uv_raw = vf0.load(off + 7);
        // vfetch_mini r6.yx__: x=high16, y=low16
        const float u = rex::xenos::HalfToFloat(u16(uv_raw >> 16));
        const float v = rex::xenos::HalfToFloat(u16(uv_raw & 0xffffu));

        float r0[4], r1[4], r2[4];
        if (static_mesh) {
            std::memcpy(r0, c4, 16);
            std::memcpy(r1, c5, 16);
            std::memcpy(r2, c6, 16);
        } else {
            // vfetch_mini r0._yxz: r0.y = comp0(x), r0.z = comp1(y), r0.w = comp2(z)
            float w[3];
            unpack_u2_10_10_10(vf0.load(off + 3), w);
            int bi[4];
            unpack_u8_8_8_8_int(vf0.load(off + 4), bi);
            // w3 = c255.y - r0.z - r0.y - r0.w
            const float w3 = c255[1] - w[1] - w[0] - w[2];
            const int a3 = int(std::floor(float(bi[3]) * c255[2] + 0.5f));
            const int a2 = int(std::floor(float(bi[2]) * c255[2] + 0.5f));
            const int a1 = int(std::floor(float(bi[1]) * c255[2] + 0.5f));
            const int a0 = int(std::floor(float(bi[0]) * c255[2] + 0.5f));
            const float* m0_3 = vc.c(4 + a3); const float* m1_3 = vc.c(5 + a3); const float* m2_3 = vc.c(6 + a3);
            const float* m0_2 = vc.c(4 + a2); const float* m1_2 = vc.c(5 + a2); const float* m2_2 = vc.c(6 + a2);
            const float* m0_1 = vc.c(4 + a1); const float* m1_1 = vc.c(5 + a1); const float* m2_1 = vc.c(6 + a1);
            const float* m0_0 = vc.c(4 + a0); const float* m1_0 = vc.c(5 + a0); const float* m2_0 = vc.c(6 + a0);
            for (int k = 0; k < 4; ++k) {
                // Note: r0.z (w[1]) multiplies a0 (bi[0]), r0.y (w[0]) multiplies a1 (bi[1]), r0.w (w[2]) multiplies a2 (bi[2]), w3 multiplies a3 (bi[3]).
                r0[k] = m0_3[k] * w3 + m0_2[k] * w[2] + m0_1[k] * w[0] + m0_0[k] * w[1];
                r1[k] = m1_3[k] * w3 + m1_2[k] * w[2] + m1_1[k] * w[0] + m1_0[k] * w[1];
                r2[k] = m2_3[k] * w3 + m2_2[k] * w[2] + m2_1[k] * w[0] + m2_0[k] * w[1];
            }
        }
        float sx = r0[0] * px + r0[1] * py + r0[2] * pz + r0[3];
        float sy = r1[0] * px + r1[1] * py + r1[2] * pz + r1[3];
        float sz = r2[0] * px + r2[1] * py + r2[2] * pz + r2[3];
        const float fog_y = sy;
        if (use_model_mat) {
            const float* m0 = mul_c198 ? c199 : c201;
            const float* m1 = mul_c198 ? c200 : c202;
            const float* m2 = mul_c198 ? c201 : c203;
            const float mx = m0[0] * sx + m0[1] * sy + m0[2] * sz + m0[3];
            const float my = m1[0] * sx + m1[1] * sy + m1[2] * sz + m1[3];
            const float mz = m2[0] * sx + m2[1] * sy + m2[2] * sz + m2[3];
            sx = mx; sy = my; sz = mz;
        }
        out[0] = c0[0] * sx + c0[1] * sy + c0[2] * sz + c0[3];
        out[1] = c1[0] * sx + c1[1] * sy + c1[2] * sz + c1[3];
        out[2] = c2[0] * sx + c2[1] * sy + c2[2] * sz + c2[3];
        out[3] = c3[0] * sx + c3[1] * sy + c3[2] * sz + c3[3];
        // o0 (+ fog factor in out[6] for vs_91402b0b65013b9d)
        out[4] = u + c197[0];
        out[5] = v + c197[1];
        float fog = 1.f;
        if (!mul_c198 && c200[0] != 0.f) {
            const float f0 = 1.f - dsat(out[2] * c198[1] + c198[0]);
            const float f1 = 1.f - dsat(fog_y * c199[1] + c199[0]);
            fog = f0 < f1 ? f0 : f1;
        }
        out[6] = fog;
        out[7] = 0.f;
        // o1
        if (mul_c198) {
            out[8]  = col[0] * c198[0];
            out[9]  = col[1] * c198[1];
            out[10] = col[2] * c198[2];
            out[11] = col[3] * c198[3];
        } else {
            out[8]  = col[0];
            out[9]  = col[1];
            out[10] = col[2];
            out[11] = col[3];
        }
    }
};

// 3. vs=9ad1b357a2eba08f (Stage 1 + Weapon Select skinned uber vertex shader, 61.4 ms/f in interpreter)
struct NativeVSUber {
    VStream vf0, vf1;
    VSConsts vc;
    const float *c0, *c1, *c2, *c3, *c4, *c5, *c6;
    const float *c196, *c197, *c198, *c199, *c200, *c201, *c202, *c203, *c204, *c205;
    const float *c206, *c207, *c208, *c209, *c210, *c211;
    const float *c230, *c231, *c232, *c233, *c234, *c254, *c255;
    bool static_mesh, no_model_mat, has_hemi, has_fog, has_rim, has_spec, normal_map_branch;
    int bone_stride;
    u32 i0_count, i0_start, i0_step;
    u32 i1_count, i1_start, i1_step;
    bool nm_const_lights{};
    float nm_l1[3]{}, nm_l2[3]{};
    float nm_o8[4]{}, nm_o9[4]{}, nm_o10[4]{}, nm_o11[4]{};

    bool init() {
        if (!vf0.init(0) || !vf1.init(1)) return false;
        vc.init();
        c0 = vc.c(0); c1 = vc.c(1); c2 = vc.c(2); c3 = vc.c(3);
        c4 = vc.c(4); c5 = vc.c(5); c6 = vc.c(6);
        c196 = vc.c(196); c197 = vc.c(197); c198 = vc.c(198); c199 = vc.c(199);
        c200 = vc.c(200); c201 = vc.c(201); c202 = vc.c(202); c203 = vc.c(203);
        c204 = vc.c(204); c205 = vc.c(205); c206 = vc.c(206); c207 = vc.c(207);
        c208 = vc.c(208); c209 = vc.c(209); c210 = vc.c(210); c211 = vc.c(211);
        c230 = vc.c(230); c231 = vc.c(231); c232 = vc.c(232); c233 = vc.c(233);
        c234 = vc.c(234); c254 = vc.c(254); c255 = vc.c(255);
        static_mesh = (c255[3] == c197[0]);
        bone_stride = int(std::floor(c254[3] + 0.5f));
        no_model_mat = (c255[3] != c209[0]); // instr 67/70: seq r3.w, c255.w, c209.x; setp_eq p0, r3.w -> p0 true when c255.w != c209.x!
        has_hemi = (c254[0] != c210[0]);
        has_fog = (c202[0] != 0.f);
        has_rim = (c254[0] != c211[0]);
        has_spec = (c205[0] != 0.f || c205[1] != 0.f || c205[2] != 0.f);
        normal_map_branch = (xenos_registers[unsigned(rex::xenos::Register::SHADER_CONSTANT_BOOL_000_031)] & 1u) != 0;
        const auto lc0 = register_file.Get<rex::xenos::LoopConstant>(unsigned(rex::xenos::Register::SHADER_CONSTANT_LOOP_00));
        const auto lc1 = register_file.Get<rex::xenos::LoopConstant>(unsigned(rex::xenos::Register::SHADER_CONSTANT_LOOP_01));
        i0_count = lc0.count; i0_start = lc0.start; i0_step = lc0.step;
        i1_count = lc1.count; i1_start = lc1.start; i1_step = lc1.step;
        nm_const_lights = normal_map_branch && i1_count == 0;
        if (nm_const_lights) {
            float up_dir[3]{0.f, 0.f, 0.f}, dn_dir[3]{0.f, 0.f, 0.f};
            float up_w = 0.f, dn_w = 0.f;
            for (u32 it = 0; it < i0_count; ++it) {
                const int aL = int(i0_start + it * i0_step);
                const float* ld = vc.c(212 + aL);
                const float* lc = vc.c(216 + aL);
                const float lum = lc[0] * c255[0] + lc[1] * c255[1] + lc[2] * c255[2];
                const float s_up = ld[1] >= 0.f ? 1.f : 0.f;
                const float s_dn = (-ld[1]) >= 0.f ? 1.f : 0.f;
                const float up_only = dsat(s_up - s_dn);
                up_dir[0] += ld[0] * lum * up_only; up_dir[1] += ld[1] * lum * up_only; up_dir[2] += ld[2] * lum * up_only;
                dn_dir[0] += ld[0] * lum * s_dn;    dn_dir[1] += ld[1] * lum * s_dn;    dn_dir[2] += ld[2] * lum * s_dn;
                up_w += lum * up_only;
                dn_w += lum * s_dn;
            }
            nm_l1[0] = up_dir[0] / up_w; nm_l1[1] = up_dir[1] / up_w; nm_l1[2] = up_dir[2] / up_w;
            nm_l2[0] = dn_dir[0] / dn_w; nm_l2[1] = dn_dir[1] / dn_w; nm_l2[2] = dn_dir[2] / dn_w;
            const float inv_l1 = drsq(nm_l1[0]*nm_l1[0] + nm_l1[1]*nm_l1[1] + nm_l1[2]*nm_l1[2]);
            const float inv_l2 = drsq(nm_l2[0]*nm_l2[0] + nm_l2[1]*nm_l2[1] + nm_l2[2]*nm_l2[2]);
            nm_l1[0] *= inv_l1; nm_l1[1] *= inv_l1; nm_l1[2] *= inv_l1;
            nm_l2[0] *= inv_l2; nm_l2[1] *= inv_l2; nm_l2[2] *= inv_l2;
            float d1[3]{0,0,0}, d2[3]{0,0,0}, s1[3]{0,0,0}, s2[3]{0,0,0};
            for (u32 it = 0; it < i0_count; ++it) {
                const int aL = int(i0_start + it * i0_step);
                const float* ld = vc.c(212 + aL);
                const float* lc = vc.c(216 + aL);
                const float* ls = vc.c(220 + aL);
                const float s_up = ld[1] >= 0.f ? 1.f : 0.f;
                const float s_dn = (-ld[1]) >= 0.f ? 1.f : 0.f;
                const float w1 = dmax(nm_l1[0]*ld[0] + nm_l1[1]*ld[1] + nm_l1[2]*ld[2], c254[0]) * s_up;
                const float w2 = dmax(nm_l2[0]*ld[0] + nm_l2[1]*ld[1] + nm_l2[2]*ld[2], c254[0]) * s_dn;
                for (int k = 0; k < 3; ++k) {
                    d1[k] += lc[k] * w1; d2[k] += lc[k] * w2;
                    s1[k] += ls[k] * s_up; s2[k] += ls[k] * s_dn;
                }
            }
            for (int k = 0; k < 3; ++k) {
                nm_o8[k]  = c203[k] * d1[k];
                nm_o9[k]  = c203[k] * d2[k];
                nm_o10[k] = c205[k] * s1[k];
                nm_o11[k] = c205[k] * s2[k];
            }
        }
        return true;
    }

    inline void eval_pos(u32 vid, float* out_pos) const {
        const u32 off0 = vid * 8u;
        u32 w0, w1, w2, w3 = 0, w4 = 0;
        if (vf0.is_bswap32 && off0 + 5u <= vf0.size_words) {
            const u32* p = vf0.base_words + off0;
            w0 = __builtin_bswap32(p[0]); w1 = __builtin_bswap32(p[1]); w2 = __builtin_bswap32(p[2]);
            if (!static_mesh) { w3 = __builtin_bswap32(p[3]); w4 = __builtin_bswap32(p[4]); }
        } else {
            w0 = vf0.load(off0 + 0); w1 = vf0.load(off0 + 1); w2 = vf0.load(off0 + 2);
            if (!static_mesh) { w3 = vf0.load(off0 + 3); w4 = vf0.load(off0 + 4); }
        }
        const float px = std::bit_cast<float>(w0);
        const float py = std::bit_cast<float>(w1);
        const float pz = std::bit_cast<float>(w2);
        float m0_buf[4], m1_buf[4], m2_buf[4];
        const float *m0 = c4, *m1 = c5, *m2 = c6;
        if (!static_mesh) {
            float w[3];
            unpack_u2_10_10_10(w3, w);
            int bi[4];
            unpack_u8_8_8_8_int(w4, bi);
            const float wb3 = c255[3] - w[0] - w[1] - w[2];
            blend_bones(vc, bone_stride, bi, w[0], w[1], w[2], wb3, m0_buf, m1_buf, m2_buf);
            m0 = m0_buf; m1 = m1_buf; m2 = m2_buf;
        }
        const float wx = m0[0] * px + m0[1] * py + m0[2] * pz + m0[3];
        const float wy = m1[0] * px + m1[1] * py + m1[2] * pz + m1[3];
        const float wz = m2[0] * px + m2[1] * py + m2[2] * pz + m2[3];
        float cx = wx, cy = wy, cz = wz;
        if (!no_model_mat) {
            cx = c206[0] * wx + c206[1] * wy + c206[2] * wz + c206[3];
            cy = c207[0] * wx + c207[1] * wy + c207[2] * wz + c207[3];
            cz = c208[0] * wx + c208[1] * wy + c208[2] * wz + c208[3];
        }
        out_pos[0] = c0[0] * cx + c0[1] * cy + c0[2] * cz + c0[3];
        out_pos[1] = c1[0] * cx + c1[1] * cy + c1[2] * cz + c1[3];
        out_pos[2] = c2[0] * cx + c2[1] * cy + c2[2] * cz + c2[3];
        out_pos[3] = c3[0] * cx + c3[1] * cy + c3[2] * cz + c3[3];
    }

    inline void eval(u32 vid, float* out, int pack_mode = 0) const {
        const u32 off0 = vid * 8u;
        u32 w0, w1, w2, w3 = 0, w4 = 0, w5, w6, w7;
        if (vf0.is_bswap32 && off0 + 8u <= vf0.size_words) {
            const u32* p = vf0.base_words + off0;
            w0 = __builtin_bswap32(p[0]); w1 = __builtin_bswap32(p[1]); w2 = __builtin_bswap32(p[2]);
            if (!static_mesh) { w3 = __builtin_bswap32(p[3]); w4 = __builtin_bswap32(p[4]); }
            w5 = __builtin_bswap32(p[5]); w6 = __builtin_bswap32(p[6]); w7 = __builtin_bswap32(p[7]);
        } else {
            w0 = vf0.load(off0 + 0); w1 = vf0.load(off0 + 1); w2 = vf0.load(off0 + 2);
            if (!static_mesh) { w3 = vf0.load(off0 + 3); w4 = vf0.load(off0 + 4); }
            w5 = vf0.load(off0 + 5); w6 = vf0.load(off0 + 6); w7 = vf0.load(off0 + 7);
        }
        const float px = std::bit_cast<float>(w0);
        const float py = std::bit_cast<float>(w1);
        const float pz = std::bit_cast<float>(w2);
        float nrm[3];
        unpack_s2_10_10_10(w5, nrm);
        float vcol[4];
        unpack_u8_8_8_8_norm_bgra(w6, vcol);
        const u32 uv_raw = w7;
        const float u = rex::xenos::HalfToFloat(u16(uv_raw >> 16));
        const float v = rex::xenos::HalfToFloat(u16(uv_raw & 0xffffu));

        // Skinning matrix rows m0 (r8), m1 (r1), m2 (r0 in xyzw = c6)
        float m0_buf[4], m1_buf[4], m2_buf[4];
        const float *m0 = c4, *m1 = c5, *m2 = c6;
        if (!static_mesh) {
            float w[3];
            unpack_u2_10_10_10(w3, w);
            int bi[4];
            unpack_u8_8_8_8_int(w4, bi);
            const float wb3 = c255[3] - w[0] - w[1] - w[2];
            blend_bones(vc, bone_stride, bi, w[0], w[1], w[2], wb3, m0_buf, m1_buf, m2_buf);
            m0 = m0_buf; m1 = m1_buf; m2 = m2_buf;
        }

        // World position r6.xyz
        const float wx = m0[0] * px + m0[1] * py + m0[2] * pz + m0[3];
        const float wy = m1[0] * px + m1[1] * py + m1[2] * pz + m1[3];
        const float wz = m2[0] * px + m2[1] * py + m2[2] * pz + m2[3];

        // Clip position r9
        float cx = wx, cy = wy, cz = wz;
        if (!no_model_mat) {
            cx = c206[0] * wx + c206[1] * wy + c206[2] * wz + c206[3];
            cy = c207[0] * wx + c207[1] * wy + c207[2] * wz + c207[3];
            cz = c208[0] * wx + c208[1] * wy + c208[2] * wz + c208[3];
        }
        const float opx = c0[0] * cx + c0[1] * cy + c0[2] * cz + c0[3];
        const float opy = c1[0] * cx + c1[1] * cy + c1[2] * cz + c1[3];
        const float opz = c2[0] * cx + c2[1] * cy + c2[2] * cz + c2[3];
        const float opw = c3[0] * cx + c3[1] * cy + c3[2] * cz + c3[3];

        // World normal r5.xyz & view vector r16.xyz
        const float wnx = m0[0] * nrm[0] + m0[1] * nrm[1] + m0[2] * nrm[2];
        const float wny = m1[0] * nrm[0] + m1[1] * nrm[1] + m1[2] * nrm[2];
        const float wnz = m2[0] * nrm[0] + m2[1] * nrm[1] + m2[2] * nrm[2];
        const float inv_wn = drsq(wnx * wnx + wny * wny + wnz * wnz);
        const float r5x = wnx * inv_wn, r5y = wny * inv_wn, r5z = wnz * inv_wn;

        const float vx = c196[0] - wx, vy = c196[1] - wy, vz = c196[2] - wz;
        const float inv_v = drsq(vx * vx + vy * vy + vz * vz);
        float r16x = vx * inv_v, r16y = vy * inv_v, r16z = vz * inv_v;

        // Ambient r12.xyz & fog r12.w
        float r12[4]{0.f, 0.f, 0.f, 1.f};
        if (has_hemi) {
            const float h = (-(r5x * c230[0] + r5y * c230[1] + r5z * c230[2])) * c254[2] + c254[2];
            r12[0] = (vcol[0] + c204[0]) * ((c232[0] - c231[0]) * h + c231[0]);
            r12[1] = (vcol[1] + c204[1]) * ((c232[1] - c231[1]) * h + c231[1]);
            r12[2] = (vcol[2] + c204[2]) * ((c232[2] - c231[2]) * h + c231[2]);
        }
        if (has_fog) {
            const float f0 = c255[3] - dsat(opz * c200[1] + c200[0]);
            const float f1 = c255[3] - dsat(wy * c201[1] + c201[0]);
            r12[3] = dmin(f0, f1);
        }

        // Rim / emissive r13.xyz
        float r13[3]{0.f, 0.f, 0.f};
        if (has_rim) {
            const float nv = std::fabs(r16x * r5x + r16y * r5y + r16z * r5z);
            const float rim = c234[1] * (c234[1] * c234[0] * (c255[3] - nv));
            r13[0] = rim * c233[0];
            r13[1] = rim * c233[1];
            r13[2] = rim * c233[2];
        }

        float o3[3]{0.f, 0.f, 0.f}, o4[3]{0.f, 0.f, 0.f};
        float o8[3]{0.f, 0.f, 0.f}, o9[3]{0.f, 0.f, 0.f};
        float o10[3]{0.f, 0.f, 0.f}, o11[3]{0.f, 0.f, 0.f};

        if (normal_map_branch) {
            const u32 off1 = vid * 2u;
            float tan_in[3], bin_in[3];
            unpack_s2_10_10_10(vf1.load(off1 + 0), tan_in);
            unpack_s2_10_10_10(vf1.load(off1 + 1), bin_in);
            const float tx = m0[0] * tan_in[0] + m0[1] * tan_in[1] + m0[2] * tan_in[2];
            const float ty = m1[0] * tan_in[0] + m1[1] * tan_in[1] + m1[2] * tan_in[2];
            const float tz = m2[0] * tan_in[0] + m2[1] * tan_in[1] + m2[2] * tan_in[2];
            const float bx = m0[0] * bin_in[0] + m0[1] * bin_in[1] + m0[2] * bin_in[2];
            const float by = m1[0] * bin_in[0] + m1[1] * bin_in[1] + m1[2] * bin_in[2];
            const float bz = m2[0] * bin_in[0] + m2[1] * bin_in[1] + m2[2] * bin_in[2];
            auto to_ts = [&](float vx_, float vy_, float vz_, float dst[3]) {
                const float ax = vx_*tx + vy_*ty + vz_*tz;
                const float ay = vx_*bx + vy_*by + vz_*bz;
                const float az = vx_*r5x + vy_*r5y + vz_*r5z;
                const float inv = drsq(ax*ax + ay*ay + az*az);
                dst[0] = ax * inv; dst[1] = ay * inv; dst[2] = az * inv;
            };
            if (nm_const_lights) {
                to_ts(-nm_l1[0], -nm_l1[1], -nm_l1[2], o3);
                to_ts(-nm_l2[0], -nm_l2[1], -nm_l2[2], o4);
                float v_ts[3];
                to_ts(r16x, r16y, r16z, v_ts);
                r16x = v_ts[0]; r16y = v_ts[1]; r16z = v_ts[2];
                for (int k = 0; k < 3; ++k) {
                    o8[k] = nm_o8[k]; o9[k] = nm_o9[k]; o10[k] = nm_o10[k]; o11[k] = nm_o11[k];
                }
            } else {
            // b0 == true: accumulate 2 dominant hemisphere lights + tangent-space transform
            float up_dir[3]{0.f, 0.f, 0.f}, dn_dir[3]{0.f, 0.f, 0.f};
            float up_w = 0.f, dn_w = 0.f;
            for (u32 it = 0; it < i0_count; ++it) {
                const int aL = int(i0_start + it * i0_step);
                const float* ld = vc.c(212 + aL);
                const float* lc = vc.c(216 + aL);
                const float lum = lc[0] * c255[0] + lc[1] * c255[1] + lc[2] * c255[2];
                const float s_up = ld[1] >= 0.f ? 1.f : 0.f;
                const float s_dn = (-ld[1]) >= 0.f ? 1.f : 0.f;
                const float up_only = dsat(s_up - s_dn);
                up_dir[0] += ld[0] * lum * up_only; up_dir[1] += ld[1] * lum * up_only; up_dir[2] += ld[2] * lum * up_only;
                dn_dir[0] += ld[0] * lum * s_dn;    dn_dir[1] += ld[1] * lum * s_dn;    dn_dir[2] += ld[2] * lum * s_dn;
                up_w += lum * up_only;
                dn_w += lum * s_dn;
            }
            for (u32 it = 0; it < i1_count; ++it) {
                const int aL = int(i1_start + it * i1_step);
                const float* lp = vc.c(224 + aL);
                const float* lc = vc.c(226 + aL);
                const float dx = wx - lp[0], dy = wy - lp[1], dz = wz - lp[2];
                const float d2 = dx * dx + dy * dy + dz * dz;
                const float inv_d = drsq(d2);
                const float dist = std::sqrt(d2);
                const float att = dsat(c255[3] - (dist - lc[3]) / (lp[3] - lc[3]));
                const float att2 = att * att;
                const float lum = (lc[0] * c255[0] + lc[1] * c255[1] + lc[2] * c255[2]) * att2;
                const float ndx = dx * inv_d, ndy = dy * inv_d, ndz = dz * inv_d;
                const float s_up = ndy >= 0.f ? 1.f : 0.f;
                const float s_dn = (-ndy) >= 0.f ? 1.f : 0.f;
                const float up_only = dsat(s_up - s_dn);
                up_dir[0] += ndx * lum * up_only; up_dir[1] += ndy * lum * up_only; up_dir[2] += ndz * lum * up_only;
                dn_dir[0] += ndx * lum * s_dn;    dn_dir[1] += ndy * lum * s_dn;    dn_dir[2] += ndz * lum * s_dn;
                up_w += lum * up_only;
                dn_w += lum * s_dn;
            }
            float l1[3]{up_dir[0] / up_w, up_dir[1] / up_w, up_dir[2] / up_w};
            float l2[3]{dn_dir[0] / dn_w, dn_dir[1] / dn_w, dn_dir[2] / dn_w};
            const float inv_l1 = drsq(l1[0]*l1[0] + l1[1]*l1[1] + l1[2]*l1[2]);
            const float inv_l2 = drsq(l2[0]*l2[0] + l2[1]*l2[1] + l2[2]*l2[2]);
            l1[0] *= inv_l1; l1[1] *= inv_l1; l1[2] *= inv_l1;
            l2[0] *= inv_l2; l2[1] *= inv_l2; l2[2] *= inv_l2;

            float d1[3]{0,0,0}, d2[3]{0,0,0}, s1[3]{0,0,0}, s2[3]{0,0,0};
            for (u32 it = 0; it < i0_count; ++it) {
                const int aL = int(i0_start + it * i0_step);
                const float* ld = vc.c(212 + aL);
                const float* lc = vc.c(216 + aL);
                const float* ls = vc.c(220 + aL);
                const float s_up = ld[1] >= 0.f ? 1.f : 0.f;
                const float s_dn = (-ld[1]) >= 0.f ? 1.f : 0.f;
                const float w1 = dmax(l1[0]*ld[0] + l1[1]*ld[1] + l1[2]*ld[2], c254[0]) * s_up;
                const float w2 = dmax(l2[0]*ld[0] + l2[1]*ld[1] + l2[2]*ld[2], c254[0]) * s_dn;
                for (int k = 0; k < 3; ++k) {
                    d1[k] += lc[k] * w1;
                    d2[k] += lc[k] * w2;
                    s1[k] += ls[k] * s_up;
                    s2[k] += ls[k] * s_dn;
                }
            }
            for (u32 it = 0; it < i1_count; ++it) {
                const int aL = int(i1_start + it * i1_step);
                const float* lp = vc.c(224 + aL);
                const float* lc = vc.c(226 + aL);
                const float* ls = vc.c(228 + aL);
                const float dx = wx - lp[0], dy = wy - lp[1], dz = wz - lp[2];
                const float d2len = dx*dx + dy*dy + dz*dz;
                const float inv_d = drsq(d2len);
                const float dist = std::sqrt(d2len);
                const float ndx = dx * inv_d, ndy = dy * inv_d, ndz = dz * inv_d;
                const float att = dsat(c255[3] - (dist - lc[3]) / (lp[3] - lc[3]));
                const float att2 = att * att;
                const float s_up = ndy >= 0.f ? 1.f : 0.f;
                const float s_dn = (-ndy) >= 0.f ? 1.f : 0.f;
                const float up_only = dsat(s_up - s_dn);
                const float w1 = dmax(ndx*l1[0] + ndy*l1[1] + ndz*l1[2], c254[0]);
                const float w2 = dmax(ndx*l2[0] + ndy*l2[1] + ndz*l2[2], c254[0]);
                for (int k = 0; k < 3; ++k) {
                    d1[k] += lc[k] * att2 * w1;
                    d2[k] += lc[k] * att2 * w2;
                    s1[k] += ls[k] * up_only * att2;
                    s2[k] += ls[k] * s_dn * att2;
                }
            }
            to_ts(-l1[0], -l1[1], -l1[2], o3);
            to_ts(-l2[0], -l2[1], -l2[2], o4);
            float v_ts[3];
            to_ts(r16x, r16y, r16z, v_ts);
            r16x = v_ts[0]; r16y = v_ts[1]; r16z = v_ts[2];
            for (int k = 0; k < 3; ++k) {
                o8[k]  = c203[k] * d1[k];
                o9[k]  = c203[k] * d2[k];
                o10[k] = c205[k] * s1[k];
                o11[k] = c205[k] * s2[k];
            }
            }
        } else {
            // b0 == false: direct per-vertex Blinn-Phong diffuse (o8) and specular (o10)
            float dif[3]{0.f, 0.f, 0.f}, spc[3]{0.f, 0.f, 0.f};
            for (u32 it = 0; it < i0_count; ++it) {
                const int aL = int(i0_start + it * i0_step);
                const float* ld = vc.c(212 + aL);
                const float* lc = vc.c(216 + aL);
                const float* ls = vc.c(220 + aL);
                const float ndl = dmax(-(r5x*ld[0] + r5y*ld[1] + r5z*ld[2]), c254[0]);
                dif[0] += lc[0] * ndl; dif[1] += lc[1] * ndl; dif[2] += lc[2] * ndl;
                if (has_spec && (ls[0] != 0.f || ls[1] != 0.f || ls[2] != 0.f)) {
                    const float hx = r16x - ld[0], hy = r16y - ld[1], hz = r16z - ld[2];
                    const float ndh = dmax((hx*r5x + hy*r5y + hz*r5z) * drsq(hx*hx + hy*hy + hz*hz), c254[0]);
                    if (ndh > 0.f) {
                        const float sp = std::exp2(std::log2(ndh) * c205[3]);
                        spc[0] += ls[0] * sp; spc[1] += ls[1] * sp; spc[2] += ls[2] * sp;
                    }
                }
            }
            for (u32 it = 0; it < i1_count; ++it) {
                const int aL = int(i1_start + it * i1_step);
                const float* lp = vc.c(224 + aL);
                const float* lc = vc.c(226 + aL);
                const float* ls = vc.c(228 + aL);
                const float dx = wx - lp[0], dy = wy - lp[1], dz = wz - lp[2];
                const float d2 = dx*dx + dy*dy + dz*dz;
                const float inv_d = drsq(d2);
                const float dist = std::sqrt(d2);
                const float ndx = dx * inv_d, ndy = dy * inv_d, ndz = dz * inv_d;
                const float att = dsat(c255[3] - (dist - lc[3]) / (lp[3] - lc[3]));
                const float att2 = att * att;
                const float ndl = dmax(-(ndx*r5x + ndy*r5y + ndz*r5z), c254[0]);
                const float d_w = att2 * ndl;
                dif[0] += lc[0] * d_w; dif[1] += lc[1] * d_w; dif[2] += lc[2] * d_w;
                if (has_spec && att2 > 0.f && (ls[0] != 0.f || ls[1] != 0.f || ls[2] != 0.f)) {
                    const float hx = r16x - ndx, hy = r16y - ndy, hz = r16z - ndz;
                    const float ndh = dmax((hx*r5x + hy*r5y + hz*r5z) * drsq(hx*hx + hy*hy + hz*hz), c254[0]);
                    if (ndh > 0.f) {
                        const float sp_w = std::exp2(std::log2(ndh) * c205[3]) * att2;
                        spc[0] += ls[0] * sp_w; spc[1] += ls[1] * sp_w; spc[2] += ls[2] * sp_w;
                    }
                }
            }
            for (int k = 0; k < 3; ++k) {
                o8[k]  = dif[k] * c203[k];
                o10[k] = spc[k] * c205[k];
            }
        }

        // Pack outputs: pack_mode==2 (tiny 4 vec4s=16 floats), pack_mode==1 (compact 7 vec4s=28 floats), or 0 (full 14 vec4s=56 floats).
        if (pack_mode == 2) {
            out[0] = opx; out[1] = opy; out[2] = opz; out[3] = opw;
            out[4] = u + c198[0]; out[5] = v + c198[1]; out[6] = vcol[3]; out[7] = r12[3];
            out[8]  = r12[0] + o8[0]; out[9]  = r12[1] + o8[1]; out[10] = r12[2] + o8[2]; out[11] = 0.f;
            out[12] = o10[0] + r13[0]; out[13] = o10[1] + r13[1]; out[14] = o10[2] + r13[2]; out[15] = 0.f;
            return;
        }
        if (pack_mode == 3) {
            // Compact normal-mapped uber (6 vec4s = 96 B/vert; GLSL VS computes euv from a_pos & uv1 from uv0 + u_uvoff!)
            out[0] = opx; out[1] = opy; out[2] = opz; out[3] = opw;
            out[4] = r16x; out[5] = r16y; out[6] = r16z; out[7] = vcol[3];
            out[8] = o3[0]; out[9] = o3[1]; out[10] = o3[2]; out[11] = r12[3];
            out[12] = o4[0]; out[13] = o4[1]; out[14] = o4[2]; out[15] = u + c198[0];
            out[16] = r12[0]; out[17] = r12[1]; out[18] = r12[2]; out[19] = v + c198[1];
            out[20] = r13[0]; out[21] = r13[1]; out[22] = r13[2]; out[23] = 0.f;
            return;
        }
        const float inv_w = 1.f / opw;
        const float euv_x = (opx * c254[2]) * inv_w + c254[2];
        const float euv_y = c255[3] - ((opy * c254[2]) * inv_w + c254[2]);
        if (pack_mode == 1) {
            out[0] = opx; out[1] = opy; out[2] = opz; out[3] = opw;
            out[4] = u + c198[0]; out[5] = v + c198[1]; out[6] = euv_x; out[7] = euv_y;
            out[8] = r5x; out[9] = r5y; out[10] = r5z; out[11] = vcol[3];
            out[12] = r12[0]; out[13] = r12[1]; out[14] = r12[2]; out[15] = r12[3];
            out[16] = o8[0];  out[17] = o8[1];  out[18] = o8[2];  out[19] = 0.f;
            out[20] = o10[0]; out[21] = o10[1]; out[22] = o10[2]; out[23] = 0.f;
            out[24] = r13[0]; out[25] = r13[1]; out[26] = r13[2]; out[27] = 0.f;
            return;
        }
        std::memset(out, 0, 56 * sizeof(float));
        out[0] = opx; out[1] = opy; out[2] = opz; out[3] = opw;
        // o0, o1
        out[4] = u + c198[0]; out[5] = v + c198[1];
        out[8] = u + c199[0]; out[9] = v + c199[1];
        // o2 = view (r16)
        out[12] = r16x; out[13] = r16y; out[14] = r16z;
        // o3, o4 = light dirs
        out[16] = o3[0]; out[17] = o3[1]; out[18] = o3[2];
        out[20] = o4[0]; out[21] = o4[1]; out[22] = o4[2];
        // o5 = screen-space env uv
        out[24] = euv_x; out[25] = euv_y;
        // o6 = world normal + vertex alpha
        out[28] = r5x; out[29] = r5y; out[30] = r5z; out[31] = vcol[3];
        // o7 = ambient + fog
        out[32] = r12[0]; out[33] = r12[1]; out[34] = r12[2]; out[35] = r12[3];
        // o8..o12
        out[36] = o8[0];  out[37] = o8[1];  out[38] = o8[2];
        out[40] = o9[0];  out[41] = o9[1];  out[42] = o9[2];
        out[44] = o10[0]; out[45] = o10[1]; out[46] = o10[2];
        out[48] = o11[0]; out[49] = o11[1]; out[50] = o11[2];
        out[52] = r13[0]; out[53] = r13[1]; out[54] = r13[2];
    }
};

// 4. vs=1639c29e6440a3d3 (Stage 1 environment/background shader, 52 ucode instrs, no skinning)
struct NativeVSEnv {
    VStream vf0, vf1;
    VSConsts vc;
    const float *c0, *c1, *c2, *c3, *c4, *c5, *c6, *c7, *c8, *c9, *c10, *c11, *c12, *c13, *c14, *c15, *c255;
    bool has_fog;

    bool init() {
        if (!vf0.init(0) || !vf1.init(1)) return false;
        vc.init();
        c0 = vc.c(0); c1 = vc.c(1); c2 = vc.c(2); c3 = vc.c(3);
        c4 = vc.c(4); c5 = vc.c(5); c6 = vc.c(6); c7 = vc.c(7);
        c8 = vc.c(8); c9 = vc.c(9); c10 = vc.c(10); c11 = vc.c(11);
        c12 = vc.c(12); c13 = vc.c(13); c14 = vc.c(14); c15 = vc.c(15);
        c255 = vc.c(255);
        has_fog = (c11[0] != 0.f);
        return true;
    }

    inline void eval_pos(u32 vid, float* out) const {
        const u32 off0 = vid * 8u;
        const float px = std::bit_cast<float>(vf0.load(off0 + 0));
        const float py = std::bit_cast<float>(vf0.load(off0 + 1));
        const float pz = std::bit_cast<float>(vf0.load(off0 + 2));
        const float wx = c4[0]*px + c4[1]*py + c4[2]*pz + c4[3];
        const float wy = c5[0]*px + c5[1]*py + c5[2]*pz + c5[3];
        const float wz = c6[0]*px + c6[1]*py + c6[2]*pz + c6[3];
        out[0] = c0[0]*wx + c0[1]*wy + c0[2]*wz + c0[3];
        out[1] = c1[0]*wx + c1[1]*wy + c1[2]*wz + c1[3];
        out[2] = c2[0]*wx + c2[1]*wy + c2[2]*wz + c2[3];
        out[3] = c3[0]*wx + c3[1]*wy + c3[2]*wz + c3[3];
    }

    inline void eval(u32 vid, float* out, int pack_mode = 0) const {
        const u32 off0 = vid * 8u;
        const float px = std::bit_cast<float>(vf0.load(off0 + 0));
        const float py = std::bit_cast<float>(vf0.load(off0 + 1));
        const float pz = std::bit_cast<float>(vf0.load(off0 + 2));
        float nrm[3];
        unpack_s2_10_10_10(vf0.load(off0 + 5), nrm);
        const u32 uv_raw = vf0.load(off0 + 7);
        // vfetch_mini r0._yx_: r0.y = comp1 (high16), r0.z = comp0 (low16)
        const float r0y = rex::xenos::HalfToFloat(u16(uv_raw >> 16));
        const float r0z = rex::xenos::HalfToFloat(u16(uv_raw & 0xffffu));

        const u32 off1 = vid * 2u;
        float tan_in[3], bin_in[3];
        unpack_s2_10_10_10(vf1.load(off1 + 0), tan_in);
        unpack_s2_10_10_10(vf1.load(off1 + 1), bin_in);

        // World pos (wx, wy, wz) = c4..c6 * pos
        const float wx = c4[0]*px + c4[1]*py + c4[2]*pz + c4[3];
        const float wy = c5[0]*px + c5[1]*py + c5[2]*pz + c5[3];
        const float wz = c6[0]*px + c6[1]*py + c6[2]*pz + c6[3];

        // World normal, binormal, tangent
        const float wnx = c4[0]*nrm[0] + c4[1]*nrm[1] + c4[2]*nrm[2];
        const float wny = c5[0]*nrm[0] + c5[1]*nrm[1] + c5[2]*nrm[2];
        const float wnz = c6[0]*nrm[0] + c6[1]*nrm[1] + c6[2]*nrm[2];

        const float wbx = c4[0]*bin_in[0] + c4[1]*bin_in[1] + c4[2]*bin_in[2];
        const float wby = c5[0]*bin_in[0] + c5[1]*bin_in[1] + c5[2]*bin_in[2];
        const float wbz = c6[0]*bin_in[0] + c6[1]*bin_in[1] + c6[2]*bin_in[2];

        const float wtx = c4[0]*tan_in[0] + c4[1]*tan_in[1] + c4[2]*tan_in[2];
        const float wty = c5[0]*tan_in[0] + c5[1]*tan_in[1] + c5[2]*tan_in[2];
        const float wtz = c6[0]*tan_in[0] + c6[1]*tan_in[1] + c6[2]*tan_in[2];

        // View-space tangent (r5), binormal (r6), normal (r2) via c12..c14
        const float vtx = c12[0]*wtx + c12[1]*wty + c12[2]*wtz;
        const float vty = c13[0]*wtx + c13[1]*wty + c13[2]*wtz;
        const float vtz = c14[0]*wtx + c14[1]*wty + c14[2]*wtz;

        const float vbx = c12[0]*wbx + c12[1]*wby + c12[2]*wbz;
        const float vby = c13[0]*wbx + c13[1]*wby + c13[2]*wbz;
        const float vbz = c14[0]*wbx + c14[1]*wby + c14[2]*wbz;

        const float vnx = c12[0]*wnx + c12[1]*wny + c12[2]*wnz;
        const float vny = c13[0]*wnx + c13[1]*wny + c13[2]*wnz;
        const float vnz = c14[0]*wnx + c14[1]*wny + c14[2]*wnz;

        // Clip position oPos = c0..c3 * (wx, wy, wz, 1)
        const float opx = c0[0]*wx + c0[1]*wy + c0[2]*wz + c0[3];
        const float opy = c1[0]*wx + c1[1]*wy + c1[2]*wz + c1[3];
        const float opz = c2[0]*wx + c2[1]*wy + c2[2]*wz + c2[3];
        const float opw = c3[0]*wx + c3[1]*wy + c3[2]*wz + c3[3];

        // View-space eye vector r1.xyz = c7.xyz - (c12..c14 * world_pos)
        const float ex = c7[0] - (c12[0]*wx + c12[1]*wy + c12[2]*wz + c12[3]);
        const float ey = c7[1] - (c13[0]*wx + c13[1]*wy + c13[2]*wz + c13[3]);
        const float ez = c7[2] - (c14[0]*wx + c14[1]*wy + c14[2]*wz + c14[3]);

        // Tangent-space eye vector: r2.x = dot(B, E), r2.y = dot(T, E), r2.z = dot(N, E) -> o4.xyz = r2.yxz = (T.E, B.E, N.E)
        const float te = vtx*ex + vty*ey + vtz*ez;
        const float be = vbx*ex + vby*ey + vbz*ez;
        const float ne = vnx*ex + vny*ey + vnz*ez;

        const float r4x = c8[1] + r0z;
        const float r4y = c8[0] + r0y;
        const float r4z = r0z * c255[2];
        const float r4w = r0y * c255[2];

        const float r1x = te * c15[1] + r4y;
        const float r1y = be * c15[1] + r4x;
        const float r1z = c8[1] * c255[3] + r0z;
        const float r1w = r0y + r0y;

        const float o0x = te * c15[0] + r4y + c8[0];
        const float o0y = be * c15[0] + r4x + c8[1];
        const float o2x = r4w + c8[0];
        const float o2y = r4z + c8[1];

        float fog = 1.f;
        if (has_fog) {
            const float f0 = c255[1] - dsat(opz * c9[1] + c9[0]);
            const float f1 = c255[1] - dsat(wy * c10[1] + c10[0]);
            fog = dmin(f0, f1);
        }

        if (pack_mode == 1) {
            // Compact 4 vec4s = 16 floats
            out[0] = opx; out[1] = opy; out[2] = opz; out[3] = opw;
            out[4] = o0x; out[5] = o0y; out[6] = r1x; out[7] = r1y;
            out[8] = o2x; out[9] = o2y; out[10] = r1z; out[11] = r1w;
            out[12] = te; out[13] = be; out[14] = ne; out[15] = fog;
            return;
        }
        // Pack pos + o0..o5 (7 * 4 = 28 floats)
        std::memset(out, 0, 28 * sizeof(float));
        out[0] = opx; out[1] = opy; out[2] = opz; out[3] = opw;
        out[4] = o0x; out[5] = o0y;
        out[8] = r1x; out[9] = r1y;
        out[12] = o2x; out[13] = o2y;
        out[16] = r1z; out[17] = r1w;
        out[20] = te;  out[21] = be; out[22] = ne;
        out[27] = fog;
    }
};

// 5. vs=2cfee0e29cc382f0 (Stage 1 ocean / water reflection shader, 51 ucode instrs, no skinning)
struct NativeVSCity1 {
    VStream vf0;
    VSConsts vc;
    const float *c0, *c1, *c2, *c3, *c4, *c5, *c6, *c8, *c9, *c10, *c11, *c12, *c13, *c14;
    float t_axis[3], b_axis[3], n_axis[3];

    bool init() {
        if (!vf0.init(0)) return false;
        vc.init();
        c0 = vc.c(0); c1 = vc.c(1); c2 = vc.c(2); c3 = vc.c(3);
        c4 = vc.c(4); c5 = vc.c(5); c6 = vc.c(6);
        c8 = vc.c(8); c9 = vc.c(9); c10 = vc.c(10);
        c11 = vc.c(11); c12 = vc.c(12); c13 = vc.c(13); c14 = vc.c(14);
        // Normalized columns of M_world (col0 = T, col2 = B, col1 = N), matching instrs 28-46.
        const float tx = c4[0], ty = c5[0], tz = c6[0];
        const float it = 1.f / std::sqrt(std::max(tx * tx + ty * ty + tz * tz, 1e-12f));
        t_axis[0] = tx * it; t_axis[1] = ty * it; t_axis[2] = tz * it;
        const float bx = c4[2], by = c5[2], bz = c6[2];
        const float ib = 1.f / std::sqrt(std::max(bx * bx + by * by + bz * bz, 1e-12f));
        b_axis[0] = bx * ib; b_axis[1] = by * ib; b_axis[2] = bz * ib;
        const float nx = c4[1], ny = c5[1], nz = c6[1];
        const float in = 1.f / std::sqrt(std::max(nx * nx + ny * ny + nz * nz, 1e-12f));
        n_axis[0] = nx * in; n_axis[1] = ny * in; n_axis[2] = nz * in;
        return true;
    }

    // Outputs 4 vec4s (a_pos, a_uv01, a_view, a_refl) for prog_water (1:1 with vs_2cfee0e29cc382f0).
    inline void eval(u32 vid, float* out) const {
        const u32 off = vid * 8u;
        u32 rw0, rw1, rw2, rw6;
        if (vf0.is_bswap32 && off + 7u <= vf0.size_words) {
            const u32* p = vf0.base_words + off;
            rw0 = __builtin_bswap32(p[0]); rw1 = __builtin_bswap32(p[1]); rw2 = __builtin_bswap32(p[2]);
            rw6 = __builtin_bswap32(p[6]);
        } else {
            rw0 = vf0.load(off + 0); rw1 = vf0.load(off + 1); rw2 = vf0.load(off + 2);
            rw6 = vf0.load(off + 6);
        }
        const float px = std::bit_cast<float>(rw0);
        const float py = std::bit_cast<float>(rw1);
        const float pz = std::bit_cast<float>(rw2);
        const float wx = c4[0] * px + c4[1] * py + c4[2] * pz + c4[3];
        const float wy = c5[0] * px + c5[1] * py + c5[2] * pz + c5[3];
        const float wz = c6[0] * px + c6[1] * py + c6[2] * pz + c6[3];
        const float cx = c0[0] * wx + c0[1] * wy + c0[2] * wz + c0[3];
        const float cy = c1[0] * wx + c1[1] * wy + c1[2] * wz + c1[3];
        const float cz = c2[0] * wx + c2[1] * wy + c2[2] * wz + c2[3];
        const float cw = c3[0] * wx + c3[1] * wy + c3[2] * wz + c3[3];
        // a_pos
        out[0] = cx; out[1] = cy; out[2] = cz; out[3] = cw;
        // a_uv01: o0.xy (normal map 1) and o1.xy (normal map 2)
        out[4] = wx * c14[2] + c10[0];
        out[5] = wz * c14[2] + c10[1];
        out[6] = wx * c14[3] + c9[0];
        out[7] = wz * c14[3] + c9[1];
        // a_view: o2.xyz (tangent-space view dir) and o4.w (fog factor)
        const float vx = c8[0] - wx, vy = c8[1] - wy, vz = c8[2] - wz;
        const float iv = 1.f / std::sqrt(std::max(vx * vx + vy * vy + vz * vz, 1e-12f));
        const float nvx = vx * iv, nvy = vy * iv, nvz = vz * iv;
        out[8]  = nvx * t_axis[0] + nvy * t_axis[1] + nvz * t_axis[2];
        out[9]  = nvx * b_axis[0] + nvy * b_axis[1] + nvz * b_axis[2];
        out[10] = nvx * n_axis[0] + nvy * n_axis[1] + nvz * n_axis[2];
        float fog = 1.f;
        if (c13[0] != 0.f) {
            const float f0 = 1.f - dsat(cz * c11[1] + c11[0]);
            const float f1 = 1.f - dsat(wy * c12[1] + c12[0]);
            fog = f0 < f1 ? f0 : f1;
        }
        out[11] = fog;
        // a_refl: o3.xy (D3D screen-space reflection UV), o6.w (vertex alpha)
        const float icw = std::fabs(cw) > 1e-6f ? (1.f / cw) : 0.f;
        out[12] = (cx * 0.5f) * icw + 0.5f;
        out[13] = 1.f - ((cy * 0.5f) * icw + 0.5f);
        float col[4];
        unpack_u8_8_8_8_norm_bgra(rw6, col);
        out[14] = col[3];
        out[15] = 1.f;
    }
};

// 6. vs=b94771958ceb468f (Stage 1 parallax cloud/sky/building shader, 60 ucode instrs, no skinning)
struct NativeVSCity2 {
    VStream vf0, vf1;
    VSConsts vc;
    const float *c0, *c1, *c2, *c3, *c4, *c5, *c6, *c7, *c8, *c9, *c10, *c11, *c12, *c13, *c14, *c15, *c255;

    bool init() {
        if (!vf0.init(0) || !vf1.init(1)) return false;
        vc.init();
        c0 = vc.c(0); c1 = vc.c(1); c2 = vc.c(2); c3 = vc.c(3);
        c4 = vc.c(4); c5 = vc.c(5); c6 = vc.c(6); c7 = vc.c(7);
        c8 = vc.c(8); c9 = vc.c(9); c10 = vc.c(10); c11 = vc.c(11);
        c12 = vc.c(12); c13 = vc.c(13); c14 = vc.c(14); c15 = vc.c(15);
        c255 = vc.c(255);
        return true;
    }

    // Outputs 4 vec4s (a_pos, a_uv01, a_uv34, a_fog) for prog_parallax (exact 1:1 with vs_b94771958ceb468f).
    inline void eval(u32 vid, float* out) const {
        const u32 off0 = vid * 8u;
        u32 rw0, rw1, rw2, rw7;
        if (vf0.is_bswap32 && off0 + 8u <= vf0.size_words) {
            const u32* p = vf0.base_words + off0;
            rw0 = __builtin_bswap32(p[0]); rw1 = __builtin_bswap32(p[1]); rw2 = __builtin_bswap32(p[2]);
            rw7 = __builtin_bswap32(p[7]);
        } else {
            rw0 = vf0.load(off0 + 0); rw1 = vf0.load(off0 + 1); rw2 = vf0.load(off0 + 2);
            rw7 = vf0.load(off0 + 7);
        }
        const float px = std::bit_cast<float>(rw0);
        const float py = std::bit_cast<float>(rw1);
        const float pz = std::bit_cast<float>(rw2);
        const float wx = c4[0] * px + c4[1] * py + c4[2] * pz + c4[3];
        const float wy = c5[0] * px + c5[1] * py + c5[2] * pz + c5[3];
        const float wz = c6[0] * px + c6[1] * py + c6[2] * pz + c6[3];
        const float cx = c0[0] * wx + c0[1] * wy + c0[2] * wz + c0[3];
        const float cy = c1[0] * wx + c1[1] * wy + c1[2] * wz + c1[3];
        const float cz = c2[0] * wx + c2[1] * wy + c2[2] * wz + c2[3];
        const float cw = c3[0] * wx + c3[1] * wy + c3[2] * wz + c3[3];
        out[0] = cx; out[1] = cy; out[2] = cz; out[3] = cw;

        const float u = rex::xenos::HalfToFloat(u16(rw7 >> 16));
        const float v = rex::xenos::HalfToFloat(u16(rw7 & 0xffffu));
        float tan_in[3], bin_in[3];
        const u32 off1 = vid * 2u;
        unpack_s2_10_10_10(vf1.load(off1 + 0), tan_in);
        unpack_s2_10_10_10(vf1.load(off1 + 1), bin_in);

        auto xform_dir = [&](const float d[3], float o[3]) {
            const float ax = c4[0] * d[0] + c4[1] * d[1] + c4[2] * d[2];
            const float ay = c5[0] * d[0] + c5[1] * d[1] + c5[2] * d[2];
            const float az = c6[0] * d[0] + c6[1] * d[1] + c6[2] * d[2];
            o[0] = c12[0] * ax + c12[1] * ay + c12[2] * az;
            o[1] = c13[0] * ax + c13[1] * ay + c13[2] * az;
            o[2] = c14[0] * ax + c14[1] * ay + c14[2] * az;
        };
        float vt[3], vb[3];
        xform_dir(tan_in, vt);
        xform_dir(bin_in, vb);
        const float vx = c7[0] - (c12[0] * wx + c12[1] * wy + c12[2] * wz + c12[3]);
        const float vy = c7[1] - (c13[0] * wx + c13[1] * wy + c13[2] * wz + c13[3]);
        const float vz = c7[2] - (c14[0] * wx + c14[1] * wy + c14[2] * wz + c14[3]);
        const float ts_x = vb[0] * vx + vb[1] * vy + vb[2] * vz;
        const float ts_y = vt[0] * vx + vt[1] * vy + vt[2] * vz;
        const float bu = u + c8[0], bv = v + c8[1];
        // a_uv01: o0.xy, o1.xy
        out[4] = ts_y * c15[0] + bu + c8[0];
        out[5] = ts_x * c15[0] + bv + c8[1];
        out[6] = ts_y * c15[1] + bu;
        out[7] = ts_x * c15[1] + bv;
        // a_uv34: o3.xy, o4.xy
        out[8]  = v + c8[1] * c255[2];
        out[9]  = u + u;
        out[10] = ts_y;
        out[11] = ts_x;
        // a_fog: o5.w
        float fog = 1.f;
        if (c11[0] != 0.f) {
            const float f0 = 1.f - dsat(cz * c9[1] + c9[0]);
            const float f1 = 1.f - dsat(wy * c10[1] + c10[0]);
            fog = f0 < f1 ? f0 : f1;
        }
        out[12] = 0.f; out[13] = 0.f; out[14] = 0.f; out[15] = fog;
    }
};

// 7. vs=59dc7cd9c0bf8d9f (Stage 1+ projectiles / bullets / beams, 9 ucode instrs, stride=7)
struct NativeVS59dc {
    VStream vf0;
    VSConsts vc;
    const float *c0, *c1, *c2, *c3, *c4;

    bool init() {
        if (!vf0.init(0)) return false;
        vc.init();
        c0 = vc.c(0); c1 = vc.c(1); c2 = vc.c(2); c3 = vc.c(3); c4 = vc.c(4);
        return true;
    }

    inline void eval_pos(u32 vid, float* out_pos) const {
        const u32 off = vid * 7u;
        const float px = std::bit_cast<float>(vf0.load(off + 0));
        const float py = std::bit_cast<float>(vf0.load(off + 1));
        const float pz = std::bit_cast<float>(vf0.load(off + 2));
        const float pw = std::bit_cast<float>(vf0.load(off + 3));
        out_pos[0] = c0[0] * px + c0[1] * py + c0[2] * pz + c0[3] * pw;
        out_pos[1] = c1[0] * px + c1[1] * py + c1[2] * pz + c1[3] * pw;
        out_pos[2] = c2[0] * px + c2[1] * py + c2[2] * pz + c2[3] * pw;
        out_pos[3] = c3[0] * px + c3[1] * py + c3[2] * pz + c3[3] * pw;
    }

    inline void eval(u32 vid, float* out) const {
        const u32 off = vid * 7u;
        const float px = std::bit_cast<float>(vf0.load(off + 0));
        const float py = std::bit_cast<float>(vf0.load(off + 1));
        const float pz = std::bit_cast<float>(vf0.load(off + 2));
        const float pw = std::bit_cast<float>(vf0.load(off + 3));
        out[0] = c0[0] * px + c0[1] * py + c0[2] * pz + c0[3] * pw;
        out[1] = c1[0] * px + c1[1] * py + c1[2] * pz + c1[3] * pw;
        out[2] = c2[0] * px + c2[1] * py + c2[2] * pz + c2[3] * pw;
        out[3] = c3[0] * px + c3[1] * py + c3[2] * pz + c3[3] * pw;
        const float u = std::bit_cast<float>(vf0.load(off + 5));
        const float v = std::bit_cast<float>(vf0.load(off + 6));
        out[4] = u + c4[0]; out[5] = v + c4[1]; out[6] = 0.f; out[7] = 0.f;
        unpack_u8_8_8_8_norm_bgra(vf0.load(off + 4), out + 8);
    }
};

} // namespace gnm_vs
