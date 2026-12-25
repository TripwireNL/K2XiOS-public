#include "SceneRig.h"
#include "Fifo.h"
#include "rsx_backend.h"
#include "eval.h"
#include "icons.h"
#include "counter.h"
#include <fstream>
#include "MacWindow.h"
namespace rsx { u32 macFramesPresented(); }

int program_tests(const char* pack, u32 limit);
using namespace fixture;

namespace {
bool queueMethods;
std::vector<u8> commands;

void queueWord(u32 value) {
    const auto offset = commands.size();
    commands.resize(offset+4);
    st32(commands.data()+offset,value);
}
}

void fixture::writeMethod(u32 method,u32 value) {
    if (!queueMethods) return backend_method(method,value);
    queueWord(1u << 18 | method);
    queueWord(value);
}

// No window, pause menu, or controller glyph overlay in the headless host.
unsigned cpu_count() { return std::thread::hardware_concurrency(); }
namespace rsx {
Image* shown_image = nullptr;
VkRect2D shown_rect{};
void pause_tick() {}
void flip_hidden() {}
void counter_present(Present&) {}
Image* icon_sheet_image(const TexDesc&) { return nullptr; }
bool icon_sheet_changed() { return false; }
}

constexpr u32 texture = L + 0x4000000;
constexpr u32 shader = L + 0x3000000;
constexpr u32 colors[] = {0xffe95640, 0xff20bdad, 0xfffbc249, 0xff6177ee};
constexpr u32 background = 0xff102034;

static void draw(bool depth, bool uploadTexture = true) {
    clear_all(background);
    M(DEPTH_TEST, depth);
    M(DEPTH_FUNC, 0x201); // LESS
    M(DEPTH_WRITE, 1);

    if (uploadTexture) {
        guest_write(texture, 128);
        for (unsigned i = 0; i < 4; ++i)
            st32(g_mem + texture + (i / 2) * 64 + (i % 2) * 4, colors[i]);
    }
    use_tex(0, {.ea = texture, .fmt = 0xa5, .w = 2, .h = 2, .pitch = 64});
    FProgram sample;
    sample.op({.op = 0x17, .a = fin(), .input = 4});
    sample.end();
    sample.put(shader);
    use_fp(shader);
    use_pass_vp({{0, 0}, {7, 8}});
    auto vertex = [](float x, float y, float u, float v) {
        attr(8, u, v);
        attr(0, x, y, -0.5f);
    };
    M(BEGIN_END, 8);
    vertex(-0.5f,  0.5f, 0, 0);
    vertex( 0.5f,  0.5f, 1, 0);
    vertex( 0.5f, -0.5f, 1, 1);
    vertex(-0.5f, -0.5f, 0, 1);
    M(BEGIN_END, 0);

    FProgram white;
    white.op({.op = 1, .a = fk(), .k = {1, 1, 1, 1}});
    white.end();
    white.put(shader + 4096);
    use_fp(shader + 4096);
    use_pass_vp({{0, 0}});
    rect(64, 64, 8, 8, 56, 56, 0.75f);
}

static u32 expected(unsigned x, unsigned y, bool depth) {
    if (x < 8 || x >= 56 || y < 8 || y >= 56) return background;
    if (!depth || x < 16 || x >= 48 || y < 16 || y >= 48) return 0xffffffff;
    return colors[2 * (y >= 32) + (x >= 32)];
}

// Pass dynamic attributes through a half register to a full-float target.
// Include midpoint ties, exponent carries, subnormals and overflow.
static int checkHalf() {
    constexpr float inputs[][4] = {
        {-0.80855757f, 0.53297609f, 1.1462954f, -0.74264455f},
        {1.00048828125f, 1.00146484375f, -1.00146484375f, 1.999755859375f},
        {0x1p-25f, 0x1.8p-24f, -0x1p-24f, 0x1.ffcp-15f},
        {65504, 65520, -65520, 0x1p-14f}
    };
    Rt r;
    r.fmt = 12;
    use_rt(r);
    clear_all(0);
    FProgram mov;
    mov.op({.op = 1, .half = 1, .a = fin(), .input = 4});
    mov.end();
    mov.put(shader);
    use_fp(shader, 0x400);
    use_pass_vp({{0, 0}, {7, 8}});
    for (unsigned i = 0; i < std::size(inputs); ++i) {
        const auto& v = inputs[i];
        attr(8, v[0], v[1], v[2], v[3]);
        rect(64, 64, 0, i * 16, 64, (i + 1) * 16, 0.5f);
    }
    guest_read(r.ea[0], 64 * 64 * 16);
    backend_wait();
    int errors = 0;
    for (unsigned i = 0; i < std::size(inputs); ++i) {
        for (unsigned c = 0; c < 4; ++c) {
            u32 addr = r.ea[0] + ((i * 16 + 8) * 64 + 32) * 16 + c * 4;
            float expected = ref::half_round(inputs[i][c]);
            float got = std::bit_cast<float>(ld32(g_mem + addr));
            if (got != expected) {
                fprintf(stderr, "half(%g): GPU %.10g expected %.10g\n", inputs[i][c], got, expected);
                ++errors;
            }
        }
    }
    return errors;
}

int replayPrograms(const char*, int, char**);

int main(int argc, char** argv) {
    const bool replay = argc >= 4 && std::string(argv[1]) == "--replay";
    const bool halfTest = argc == 2 && std::string(argv[1]) == "--half";
    if (halfTest || replay || (argc == 3 && std::string(argv[1]) == "--programs")) {
        setvbuf(stdout, nullptr, _IONBF, 0);
        host_init();
        backend_start({.window = false, .load_programs = false});
        reset_state();
        const int result = halfTest ? checkHalf() :
                           replay ? replayPrograms(argv[2], argc - 3, argv + 3) : program_tests(argv[2], ~0u);
        backend_wait();
        vk_shutdown();
        fflush(nullptr);
        std::_Exit(result || vk_errors ? 1 : 0);
    }
    const bool window = argc == 2 && std::string(argv[1]) == "--window";
    const bool fifoTest = argc == 2 && std::string(argv[1]) == "--fifo";
    const bool updates = argc == 2 && std::string(argv[1]) == "--texture-updates";
    const bool depth = argc == 1 || window || fifoTest || updates;
    if (!depth && (argc != 2 || std::string(argv[1]) != "--no-depth")) return 2;
    host_init();
    backend_start({.window = window, .load_programs = false});
    queueMethods = window || fifoTest;
    constexpr u32 flipMethod = 0xe944; // K2XPC's private GCM flip method
    if (queueMethods) {
        queueWord(16 | 2); // call the draw list
        writeMethod(flipMethod,0);
        queueWord(0); // patched below to jump past the draw list
    }
    reset_state();
    Rt target;
    use_rt(target);
    draw(depth);
    if (updates) {
        constexpr u32 changed=0xff70de45;
        guest_read(target.ea[0],64*64*4);
        backend_wait();
        if (ld32(g_mem+target.ea[0]+(24*64+24)*4)!=colors[0])
            kz_fatal(nullptr,"texture update fixture did not draw the initial texture");
        st32(g_mem+texture,changed); // An ordinary CPU store between command submissions.
        backend_tick(RSX_NEW_COMMANDS);
        draw(depth,false);
        guest_read(target.ea[0],64*64*4);
        backend_wait();
        const u32 actual=ld32(g_mem+target.ea[0]+(24*64+24)*4);
        if (actual!=changed)
            kz_fatal(nullptr,"texture cache retained %08X after guest store of %08X",actual,changed);
        vk_shutdown();
        fprintf(stderr,"PASS ordinary guest texture store appears in the next submission\n");
        std::_Exit(vk_errors ? 1 : 0);
    }
    if (queueMethods) {
        queueWord(0x00020000); // return to the flip command
        const u32 put = static_cast<u32>(commands.size());
        st32(commands.data()+12,put | 1);
        RsxFifo fifo;
        auto read = [&](u32 address) -> std::optional<u32> {
            if (address % 4 || u64(address)+4 > put) return std::nullopt;
            return ld32(commands.data()+address);
        };
        auto write = [&](u32 method,u32 value) {
            if (method == flipMethod)
                backend_flip(target.ea[0] - L, target.w * 4, target.w, target.h);
            else
                backend_method(method,value);
        };
        bool drained = false;
        for (u32 packet=0; packet < put/4; ++packet) {
            auto result = fifo.step(put,read,write);
            if (result == RsxFifo::Result::idle) { drained = true; break; }
            if (result != RsxFifo::Result::progress) break;
        }
        if (!drained) kz_fatal(nullptr,"synthetic RSX FIFO did not drain");
        printf("RSX FIFO: consumed %u command bytes\n",put);
    }
    if (window) {
        backend_wait();
        if (macFramesPresented() != 1) kz_fatal(nullptr, "RSX test frame was not presented");
        printf("RSX FIFO: presented one frame in the Mac window\n");
        auto end = std::chrono::steady_clock::now() + std::chrono::seconds(3);
        while (std::chrono::steady_clock::now() < end) {
            pumpMacWindow();
            std::this_thread::sleep_for(std::chrono::milliseconds(10));
        }
    }
    guest_read(target.ea[0], 64 * 64 * 4);
    backend_wait();
    const char* path = window ? "window.ppm" : fifoTest ? "fifo.ppm" :
                       depth ? "scene.ppm" : "no-depth.ppm";
    std::ofstream output(path, std::ios::binary);
    output << "P6\n64 64\n255\n";
    unsigned failures = 0;
    for (unsigned y = 0; y < 64; ++y) {
        for (unsigned x = 0; x < 64; ++x) {
            u32 pixel = ld32(g_mem + target.ea[0] + (64 * y + x) * 4);
            for (int shift : {16, 8, 0}) output.put(char(pixel >> shift));
            if (pixel == expected(x, y, depth)) continue;
            ++failures;
            if (failures <= 8)
                fprintf(stderr, "(%u,%u) got %08x expected %08x\n", x, y, pixel, expected(x, y, depth));
        }
    }
    output.close();
    vk_shutdown();
    printf("RSX depth %s: %u mismatches / 4096 pixels\n", depth ? "on" : "off", failures);
    // Upstream pipeline workers are detached and live until process exit.
    fflush(nullptr);
    std::_Exit(failures || vk_errors || !output ? 1 : 0);
}
