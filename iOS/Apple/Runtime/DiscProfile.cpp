#include "services.h"
#include "Host.h"
#include <fstream>
#include <mutex>

static std::filesystem::path discRoot;

std::filesystem::path fs_user_root() {
    // The launcher gives the disc runtime its own profile before startup.
    return std::filesystem::current_path();
}

std::filesystem::path fs_disc_root() {
    return discRoot;
}

void setDiscRoot(const char* disc) {
    discRoot = std::filesystem::path(disc);
}

bool read_file(const std::filesystem::path& path, std::vector<u8>& out) {
    std::ifstream file(path, std::ios::binary | std::ios::ate);
    const auto size = file.tellg();
    if (size < 0 || size > 65536) return false;
    file.seekg(0);
    out.resize(static_cast<size_t>(size));
    return static_cast<bool>(file.read(reinterpret_cast<char*>(out.data()), size));
}


u32 svc_alloc(u32 size, u32 alignment) {
    constexpr u32 base = 0xe2000000, capacity = 0x01000000;
    static const bool ready = [] { mapGuest(base, capacity); return true; }();
    (void)ready;
    static std::mutex lock;
    static u32 offset;
    std::lock_guard guard(lock);
    if (!size || !alignment || (alignment & (alignment - 1))) stop("service allocation alignment");
    const u64 start = (u64(offset) + alignment - 1) & ~(u64(alignment) - 1);
    if (start + size > capacity) stop("service allocations exceeded guest space");
    offset = static_cast<u32>(start + size);
    return base + static_cast<u32>(start);
}
