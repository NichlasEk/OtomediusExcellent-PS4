struct Scanout {
    int port;
    unsigned frame;
    void* buffers[2];
};
Scanout scanout{};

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
    if (!scanout.frame) open_scanout(width, height);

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
            output[y * width + x] = value | 0xff000000;
        }
    }
    if (sceVideoOutSubmitFlip(scanout.port, index, ORBIS_VIDEO_OUT_FLIP_VSYNC, ++scanout.frame) < 0)
        stop("Orbis VideoOut flip failed");
    static bool seen_color;
    if (scanout.frame <= 3 || (colored && !seen_color) || !(scanout.frame % 60)) {
        trace("OTOMEDIUS VIDEOOUT FLIP frame=%u %ux%u nonblack=%u swizzle=%03x time_us=%llu", scanout.frame, width, height, colored, fetch.swizzle, static_cast<unsigned long long>(sceKernelGetProcessTime()));
        seen_color |= colored != 0;
    }
}
