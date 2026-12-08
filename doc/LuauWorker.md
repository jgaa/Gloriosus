# Restricted Luau worker

The worker is built on Linux x86-64 and AArch64 using the pinned [Luau 0.749 release](https://github.com/luau-lang/luau/releases/tag/0.749). Only the worker links the compiler and VM. The backend probes the installed helper before advertising it and uses a fresh process for every invocation. Each worker verifies its restrictions before receiving source. Unsupported kernels, missing workers, and enclosing sandboxes that prevent the checks make the tool unavailable.

The parent launches a fixed executable with a minimal environment, a neutral working directory and framed pipes. The worker closes inherited descriptors, disables core files, applies resource ceilings and installs a default-deny Linux seccomp filter. It retains access to its input and output pipes and the syscalls needed for memory and timing. The self-test checks that opening a file and creating a socket are denied.

The worker accepts up to 64 KiB of UTF-8 source and 1 MiB of JSON data. It maps JSON null to `json_null`, arrays to 1-based tables, and objects to string-keyed tables. An empty table created by the script is an object. Input arrays retain their array identity when empty. Mixed keys, sparse arrays, cycles, unsupported types and nonfinite numbers are rejected. Only the audited base functions and selected math, table, and string functions are exposed. The worker compiles source itself and runs it in a fresh sandboxed VM and script thread.

The VM allocator is capped at 32 MiB and the process address space at 128 MiB. The JSON depth limit is 32 and the serialized response limit is 64 KiB, including up to 16 KiB of captured print data. The parent enforces a two-second wall deadline and kills and reaps the worker on cancellation or timeout. The kernel also enforces a two-second CPU limit. The VM independently exits at 100,000 interrupt safepoints. Safepoints are counted separately from instructions.

The native tests exercise successful computation, denied system APIs, JSON conversion, cycles, and terminating a runaway script. The application also requires the same OS-isolation probe inside Flatpak.
