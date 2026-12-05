// HLE for the firmware imports Time Travelers (NPJH50597) uses that the host carried over from the VCS profile did
// not implement. Written from the PSP SDK headers (pspthreadman.h, psputility_*.h, pspiofilemgr.h, ...) and from
// what the game does in PPSSPP (programs/PpssppHarness), not from PPSSPP source. Included by tt_profile.cpp inside
// namespace tt::{anonymous}, so it shares the thread / file / audio tables declared there.

// ms0: and fatms0: paths are writable host folders beside TTNative.exe (ms0\...), never inside the game root, which may
// be a shared read-only extract. Every other device maps through the runtime (disc0:, umd0:, host0: -> game root).
std::filesystem::path memory_stick_root(const psprecomp::Runtime &runtime) {
    const ::tt::TtConfiguration &config = ::tt::tt_configuration();
    if (config.initialized && !config.executable_directory.empty()) return config.executable_directory / "ms0";
    return runtime.game_root() / "ms0";
}

std::filesystem::path guest_native_path(const psprecomp::Runtime &runtime, const std::string &psp_path) {
    std::string lower = psp_path.substr(0u, std::min<std::size_t>(psp_path.size(), 8u));
    std::transform(lower.begin(), lower.end(), lower.begin(), [](unsigned char c) {
        return static_cast<char>(std::tolower(c));
    });
    if (lower.rfind("ms0:", 0u) == 0u || lower.rfind("fatms0:", 0u) == 0u) {
        std::string relative = psp_path.substr(psp_path.find(':') + 1u);
        while (!relative.empty() && (relative.front() == '/' || relative.front() == '\\')) relative.erase(0u, 1u);
        std::replace(relative.begin(), relative.end(), '\\', '/');
        std::filesystem::path clean;
        for (const auto &part : std::filesystem::path(relative)) {
            if (part == "..") throw psprecomp::Error("Rejected PSP path traversal: " + psp_path);
            if (part != ".") clean /= part;
        }
        return memory_stick_root(runtime) / clean;
    }
    return runtime.translate_path(psp_path);
}

// PGD (DNAS) files. The firmware decrypts a file with a "\0PGD" header once the game passes its key through
// sceIoIoctl(fd, 0x04100001, key, 16); from then on reads and seeks address the plaintext (data_size bytes, at
// decrypted-header offset 0x44). Time Travelers' media-install archive PSP_GAME/INSDIR/TT1MEM.DNS is one: 591,537,680
// bytes on the disc, 582,436,942 bytes (a CRI CPK) decrypted. The host does not decrypt; it serves a decrypted copy
// from PSPRECOMP_PGD_DIR (same relative path as on the disc, e.g. <dir>/PSP_GAME/INSDIR/TT1MEM.DNS, or just the file
// name) or from pgd\ beside TTNative.exe.
std::unordered_map<std::int32_t, std::string> pgd_candidate_paths;

void note_pgd_candidate(std::int32_t fd, const std::string &psp_path, const std::filesystem::path &native) {
    std::ifstream input(native, std::ios::binary);
    char magic[4]{};
    input.read(magic, 4);
    if (input.gcount() == 4 && magic[0] == '\0' && magic[1] == 'P' && magic[2] == 'G' && magic[3] == 'D')
        pgd_candidate_paths[fd] = psp_path;
    else
        pgd_candidate_paths.erase(fd);
}

std::filesystem::path find_decrypted_pgd(const std::string &psp_path) {
    std::string relative = psp_path.substr(psp_path.find(':') == std::string::npos ? 0u : psp_path.find(':') + 1u);
    while (!relative.empty() && (relative.front() == '/' || relative.front() == '\\')) relative.erase(0u, 1u);
    std::vector<std::filesystem::path> roots;
    if (const char *dir = std::getenv("PSPRECOMP_PGD_DIR"); dir != nullptr && *dir != '\0') roots.emplace_back(dir);
    const ::tt::TtConfiguration &config = ::tt::tt_configuration();
    if (config.initialized && !config.executable_directory.empty()) roots.push_back(config.executable_directory / "pgd");
    std::error_code error;
    for (const auto &root : roots) {
        for (const auto &candidate : {root / std::filesystem::path(relative), root / std::filesystem::path(relative).filename()}) {
            if (!std::filesystem::is_regular_file(candidate, error)) continue;
            std::ifstream input(candidate, std::ios::binary);
            char magic[4]{};
            input.read(magic, 4);
            if (input.gcount() == 4 && !(magic[0] == '\0' && magic[1] == 'P' && magic[2] == 'G' && magic[3] == 'D'))
                return candidate;
        }
    }
    return {};
}

bool hle_trace_enabled() {
    static const bool enabled = std::getenv("PSPRECOMP_HLE_TRACE") != nullptr;
    return enabled;
}

// ---------------------------------------------------------------------------------------------------------------
// Lightweight mutexes. The guest owns a 32-byte SceLwMutexWorkarea: lockLevel @0, lockThread @4, attr @8,
// numWaitThreads @0xC, uid @0x10. The host keeps the waiters.
struct LwMutexWaiter {
    std::int32_t uid{};
    psprecomp::AllegrexContext context{};
    std::int32_t count{};
};
struct LwMutexRecord {
    std::string name;
    std::uint32_t workarea{};
    std::uint32_t attributes{};
    std::vector<LwMutexWaiter> waiters;
};
struct LwMutexTable {
    std::int32_t next_uid{0x700};
    std::unordered_map<std::int32_t, LwMutexRecord> mutexes;
};
LwMutexTable lw_mutex_table;

constexpr std::uint32_t kLwMutexNotFound = 0x800201CAu;
constexpr std::uint32_t kLwMutexLocked = 0x800201CBu;
constexpr std::uint32_t kLwMutexUnlocked = 0x800201CCu;
constexpr std::uint32_t kLwMutexUnlockUnderflow = 0x800201CEu;
constexpr std::uint32_t kLwMutexRecursiveNotAllowed = 0x800201CFu;
constexpr std::uint32_t kLwMutexAttrRecursive = 0x200u;

LwMutexRecord *find_lw_mutex(psprecomp::Runtime &rt, std::uint32_t workarea) {
    if (workarea == 0u || !rt.memory().contains(workarea, 0x20u)) return nullptr;
    const auto uid = static_cast<std::int32_t>(rt.memory().load32(workarea + 0x10u));
    const auto found = lw_mutex_table.mutexes.find(uid);
    if (found == lw_mutex_table.mutexes.end() || found->second.workarea != workarea) return nullptr;
    return &found->second;
}

std::uint32_t current_thread_id_for_lock() {
    // module_start runs as uid 0 in this host; a lock owner of 0 would read as "unlocked" to guest code that checks
    // lockThread, so it is reported as a distinct id.
    return thread_table.current_uid == 0 ? 0xFFFFu : static_cast<std::uint32_t>(thread_table.current_uid);
}

// ---------------------------------------------------------------------------------------------------------------
// Utility dialogs other than savedata: message dialog, screenshot, game-data install. Each runs the common
// INIT -> VISIBLE -> QUIT -> FINISHED -> NONE state machine with no on-screen UI; the message dialog answers YES.
struct SimpleUtilityDialog {
    const char *name{};
    UtilityStatus status{UtilityStatus::None};
    std::uint32_t parameter_address{};
};
SimpleUtilityDialog msg_dialog{"msg_dialog"};
SimpleUtilityDialog screenshot_dialog{"screenshot"};
SimpleUtilityDialog gamedata_install_dialog{"gamedata_install"};
std::unordered_set<std::uint32_t> loaded_utility_modules;

struct LowLevelAtrac {
    std::uint32_t codec{};
    std::uint32_t source_channels{2u};
    std::uint32_t output_channels{2u};
    std::uint32_t bytes_per_frame{};
    std::unique_ptr<tt::Atrac3PlusFrameDecoder> decoder;
    std::uint64_t frames{};
    std::uint64_t failed_frames{};
};
std::array<LowLevelAtrac, 6> low_level_atrac{};

std::uint32_t main_module_start{0x08804000u};
std::uint32_t main_module_end{};
constexpr std::int32_t kMainModuleUid = 0x3FF;

void reset_tt_boot_hle_state(std::uint32_t user_arena_start) {
    lw_mutex_table = LwMutexTable{};
    msg_dialog.status = screenshot_dialog.status = gamedata_install_dialog.status = UtilityStatus::None;
    loaded_utility_modules.clear();
    for (auto &state : low_level_atrac) state = LowLevelAtrac{};
    main_module_end = user_arena_start;
}

void install_tt_boot_hle(psprecomp::Runtime &runtime, std::uint32_t user_arena_start) {
    reset_tt_boot_hle_state(user_arena_start);

    // ---- Kernel_Library ----------------------------------------------------------------------------------------
    // Interrupts are not modelled on the guest CPU; suspend returns a non-zero "were enabled" flag for resume.
    runtime.register_hle("Kernel_Library", 0x092968F4u, // sceKernelCpuSuspendIntr
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, 1u); });
    runtime.register_hle("Kernel_Library", 0x5F10D406u, // sceKernelCpuResumeIntr
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { set_success(ctx); });
    runtime.register_hle("Kernel_Library", 0x1839852Au, // sceKernelMemcpy(dst, src, size) -> dst
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t dst = ctx.gpr[4], src = ctx.gpr[5], size = ctx.gpr[6];
            if (size != 0u && rt.memory().contains(dst, size) && rt.memory().contains(src, size)) {
                std::uint8_t *d = rt.memory().raw_pointer(dst, size);
                const std::uint8_t *s = rt.memory().raw_pointer(src, size);
                if (d != nullptr && s != nullptr) std::memmove(d, s, size);
            }
            ctx.set_gpr(2, dst);
        });
    runtime.register_hle("Kernel_Library", 0xA089ECA4u, // sceKernelMemset(dst, value, size) -> dst
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t dst = ctx.gpr[4], size = ctx.gpr[6];
            if (size != 0u && rt.memory().contains(dst, size)) {
                if (std::uint8_t *d = rt.memory().raw_pointer(dst, size))
                    std::memset(d, static_cast<int>(ctx.gpr[5] & 0xFFu), size);
            }
            ctx.set_gpr(2, dst);
        });

    // sceKernelGetThreadId: newer SDKs import it from Kernel_Library as well as ThreadManForUser.
    runtime.register_hle("Kernel_Library", 0x293B45B8u,
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            ctx.set_gpr(2, static_cast<std::uint32_t>(thread_table.current_uid));
        });

    // sceKernelCreateLwMutex(workarea, name, attr, initialCount, option)
    runtime.register_hle("ThreadManForUser", 0x19CFF145u,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t workarea = ctx.gpr[4];
            if (workarea == 0u || !rt.memory().contains(workarea, 0x20u)) {
                ctx.set_gpr(2, 0x800200D3u);
                return;
            }
            const std::string name = ctx.gpr[5] != 0u ? rt.memory().read_c_string(ctx.gpr[5], 32u) : "lwmutex";
            const std::uint32_t attributes = ctx.gpr[6];
            const auto initial = static_cast<std::int32_t>(ctx.gpr[7]);
            if (initial < 0 || (initial > 1 && (attributes & kLwMutexAttrRecursive) == 0u)) {
                ctx.set_gpr(2, 0x800201BDu); // SCE_KERNEL_ERROR_ILLEGAL_COUNT
                return;
            }
            const std::int32_t uid = lw_mutex_table.next_uid++;
            lw_mutex_table.mutexes.emplace(uid, LwMutexRecord{name, workarea, attributes, {}});
            rt.memory().store32(workarea + 0x0u, static_cast<std::uint32_t>(initial));
            rt.memory().store32(workarea + 0x4u, initial > 0 ? current_thread_id_for_lock() : 0u);
            rt.memory().store32(workarea + 0x8u, attributes);
            rt.memory().store32(workarea + 0xCu, 0u);
            rt.memory().store32(workarea + 0x10u, static_cast<std::uint32_t>(uid));
            if (hle_trace_enabled())
                std::cerr << "[lwmutex] create uid=" << uid << " name=\"" << name << "\" work="
                          << psprecomp::hex32(workarea) << " attr=" << psprecomp::hex32(attributes) << "\n";
            set_success(ctx);
        });
    // sceKernelDeleteLwMutex(workarea)
    runtime.register_hle("ThreadManForUser", 0x60107536u,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            LwMutexRecord *mutex = find_lw_mutex(rt, ctx.gpr[4]);
            if (mutex == nullptr) {
                ctx.set_gpr(2, kLwMutexNotFound);
                return;
            }
            for (auto &waiter : mutex->waiters) {
                waiter.context.set_gpr(2, 0x800201B5u); // SCE_KERNEL_ERROR_WAIT_DELETE
                enqueue_continuation(waiter.uid, waiter.context);
            }
            const auto uid = static_cast<std::int32_t>(rt.memory().load32(ctx.gpr[4] + 0x10u));
            rt.memory().zero(ctx.gpr[4], 0x20u);
            lw_mutex_table.mutexes.erase(uid);
            set_success(ctx);
            (void)preempt_if_higher_priority(ctx, "lwmutex-delete");
        });
    // sceKernelLockLwMutex(workarea, count, timeout) / sceKernelLockLwMutexCB. The timeout is not modelled.
    auto lw_mutex_lock = [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
        const std::uint32_t workarea = ctx.gpr[4];
        const auto count = static_cast<std::int32_t>(ctx.gpr[5]);
        LwMutexRecord *mutex = find_lw_mutex(rt, workarea);
        if (mutex == nullptr) {
            ctx.set_gpr(2, kLwMutexNotFound);
            return;
        }
        if (count <= 0 || (count > 1 && (mutex->attributes & kLwMutexAttrRecursive) == 0u)) {
            ctx.set_gpr(2, 0x800201BDu);
            return;
        }
        const auto level = static_cast<std::int32_t>(rt.memory().load32(workarea));
        const std::uint32_t owner = rt.memory().load32(workarea + 4u);
        const std::uint32_t self = current_thread_id_for_lock();
        if (level == 0) {
            rt.memory().store32(workarea, static_cast<std::uint32_t>(count));
            rt.memory().store32(workarea + 4u, self);
            set_success(ctx);
            return;
        }
        if (owner == self) {
            if ((mutex->attributes & kLwMutexAttrRecursive) == 0u) {
                ctx.set_gpr(2, kLwMutexRecursiveNotAllowed);
                return;
            }
            rt.memory().store32(workarea, static_cast<std::uint32_t>(level + count));
            set_success(ctx);
            return;
        }
        const psprecomp::AllegrexContext suspended = make_wait_context(ctx);
        mutex->waiters.push_back(LwMutexWaiter{thread_table.current_uid, suspended, count});
        rt.memory().store32(workarea + 0xCu, static_cast<std::uint32_t>(mutex->waiters.size()));
        (void)suspend_current_thread(rt, ctx, suspended, "lwmutex " + mutex->name);
    };
    runtime.register_hle("Kernel_Library", 0xBEA46419u, lw_mutex_lock);
    runtime.register_hle("Kernel_Library", 0x1FC64E09u, lw_mutex_lock);
    // sceKernelUnlockLwMutex(workarea, count)
    runtime.register_hle("Kernel_Library", 0x15B6446Bu,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t workarea = ctx.gpr[4];
            const auto count = static_cast<std::int32_t>(ctx.gpr[5]);
            LwMutexRecord *mutex = find_lw_mutex(rt, workarea);
            if (mutex == nullptr) {
                ctx.set_gpr(2, kLwMutexNotFound);
                return;
            }
            const auto level = static_cast<std::int32_t>(rt.memory().load32(workarea));
            if (level == 0 || rt.memory().load32(workarea + 4u) != current_thread_id_for_lock()) {
                ctx.set_gpr(2, kLwMutexUnlocked);
                return;
            }
            if (count <= 0 || count > level) {
                ctx.set_gpr(2, kLwMutexUnlockUnderflow);
                return;
            }
            const std::int32_t remaining = level - count;
            rt.memory().store32(workarea, static_cast<std::uint32_t>(remaining));
            if (remaining == 0) {
                rt.memory().store32(workarea + 4u, 0u);
                if (!mutex->waiters.empty()) {
                    LwMutexWaiter next = mutex->waiters.front();
                    mutex->waiters.erase(mutex->waiters.begin());
                    rt.memory().store32(workarea, static_cast<std::uint32_t>(next.count));
                    rt.memory().store32(workarea + 4u,
                        next.uid == 0 ? 0xFFFFu : static_cast<std::uint32_t>(next.uid));
                    rt.memory().store32(workarea + 0xCu, static_cast<std::uint32_t>(mutex->waiters.size()));
                    next.context.set_gpr(2, 0u);
                    enqueue_continuation(next.uid, next.context);
                }
            }
            set_success(ctx);
            (void)preempt_if_higher_priority(ctx, "lwmutex-unlock");
        });

    // ---- LoadExecForUser / ModuleMgrForUser ----------------------------------------------------------------------
    runtime.register_hle("LoadExecForUser", 0x05572A5Fu, // sceKernelExitGame
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &) { rt.stop("Game called sceKernelExitGame"); });
    runtime.register_hle("ModuleMgrForUser", 0x8F2DF740u, // sceKernelStopUnloadSelfModuleWithStatus
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            rt.stop("Game unloaded its own module (status " + psprecomp::hex32(ctx.gpr[5]) + ")");
        });
    runtime.register_hle("ModuleMgrForUser", 0xD8B73127u, // sceKernelGetModuleIdByAddress(address)
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t address = ctx.gpr[4] & 0x3FFFFFFFu;
            const bool inside = address >= main_module_start && address < main_module_end;
            ctx.set_gpr(2, inside ? static_cast<std::uint32_t>(kMainModuleUid) : 0x8002012Eu);
        });
    runtime.register_hle("ModuleMgrForUser", 0xF0A26395u, // sceKernelGetModuleId
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            ctx.set_gpr(2, static_cast<std::uint32_t>(kMainModuleUid));
        });

    // ---- StdioForUser --------------------------------------------------------------------------------------------
    runtime.register_hle("StdioForUser", 0x172D316Eu, // sceKernelStdin
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, 0u); });
    runtime.register_hle("StdioForUser", 0xA6BAB2E9u, // sceKernelStdout
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, 1u); });
    runtime.register_hle("StdioForUser", 0xF78BA90Au, // sceKernelStderr
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, 2u); });

    // ---- SysMemUserForUser ---------------------------------------------------------------------------------------
    runtime.register_hle("SysMemUserForUser", 0x13A5ABEFu, // sceKernelPrintf(format, ...): logged unformatted
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            if (ctx.gpr[4] != 0u) std::cerr << "[guest-printf] " << rt.memory().read_c_string(ctx.gpr[4], 1024u) << "\n";
            set_success(ctx);
        });
    runtime.register_hle("SysMemUserForUser", 0xF919F628u, // sceKernelTotalFreeMemSize
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t low = (partition_table.next_address + 0xFFu) & ~0xFFu;
            const std::uint32_t high = thread_table.next_stack_top & ~0xFFu;
            ctx.set_gpr(2, high > low ? high - low : 0u);
        });

    // ---- ThreadManForUser ----------------------------------------------------------------------------------------
    runtime.register_hle("ThreadManForUser", 0x94AA61EEu, // sceKernelGetThreadCurrentPriority
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            ctx.set_gpr(2, thread_priority(thread_table.current_uid) == 0xFFFFFFFFu
                ? 32u : thread_priority(thread_table.current_uid));
        });
    // sceKernelReferThreadStatus(uid, SceKernelThreadInfo *info); uid 0 = the calling thread.
    runtime.register_hle("ThreadManForUser", 0x17C1684Eu,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const auto requested = static_cast<std::int32_t>(ctx.gpr[4]);
            const std::int32_t uid = requested == 0 ? thread_table.current_uid : requested;
            const auto found = thread_table.threads.find(uid);
            const std::uint32_t info = ctx.gpr[5];
            if (found == thread_table.threads.end()) {
                ctx.set_gpr(2, 0x80020198u);
                return;
            }
            if (info == 0u || !rt.memory().contains(info, 4u)) {
                ctx.set_gpr(2, 0x800200D3u);
                return;
            }
            const std::uint32_t size = std::min<std::uint32_t>(rt.memory().load32(info), 0x68u);
            if (!rt.memory().contains(info, size)) {
                ctx.set_gpr(2, 0x800200D3u);
                return;
            }
            std::array<std::uint8_t, 0x68> block{};
            const ThreadRecord &thread = found->second;
            auto put32 = [&block](std::size_t offset, std::uint32_t value) {
                std::memcpy(block.data() + offset, &value, 4u);
            };
            put32(0x00, size);
            std::memcpy(block.data() + 0x04, thread.name.data(), std::min<std::size_t>(thread.name.size(), 31u));
            put32(0x24, thread.attributes);
            std::uint32_t status = 0x2u; // READY
            switch (thread.state) {
            case ThreadState::Created: status = 0x10u; break;   // DORMANT
            case ThreadState::Running: status = 0x1u; break;
            case ThreadState::Ready: status = 0x2u; break;
            case ThreadState::Sleeping:
            case ThreadState::Delayed:
            case ThreadState::IoDeferred: status = 0x4u; break; // WAIT
            case ThreadState::Completed: status = 0x10u; break;
            }
            if (uid == thread_table.current_uid) status = 0x1u;
            if (thread.externally_suspended) status |= 0x8u;
            put32(0x28, status);
            put32(0x2C, thread.entry);
            put32(0x30, thread.stack_bottom);
            put32(0x34, thread.stack_size);
            put32(0x38, 0u);
            put32(0x3C, thread.priority);
            put32(0x40, thread.priority);
            put32(0x4C, thread.wakeup_count);
            put32(0x50, thread.exit_status);
            rt.memory().copy_in(info, std::span<const std::uint8_t>(block.data(), size));
            set_success(ctx);
        });
    // sceKernelReferEventFlagStatus(uid, SceKernelEventFlagInfo *info)
    runtime.register_hle("ThreadManForUser", 0xA66B0120u,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const auto found = event_flag_table.flags.find(static_cast<std::int32_t>(ctx.gpr[4]));
            const std::uint32_t info = ctx.gpr[5];
            if (found == event_flag_table.flags.end()) {
                ctx.set_gpr(2, 0x8002019Au);
                return;
            }
            if (info == 0u || !rt.memory().contains(info, 4u)) {
                ctx.set_gpr(2, 0x800200D3u);
                return;
            }
            const std::uint32_t size = std::min<std::uint32_t>(rt.memory().load32(info), 0x34u);
            if (!rt.memory().contains(info, size)) {
                ctx.set_gpr(2, 0x800200D3u);
                return;
            }
            std::array<std::uint8_t, 0x34> block{};
            const EventFlagRecord &flag = found->second;
            auto put32 = [&block](std::size_t offset, std::uint32_t value) {
                std::memcpy(block.data() + offset, &value, 4u);
            };
            put32(0x00, size);
            std::memcpy(block.data() + 0x04, flag.name.data(), std::min<std::size_t>(flag.name.size(), 31u));
            put32(0x24, flag.attributes);
            put32(0x28, flag.initial_pattern);
            put32(0x2C, flag.current_pattern);
            put32(0x30, static_cast<std::uint32_t>(flag.waiters.size()));
            rt.memory().copy_in(info, std::span<const std::uint8_t>(block.data(), size));
            set_success(ctx);
        });

    // ---- UtilsForUser --------------------------------------------------------------------------------------------
    runtime.register_hle("UtilsForUser", 0x27CC57F0u, // sceKernelLibcTime(time_t *t)
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const auto now = static_cast<std::uint32_t>(std::time(nullptr));
            if (ctx.gpr[4] != 0u && rt.memory().contains(ctx.gpr[4], 4u)) rt.memory().store32(ctx.gpr[4], now);
            ctx.set_gpr(2, now);
        });
    runtime.register_hle("UtilsForUser", 0x71EC4271u, // sceKernelLibcGettimeofday(timeval *tv, timezone *tz)
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const auto now = std::chrono::system_clock::now().time_since_epoch();
            const auto usec = std::chrono::duration_cast<std::chrono::microseconds>(now).count();
            if (ctx.gpr[4] != 0u && rt.memory().contains(ctx.gpr[4], 8u)) {
                rt.memory().store32(ctx.gpr[4], static_cast<std::uint32_t>(usec / 1'000'000));
                rt.memory().store32(ctx.gpr[4] + 4u, static_cast<std::uint32_t>(usec % 1'000'000));
            }
            if (ctx.gpr[5] != 0u && rt.memory().contains(ctx.gpr[5], 8u)) {
                rt.memory().store32(ctx.gpr[5], 0u);
                rt.memory().store32(ctx.gpr[5] + 4u, 0u);
            }
            set_success(ctx);
        });
    runtime.register_hle("UtilsForUser", 0x91E4F6A7u, // sceKernelLibcClock: microseconds of CPU time
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            ctx.set_gpr(2, static_cast<std::uint32_t>(system_time_microseconds()));
        });

    // ---- IoFileMgrForUser ----------------------------------------------------------------------------------------
    runtime.register_hle("IoFileMgrForUser", 0x42EC03ACu, // sceIoWrite(fd, data, size)
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const auto fd = static_cast<std::int32_t>(ctx.gpr[4]);
            const std::uint32_t data = ctx.gpr[5], size = ctx.gpr[6];
            if (size != 0u && !rt.memory().contains(data, size)) {
                ctx.set_gpr(2, 0x800200D3u);
                return;
            }
            if (fd == 1 || fd == 2) {
                std::string text(size, '\0');
                for (std::uint32_t i = 0u; i < size; ++i) text[i] = static_cast<char>(rt.memory().load8(data + i));
                while (!text.empty() && (text.back() == '\n' || text.back() == '\r')) text.pop_back();
                std::cerr << "[guest-" << (fd == 1 ? "stdout" : "stderr") << "] " << text << "\n";
                ctx.set_gpr(2, size);
                return;
            }
            const auto it = file_table.files.find(fd);
            if (it == file_table.files.end()) {
                ctx.set_gpr(2, 0x80020323u); // SCE_KERNEL_ERROR_BADF
                return;
            }
            if (size != 0u) {
                const std::uint8_t *source = rt.memory().raw_pointer(data, size);
                it->second.clear();
                it->second.write(reinterpret_cast<const char *>(source), static_cast<std::streamsize>(size));
                it->second.flush();
            }
            ctx.set_gpr(2, it->second.good() ? size : 0x80010005u);
        });
    runtime.register_hle("IoFileMgrForUser", 0x06A70004u, // sceIoMkdir(path, mode)
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::string path = rt.memory().read_c_string(ctx.gpr[4]);
            std::error_code error;
            const auto native = guest_native_path(rt, path);
            if (std::filesystem::exists(native, error)) {
                ctx.set_gpr(2, 0x80010011u); // EEXIST
                return;
            }
            std::filesystem::create_directories(native, error);
            if (hle_trace_enabled()) std::cerr << "[io] mkdir \"" << path << "\" -> " << native.string() << "\n";
            ctx.set_gpr(2, error ? 0x80010002u : 0u);
        });
    runtime.register_hle("IoFileMgrForUser", 0x779103A0u, // sceIoRename(old, new)
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            std::error_code error;
            const auto from = guest_native_path(rt, rt.memory().read_c_string(ctx.gpr[4]));
            const auto to = guest_native_path(rt, rt.memory().read_c_string(ctx.gpr[5]));
            if (!std::filesystem::exists(from, error)) {
                ctx.set_gpr(2, 0x80010002u);
                return;
            }
            std::filesystem::rename(from, to, error);
            ctx.set_gpr(2, error ? 0x80010005u : 0u);
        });
    // sceIoIoctl(fd, command, in, inlen, out, outlen): device controls (UMD read-ahead, file-sector queries) have
    // nothing to do on host files; the output buffer is cleared.
    runtime.register_hle("IoFileMgrForUser", 0x63632449u,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t out = ctx.gpr[8], out_length = ctx.gpr[9];
            const auto fd = static_cast<std::int32_t>(ctx.gpr[4]);
            if (hle_trace_enabled())
                std::cerr << "[io] ioctl fd=" << fd << " cmd=" << psprecomp::hex32(ctx.gpr[5]) << "\n";
            if (ctx.gpr[5] == 0x04100001u && file_table.cpk_folder_handles.contains(fd)) {
                set_success(ctx);   // TT1MEM.DNS unpacked by the setup: the folder is already plaintext
                return;
            }
            if (ctx.gpr[5] == 0x04100001u) { // PGD key: switch the handle to the plaintext
                const auto candidate = pgd_candidate_paths.find(fd);
                const auto file = file_table.files.find(fd);
                if (candidate == pgd_candidate_paths.end() || file == file_table.files.end()) {
                    ctx.set_gpr(2, 0x80010016u); // not a PGD file
                    return;
                }
                const std::filesystem::path decrypted = find_decrypted_pgd(candidate->second);
                if (decrypted.empty()) {
                    rt.stop("PGD-encrypted file " + candidate->second +
                            " needs a decrypted copy: set PSPRECOMP_PGD_DIR to a folder holding it under the same "
                            "relative path (PSP_GAME/...) or put it in pgd\\ beside TTNative.exe");
                    return;
                }
                std::fstream plain(decrypted, std::ios::binary | std::ios::in);
                if (!plain) {
                    ctx.set_gpr(2, 0x80010002u);
                    return;
                }
                file->second = std::move(plain);
                remember_opened_native_file(decrypted); // movies inside the install CPK are found there
                const std::string psp_path = candidate->second;
                pgd_candidate_paths.erase(candidate);
                static std::unordered_set<std::string> reported;
                if (reported.insert(decrypted.string()).second)
                    std::cerr << "[io] PGD " << psp_path << " -> decrypted copy " << decrypted.string() << "\n";
                set_success(ctx);
                return;
            }
            if (out != 0u && out_length != 0u && out_length <= 0x1000u && rt.memory().contains(out, out_length))
                rt.memory().zero(out, out_length);
            set_success(ctx);
        });

    // ---- small libraries -----------------------------------------------------------------------------------------
    runtime.register_hle("sceCtrl", 0xA7144800u, // sceCtrlSetIdleCancelThreshold
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { set_success(ctx); });
    runtime.register_hle("sceGe_user", 0x4C06E472u, // sceGeContinue: lists run to completion on enqueue
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { set_success(ctx); });
    runtime.register_hle("sceGe_user", 0xB448EC0Du, // sceGeBreak
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { set_success(ctx); });
    runtime.register_hle("sceHprm", 0x7E69EDA4u, // sceHprmIsHeadphoneExist
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, 0u); });
    runtime.register_hle("sceImpose", 0x36AA6E91u, // sceImposeSetLanguageMode(language, button)
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { set_success(ctx); });
    runtime.register_hle("scePower", 0x469989ADu, // scePower_469989AD(pll, cpu, bus): clock change
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { set_success(ctx); });
    runtime.register_hle("sceAudio", 0x43196845u, // sceAudioOutput2Release
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            if (!audio_channels[8].reserved) {
                ctx.set_gpr(2, 0x80268002u);
                return;
            }
            audio_channels[8] = {};
            tt::audio_output_reset_channel(8u);
            set_success(ctx);
        });

    // ---- sceRtc --------------------------------------------------------------------------------------------------
    runtime.register_hle("sceRtc", 0x57726BC1u, // sceRtcGetDayOfWeek(year, month, day) -> 0 = Sunday
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            int y = static_cast<int>(ctx.gpr[4]);
            const int m = static_cast<int>(ctx.gpr[5]);
            const int d = static_cast<int>(ctx.gpr[6]);
            static constexpr int offsets[] = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
            if (m < 1 || m > 12) {
                ctx.set_gpr(2, 0u);
                return;
            }
            if (m < 3) y -= 1;
            ctx.set_gpr(2, static_cast<std::uint32_t>((y + y / 4 - y / 100 + y / 400 + offsets[m - 1] + d) % 7));
        });
    runtime.register_hle("sceRtc", 0xF2A4AFE5u, // sceRtcTickAddSeconds(u64 *dst, const u64 *src, s64 seconds)
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t dst = ctx.gpr[4], src = ctx.gpr[5];
            if (!rt.memory().contains(dst, 8u) || !rt.memory().contains(src, 8u)) {
                ctx.set_gpr(2, 0x800200D3u);
                return;
            }
            const std::int64_t seconds = static_cast<std::int64_t>(
                static_cast<std::uint64_t>(ctx.gpr[6]) | (static_cast<std::uint64_t>(ctx.gpr[7]) << 32u));
            const std::uint64_t tick = static_cast<std::uint64_t>(rt.memory().load32(src)) |
                (static_cast<std::uint64_t>(rt.memory().load32(src + 4u)) << 32u);
            const std::uint64_t result = tick + static_cast<std::uint64_t>(seconds * 1'000'000);
            rt.memory().store32(dst, static_cast<std::uint32_t>(result));
            rt.memory().store32(dst + 4u, static_cast<std::uint32_t>(result >> 32u));
            set_success(ctx);
        });

    // ---- sceSasCore ----------------------------------------------------------------------------------------------
    runtime.register_hle("sceSasCore", 0xBD11B7C2u, // __sceSasGetGrain(core)
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, sas_state.grain_size); });
    runtime.register_hle("sceSasCore", 0xD1E0A01Eu, // __sceSasSetGrain(core, grain)
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t grain = ctx.gpr[5];
            if (grain < 0x40u || grain > 0x800u || (grain & 0x1Fu) != 0u) {
                ctx.set_gpr(2, 0x80420001u); // SAS invalid grain
                return;
            }
            sas_state.grain_size = grain;
            set_success(ctx);
        });
    runtime.register_hle("sceSasCore", 0xE175EF66u, // __sceSasGetOutputmode(core)
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { ctx.set_gpr(2, sas_state.output_mode); });
    runtime.register_hle("sceSasCore", 0xE855BF76u, // __sceSasSetOutputmode(core, mode)
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            if (ctx.gpr[5] > 1u) {
                ctx.set_gpr(2, 0x80420003u);
                return;
            }
            sas_state.output_mode = ctx.gpr[5];
            set_success(ctx);
        });
    runtime.register_hle("sceSasCore", 0x07F58C24u, // __sceSasGetAllEnvelopeHeights(core, int heights[32])
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t heights = ctx.gpr[5];
            if (!rt.memory().contains(heights, 32u * 4u)) {
                ctx.set_gpr(2, 0x800200D3u);
                return;
            }
            for (std::uint32_t voice = 0u; voice < 32u; ++voice)
                rt.memory().store32(heights + voice * 4u, sas_state.voices[voice].envelope_height);
            set_success(ctx);
        });
    // __sceSasSetVoicePCM(core, voice, buffer, samples, loop): a voice that plays `samples` signed 16-bit mono samples
    // from `buffer`; `loop` >= 0 is the sample index it jumps back to at the end, a negative value stops the voice.
    runtime.register_hle("sceSasCore", 0xE1CD9561u,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            auto *voice = sas_voice(ctx.gpr[4], static_cast<std::int32_t>(ctx.gpr[5]), ctx);
            if (!voice) return;
            const std::uint32_t address = ctx.gpr[6];
            const auto samples = static_cast<std::int32_t>(ctx.gpr[7]);
            const auto loop = static_cast<std::int32_t>(ctx.gpr[8]);
            if (samples <= 0 || samples > 0x10000) {
                ctx.set_gpr(2, kSasErrorInvalidParameter);
                return;
            }
            if (!rt.memory().contains(address, static_cast<std::size_t>(samples) * 2u)) {
                set_success(ctx);
                return;
            }
            static int reported = 0;
            if (reported < 8) {
                ++reported;
                std::cerr << "[sas] PCM voice=" << static_cast<std::int32_t>(ctx.gpr[5])
                          << " buffer=" << psprecomp::hex32(address) << " samples=" << samples
                          << " loop=" << loop << " pitch=" << voice->pitch << "\n";
            }
            voice->type = SasVoiceType::Pcm;
            voice->data_address = address;
            voice->data_size = samples;
            voice->pcm_loop_start = loop;
            voice->loop = loop >= 0;
            sas_reset_decoder(*voice);
            if (voice->on) voice->playing = true;
            set_success(ctx);
        });

    // ---- sceAtrac3plus low-level --------------------------------------------------------------------------------
    // CRI Atom's "CRI Atom Atrac Decode" thread decodes ATRAC3+ itself: sceAtracGetAtracID(codec) reserves an id,
    // sceAtracLowLevelInitDecoder(id, {sourceChannels, outputChannels, sourceBytesPerFrame}) sets the frame format,
    // and each sceAtracLowLevelDecode(id, src, *srcConsumed, dst, *dstBytes) turns one frame into 2048 samples per
    // output channel (signed 16-bit, interleaved).
    runtime.register_hle("sceAtrac3plus", 0x780F88D1u, // sceAtracGetAtracID(codecType)
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t codec = ctx.gpr[4];
            if (codec != 0x1000u && codec != 0x1001u) {
                ctx.set_gpr(2, 0x80630004u); // ATRAC_ERROR_INVALID_CODECTYPE
                return;
            }
            for (std::size_t id = 0; id < atrac_contexts.size(); ++id) {
                if (!atrac_contexts[id].allocated) {
                    close_atrac_decoder(atrac_contexts[id]);
                    atrac_contexts[id] = AtracContextState{};
                    atrac_contexts[id].allocated = true;
                    atrac_contexts[id].header.atrac3plus = codec == 0x1000u;
                    low_level_atrac[id] = LowLevelAtrac{};
                    low_level_atrac[id].codec = codec;
                    if (hle_trace_enabled() || std::getenv("PSPRECOMP_AUDIO_DIAG") != nullptr)
                        std::cerr << "[atrac] low-level id=" << id << " codec=" << psprecomp::hex32(codec) << "\n";
                    ctx.set_gpr(2, static_cast<std::uint32_t>(id));
                    return;
                }
            }
            ctx.set_gpr(2, 0x80630003u); // ATRAC_ERROR_NO_ATRACID
        });
    runtime.register_hle("sceAtrac3plus", 0x132F1ECAu, // sceAtracReinit(at3Count, at3plusCount)
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { set_success(ctx); });
    runtime.register_hle("sceAtrac3plus", 0x1575D64Bu, // sceAtracLowLevelInitDecoder(id, params)
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t id = ctx.gpr[4], params = ctx.gpr[5];
            if (id >= atrac_contexts.size() || !atrac_contexts[id].allocated) {
                ctx.set_gpr(2, 0x80630005u);
                return;
            }
            if (!rt.memory().contains(params, 12u)) {
                ctx.set_gpr(2, 0x800200D3u);
                return;
            }
            LowLevelAtrac &state = low_level_atrac[id];
            state.source_channels = rt.memory().load32(params);
            state.output_channels = rt.memory().load32(params + 4u);
            state.bytes_per_frame = rt.memory().load32(params + 8u);
            if (state.output_channels == 0u || state.output_channels > 2u) state.output_channels = 2u;
            state.decoder = std::make_unique<tt::Atrac3PlusFrameDecoder>();
            const bool opened = state.decoder->open(state.source_channels, state.bytes_per_frame,
                                                    state.codec == 0x1000u);
            std::cerr << "[atrac] low-level init id=" << id << " codec=" << psprecomp::hex32(state.codec)
                      << " channels=" << state.source_channels << "->" << state.output_channels
                      << " frame=" << state.bytes_per_frame
                      << " decoder=" << (opened ? (state.codec == 0x1000u ? "atrac3p" : "atrac3") : "none (silence)")
                      << "\n";
            set_success(ctx);
        });
    runtime.register_hle("sceAtrac3plus", 0x0C116E1Bu, // sceAtracLowLevelDecode(id, src, *srcConsumed, dst, *dstBytes)
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t id = ctx.gpr[4];
            if (id >= atrac_contexts.size() || !atrac_contexts[id].allocated) {
                ctx.set_gpr(2, 0x80630005u);
                return;
            }
            LowLevelAtrac &state = low_level_atrac[id];
            const std::uint32_t source = ctx.gpr[5], consumed_ptr = ctx.gpr[6];
            const std::uint32_t destination = ctx.gpr[7], written_ptr = ctx.gpr[8];
            const std::uint32_t samples = state.codec == 0x1000u ? 2048u : 1024u;
            const std::uint32_t output_bytes = samples * state.output_channels * 2u;
            if (!rt.memory().contains(destination, output_bytes)) {
                ctx.set_gpr(2, 0x800200D3u);
                return;
            }
            std::vector<std::int16_t> pcm(static_cast<std::size_t>(samples) * state.output_channels);
            std::size_t decoded = 0u;
            if (state.decoder && state.decoder->is_open() && state.bytes_per_frame != 0u &&
                rt.memory().contains(source, state.bytes_per_frame)) {
                std::vector<std::uint8_t> frame(state.bytes_per_frame);
                rt.memory().copy_out(source, frame);
                decoded = state.decoder->decode(frame, pcm, state.output_channels);
            }
            rt.memory().copy_in(destination, std::span<const std::uint8_t>(
                reinterpret_cast<const std::uint8_t *>(pcm.data()), pcm.size() * sizeof(std::int16_t)));
            if (rt.memory().contains(consumed_ptr, 4u)) rt.memory().store32(consumed_ptr, state.bytes_per_frame);
            if (rt.memory().contains(written_ptr, 4u)) rt.memory().store32(written_ptr, output_bytes);
            ++state.frames;
            if (decoded == 0u) ++state.failed_frames;
            if ((state.frames <= 2u || (state.failed_frames != 0u && state.failed_frames <= 3u && decoded == 0u)) &&
                (hle_trace_enabled() || std::getenv("PSPRECOMP_AUDIO_DIAG") != nullptr || decoded == 0u))
                std::cerr << "[atrac] low-level decode id=" << id << " frame#" << state.frames
                          << " samples=" << decoded << " failed=" << state.failed_frames << "\n";
            set_success(ctx);
        });

    // ---- sceMpeg AVC YCbCr path ----------------------------------------------------------------------------------
    // Movies decode through sceMpegAvcDecode (FFmpeg) in this host; the YCbCr variants report success and an
    // empty picture until a Time Travelers movie path needs them.
    runtime.register_hle("sceMpeg", 0x211A057Cu, // sceMpegAvcQueryYCbCrSize(mpeg, mode, width, height, *size)
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t width = ctx.gpr[6], height = ctx.gpr[7], out = ctx.gpr[8];
            if ((width & 15u) != 0u || (height & 15u) != 0u || width > 480u || height > 272u) {
                ctx.set_gpr(2, 0x806101FEu); // MPEG invalid value
                return;
            }
            if (rt.memory().contains(out, 4u)) rt.memory().store32(out, (width / 2u) * (height / 2u) * 6u + 128u);
            set_success(ctx);
        });
    runtime.register_hle("sceMpeg", 0x67179B1Bu, // sceMpegAvcInitYCbCr(mpeg, mode, width, height, buffer)
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { set_success(ctx); });
    runtime.register_hle("sceMpeg", 0xF0EB1125u, // sceMpegAvcDecodeYCbCr(mpeg, au, buffer, *init)
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            if (rt.memory().contains(ctx.gpr[7], 4u)) rt.memory().store32(ctx.gpr[7], 0u);
            static bool reported = false;
            if (!reported) {
                reported = true;
                std::cerr << "[mpeg] sceMpegAvcDecodeYCbCr returns no picture in this host\n";
            }
            set_success(ctx);
        });
    runtime.register_hle("sceMpeg", 0xF2930C9Cu, // sceMpegAvcDecodeStopYCbCr(mpeg, buffer, *status)
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            if (rt.memory().contains(ctx.gpr[6], 4u)) rt.memory().store32(ctx.gpr[6], 0u);
            set_success(ctx);
        });
    // sceMpegAvcDecodeDetail(mpeg, SceMpegAvcDecodeDetail *detail): decodeResult @0, videoFrameCount @4, width @8,
    // height @0xC, crop left/right/top/bottom @0x10-0x1C, frameStatus @0x20. The Sofdec player copies width and
    // height into its picture descriptor right after sceMpegAvcDecode.
    runtime.register_hle("sceMpeg", 0x0F6C18D7u,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const auto state = mpeg_contexts.find(ctx.gpr[4]);
            const std::uint32_t detail = ctx.gpr[5];
            if (state == mpeg_contexts.end()) {
                ctx.set_gpr(2, 0x806101FEu);
                return;
            }
            if (!rt.memory().contains(detail, 0x24u)) {
                ctx.set_gpr(2, 0x800200D3u);
                return;
            }
            const MpegContextState &mpeg = state->second;
            rt.memory().store32(detail + 0x00u, 0u);
            rt.memory().store32(detail + 0x04u, mpeg.decoded_video_frames);
            rt.memory().store32(detail + 0x08u, mpeg.header.width);
            rt.memory().store32(detail + 0x0Cu, mpeg.header.height);
            for (std::uint32_t offset = 0x10u; offset < 0x20u; offset += 4u) rt.memory().store32(detail + offset, 0u);
            rt.memory().store32(detail + 0x20u, mpeg.decoded_video_frames != 0u ? 1u : 0u);
            set_success(ctx);
        });
    // sceMpegAvcDecodeMode(mpeg, SceMpegAvcMode *mode): mode @0 (-1 = keep), pixelFormat @4 (0 = 5650, 1 = 5551,
    // 2 = 4444, 3 = 8888). Time Travelers' Sofdec player asks for a 16-bit format: its two movie buffers are
    // 512 x 272 x 2 bytes apart, and 32-bit output overran into the player object behind them.
    runtime.register_hle("sceMpeg", 0xA11C7026u,
        [](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
            const auto state = mpeg_contexts.find(ctx.gpr[4]);
            const std::uint32_t mode = ctx.gpr[5];
            if (state == mpeg_contexts.end()) {
                ctx.set_gpr(2, 0x806101FEu);
                return;
            }
            if (mode == 0u || !rt.memory().contains(mode, 8u)) {
                ctx.set_gpr(2, 0x806101FEu);
                return;
            }
            const std::uint32_t pixel_format = rt.memory().load32(mode + 4u);
            if (pixel_format > 3u) {
                ctx.set_gpr(2, 0x806101FEu);
                return;
            }
            state->second.video_pixel_mode = pixel_format;
            if (hle_trace_enabled() || std::getenv("PSPRECOMP_MPEG_DIAG") != nullptr)
                std::cerr << "[mpeg] decode mode=" << static_cast<std::int32_t>(rt.memory().load32(mode))
                          << " pixel_format=" << pixel_format << "\n";
            set_success(ctx);
        });
    runtime.register_hle("sceMpeg", 0x4571CC64u, // sceMpegAvcDecodeFlush(mpeg)
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) { set_success(ctx); });

    // ---- sceUtility ----------------------------------------------------------------------------------------------
    // sceUtilityLoadModule(id) / sceUtilityUnloadModule(id). Modules the host emulates are always present; a second
    // load of the same id reports SCE_KERNEL_ERROR_MODULE_ALREADY_LOADED like the firmware (PPSSPP returned it for
    // 0x300 / 0x302 at boot and the game carried on).
    runtime.register_hle("sceUtility", 0x2A2B3DE0u,
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            const std::uint32_t id = ctx.gpr[4];
            if (hle_trace_enabled()) std::cerr << "[utility] load module " << psprecomp::hex32(id) << "\n";
            ctx.set_gpr(2, loaded_utility_modules.insert(id).second ? 0u : 0x80020139u);
        });
    runtime.register_hle("sceUtility", 0xE49BFE92u,
        [](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
            ctx.set_gpr(2, loaded_utility_modules.erase(ctx.gpr[4]) == 1u ? 0u : 0x80111103u);
        });

    struct DialogNids {
        SimpleUtilityDialog *dialog;
        std::uint32_t init, update, get_status, shutdown;
    };
    const DialogNids dialogs[] = {
        {&msg_dialog, 0x2AD8E239u, 0x95FC253Bu, 0x9A1C91D7u, 0x67AF3428u},
        {&screenshot_dialog, 0x0251B134u, 0xAB083EA9u, 0xD81957B7u, 0xF9E0008Cu},
        {&gamedata_install_dialog, 0x24AC31EBu, 0x4AECD179u, 0xB57E95D9u, 0x32E32DCBu},
    };
    for (const DialogNids &entry : dialogs) {
        SimpleUtilityDialog *dialog = entry.dialog;
        runtime.register_hle("sceUtility", entry.init,
            [dialog](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
                const std::uint32_t parameter = ctx.gpr[4];
                if (dialog->status != UtilityStatus::None) {
                    ctx.set_gpr(2, 0x80110001u);
                    return;
                }
                if (parameter == 0u || !rt.memory().contains(parameter, 0x30u)) {
                    ctx.set_gpr(2, 0x80110004u);
                    return;
                }
                dialog->status = UtilityStatus::Init;
                dialog->parameter_address = parameter;
                rt.memory().store32(parameter + kUtilityCommonResultOffset, 0u);
                if (dialog == &msg_dialog && rt.memory().contains(parameter, 0x244u)) {
                    // SceUtilityMsgDialogParams: result @0x30, mode @0x34, errorValue @0x38, message @0x3C,
                    // options @0x23C, buttonPressed @0x240.
                    const std::uint32_t mode = rt.memory().load32(parameter + 0x34u);
                    std::cerr << "[utility] msg dialog mode=" << mode;
                    if (mode == 0u) std::cerr << " error=" << psprecomp::hex32(rt.memory().load32(parameter + 0x38u));
                    else std::cerr << " text=\"" << rt.memory().read_c_string(parameter + 0x3Cu, 512u) << "\"";
                    std::cerr << " options=" << psprecomp::hex32(rt.memory().load32(parameter + 0x23Cu)) << "\n";
                } else {
                    std::cerr << "[utility] " << dialog->name << " init param=" << psprecomp::hex32(parameter) << "\n";
                }
                set_success(ctx);
            });
        runtime.register_hle("sceUtility", entry.update,
            [dialog](psprecomp::Runtime &rt, psprecomp::AllegrexContext &ctx) {
                if (dialog->status == UtilityStatus::Init) {
                    dialog->status = UtilityStatus::Visible;
                } else if (dialog->status == UtilityStatus::Visible) {
                    const std::uint32_t parameter = dialog->parameter_address;
                    if (dialog == &msg_dialog && rt.memory().contains(parameter, 0x244u)) {
                        rt.memory().store32(parameter + 0x30u, 0u);
                        rt.memory().store32(parameter + 0x240u, 1u); // YES
                    }
                    rt.memory().store32(parameter + kUtilityCommonResultOffset, 0u);
                    dialog->status = UtilityStatus::Quit;
                } else if (dialog->status == UtilityStatus::None || dialog->status == UtilityStatus::Finished) {
                    ctx.set_gpr(2, 0x80110001u);
                    return;
                }
                set_success(ctx);
            });
        runtime.register_hle("sceUtility", entry.get_status,
            [dialog](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
                const UtilityStatus reported = dialog->status;
                ctx.set_gpr(2, static_cast<std::uint32_t>(reported));
                if (reported == UtilityStatus::Init) dialog->status = UtilityStatus::Visible;
                else if (reported == UtilityStatus::Finished) dialog->status = UtilityStatus::None;
            });
        runtime.register_hle("sceUtility", entry.shutdown,
            [dialog](psprecomp::Runtime &, psprecomp::AllegrexContext &ctx) {
                if (dialog->status != UtilityStatus::Quit) {
                    ctx.set_gpr(2, 0x80110001u);
                    return;
                }
                dialog->status = UtilityStatus::Finished;
                set_success(ctx);
            });
    }
}
