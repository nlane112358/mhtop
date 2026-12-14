# mhtop

<p align="center">
  <img src="https://img.shields.io/badge/C-11-00599C?logo=c&logoColor=white" alt="C11" />
  <img src="https://img.shields.io/badge/Platform-macOS-000000?logo=apple&logoColor=white" alt="macOS" />
  <img src="https://img.shields.io/badge/Telemetry-Mach%20%7C%20IOKit%20%7C%20libproc-0284c7" alt="Mach | IOKit | libproc" />
  <img src="https://img.shields.io/badge/UI-ncurses-16a34a" alt="ncurses" />
</p>

**Native macOS Terminal Activity Monitor — Apple Silicon Telemetry, Rosetta 2 & Sleep-Assertion Tracking, and Live Process Inspector with Zero Third-Party Dependencies.**

mhtop monitors CPU, GPU, unified memory, swap, battery, thermal state, and per-process resource usage directly through macOS system interfaces (`Mach`, `sysctl`, `IOKit`, `CoreFoundation`, and `libproc`), compiled with `clang` and system `ncurses` into a single lightweight binary.

---

## Architecture

1. **Hardware & Power Telemetry (`src/sys_cpu.c`, `src/sys_gpu.c`, `src/sys_mem.c`, `src/sys_power.c`):**
   Samples P-core / E-core topology (`hw.perflevel0/1.physicalcpu`), per-core CPU utilization deltas (`host_processor_info`), load averages, and uptime; queries `IOAccelerator` `PerformanceStatistics` via IOKit for GPU device/renderer/tiler utilization, memory usage, and model name; reads `host_statistics64`, `vm.swapusage`, and `kern.memorystatus_vm_pressure_level` for app, wired, compressed, cached-file, and swap usage; and pulls battery/AC status (`IOPSCopyPowerSourcesInfo`) plus CPU thermal level (`machdep.xcpm.cpu_thermal_level`).
2. **Process Sampling & On-Demand Inspection (`src/proc_mgr.c`, `src/proc_inspect.c`):**
   Enumerates processes via `sysctl` (`KERN_PROC_ALL`) with PID + start-time caching to avoid PID-reuse artifacts and cached UID resolution; computes CPU deltas (`PROC_PIDTASKALLINFO`), physical footprint, disk I/O rates, and interrupt wakeups (`proc_pid_rusage` `RUSAGE_INFO_V4` with `V2`/resident-size fallback); tags Rosetta 2 processes (`P_TRANSLATED`), `.app` bundles, and sleep-preventing IOKit assertions (`IOPMCopyAssertionsByProcess`); handles filtering, `qsort_r` sorting, DFS tree reordering, and signaling (`kill`). On-demand inspection fetches executable path (`proc_pidpath`), CWD (`PROC_PIDVNODEPATHINFO`), command-line arguments (`KERN_PROCARGS2`), FD count (`PROC_PIDLISTFDS`), and up to 12 open IPv4/IPv6 TCP/UDP sockets (`PROC_PIDFDSOCKETINFO`).
3. **Terminal UI & Sampling Loop (`src/main.c`, `src/ui.c`, `src/types.h`):**
   Parses CLI flags (`-d refresh_ms`, `-h`), runs a monotonic `mach_absolute_time` sampling loop with a 40-sample history ring buffer, handles `SIGINT`/`SIGTERM`, and renders an `ncurses` dashboard (minimum `48×8`) featuring per-core bars, GPU/memory/swap bars, Unicode sparklines (`CPU` / `GPU` / `MEM`), a sortable flat or tree process table, inline filter editing, signal prompts, help modal, and a live inspector modal refreshed only while open.

---

## Quickstart

### 1. Build & Run

Requires macOS with `clang` and system `ncurses`, `IOKit`, and `CoreFoundation` frameworks.

```sh
# Build ./mhtop (C11, -O2)
make

# Run with default 1000 ms refresh, custom interval (200–60000 ms), or root visibility
./mhtop
./mhtop -d 500
sudo ./mhtop          # Full visibility into root/system daemons, paths, args & sockets

# Install to /usr/local/bin/mhtop or remove build artifacts
make install
make clean
```

### 2. Interactive Controls

Process rows display a `FLG` column marking Rosetta 2 translated processes (`R2` vs. native `N`) and active sleep-prevention assertions (`S`).

| Key | Action |
| --- | --- |
| `j` / `k` / `↑` / `↓` | Move selection |
| `g` / `G` | Jump to top / bottom |
| `PgUp` / `PgDn` | Scroll by 15 rows |
| `c` / `m` / `d` / `p` / `n` | Sort by CPU / Footprint / Disk/s / PID / Command |
| `r` | Reverse sort order |
| `t` | Toggle process tree view |
| `/` | Filter by name, `.app` bundle, user, or PID (`Enter` apply, `Esc` clear) |
| `Enter` / `i` | Open/close Process Inspector (`Esc` or `q` also closes) |
| `f` | Freeze or resume live sampling |
| `+` (`=`) / `-` | Faster / slower refresh in `200 ms` steps (`200 ms`–`5000 ms`) |
| `K` | Send signal (`1` `SIGTERM`, `2` `SIGKILL`, `3` `SIGSTOP`, `4` `SIGCONT`, `Esc` cancel) |
| `?` | Open help modal (any key closes) |
| `q` | Quit |
