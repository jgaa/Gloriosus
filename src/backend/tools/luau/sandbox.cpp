#include "sandbox.h"

#include <cerrno>
#include <cstddef>
#include <fcntl.h>
#include <iterator>
#include <linux/audit.h>
#include <linux/filter.h>
#include <linux/seccomp.h>
#include <sys/mman.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/syscall.h>
#include <unistd.h>

namespace gloriosus::tools::luau {
namespace {

bool limit(int resource, rlim_t maximum)
{
    const rlimit value{maximum, maximum};
    return setrlimit(resource, &value) == 0;
}

} // namespace

bool isolate()
{
#if defined(__x86_64__) && !defined(__ILP32__)
    constexpr unsigned arch = AUDIT_ARCH_X86_64;
#elif defined(__aarch64__)
    constexpr unsigned arch = AUDIT_ARCH_AARCH64;
#else
#error "Unsupported Luau worker seccomp architecture"
#endif
    // Close all inherited descriptors before lowering their limit. Old kernels or
    // outer sandboxes denying close_range or seccomp cannot run the worker.
    if (syscall(SYS_close_range, 2u, ~0u, 0u) != 0 ||
        !limit(RLIMIT_NOFILE, 2) || !limit(RLIMIT_CORE, 0) ||
        !limit(RLIMIT_CPU, 2) || !limit(RLIMIT_AS, 128 * 1024 * 1024) ||
        prctl(PR_SET_NO_NEW_PRIVS, 1, 0, 0, 0) != 0)
        return false;

#define ALLOW(call) BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_##call, 0, 1), BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW)
#define LOAD(field) BPF_STMT(BPF_LD | BPF_W | BPF_ABS, offsetof(seccomp_data, field))
    constexpr auto denied = SECCOMP_RET_ERRNO | EPERM;
    sock_filter filter[] = {
        LOAD(arch),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, arch, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_KILL_PROCESS),
        LOAD(nr),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_read, 0, 4),
        LOAD(args[0]),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, STDIN_FILENO, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, denied),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_write, 0, 4),
        LOAD(args[0]),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, STDOUT_FILENO, 0, 1),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, denied),
        BPF_JUMP(BPF_JMP | BPF_JEQ | BPF_K, SYS_mmap, 0, 6),
        LOAD(args[3]),
        BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, MAP_ANONYMOUS, 0, 3),
        LOAD(args[2]),
        BPF_JUMP(BPF_JMP | BPF_JSET | BPF_K, PROT_EXEC, 1, 0),
        BPF_STMT(BPF_RET | BPF_K, SECCOMP_RET_ALLOW),
        BPF_STMT(BPF_RET | BPF_K, denied),
        ALLOW(brk),
        ALLOW(munmap),
        ALLOW(mremap),
        ALLOW(madvise),
        ALLOW(clock_gettime),
        ALLOW(futex),
        ALLOW(rt_sigreturn),
        ALLOW(exit),
        ALLOW(exit_group),
        BPF_STMT(BPF_RET | BPF_K, denied)
    };
#undef LOAD
#undef ALLOW

    const sock_fprog program{static_cast<unsigned short>(std::size(filter)), filter};
    return syscall(SYS_seccomp, SECCOMP_SET_MODE_FILTER, 0, &program) == 0;
}

bool verifyIsolation()
{
    const auto file = openat(AT_FDCWD, "/etc/passwd", O_RDONLY);
    if (file != -1 || errno != EPERM)
        return false;
    const auto network = socket(AF_INET, SOCK_STREAM, 0);
    if (network != -1 || errno != EPERM)
        return false;
    const auto process = syscall(SYS_getppid);
    return process == -1 && errno == EPERM;
}

} // namespace gloriosus::tools::luau
