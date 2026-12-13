#include "ui.h"
#include "proc_mgr.h"

#include <ctype.h>
#include <inttypes.h>
#include <limits.h>
#include <locale.h>
#include <ncurses.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

enum {
    CP_GREEN = 1,
    CP_CYAN,
    CP_YELLOW,
    CP_RED,
    CP_HEADER,
    CP_MUTED,
    CP_ROSETTA
};

static void print_at(int y, int x, int max_width, const char *format, ...) {
    if (y < 0 || y >= LINES || x < 0 || x >= COLS || max_width <= 0) return;
    int available = COLS - x;
    if (max_width > available) max_width = available;
    char text[1024];
    va_list args;
    va_start(args, format);
    vsnprintf(text, sizeof(text), format, args);
    va_end(args);
    mvaddnstr(y, x, text, max_width);
}

void ui_init(UiState *ui, int refresh_ms) {
    memset(ui, 0, sizeof(*ui));
    ui->sort_field = SORT_CPU;
    ui->refresh_ms = refresh_ms;
    ui->view_dirty = true;

    setlocale(LC_ALL, "");
    initscr();
    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    curs_set(0);
    timeout(50);

    if (has_colors()) {
        start_color();
        use_default_colors();
        init_pair(CP_GREEN, COLOR_GREEN, -1);
        init_pair(CP_CYAN, COLOR_CYAN, -1);
        init_pair(CP_YELLOW, COLOR_YELLOW, -1);
        init_pair(CP_RED, COLOR_RED, -1);
        init_pair(CP_HEADER, COLOR_BLACK, COLOR_CYAN);
        init_pair(CP_MUTED, COLOR_BLUE, -1);
        init_pair(CP_ROSETTA, COLOR_MAGENTA, -1);
    }
}

void ui_shutdown(void) {
    endwin();
}

static void draw_bar(int y, int x, int width, double pct, int color_pair) {
    if (y < 0 || y >= LINES || x < 0 || x >= COLS || width < 4) return;
    if (width > COLS - x) width = COLS - x;
    if (width < 4) return;
    if (pct < 0.0) pct = 0.0;
    if (pct > 100.0) pct = 100.0;

    int inner = width - 2;
    int filled = (int)((pct / 100.0) * inner + 0.5);
    mvaddch(y, x, '[');
    attron(COLOR_PAIR(color_pair));
    for (int i = 0; i < inner; i++) addch(i < filled ? '|' : ' ');
    attroff(COLOR_PAIR(color_pair));
    addch(']');
}

static void format_uptime(uint64_t seconds, char *buf, size_t len) {
    uint64_t days = seconds / 86400;
    uint64_t hours = (seconds % 86400) / 3600;
    uint64_t minutes = (seconds % 3600) / 60;
    if (days > 0) {
        snprintf(buf, len, "%" PRIu64 "d %02" PRIu64 ":%02" PRIu64,
                 days, hours, minutes);
    } else {
        snprintf(buf, len, "%02" PRIu64 ":%02" PRIu64, hours, minutes);
    }
}

static void draw_help_modal(void) {
    int height = LINES < 20 ? LINES - 2 : 18;
    int width = COLS < 62 ? COLS - 2 : 58;
    if (height < 8 || width < 32) return;

    int y = (LINES - height) / 2;
    int x = (COLS - width) / 2;
    WINDOW *win = newwin(height, width, y, x);
    if (!win) return;

    box(win, 0, 0);
    wattron(win, A_BOLD);
    mvwaddnstr(win, 1, 2, "mhtop — Mac-Friendly Keybindings", width - 4);
    wattroff(win, A_BOLD);
    const char *help[] = {
        "j / k / Arrows   Move selection",
        "g / G            Jump to top / bottom",
        "c/m/d/p/n        Sort by CPU / Mem / Disk / PID / Name",
        "FLG: R2 = Rosetta, S = prevents idle sleep",
        "r                Reverse sort order",
        "t                Toggle process tree view",
        "/                Filter name, .app, user, or PID",
        "Enter / i        Inspect selected process",
        "f                Freeze or resume live samples",
        "+ / -            Faster or slower refresh interval",
        "K                Pick TERM / KILL / STOP / CONT",
        "?                Close this help screen",
        "q                Quit"
    };
    int max_lines = height - 4;
    int lines = (int)(sizeof(help) / sizeof(help[0]));
    if (lines > max_lines) lines = max_lines;
    for (int i = 0; i < lines; i++) {
        mvwaddnstr(win, i + 3, 2, help[i], width - 4);
    }
    if (height >= 16) {
        mvwaddnstr(win, height - 2, 2, "Press any key to close...", width - 4);
    }
    wrefresh(win);
    delwin(win);
}

static void format_rate(double bytes_per_sec, char *buf, size_t len) {
    if (bytes_per_sec >= 1048576.0) {
        snprintf(buf, len, "%5.1fM", bytes_per_sec / 1048576.0);
    } else if (bytes_per_sec >= 1024.0) {
        snprintf(buf, len, "%5.0fK", bytes_per_sec / 1024.0);
    } else if (bytes_per_sec >= 1.0) {
        snprintf(buf, len, "%5.0fB", bytes_per_sec);
    } else {
        snprintf(buf, len, "%6s", "0");
    }
}

static void draw_sparkline(int y, int x, const double *ring, int count,
                           int head, int width, int color) {
    static const char *blocks[] = {"▁", "▂", "▃", "▄", "▅", "▆", "▇", "█"};
    if (!ring || y < 0 || y >= LINES || x < 0 || x >= COLS || width <= 0) return;
    if (width > COLS - x) width = COLS - x;
    if (width <= 0) return;
    if (count < 0) count = 0;
    if (count > MHTOP_HIST_LEN) count = MHTOP_HIST_LEN;
    head %= MHTOP_HIST_LEN;
    if (head < 0) head += MHTOP_HIST_LEN;

    int show = count < width ? count : width;
    int start = (head - show + MHTOP_HIST_LEN) % MHTOP_HIST_LEN;
    move(y, x);
    attron(COLOR_PAIR(color));
    for (int i = 0; i < width - show; i++) addch(' ');
    for (int i = 0; i < show; i++) {
        double value = ring[(start + i) % MHTOP_HIST_LEN];
        if (value < 0.0) value = 0.0;
        if (value > 100.0) value = 100.0;
        int block = (int)((value / 100.0) * 7.0 + 0.5);
        if (block < 0) block = 0;
        if (block > 7) block = 7;
        addstr(blocks[block]);
    }
    attroff(COLOR_PAIR(color));
}

static void draw_inspect_modal(const ProcInfo *proc, const ProcDetail *detail) {
    if (!proc || !detail) return;
    int height = LINES > 24 ? 20 : LINES - 2;
    int width = COLS > 86 ? 80 : COLS - 4;
    if (height < 12 || width < 44) return;

    int y = (LINES - height) / 2;
    int x = (COLS - width) / 2;
    int inner_width = width - 4;
    WINDOW *win = newwin(height, width, y, x);
    if (!win) return;
    box(win, 0, 0);

    wattron(win, A_BOLD);
    mvwprintw(win, 1, 2, "Process Inspector — PID %d (%s)%s",
              proc->pid, proc->name,
              proc->prevents_sleep ? " [Preventing Sleep]" : "");
    wattroff(win, A_BOLD);
    mvwprintw(win, 2, 2, "User: %-12s Threads: %d Wakeups/s: %.1f FDs: %d",
              proc->user, proc->threads, proc->wkups_per_sec, detail->total_fds);
    mvwprintw(win, 4, 2, "Exec: %.*s", inner_width - 6,
              detail->exec_path[0] ? detail->exec_path : "(restricted)");
    mvwprintw(win, 5, 2, "CWD:  %.*s", inner_width - 6,
              detail->cwd[0] ? detail->cwd : "(restricted)");
    mvwprintw(win, 6, 2, "Args: %.*s", inner_width - 6,
              detail->cmdline[0] ? detail->cmdline : "(restricted)");

    wattron(win, A_BOLD);
    mvwprintw(win, 8, 2, "Open IP Sockets (%d shown):", detail->socket_count);
    wattroff(win, A_BOLD);
    int max_socket_rows = height - 11;
    if (detail->socket_count == 0) {
        mvwprintw(win, 9, 4, "(none or restricted; try running as root)");
    } else {
        for (int i = 0; i < detail->socket_count && i < max_socket_rows; i++) {
            mvwprintw(win, 9 + i, 4, "%.*s", inner_width - 4,
                      detail->sockets[i]);
        }
    }
    mvwprintw(win, height - 2, 2, "Esc / Enter / i closes this panel");
    wrefresh(win);
    delwin(win);
}

static const char *pressure_name(int level) {
    switch (level) {
        case 1: return "Normal";
        case 2: return "Warn";
        case 4: return "Critical";
        default: return "N/A";
    }
}

void ui_sync_selection(UiState *ui, const ProcInfo *procs, int nprocs) {
    if (nprocs <= 0) {
        ui->selected = 0;
        ui->selected_pid = 0;
        ui->scroll = 0;
        return;
    }

    if (ui->selected_pid > 0) {
        for (int i = 0; i < nprocs; i++) {
            if (procs[i].pid == ui->selected_pid) {
                ui->selected = i;
                return;
            }
        }
    }

    if (ui->selected >= nprocs) ui->selected = nprocs - 1;
    if (ui->selected < 0) ui->selected = 0;
    ui->selected_pid = procs[ui->selected].pid;
}

void ui_render(UiState *ui, const CpuInfo *cpu, const GpuStats *gpu,
               const MemStats *mem, const PowerStats *pwr,
               const MetricHistory *hist, const ProcInfo *procs,
               int nprocs, int total_procs, const ProcDetail *detail) {
    ui_sync_selection(ui, procs, nprocs);
    if (LINES < 8 || COLS < 48) {
        erase();
        print_at(0, 0, COLS, "mhtop needs a terminal at least 48 columns by 8 rows.");
        refresh();
        return;
    }

    erase();

    int row = 0;
    char uptime[32];
    format_uptime(cpu->uptime_sec, uptime, sizeof(uptime));
    attron(A_BOLD);
    if (cpu->p_cores > 0 && cpu->e_cores > 0) {
        print_at(row, 1, COLS - 2,
                 "mhtop%s | %s (%dP+%dE) | Up %s | %.1fs | Load %.2f %.2f %.2f",
                 ui->frozen ? " [FROZEN]" : "", cpu->brand,
                 cpu->p_cores, cpu->e_cores, uptime, ui->refresh_ms / 1000.0,
                 cpu->loadavg[0], cpu->loadavg[1], cpu->loadavg[2]);
    } else {
        print_at(row, 1, COLS - 2,
                 "mhtop%s | %s (%u cores) | Up %s | %.1fs | Load %.2f %.2f %.2f",
                 ui->frozen ? " [FROZEN]" : "", cpu->brand,
                 cpu->core_count, uptime, ui->refresh_ms / 1000.0,
                 cpu->loadavg[0], cpu->loadavg[1], cpu->loadavg[2]);
    }
    attroff(A_BOLD);

    if (pwr->has_battery) {
        char battery[48];
        if (pwr->is_charging) {
            snprintf(battery, sizeof(battery), "BAT %d%% (Chg)", pwr->battery_pct);
        } else if (pwr->on_ac) {
            snprintf(battery, sizeof(battery), "BAT %d%% (AC)", pwr->battery_pct);
        } else if (pwr->time_remaining_min > 0) {
            snprintf(battery, sizeof(battery), "BAT %d%% (%dh%02dm)",
                     pwr->battery_pct, pwr->time_remaining_min / 60,
                     pwr->time_remaining_min % 60);
        } else {
            snprintf(battery, sizeof(battery), "BAT %d%%", pwr->battery_pct);
        }
        int battery_x = COLS - (int)strlen(battery) - 2;
        if (battery_x > 55) {
            int color = pwr->battery_pct <= 15 ? CP_RED
                      : pwr->battery_pct <= 35 ? CP_YELLOW : CP_GREEN;
            attron(COLOR_PAIR(color) | A_BOLD);
            print_at(row, battery_x, (int)strlen(battery), "%s", battery);
            attroff(COLOR_PAIR(color) | A_BOLD);
        }
    }
    row++;

    int half_width = (COLS - 4) / 2;
    int bar_width = half_width - 16;
    int max_core_rows = LINES >= 30 ? 8 : LINES >= 22 ? 5 : 2;
    int core_rows = (int)((cpu->core_count + 1) / 2);
    if (core_rows > max_core_rows) core_rows = max_core_rows;
    natural_t shown_cores = (natural_t)(core_rows * 2);
    if (shown_cores > cpu->core_count) shown_cores = cpu->core_count;

    for (natural_t i = 0; i < shown_cores && row + (int)(i / 2) < LINES - 5; i++) {
        int x = i % 2 == 0 ? 1 : half_width + 3;
        int y = row + (int)(i / 2);
        double pct = cpu->core_pcts ? cpu->core_pcts[i] : 0.0;
        int color = pct > 80.0 ? CP_RED : pct > 50.0 ? CP_YELLOW : CP_GREEN;
        print_at(y, x, 4, "C%02u", i);
        draw_bar(y, x + 4, bar_width, pct, color);
        print_at(y, x + 5 + bar_width, 7, "%5.1f%%", pct);
    }
    row += core_rows + 1;

    int wide_bar = COLS - 57;
    if (wide_bar < 4) wide_bar = 4;
    if (gpu->available) {
        print_at(row, 1, 4, "GPU ");
        draw_bar(row, 5, wide_bar, (double)gpu->device_pct, CP_CYAN);
        print_at(row, 6 + wide_bar, COLS - (7 + wide_bar),
                 "%3" PRId64 "%% R:%" PRId64 "%% T:%" PRId64 "%% Mem %.1f/%.1fG %s",
                 gpu->device_pct, gpu->renderer_pct, gpu->tiler_pct,
                 (double)gpu->in_use_bytes / 1073741824.0,
                 (double)gpu->alloc_bytes / 1073741824.0, gpu->model);
    } else {
        print_at(row, 1, COLS - 2, "GPU [telemetry unavailable]");
    }
    row++;

    uint64_t used = mem->app_mem + mem->wired + mem->compressed;
    double mem_pct = mem->total > 0
                         ? 100.0 * (double)used / (double)mem->total : 0.0;
    int pressure_color = mem->pressure_level >= 4 ? CP_RED
                       : mem->pressure_level == 2 ? CP_YELLOW : CP_GREEN;
    print_at(row, 1, 4, "MEM ");
    draw_bar(row, 5, wide_bar, mem_pct, pressure_color);
    print_at(row, 6 + wide_bar, COLS - (7 + wide_bar),
             "%.1f/%.1fG | %s",
             (double)used / 1073741824.0,
             (double)mem->total / 1073741824.0,
             pressure_name(mem->pressure_level));
    row++;

    print_at(row, 1, COLS - 2,
             "App %.1fG  Wired %.1fG  Compressed %.1fG  Cached Files %.1fG",
             (double)mem->app_mem / 1073741824.0,
             (double)mem->wired / 1073741824.0,
             (double)mem->compressed / 1073741824.0,
             (double)mem->cached_files / 1073741824.0);
    row++;

    double swap_pct = mem->swap_total > 0
                          ? 100.0 * (double)mem->swap_used / (double)mem->swap_total
                          : 0.0;
    print_at(row, 1, 4, "SWP ");
    draw_bar(row, 5, wide_bar, swap_pct, CP_YELLOW);
    if (pwr->thermal_level >= 0) {
        print_at(row, 6 + wide_bar, COLS - (7 + wide_bar),
                 "%.2f/%.2fG | %d/%d procs | Thermal %d",
                 (double)mem->swap_used / 1073741824.0,
                 (double)mem->swap_total / 1073741824.0,
                 nprocs, total_procs, pwr->thermal_level);
    } else {
        print_at(row, 6 + wide_bar, COLS - (7 + wide_bar),
                 "%.2f/%.2fG | %d/%d procs | %s",
                 (double)mem->swap_used / 1073741824.0,
                 (double)mem->swap_total / 1073741824.0,
                 nprocs, total_procs, ui->tree_mode ? "Tree" : "Flat");
    }
    row++;
    if (hist && hist->count > 0 && COLS >= 64 && row < LINES - 2) {
        int spark_width = (COLS - 28) / 3;
        if (spark_width > MHTOP_HIST_LEN) spark_width = MHTOP_HIST_LEN;
        if (spark_width >= 8) {
            print_at(row, 1, 4, "CPU ");
            draw_sparkline(row, 5, hist->cpu, hist->count, hist->head,
                           spark_width, CP_GREEN);
            print_at(row, 7 + spark_width, 4, "GPU ");
            draw_sparkline(row, 11 + spark_width, hist->gpu, hist->count,
                           hist->head, spark_width, CP_CYAN);
            print_at(row, 13 + 2 * spark_width, 4, "MEM ");
            draw_sparkline(row, 17 + 2 * spark_width, hist->mem, hist->count,
                           hist->head, spark_width, pressure_color);
        }
    }
    row += 2;

    if (row >= LINES - 1) {
        print_at(LINES - 1, 1, COLS - 2,
                 "Resize terminal to see process list.  [?]Help  [q]Quit");
        refresh();
        if (ui->show_help) draw_help_modal();
        return;
    }

    const char *direction = ui->sort_asc ? "^" : "v";
    char header_pid[12], header_cpu[12], header_mem[12], header_disk[12], header_cmd[16];
    snprintf(header_pid, sizeof(header_pid), "PID%s", ui->sort_field == SORT_PID ? direction : "");
    snprintf(header_cpu, sizeof(header_cpu), "CPU%%%s", ui->sort_field == SORT_CPU ? direction : "");
    snprintf(header_mem, sizeof(header_mem), "FOOTPRT%s", ui->sort_field == SORT_MEM ? direction : "");
    snprintf(header_disk, sizeof(header_disk), "DISK/s%s", ui->sort_field == SORT_DISK ? direction : "");
    snprintf(header_cmd, sizeof(header_cmd), "COMMAND%s", ui->sort_field == SORT_NAME ? direction : "");

    int command_width = COLS > 59 ? COLS - 59 : 10;
    attron(COLOR_PAIR(CP_HEADER) | A_BOLD);
    print_at(row, 0, COLS,
             "%-7s %-10s %4s %-5s %7s %9s %7s  %-*.*s",
             header_pid, "USER", "THR", "FLG", header_cpu, header_mem,
             header_disk,
             command_width, command_width, header_cmd);
    attroff(COLOR_PAIR(CP_HEADER) | A_BOLD);
    row++;

    int visible_rows = LINES - row - 1;
    if (visible_rows < 0) visible_rows = 0;
    if (ui->selected < ui->scroll) ui->scroll = ui->selected;
    if (ui->selected >= ui->scroll + visible_rows && visible_rows > 0) {
        ui->scroll = ui->selected - visible_rows + 1;
    }
    if (ui->scroll < 0) ui->scroll = 0;

    int actual_command_width = COLS > 59 ? COLS - 59 : 10;
    for (int i = 0; i < visible_rows && ui->scroll + i < nprocs; i++) {
        const ProcInfo *proc = &procs[ui->scroll + i];
        bool selected = ui->scroll + i == ui->selected;
        char command[256] = "";
        if (ui->tree_mode && proc->tree_depth > 0) {
            for (int depth = 0; depth < proc->tree_depth - 1; depth++) {
                strlcat(command, "  ", sizeof(command));
            }
            strlcat(command, "|- ", sizeof(command));
        }
        if (proc->is_rosetta) strlcat(command, "[R2] ", sizeof(command));
        strlcat(command, proc->name, sizeof(command));
        if (proc->app_bundle[0] != '\0' && strcasecmp(proc->app_bundle, proc->name) != 0) {
            char bundle_tag[80];
            snprintf(bundle_tag, sizeof(bundle_tag), " [%s]", proc->app_bundle);
            strlcat(command, bundle_tag, sizeof(command));
        }

        if (selected) attron(A_REVERSE);
        char flags[6];
        snprintf(flags, sizeof(flags), "%s%s",
                 proc->is_rosetta ? "R2" : "N ",
                 proc->prevents_sleep ? " S" : "  ");
        if (proc->is_rosetta && !selected) {
            attron(COLOR_PAIR(CP_ROSETTA) | A_BOLD);
        } else if (proc->prevents_sleep && !selected) {
            attron(COLOR_PAIR(CP_YELLOW) | A_BOLD);
        }
        if (proc->metrics_available) {
            char disk_rate[12];
            format_rate(proc->disk_bps, disk_rate, sizeof(disk_rate));
            print_at(row + i, 0, COLS,
                     "%-7d %-10.10s %4d %-5s %6.1f%% %7.1fMB %7s  %-*.*s",
                     proc->pid, proc->user, proc->threads, flags, proc->cpu_pct,
                     (double)proc->mem_bytes / 1048576.0, disk_rate,
                     actual_command_width, actual_command_width, command);
        } else {
            print_at(row + i, 0, COLS,
                     "%-7d %-10.10s %4s %-5s %7s %9s %7s  %-*.*s",
                     proc->pid, proc->user, "-", flags, "-", "-", "-",
                     actual_command_width, actual_command_width, command);
        }
        if (proc->is_rosetta && !selected) {
            attroff(COLOR_PAIR(CP_ROSETTA) | A_BOLD);
        } else if (proc->prevents_sleep && !selected) {
            attroff(COLOR_PAIR(CP_YELLOW) | A_BOLD);
        }
        if (selected) attroff(A_REVERSE);
    }

    if (ui->filter_editing) {
        attron(A_BOLD);
        print_at(LINES - 1, 1, COLS - 2, "Filter: %s_  (Enter: apply, Esc: clear)", ui->filter);
        attroff(A_BOLD);
        curs_set(1);
        int cursor_x = 9 + (int)strlen(ui->filter);
        if (cursor_x >= COLS) cursor_x = COLS - 1;
        move(LINES - 1, cursor_x);
    } else if (ui->kill_prompt && nprocs > 0) {
        const ProcInfo *target = &procs[ui->selected];
        attron(COLOR_PAIR(CP_RED) | A_BOLD);
        print_at(LINES - 1, 1, COLS - 2,
                 "Signal PID %d (%s): [1]TERM [2]KILL [3]STOP [4]CONT [Esc]Cancel",
                 target->pid, target->name);
        attroff(COLOR_PAIR(CP_RED) | A_BOLD);
        curs_set(0);
    } else {
        curs_set(0);
        print_at(LINES - 1, 1, COLS - 2,
                 "[/]Filter%s%s [Enter]Inspect [f]Freeze [t]Tree [c/m/d/p/n]Sort [K]Signal [?]Help [q]Quit %s",
                 ui->filter[0] ? ":" : "", ui->filter, ui->status_msg);
    }

    refresh();
    if (ui->show_help) draw_help_modal();
    if (ui->show_inspect && nprocs > 0) {
        draw_inspect_modal(&procs[ui->selected], detail);
    }
}

bool ui_handle_input(UiState *ui, const ProcInfo *procs, int nprocs,
                     bool *had_input) {
    int ch = getch();
    if (ch == ERR) {
        if (had_input) *had_input = false;
        return true;
    }
    if (had_input) *had_input = true;
    if (ch == KEY_RESIZE) return true;
    ui->status_msg[0] = '\0';

    if (ui->show_help) {
        ui->show_help = false;
        return true;
    }

    if (ui->show_inspect) {
        if (ch == 27 || ch == 'i' || ch == '\n' || ch == '\r' ||
            ch == KEY_ENTER || ch == 'q') {
            ui->show_inspect = false;
        }
        return true;
    }

    if (ui->filter_editing) {
        size_t length = strlen(ui->filter);
        if (ch == 27) {
            ui->filter[0] = '\0';
            ui->filter_editing = false;
            ui->selected = 0;
            ui->selected_pid = 0;
            ui->scroll = 0;
            ui->view_dirty = true;
        } else if (ch == '\n' || ch == '\r' || ch == KEY_ENTER) {
            ui->filter_editing = false;
        } else if (ch == KEY_BACKSPACE || ch == 127 || ch == 8) {
            if (length > 0) {
                ui->filter[length - 1] = '\0';
                ui->view_dirty = true;
                ui->selected = 0;
                ui->selected_pid = 0;
                ui->scroll = 0;
            }
        } else if (ch >= 0 && ch <= UCHAR_MAX && isprint((unsigned char)ch) &&
                   length < sizeof(ui->filter) - 1) {
            ui->filter[length] = (char)ch;
            ui->filter[length + 1] = '\0';
            ui->selected = 0;
            ui->selected_pid = 0;
            ui->scroll = 0;
            ui->view_dirty = true;
        }
        return true;
    }

    if (ui->kill_prompt) {
        ui->kill_prompt = false;
        if (ch == 27 || nprocs <= 0 || ui->selected >= nprocs) return true;
        int sig = 0;
        const char *signal_name = NULL;
        if (ch == '1') { sig = SIGTERM; signal_name = "SIGTERM"; }
        else if (ch == '2') { sig = SIGKILL; signal_name = "SIGKILL"; }
        else if (ch == '3') { sig = SIGSTOP; signal_name = "SIGSTOP"; }
        else if (ch == '4') { sig = SIGCONT; signal_name = "SIGCONT"; }

        if (sig != 0) {
            pid_t target = procs[ui->selected].pid;
            if (proc_mgr_send_signal(target, sig) == 0) {
                snprintf(ui->status_msg, sizeof(ui->status_msg),
                         "Sent %s to PID %d", signal_name, target);
            } else {
                snprintf(ui->status_msg, sizeof(ui->status_msg),
                         "Failed to send %s to PID %d (try sudo)", signal_name, target);
            }
        }
        return true;
    }

    switch (ch) {
        case 'q': return false;
        case 'j': case KEY_DOWN:
            if (ui->selected < nprocs - 1) ui->selected++;
            if (nprocs > 0) ui->selected_pid = procs[ui->selected].pid;
            break;
        case 'k': case KEY_UP:
            if (ui->selected > 0) ui->selected--;
            if (nprocs > 0) ui->selected_pid = procs[ui->selected].pid;
            break;
        case 'g':
            ui->selected = 0;
            ui->scroll = 0;
            if (nprocs > 0) ui->selected_pid = procs[ui->selected].pid;
            break;
        case 'G':
            ui->selected = nprocs > 0 ? nprocs - 1 : 0;
            if (nprocs > 0) ui->selected_pid = procs[ui->selected].pid;
            break;
        case KEY_NPAGE:
            ui->selected += 15;
            if (ui->selected >= nprocs) ui->selected = nprocs > 0 ? nprocs - 1 : 0;
            if (nprocs > 0) ui->selected_pid = procs[ui->selected].pid;
            break;
        case KEY_PPAGE:
            ui->selected -= 15;
            if (ui->selected < 0) ui->selected = 0;
            if (nprocs > 0) ui->selected_pid = procs[ui->selected].pid;
            break;
        case 'c': ui->sort_field = SORT_CPU; ui->view_dirty = true; break;
        case 'm': ui->sort_field = SORT_MEM; ui->view_dirty = true; break;
        case 'd': ui->sort_field = SORT_DISK; ui->view_dirty = true; break;
        case 'p': ui->sort_field = SORT_PID; ui->view_dirty = true; break;
        case 'n': ui->sort_field = SORT_NAME; ui->view_dirty = true; break;
        case 'r': ui->sort_asc = !ui->sort_asc; ui->view_dirty = true; break;
        case 't': ui->tree_mode = !ui->tree_mode; ui->view_dirty = true; break;
        case 'f': ui->frozen = !ui->frozen; break;
        case 'i': case '\n': case '\r': case KEY_ENTER:
            if (nprocs > 0) ui->show_inspect = true;
            break;
        case '+': case '=':
            if (ui->refresh_ms > 200) {
                ui->refresh_ms -= 200;
                if (ui->refresh_ms < 200) ui->refresh_ms = 200;
            }
            snprintf(ui->status_msg, sizeof(ui->status_msg),
                     "Refresh: %.1fs", ui->refresh_ms / 1000.0);
            break;
        case '-':
            if (ui->refresh_ms < 5000) {
                ui->refresh_ms += 200;
                if (ui->refresh_ms > 5000) ui->refresh_ms = 5000;
            }
            snprintf(ui->status_msg, sizeof(ui->status_msg),
                     "Refresh: %.1fs", ui->refresh_ms / 1000.0);
            break;
        case '/': ui->filter_editing = true; break;
        case 'K': if (nprocs > 0) ui->kill_prompt = true; break;
        case '?': ui->show_help = true; break;
        default: break;
    }
    return true;
}
