// Lightweight L3+R3 (X+M on keyboard) live debug & performance HUD overlay.
// Rendered directly to FBO 0 via prog_sprite with a built-in 5x7 bitmap font (zero external assets).
namespace debug_menu_ui {

static GLuint font_tex = 0;

static constexpr u8 kGlyph5x7[64][7] = {
    // 0x20 ' ' .. 0x2F '/'
    {0,0,0,0,0,0,0},                         // ' '
    {4,4,4,4,4,0,4},                         // '!'
    {10,10,0,0,0,0,0},                       // '"'
    {10,31,10,10,31,10,0},                   // '#'
    {4,15,20,14,5,30,4},                     // '$'
    {24,25,2,4,8,19,3},                      // '%'
    {12,18,20,8,21,18,13},                   // '&'
    {4,4,0,0,0,0,0},                         // '''
    {2,4,8,8,8,4,2},                         // '('
    {8,4,2,2,2,4,8},                         // ')'
    {0,4,21,14,21,4,0},                      // '*'
    {0,4,4,31,4,4,0},                        // '+'
    {0,0,0,0,4,4,8},                         // ','
    {0,0,0,31,0,0,0},                        // '-'
    {0,0,0,0,0,12,12},                       // '.'
    {0,1,2,4,8,16,0},                        // '/'
    // 0x30 '0' .. 0x3F '?'
    {14,17,19,21,25,17,14},                  // '0'
    {4,12,4,4,4,4,14},                       // '1'
    {14,17,1,6,8,16,31},                     // '2'
    {14,17,1,6,1,17,14},                     // '3'
    {2,6,10,18,31,2,2},                      // '4'
    {31,16,30,1,1,17,14},                    // '5'
    {6,8,16,30,17,17,14},                    // '6'
    {31,1,2,4,8,8,8},                        // '7'
    {14,17,17,14,17,17,14},                  // '8'
    {14,17,17,15,1,2,12},                    // '9'
    {0,12,12,0,12,12,0},                     // ':'
    {0,4,4,0,4,4,8},                         // ';'
    {2,4,8,16,8,4,2},                        // '<'
    {0,0,31,0,31,0,0},                       // '='
    {8,4,2,1,2,4,8},                         // '>'
    {14,17,1,2,4,0,4},                       // '?'
    // 0x40 '@' .. 0x4F 'O'
    {14,17,23,21,23,16,14},                  // '@'
    {14,17,17,31,17,17,17},                  // 'A'
    {30,17,17,30,17,17,30},                  // 'B'
    {14,17,16,16,16,17,14},                  // 'C'
    {30,17,17,17,17,17,30},                  // 'D'
    {31,16,16,30,16,16,31},                  // 'E'
    {31,16,16,30,16,16,16},                  // 'F'
    {14,17,16,23,17,17,15},                  // 'G'
    {17,17,17,31,17,17,17},                  // 'H'
    {14,4,4,4,4,4,14},                       // 'I'
    {7,2,2,2,2,18,12},                       // 'J'
    {17,18,20,24,20,18,17},                  // 'K'
    {16,16,16,16,16,16,31},                  // 'L'
    {17,27,21,21,17,17,17},                  // 'M'
    {17,25,21,19,17,17,17},                  // 'N'
    {14,17,17,17,17,17,14},                  // 'O'
    // 0x50 'P' .. 0x5F '_'
    {30,17,17,30,16,16,16},                  // 'P'
    {14,17,17,17,21,18,13},                  // 'Q'
    {30,17,17,30,20,18,17},                  // 'R'
    {15,16,16,14,1,1,30},                    // 'S'
    {31,4,4,4,4,4,4},                        // 'T'
    {17,17,17,17,17,17,14},                  // 'U'
    {17,17,17,17,17,10,4},                   // 'V'
    {17,17,17,21,21,27,17},                  // 'W'
    {17,17,10,4,10,17,17},                   // 'X'
    {17,17,10,4,4,4,4},                      // 'Y'
    {31,1,2,4,8,16,31},                      // 'Z'
    {14,8,8,8,8,8,14},                       // '['
    {0,16,8,4,2,1,0},                        // '\\'
    {14,2,2,2,2,2,14},                       // ']'
    {4,10,17,0,0,0,0},                       // '^'
    {0,0,0,0,0,0,31},                        // '_'
};

static void ensure_font_tex() {
    if (font_tex) return;
    // 16x4 grid of 8x8 cells = 128x32 RGBA texture. Cell 0 (space) has solid white at top-left pixel (0,0) for solid rects.
    static u32 pixels[128 * 32];
    std::memset(pixels, 0, sizeof(pixels));
    pixels[0] = 0xffffffffu; // UV (0.5/128, 0.5/32) = solid white texel for background panels!
    for (unsigned g = 1; g < 64; ++g) {
        const unsigned gx = (g & 15u) * 8u;
        const unsigned gy = (g >> 4) * 8u;
        for (unsigned r = 0; r < 7; ++r) {
            const u8 bits = kGlyph5x7[g][r];
            for (unsigned c = 0; c < 5; ++c) {
                if (bits & (16u >> c))
                    pixels[(gy + r) * 128u + (gx + c + 1u)] = 0xffffffffu;
            }
        }
    }
    glGenTextures(1, &font_tex);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, font_tex);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, 128, 32, 0, GL_RGBA, GL_UNSIGNED_BYTE, pixels);
}

struct QuadBuilder {
    static constexpr unsigned kMaxQuads = 512;
    float vtx[kMaxQuads * 4 * 8];
    u16 idx[kMaxQuads * 6];
    unsigned nq = 0;

    void quad(float x0, float y0, float x1, float y1,
              float u0, float v0, float u1, float v1,
              float r, float g, float b, float a) {
        if (nq >= kMaxQuads) return;
        const u16 vb = u16(nq * 4u);
        float* d = vtx + nq * 32u;
        d[0]=x0; d[1]=y0; d[2]=r; d[3]=g; d[4]=b; d[5]=a; d[6]=u0; d[7]=v0;
        d[8]=x1; d[9]=y0; d[10]=r; d[11]=g; d[12]=b; d[13]=a; d[14]=u1; d[15]=v0;
        d[16]=x1; d[17]=y1; d[18]=r; d[19]=g; d[20]=b; d[21]=a; d[22]=u1; d[23]=v1;
        d[24]=x0; d[25]=y1; d[26]=r; d[27]=g; d[28]=b; d[29]=a; d[30]=u0; d[31]=v1;
        u16* ix = idx + nq * 6u;
        ix[0]=vb+0; ix[1]=vb+1; ix[2]=vb+2;
        ix[3]=vb+0; ix[4]=vb+2; ix[5]=vb+3;
        ++nq;
    }

    void rect(float x0, float y0, float x1, float y1, float r, float g, float b, float a) {
        quad(x0, y0, x1, y1, 0.5f / 128.f, 0.5f / 32.f, 0.5f / 128.f, 0.5f / 32.f, r, g, b, a);
    }

    void text(float x, float y, float scale, const char* s, float r, float g, float b, float a = 1.f) {
        for (; *s; ++s, x += 6.f * scale) {
            unsigned ch = static_cast<unsigned char>(*s);
            if (ch >= 'a' && ch <= 'z') ch -= 32u;
            if (ch <= 0x20 || ch >= 0x60) continue;
            const unsigned gi = ch - 0x20u;
            const float u0 = float((gi & 15u) * 8u + 1u) / 128.f;
            const float u1 = float((gi & 15u) * 8u + 6u) / 128.f;
            const float v0 = float((gi >> 4) * 8u) / 32.f;
            const float v1 = float((gi >> 4) * 8u + 7u) / 32.f;
            quad(x, y, x + 5.f * scale, y + 7.f * scale, u0, v0, u1, v1, r, g, b, a);
        }
    }
};

static void render_overlay(GLuint prog_sprite, GLint u_sprite_alpha, GLuint sprite_vbo, GLuint sprite_ibo) {
    const bool is_open = ::debug_menu::open.load(std::memory_order_relaxed);
    const bool fps_on = ::debug_menu::show_fps.load(std::memory_order_relaxed);
    if (!is_open && !fps_on) return;

    ensure_font_tex();
    static QuadBuilder qb{};
    qb.nq = 0;

    const unsigned fps10 = ::debug_menu::last_fps_x10.load(std::memory_order_relaxed);
    const unsigned gl10 = ::debug_menu::last_gl_x10.load(std::memory_order_relaxed);
    const unsigned drw = ::debug_menu::last_draws.load(std::memory_order_relaxed);
    const int ds = ::debug_menu::dev_shield.load(std::memory_order_relaxed);

    if (fps_on) {
        char buf[80];
        if (ds > 0) {
            std::snprintf(buf, sizeof(buf), "[SHIELD:%s] %u.%u FPS  MAX %uMS  GL %u.%uMS  DRW %u",
                          ds == 2 ? "NOHIT" : "NODEATH",
                          fps10 / 10u, fps10 % 10u, present_timing.worst_ms, gl10 / 10u, gl10 % 10u, drw);
        } else {
            std::snprintf(buf, sizeof(buf), "%u.%u FPS  MAX %uMS  GL %u.%uMS  DRW %u",
                          fps10 / 10u, fps10 % 10u, present_timing.worst_ms, gl10 / 10u, gl10 % 10u, drw);
        }
        const float w = float(std::strlen(buf)) * 12.f + 16.f;
        qb.rect(1268.f - w, 10.f, 1268.f, 34.f, 0.f, 0.f, 0.f, 0.65f);
        const float fr = fps10 >= 550u ? 0.3f : 1.f;
        const float fg = fps10 >= 550u ? 1.f  : fps10 >= 300u ? 0.85f : 0.3f;
        const float fb = fps10 >= 550u ? 0.4f : 0.2f;
        qb.text(1268.f - w + 8.f, 15.f, 2.f, buf, fr, fg, fb, 1.f);
    }

    if (is_open) {
        const int cur = ::debug_menu::cursor.load(std::memory_order_relaxed);
        const int st = ::debug_menu::stage_select.load(std::memory_order_relaxed);
        const int ps = ::debug_menu::power_shot.load(std::memory_order_relaxed);
        const bool kd = ::debug_menu::konami_debug.load(std::memory_order_relaxed);
        const int rm = ::debug_menu::refl_mode.load(std::memory_order_relaxed);
        const bool qnd = ::debug_menu::quad_no_depth.load(std::memory_order_relaxed);
        const char* ds_str = ds == 0 ? "OFF" : ds == 1 ? "NO DEATH" : "NO HIT";
        static constexpr const char* kStageNames[12]{
            "OFF", "STAGE 1", "STAGE 2", "STAGE 3", "STAGE 4", "STAGE 5",
            "STAGE 6", "STAGE 7", "STAGE 8", "EX 1", "EX 2", "EX 3"
        };
        const char* st_str = kStageNames[(st >= 0 && st < 12) ? st : 0];
        const char* rm_str = rm == 0 ? "60HZ" : rm == 1 ? "30HZ" : rm == 2 ? "15HZ" : "OFF";

        qb.rect(24.f, 24.f, 560.f, 380.f, 0.04f, 0.06f, 0.12f, 0.88f);
        qb.rect(24.f, 24.f, 560.f, 52.f, 0.12f, 0.25f, 0.48f, 0.94f);
        qb.text(36.f, 31.f, 2.f, "OTOMEDIUS DEBUG MENU (L3+R3)", 1.f, 1.f, 1.f, 1.f);

        char lines[::debug_menu::kNumItems][64];
        std::snprintf(lines[0], sizeof(lines[0]), "DEV-SHIELD   : %s", ds_str);
        std::snprintf(lines[1], sizeof(lines[1]), "STAGE SELECT : %s", st_str);
        std::snprintf(lines[2], sizeof(lines[2]), "POWER SHOT   : LV%d", ps);
        std::snprintf(lines[3], sizeof(lines[3]), "DEBUG MODE   : %s", kd ? "ON" : "OFF");
        std::snprintf(lines[4], sizeof(lines[4]), "WATER REFL   : %s", rm_str);
        std::snprintf(lines[5], sizeof(lines[5]), "BULLET DEPTH : %s", qnd ? "NO DEPTH" : "NORMAL");
        std::snprintf(lines[6], sizeof(lines[6]), "FPS COUNTER  : %s", fps_on ? "ON" : "OFF");
        std::snprintf(lines[7], sizeof(lines[7]), "SCENE RES    : %s",
                      ::debug_menu::scene_540p.load(std::memory_order_relaxed) ? "540P" : "720P");
        std::snprintf(lines[8], sizeof(lines[8]), "SMALL MESH   : %s",
                      ::debug_menu::cache_small_meshes.load(std::memory_order_relaxed) ? "GPU CACHE" : "BATCH");
        std::snprintf(lines[9], sizeof(lines[9]), "CLOSE MENU");

        for (int i = 0; i < ::debug_menu::kNumItems; ++i) {
            const float y = 66.f + float(i) * 28.f;
            if (i == cur) {
                qb.rect(32.f, y - 3.f, 552.f, y + 19.f, 0.22f, 0.38f, 0.65f, 0.85f);
                qb.text(38.f, y, 2.f, ">", 1.f, 0.92f, 0.3f, 1.f);
            }
            const float r = (i == cur) ? 1.f : 0.85f;
            const float g = (i == cur) ? 0.95f : 0.9f;
            const float b = (i == cur) ? 0.4f : 0.95f;
            qb.text(56.f, y, 2.f, lines[i], r, g, b, 1.f);
        }
        qb.text(36.f, 352.f, 2.f, "DPAD/STICK:MOVE  L/R/A:SET  B:EXIT", 0.6f, 0.75f, 0.9f, 1.f);
    }

    if (!qb.nq) return;
    int gw = 1280, gh = 720;
    cordial_gl_geometry(&gw, &gh);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, gw, gh);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDepthMask(GL_FALSE);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glEnable(GL_BLEND);
    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
    glUseProgram(prog_sprite);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, font_tex);
    static constexpr float kAlpha[4]{0.f, 0.f, 1.f, 0.f};
    glUniform4fv(u_sprite_alpha, 1, kAlpha);
    glBindBuffer(GL_ARRAY_BUFFER, sprite_vbo);
    glBufferSubData(GL_ARRAY_BUFFER, 0, GLsizeiptr(qb.nq * 4u * 8u * sizeof(float)), qb.vtx);
    glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, sprite_ibo);
    glBufferSubData(GL_ELEMENT_ARRAY_BUFFER, 0, GLsizeiptr(qb.nq * 6u * sizeof(u16)), qb.idx);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 32, reinterpret_cast<const void*>(0));
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 4, GL_FLOAT, GL_FALSE, 32, reinterpret_cast<const void*>(8));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 2, GL_FLOAT, GL_FALSE, 32, reinterpret_cast<const void*>(24));
    for (unsigned a = 3; a < 14; ++a) glDisableVertexAttribArray(a);
    glDrawElements(GL_TRIANGLES, GLsizei(qb.nq * 6u), GL_UNSIGNED_SHORT, nullptr);
}

} // namespace debug_menu_ui
