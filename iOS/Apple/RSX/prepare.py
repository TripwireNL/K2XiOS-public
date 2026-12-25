"""Generate headless sources for K2XPC 617862d in the build directory."""
from hashlib import sha256
from pathlib import Path
import subprocess

root = Path(__file__).resolve().parents[2]
gpu = root / "upstream/runtime/src/gpu"
headers = Path("spirv/unified1")
headers.mkdir(parents=True, exist_ok=True)
base = "https://raw.githubusercontent.com/KhronosGroup/SPIRV-Headers/vulkan-sdk-1.4.309.0/include/spirv/unified1/"
for name, digest in {
    "spirv.hpp": "2b9333cdf1d580c9875e37dad2579c6bf808081dda2a69499774a00537a289bd",
    "GLSL.std.450.h": "8bca15bf3e149e5927e366adfe048c00535273e81dd21e3f0f0bc1f58fd9f293",
}.items():
    path = headers / name
    if not path.exists() or sha256(path.read_bytes()).hexdigest() != digest:
        data = subprocess.check_output(["curl", "-fsSL", "--retry", "2", base + name])
        if sha256(data).hexdigest() != digest:
            raise SystemExit(f"Unexpected header checksum for {name}")
        path.write_bytes(data)


def adapt(path, digest, edits):
    # Inclusive upstream line ranges are safe only for these exact source bytes.
    data = path.read_bytes()
    if sha256(data).hexdigest() != digest:
        raise SystemExit(f"Unexpected {path}, expected upstream 617862d")
    lines = data.decode().splitlines()
    for first, last, replacement in reversed(edits):
        lines[first - 1:last] = replacement.splitlines()
    result = "\n".join(lines) + "\n"
    dest = Path(path.name)
    if not dest.exists() or dest.read_text() != result:
        dest.write_text(result)


# Keep compressed guest layout while uploading an uncompressed Vulkan image
# on devices that do not support BC textures.
texture = gpu / "texture.cpp"
texture_edits = {
    141: [("(((w + f.block_dim - 1) / f.block_dim) * ((h + f.block_dim - 1) / f.block_dim) * z * f.block_bytes + 31)", "(uploadBytes(f, w, h, z) + 31)")],
    146: [("texels_from_guest(c.dst", "uploadTexels(c.dst")],
    151: [("(((w + f.block_dim - 1) / f.block_dim) * ((h + f.block_dim - 1) / f.block_dim) * z * f.block_bytes + 15)", "(uploadBytes(f, w, h, z) + 15)")],
    155: [("(f.vk == VK_FORMAT_D24_UNORM_S8_UINT ? vk.depth24 : f.vk)", "uploadFormat(f)")],
    160: [("f.vk == VK_FORMAT_D24_UNORM_S8_UINT ? vk.depth24 : f.vk", "uploadFormat(f)")],
    184: [
        ("((w + f.block_dim - 1) / f.block_dim) * ((h + f.block_dim - 1) / f.block_dim) * z * f.block_bytes", "uploadBytes(f, w, h, z)"),
        ("texels_from_guest(want.data()", "uploadTexels(want.data()"),
    ],
    191: [("(((w + f.block_dim - 1) / f.block_dim) * ((h + f.block_dim - 1) / f.block_dim) * z * f.block_bytes + 15)", "(uploadBytes(f, w, h, z) + 15)")],
}
texture_lines = texture.read_text().splitlines()
edits = [(16, 16, '#include "BlockTexture.h"'),
         (138, 138, '#include "TextureUpload.inc"')]
for number, replacements in texture_edits.items():
    line = texture_lines[number - 1]
    for before, after in replacements:
        if before not in line:
            raise SystemExit(f"Unexpected texture upload code at line {number}")
        line = line.replace(before, after)
    edits.append((number, number, line))
adapt(texture, "24f71401ea8dcbbfdd4b0246b4ac0900942c5d3c4570463bd52b65d2da2471a8", edits)


adapt(gpu / "state.cpp", "e7ca2bef880a944d1a6d2ad52fb25d23c00d39c318890c49ecfe22e857b7684c", [
    (70, 70, """static bool mirror(u32 ea, u32 size) {
    if (!vmem_ring_base) return false; // Stream vertices if no mirror was allocated."""),
    (278, 278, """    const bool expanded = !vk.feat.textureCompressionBC && f->block_dim == 4;
    i->last_batch = cur->id; VkFormat vf = i->fmt; if (!f->depth && !caps && !expanded) vf = f->vk;"""),
    (280, 280, """    if (gamma) { if (gamma != 7 || f->srgb == VK_FORMAT_UNDEFINED) kz_fatal(nullptr, "gpu: texture unit %u: gamma %X on format %02X", n, gamma, fmt); vf = caps || expanded ? VK_FORMAT_B8G8R8A8_SRGB : f->srgb; }"""),
    (300, 300, """// Metal's strip restart semantics differ from the guest. The
// existing list expansion preserves winding and restart segmentation.
static VkPrimitiveTopology native_topology(u32 p) {
    switch (p) {
    case 1: return VK_PRIMITIVE_TOPOLOGY_POINT_LIST;
    case 2: return VK_PRIMITIVE_TOPOLOGY_LINE_LIST;
    case 5: return VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    default: return VK_PRIMITIVE_TOPOLOGY_MAX_ENUM;
    }
}"""),
    (411, 411, """    // The EU disc uses a different shader for the same depth-based color grading pass.
    if ((post_off & FX_COLOR) &&
        (fprog->hash == 0xFED13F696298E5ADull || fprog->hash == 0x249CE49924574D77ull)) return;"""),
    (418, 418, """    // Attachment selection and texture binding must use the effective state.
    if (bounds && !vk.feat.depthBounds) {
        static bool warned = false;
        if (!warned) {
            warned = true;
            kz_log("gpu: depth bounds unavailable on %s; skipping depth-bounds culling", vk.props.deviceName);
        }
        bounds = false;
    }
""" + (gpu / "state.cpp").read_text().splitlines()[417]),
    (759, 759, (gpu / "state.cpp").read_text().splitlines()[758].replace(
        "h < 720", "h < 540",
    ).replace("w < 1280", "w < 960")),
    (768, 768, """    if (!(can & VK_SAMPLE_COUNT_2_BIT)) {
        // Keep the guest's two-sample layout and use the smallest supported
        // native target for the renderer's existing sample expansion path.
        o.n = 0;
        if (vk.feat.sampleRateShading) {
            for (u32 n : {4u, 8u}) {
                if (!(can & n)) continue;
                o.n = n;
                break;
            }
        }
        if (!o.n) kz_fatal(nullptr, "gpu: %s has no usable multisample count (mask %x)", vk.props.deviceName, can);
    }
    for (u32 n : {8u, 4u}) {
        if (n > m || !(can & n) || !vk.feat.sampleRateShading) continue;
        o.n = n;
        break;
    }"""),
])


# Retain the renderer's blit and queue submission and replace the window
# creation and swapchain policy with their macOS equivalents.
adapt(gpu / "vk.cpp", "6cd08988159211be60f2f2acc5c7786bedad6ca0f480a9d841b6734fb45974b0", [
    (4, 6, '#define VK_USE_PLATFORM_METAL_EXT\n#include "MacWindow.h"\n#include <TargetConditionals.h>'),
    (27, 27, """#if TARGET_OS_IOS
static constexpr u32 RING_SIZE = 128u << 20, VRING_SIZE = 64u << 20, MIRROR_SIZE = 0;
#else
static constexpr u32 RING_SIZE = 192u << 20, VRING_SIZE = 64u << 20, MIRROR_SIZE = 256u << 20;
#endif
static constexpr u32 UBO_SLACK = 65536, BATCHES = 32;"""),
    (226, 328, '#include "Swapchain.inc"'),
    (368, 368, "            if (vk.feat.depthBounds && (fresh || n.bounds_test != s.bounds_test)) vk.SetDepthBoundsTestEnable(cb, n.bounds_test);"),
    (404, 410, """    if (b.present.src && surface) {
        if (!swap || swap_again) swap_create();
        if (swap && swap_w && swap_h) {
            acquire = sem_acquire[acquire_at++ % (BATCHES + 1)];
            VkResult r = vkAcquireNextImageKHR(vk.dev, swap, 1000000000, acquire, VK_NULL_HANDLE, &image);
            if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_TIMEOUT || r == VK_NOT_READY) {
                swap_again |= r == VK_ERROR_OUT_OF_DATE_KHR;
                image = ~0u;
            } else if (r == VK_SUBOPTIMAL_KHR) swap_again = true;
            else VKC(r);
        }
    }"""),
    (417, 423, """        vkCmdBlitImage(cb, b.present.src->i, VK_IMAGE_LAYOUT_TRANSFER_SRC_OPTIMAL,
                       t, VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL, 1, &bl, VK_FILTER_LINEAR);
        m.dstAccessMask = 0;
        m.oldLayout = VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
        m.newLayout = VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
        vkCmdPipelineBarrier(cb, VK_PIPELINE_STAGE_TRANSFER_BIT, VK_PIPELINE_STAGE_BOTTOM_OF_PIPE_BIT,
                             0, 0, nullptr, 0, nullptr, 1, &m);"""),
    (428, 429, """    if (image != ~0u) {
        VkPresentInfoKHR p{ VK_STRUCTURE_TYPE_PRESENT_INFO_KHR };
        p.waitSemaphoreCount = 1;
        p.pWaitSemaphores = &sem_render[image];
        p.swapchainCount = 1;
        p.pSwapchains = &swap;
        p.pImageIndices = &image;
        VkResult result = vkQueuePresentKHR(vk.queue, &p);
        if (result == VK_ERROR_OUT_OF_DATE_KHR || result == VK_SUBOPTIMAL_KHR) swap_again = true;
        else VKC(result);
        if (result >= 0) ++presented;
    }"""),
    (432, 432, "    thread_critical();"),
    (449, 450, """    if (o.window) ext = { VK_KHR_SURFACE_EXTENSION_NAME, VK_EXT_METAL_SURFACE_EXTENSION_NAME };"""),
    (464, 464, """    if (o.window) {
        VkMetalSurfaceCreateInfoEXT si{ VK_STRUCTURE_TYPE_METAL_SURFACE_CREATE_INFO_EXT };
        si.pLayer = createMacLayer();
        auto create = reinterpret_cast<PFN_vkCreateMetalSurfaceEXT>(
            vkGetInstanceProcAddr(vk.inst, "vkCreateMetalSurfaceEXT"));
        if (!create) kz_fatal(nullptr, "MoltenVK Metal surface extension is unavailable");
        VKC(create(vk.inst, &si, nullptr, &surface));
    }"""),
    (474, 474, """    if (!have.textureCompressionBC) kz_log("gpu: expand BC textures before upload");
    if (!have.independentBlend) kz_log("gpu: require matching blend state for active color attachments");"""),
    (476, 476, (gpu / "vk.cpp").read_text().splitlines()[475].replace(
        "f.textureCompressionBC = f.independentBlend = VK_TRUE;",
        "f.textureCompressionBC = have.textureCompressionBC; f.independentBlend = have.independentBlend;",
    )),
    (478, 478, """    auto has = [&](const char* s) {
        for (auto& e : ep) if (!strcmp(e.extensionName, s)) return true;
        return false;
    };
    ext.clear();
    if (o.window) ext.push_back(VK_KHR_SWAPCHAIN_EXTENSION_NAME);
    if (has("VK_KHR_portability_subset")) ext.push_back("VK_KHR_portability_subset");"""),
    (490, 490, ""),
    (505, 505, """    if (o.window) {
        VkSemaphoreCreateInfo si{ VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO };
        for (auto& s : sem_acquire) VKC(vkCreateSemaphore(vk.dev, &si, nullptr, &s));
    }"""),
    (520, 520, gpu.joinpath("vk.cpp").read_text().splitlines()[519] + " destroyMacSwapchain();"),
    (523, 523, ""),
])

# Track ownership without claiming the guest pages are write-protected.
# Keep the renderer's content hashing implementation.
adapt(gpu / "watch.cpp", "6f588cab88dbe7cb32bd96973524c7335fe5d4af370a0549211cf896a71b56be", [
    (1, 3, ""),
    (10, 87, '#include "MemoryWatch.inc"'),
])

# Omit platform includes and thread priority hints.
adapt(gpu / "pipeline.cpp", "64376638ece08a74111dd2ab12bcff802d39e7d819992513e6bbb6d57ce1494c", [
    (5, 5, ""), (12, 12, ""), (17, 17, ""),
    (146, 146, """        if (!vk.feat.independentBlend && cb.attachmentCount > 1) {
            VkPipelineColorBlendAttachmentState* shared = nullptr;
            for (u32 i = 0; i < cb.attachmentCount; ++i) {
                if (!t.color[i]) continue;
                if (!at[i].blendEnable) at[i] = {VK_FALSE, {}, {}, {}, {}, {}, {}, at[i].colorWriteMask};
                if (shared && std::memcmp(&at[i], shared, sizeof at[i]))
                    kz_fatal(nullptr, "gpu: independent blend states are required for this draw");
                shared = &at[i];
            }
            for (u32 i = 0; i < cb.attachmentCount; ++i)
                if (!t.color[i]) at[i] = *shared;
        }
        cb.pAttachments = at; dy.dynamicStateCount = (u32)dyn.size(); dy.pDynamicStates = dyn.data();"""),
    (173, 173, """    if (vk.eds) {
        dy.insert(dy.end(), { VK_DYNAMIC_STATE_CULL_MODE_EXT, VK_DYNAMIC_STATE_FRONT_FACE_EXT, VK_DYNAMIC_STATE_PRIMITIVE_TOPOLOGY_EXT, VK_DYNAMIC_STATE_DEPTH_TEST_ENABLE_EXT, VK_DYNAMIC_STATE_DEPTH_WRITE_ENABLE_EXT, VK_DYNAMIC_STATE_DEPTH_COMPARE_OP_EXT, VK_DYNAMIC_STATE_STENCIL_TEST_ENABLE_EXT, VK_DYNAMIC_STATE_STENCIL_OP_EXT });
        if (vk.feat.depthBounds) dy.push_back(VK_DYNAMIC_STATE_DEPTH_BOUNDS_TEST_ENABLE_EXT);
    }"""),
    (191, 191, ""),
])

host = root / "upstream/tests/rsx/host.cpp"
adapt(host, "33002cd48164dcccb552b7f9cbf47bfb4738226b6d9a3e072423cb43d76455b4", [
    (1, 3, "#include <sys/mman.h>"),
    (11, 11, host.read_text().splitlines()[10].replace(
        "TerminateProcess(GetCurrentProcess(), 3); for (;;);", "std::_Exit(3);")),
    (15, 15, "u64 gcm_time_ns() { return __rdtsc(); }"),
    (18, 18, """    g_mem = static_cast<u8*>(mmap(nullptr, (1ull << 32) + 0x10000,
        PROT_NONE, MAP_PRIVATE | MAP_ANON, -1, 0));
    if (g_mem == MAP_FAILED) kz_fatal(nullptr, "guest reservation failed");
    for (auto [a, n] : live) mem_commit(a, n);"""),
    (25, 25, """void mem_commit(u32 a, u32 n) {
    if (mprotect(g_mem + a, n, PROT_READ | PROT_WRITE) != 0)
        kz_fatal(nullptr, "no memory at %08X", a);
}"""),
])

adapt(gpu / "shader_fp.cpp", "9e106745836c3e45ce173df1d1b99837ca3a38351a9201cce04efa5c45962546", [
    (124, 124, Path(__file__).with_name("Half.inc").read_text()),
    (417, 418, """                Id q = pack_half(i.mask(a) ? v[a] : zero, i.mask(b) ? v[b] : zero);
                Id n = ext(GLSLstd450UnpackHalf2x16, v_f[2], { q });"""),
])

# Build a separate diagnostic path. The full suite still uses upstream
# programs.cpp verbatim. Replay must consume the same random draws, including
# mutations of passing programs, or later batches receive different inputs.
source = root / "upstream/tests/rsx/programs.cpp"
if sha256(source.read_bytes()).hexdigest() != "c470ba0a8fcc9db8e27114c5a9b61a655bdbf799d5d1855f7a839ae4a776464a":
    raise ValueError("Review replay seed sequence for this upstream revision")
lines = source.read_text().splitlines()
replay = lines[:74]
replay[71] = lines[71].split("mutants++;")[0] + "(void)q; }"
replay[68] = lines[68] + " }"
replay[67] = """            Prog& p = *fp[first + i]; char why[200];
            if (selected.count(p.name)) {
                ++tested;
                printf("replaying %s\\n", p.name);
                if (u32 w = judge(sc[i], sc[i].code, p.control & 0xFFFFFF, got, i, v, why)) {"""
replay[62] = "            if (!selected.count(p.name)) continue;\n" + lines[62]
replay[50] = """std::set<std::string> selected;
int fragments(std::vector<Prog>& all, u32 limit) {
    unsigned tested = 0;"""
# Search for exact witnesses only after a component has failed. Keep its
# original verdict even if an additional sample reproduces the GPU value.
witness = """
                int match = 0;
                for (int run = NOISE + 1; run <= 1024; ++run) {
%s
                    if (!out[L_].killed && std::isfinite(g) && out[L_].color[t][c] == g) {
                        match = run;
                        break;
                    }
                }
                printf("  pixel %%u,%%u target %%u channel %%u GPU %%.10g exact sample %%d (0 = none)\\n",
                       x-tx, y-ty, t, c, g, match);
                """ % "\n".join(lines[39:42])
replay[45] = lines[45].replace("if (!wrong++)", witness + "if (!wrong++)")
replay.append("""
    printf("Replay: %u programs, %u wrong, %llu components wrong\\n", tested, bad, v.wrong);
    return tested != selected.size() || bad;
}
}
int replayPrograms(const char* path, int count, char** ids) {
    selected.insert(ids, ids + count);
    auto all = load(path);
    unsigned vertices = 0;
    for (const auto& p : all) if (p.kind == 0) {
        ++vertices;
        for (int j = 0; j < 8 * 16 * 4 + 512 * 4; ++j)
            if (rng() % 20) rng();
    }
    for (unsigned i = 0; i < vertices; i += 5) rng();
    return fragments(all, ~0u);
}
""")
dest = Path("Replay.cpp")
result = "\n".join(replay)
if not dest.exists() or dest.read_text() != result:
    dest.write_text(result)

# Use the same test scene for direct method writes and RSX FIFO submission.
# Keep these fixture helpers separate from the upstream shader suite's rig.
rig = root / "upstream/tests/rsx/rig.h"
fixture = rig.read_text().replace(
    'using namespace rsx;', 'namespace fixture {\nusing namespace rsx;\nvoid writeMethod(u32, u32);'
).replace(
    'backend_method(m, v);', 'writeMethod(m, v);'
).replace(
    'backend_method(m, std::bit_cast<u32>(v));', 'writeMethod(m, std::bit_cast<u32>(v));'
).replace('int program_tests(const char* pack, u32 limit);', '}')
dest = Path("SceneRig.h")
if not dest.exists() or dest.read_text() != fixture:
    dest.write_text(fixture)
