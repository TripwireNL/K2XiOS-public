static bool expandBlocks(const Format& f) {
    return !vk.feat.textureCompressionBC && f.block_dim == 4;
}

static u32 uploadBytes(const Format& f, u32 width, u32 height, u32 depth) {
    if (expandBlocks(f)) return width * height * depth * 4;
    return ((width + f.block_dim - 1) / f.block_dim) *
           ((height + f.block_dim - 1) / f.block_dim) * depth * f.block_bytes;
}

static VkFormat uploadFormat(const Format& f) {
    if (expandBlocks(f)) return VK_FORMAT_B8G8R8A8_UNORM;
    return f.vk == VK_FORMAT_D24_UNORM_S8_UINT ? vk.depth24 : f.vk;
}

static void uploadTexels(u8* out, const u8* src, const TexDesc& d, const Format& f,
                         u32 width, u32 height, u32 depth) {
    if (!expandBlocks(f)) return texels_from_guest(out, src, d, f, width, height, depth);
    const auto format = f.vk == VK_FORMAT_BC1_RGBA_UNORM_BLOCK ? BlockTexture::bc1 :
                        f.vk == VK_FORMAT_BC2_UNORM_BLOCK ? BlockTexture::bc2 : BlockTexture::bc3;
    static thread_local std::vector<u8> blocks;
    blocks.resize((size_t((width + 3) / 4) * ((height + 3) / 4) * depth) * f.block_bytes);
    texels_from_guest(blocks.data(), src, d, f, width, height, depth);
    decodeBlocks(blocks.data(), out, width, height, depth, format);
}
