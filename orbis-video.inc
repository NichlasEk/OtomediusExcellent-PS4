#ifdef OTOMEDIUS_GNM
#include <GLES2/gl2.h>
#include "gl_bridge.h"
namespace gnm_scene {
extern bool scene_drawn_this_frame;
extern bool refl_drawn_this_frame;
extern bool refl_resolved_this_frame;
extern bool presenting_on_gpu;
extern u32 scene_resolved_addr;
extern u32 refl_resolved_addr;
extern float scene_clear_rgb[3];
extern float refl_clear_rgb[3];
void flush_refl_if_active();
void flush_before_present();
void end_frame();
bool prof_is_enabled();
void prof_record_swap(u64 start, u64 end, unsigned frame);
void prof_add_idle_us(u64 us);
void prof_add_irq_us(u64 us);
void prof_add_sleep_us(u64 us);
} // namespace gnm_scene
#endif

struct Scanout {
    int port;
    unsigned frame;
    void* buffers[2];
#ifdef OTOMEDIUS_GNM
    GLuint program;
    GLuint texture;
    GLuint vbo;
#endif
};
Scanout scanout{};
extern "C" u32 otomedius_video_frame_count() { return scanout.frame; }

#ifdef OTOMEDIUS_GNM
// Submission intervals on the VideoOut producer, including frames that use CPU scanout.
struct PresentTiming {
    u64 previous_us = 0;
    u64 intervals[60]{};
    unsigned count = 0;
    unsigned worst_ms = 0;

    void record(unsigned frame) {
        const u64 now = sceKernelGetProcessTime();
        if (previous_us) intervals[count++] = now - previous_us;
        previous_us = now;
        if (count < 60) return;
        std::sort(intervals, intervals + count);
        worst_ms = unsigned((intervals[59] + 500) / 1000);
        trace("OTOMEDIUS PACING end=%u p95_us=%llu max_us=%llu",
              frame, static_cast<unsigned long long>(intervals[56]),
              static_cast<unsigned long long>(intervals[59]));
        count = 0;
    }
};
static PresentTiming present_timing{};

static u32 gnm_scanout_pixels[1280 * 720];

void open_scanout(u32 width, u32 height) {
    if (cordial_gl_start(stdout)) stop("Orbis GNM/GL startup failed");
    cordial_gl_pipeline(1);
    cordial_gl_defer_flip(1);
    int gw = 0, gh = 0;
    if (cordial_gl_geometry(&gw, &gh)) stop("Orbis GNM/GL geometry failed");
    const char* sources[]{
        "#version 100\nattribute vec2 position;varying vec2 uv;void main(){"
        "uv=position*vec2(0.5,-0.5)+0.5;gl_Position=vec4(position,0.0,1.0);}",
        "#version 100\nprecision mediump float;varying vec2 uv;uniform sampler2D image;"
        "void main(){gl_FragColor=vec4(texture2D(image,uv).rgb,1.0);}"
    };
    scanout.program = glCreateProgram();
    for (unsigned i = 0; i < 2; ++i) {
        GLuint sh = glCreateShader(i ? GL_FRAGMENT_SHADER : GL_VERTEX_SHADER);
        glShaderSource(sh, 1, &sources[i], nullptr);
        glCompileShader(sh);
        GLint ok = 0;
        glGetShaderiv(sh, GL_COMPILE_STATUS, &ok);
        if (!ok) stop("GNM scanout shader compile failed");
        glAttachShader(scanout.program, sh);
        glDeleteShader(sh);
    }
    glBindAttribLocation(scanout.program, 0, "position");
    glLinkProgram(scanout.program);
    GLint ok = 0;
    glGetProgramiv(scanout.program, GL_LINK_STATUS, &ok);
    if (!ok) stop("GNM scanout shader link failed");
    glUseProgram(scanout.program);
    glUniform1i(glGetUniformLocation(scanout.program, "image"), 0);
    glGenBuffers(1, &scanout.vbo);
    glBindBuffer(GL_ARRAY_BUFFER, scanout.vbo);
    constexpr float strip[]{-1.f, 1.f, 1.f, 1.f, -1.f, -1.f, 1.f, -1.f};
    glBufferData(GL_ARRAY_BUFFER, sizeof(strip), strip, GL_STATIC_DRAW);
    glGenTextures(1, &scanout.texture);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, scanout.texture);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA, width, height, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    sceSystemServiceHideSplashScreen();
    trace("OTOMEDIUS GNM INIT PASS %dx%d", gw, gh);
}
#else
void open_scanout(u32 width, u32 height) {
    const u32 bytes = width * height * 4;
    if (bytes & (page - 1)) stop("unaligned Orbis scanout");
    off_t backing;
    const int allocated = sceKernelAllocateDirectMemory(
        0, sceKernelGetDirectMemorySize(), bytes * 2, page, ORBIS_KERNEL_WC_GARLIC, &backing);
    if (allocated) stop("Orbis scanout allocation failed");
    void* target = nullptr;
    const int mapped = sceKernelMapNamedDirectMemory(
        &target, bytes * 2, ORBIS_KERNEL_PROT_CPU_RW | ORBIS_KERNEL_PROT_GPU_READ,
        0, backing, page, "Otomedius VideoOut");
    if (mapped) {
        sceKernelReleaseDirectMemory(backing, bytes * 2);
        stop("Orbis scanout mapping failed");
    }
    scanout.port = sceVideoOutOpen(ORBIS_VIDEO_USER_MAIN, ORBIS_VIDEO_OUT_BUS_MAIN, 0, nullptr);
    if (scanout.port < 0) {
        sceKernelReleaseDirectMemory(backing, bytes * 2);
        stop("Orbis VideoOut open failed");
    }
    scanout.buffers[0] = target;
    scanout.buffers[1] = static_cast<u8*>(target) + bytes;
    OrbisVideoOutBufferAttribute attributes{};
    sceVideoOutSetBufferAttribute(&attributes, ORBIS_VIDEO_OUT_PIXEL_FORMAT_A8B8G8R8_SRGB,
                                  ORBIS_VIDEO_OUT_TILING_MODE_LINEAR, ORBIS_VIDEO_OUT_ASPECT_RATIO_16_9,
                                  width, height, width);
    const int registered = sceVideoOutRegisterBuffers(scanout.port, 0, scanout.buffers, 2, &attributes);
    if (registered < 0) {
        sceVideoOutClose(scanout.port);
        sceKernelReleaseDirectMemory(backing, bytes * 2);
        stop("Orbis scanout registration failed");
    }
}
#endif

#include "orbis-texture-layout.inc"

void present_xenos_scanout(u32 address, u32 width, u32 height) {
    using namespace rex::xenos;
    constexpr u32 fetch_base = static_cast<u32>(Register::SHADER_CONSTANT_FETCH_00_0);
    TextureFetch fetch{};
    std::memcpy(&fetch, xenos_registers + fetch_base, sizeof(fetch));
    const u32 pitch = fetch.pitch << 5;
    const u32 rows = fetch.tiled ? (height + 31) & ~31u : height;
    if (width != 1280 || height != 720 || pitch < width || (fetch.base_address << 12) != address ||
        fetch.format != TextureFormat::k_8_8_8_8 || fetch.size_2d.width + 1 != width ||
        fetch.size_2d.height + 1 != height)
        stop("unsupported Xenos scanout layout");
    const u8* source = gpu_memory(address, pitch * rows * 4);
    if (!source) stop("unmapped Xenos scanout surface");
#ifdef OTOMEDIUS_GNM
    if (!scanout.program) open_scanout(width, height);
#else
    if (!scanout.frame) open_scanout(width, height);
#endif

#ifdef OTOMEDIUS_GNM
    if (gnm_scene::presenting_on_gpu) {
        gnm_scene::flush_before_present();
        const u64 st0 = gnm_scene::prof_is_enabled() ? sceKernelGetProcessTime() : 0;
        if (cordial_gl_present()) stop("Orbis GNM/GL GPU scene present failed");
        if (gnm_scene::prof_is_enabled()) gnm_scene::prof_record_swap(st0, sceKernelGetProcessTime(), scanout.frame + 1);
        present_timing.record(scanout.frame + 1);
        gnm_scene::end_frame();
        ++scanout.frame;
        if (scanout.frame <= 3 || !(scanout.frame % 60)) {
            trace("OTOMEDIUS VIDEOOUT FLIP frame=%u %ux%u nonblack=921600 swizzle=%03x time_us=%llu",
                  scanout.frame, width, height, fetch.swizzle,
                  static_cast<unsigned long long>(sceKernelGetProcessTime()));
        }
        return;
    }
    gnm_scene::end_frame();
    auto* output = gnm_scanout_pixels;
#else
    const unsigned index = scanout.frame & 1;
    if (scanout.frame >= 2) {
        const u64 deadline = sceKernelGetProcessTime() + 50'000;
        OrbisVideoOutFlipStatus status{};
        for (;;) {
            if (sceVideoOutGetFlipStatus(scanout.port, &status) < 0) stop("Orbis flip status failed");
            if (status.flipArg >= scanout.frame && status.currentBuffer != static_cast<int>(index)) break;
            if (sceKernelGetProcessTime() >= deadline) stop("Orbis scanout buffer busy");
            sceKernelUsleep(500);
        }
    }
    auto* output = static_cast<u32*>(scanout.buffers[index]);
#endif
    unsigned colored = 0;
    const unsigned swizzle = fetch.swizzle & 0x1ff;
    const unsigned rgb = REXGPU_SWIZZLE_RGBA & 0x1ff;
    constexpr unsigned bgr = (0u<<6) | (1u<<3) | 2u;
    for (u32 y = 0; y < height; ++y) {
        for (u32 x = 0; x < width; ++x) {
            const u32 offset = fetch.tiled ? scanout_tile_offset(x, y, pitch) : (y * pitch + x) * 4;
            u32 value;
            std::memcpy(&value, source + offset, sizeof(value));
            value = GPUSwap(value, fetch.endianness) & 0x00ffffff;
            if (swizzle == bgr) {
                value = ((value & 255) << 16) | (value & 0xff00) | (value >> 16);
            } else if (swizzle != rgb) {
                const unsigned components[]{value & 255, (value >> 8) & 255, value >> 16, 255, 0, 255, 0, 0};
                value = components[swizzle & 7] | (components[(swizzle >> 3) & 7] << 8) |
                        (components[(swizzle >> 6) & 7] << 16);
            }
            colored += value != 0;
#ifdef OTOMEDIUS_GNM
            // GL_RGBA expects R in byte 0, G in byte 1, B in byte 2 (swap R/B from XRGB).
            output[y * width + x] = ((value & 255u) << 16) | (value & 0xff00u) | ((value >> 16) & 255u) | 0xff000000u;
#else
            output[y * width + x] = value | 0xff000000;
#endif
        }
    }
#ifdef OTOMEDIUS_GNM
    int gw = 0, gh = 0;
    if (cordial_gl_geometry(&gw, &gh)) stop("Orbis GNM/GL present geometry failed");
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, gw, gh);
    glDisable(GL_SCISSOR_TEST);
    glDisable(GL_DEPTH_TEST);
    glDisable(GL_STENCIL_TEST);
    glDisable(GL_CULL_FACE);
    glDisable(GL_BLEND);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glUseProgram(scanout.program);
    glBindBuffer(GL_ARRAY_BUFFER, scanout.vbo);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, nullptr);
    glEnableVertexAttribArray(0);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, scanout.texture);
    glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, width, height, GL_RGBA, GL_UNSIGNED_BYTE, output);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    if (cordial_gl_present()) stop("Orbis GNM/GL present failed");
    present_timing.record(scanout.frame + 1);
    ++scanout.frame;
#else
    if (sceVideoOutSubmitFlip(scanout.port, index, ORBIS_VIDEO_OUT_FLIP_VSYNC, ++scanout.frame) < 0)
        stop("Orbis VideoOut flip failed");
#endif
    static bool seen_color;
    if (scanout.frame <= 3 || (colored && !seen_color) || !(scanout.frame % 60)) {
        trace("OTOMEDIUS VIDEOOUT FLIP frame=%u %ux%u nonblack=%u swizzle=%03x time_us=%llu", scanout.frame, width, height, colored, fetch.swizzle, static_cast<unsigned long long>(sceKernelGetProcessTime()));
        seen_color |= colored != 0;
    }
}
