// Xenos 2D macro-tiling. Coordinates and pitch are in texels or compression blocks.
u32 scanout_tile_offset(u32 x, u32 y, u32 pitch, unsigned log_bytes = 2) {
    const u32 macro = ((x >> 5) + (y >> 5) * ((pitch + 31) >> 5)) << (7 + log_bytes);
    const u32 micro = ((x & 7) + ((y & 14) << 2)) << log_bytes;
    const u32 offset = macro + ((micro & ~15u) << 1) + (micro & 15) + ((y & 1) << 4);
    return ((offset & ~511u) << 3) + ((y & 16) << 7) + ((offset & 448) << 2) +
           (((((y & 8) >> 2) + (x >> 3)) & 3) << 6) + (offset & 63);
}
