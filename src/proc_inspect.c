#include "proc_inspect.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/proc_info.h>
#include <sys/socket.h>
#include <sys/sysctl.h>

static const char *tcp_state_str(int state) {
    switch (state) {
        case TSI_S_CLOSED:       return "CLOSED";
        case TSI_S_LISTEN:       return "LISTEN";
        case TSI_S_SYN_SENT:     return "SYN_SENT";
        case TSI_S_SYN_RECEIVED: return "SYN_RCVD";
        case TSI_S_ESTABLISHED:  return "ESTAB";
        case TSI_S__CLOSE_WAIT:  return "CLOSE_WAIT";
        case TSI_S_FIN_WAIT_1:   return "FIN_WAIT1";
        case TSI_S_CLOSING:      return "CLOSING";
        case TSI_S_LAST_ACK:     return "LAST_ACK";
        case TSI_S_FIN_WAIT_2:   return "FIN_WAIT2";
        case TSI_S_TIME_WAIT:    return "TIME_WAIT";
        default:                 return "TCP";
    }
}

static void fetch_cmdline(pid_t pid, char *buf, size_t len) {
    if (len == 0) return;
    buf[0] = '\0';

    int argmax = 0;
    size_t size = sizeof(argmax);
    int max_mib[2] = {CTL_KERN, KERN_ARGMAX};
    if (sysctl(max_mib, 2, &argmax, &size, NULL, 0) != 0 || argmax <= 0) {
        argmax = 65536;
    }
    if (argmax > 262144) argmax = 262144;

    char *raw = malloc((size_t)argmax);
    if (!raw) return;

    int mib[3] = {CTL_KERN, KERN_PROCARGS2, pid};
    size_t actual = (size_t)argmax;
    if (sysctl(mib, 3, raw, &actual, NULL, 0) != 0 || actual <= sizeof(int)) {
        free(raw);
        return;
    }
    if (actual > (size_t)argmax) actual = (size_t)argmax;

    int argc = 0;
    memcpy(&argc, raw, sizeof(argc));
    if (argc < 0) argc = 0;

    const char *cursor = raw + sizeof(int);
    const char *end = raw + actual;
    while (cursor < end && *cursor != '\0') cursor++;
    while (cursor < end && *cursor == '\0') cursor++;

    for (int i = 0; cursor < end && i < argc; i++) {
        size_t remaining = (size_t)(end - cursor);
        size_t segment_len = strnlen(cursor, remaining);
        if (segment_len == remaining) break;

        if (i > 0) strlcat(buf, " ", len);
        size_t current_len = strlen(buf);
        if (current_len + 1 < len) {
            size_t copy_len = segment_len;
            if (copy_len > len - current_len - 1) {
                copy_len = len - current_len - 1;
            }
            memcpy(buf + current_len, cursor, copy_len);
            buf[current_len + copy_len] = '\0';
        }
        cursor += segment_len + 1;
    }

    free(raw);
}

static void format_in_socket(const struct in_sockinfo *info, int family,
                             const char *protocol, const char *state,
                             char *out, size_t len) {
    char local_address[INET6_ADDRSTRLEN] = "*";
    char foreign_address[INET6_ADDRSTRLEN] = "*";
    uint16_t local_port = ntohs((uint16_t)info->insi_lport);
    uint16_t foreign_port = ntohs((uint16_t)info->insi_fport);

    if (family == AF_INET) {
        (void)inet_ntop(AF_INET, &info->insi_laddr.ina_46.i46a_addr4,
                        local_address, sizeof(local_address));
        (void)inet_ntop(AF_INET, &info->insi_faddr.ina_46.i46a_addr4,
                        foreign_address, sizeof(foreign_address));
    } else if (family == AF_INET6) {
        (void)inet_ntop(AF_INET6, &info->insi_laddr.ina_6,
                        local_address, sizeof(local_address));
        (void)inet_ntop(AF_INET6, &info->insi_faddr.ina_6,
                        foreign_address, sizeof(foreign_address));
    }

    if (foreign_port > 0) {
        snprintf(out, len, "%-4s %s:%u -> %s:%u (%s)", protocol,
                 local_address, local_port, foreign_address, foreign_port, state);
    } else {
        snprintf(out, len, "%-4s %s:%u (%s)", protocol,
                 local_address, local_port, state);
    }
}

static void fetch_sockets(pid_t pid, ProcDetail *out) {
    int buffer_size = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, NULL, 0);
    if (buffer_size <= 0) return;

    struct proc_fdinfo *fds = malloc((size_t)buffer_size);
    if (!fds) return;

    int actual_size = proc_pidinfo(pid, PROC_PIDLISTFDS, 0, fds, buffer_size);
    if (actual_size <= 0) {
        free(fds);
        return;
    }

    int fd_count = actual_size / (int)sizeof(*fds);
    out->total_fds = fd_count;
    for (int i = 0; i < fd_count && out->socket_count < MHTOP_MAX_SOCKETS; i++) {
        if (fds[i].proc_fdtype != PROX_FDTYPE_SOCKET) continue;

        struct socket_fdinfo socket_info;
        if (proc_pidfdinfo(pid, fds[i].proc_fd, PROC_PIDFDSOCKETINFO,
                           &socket_info, sizeof(socket_info)) != (int)sizeof(socket_info)) {
            continue;
        }

        int family = socket_info.psi.soi_family;
        if (family != AF_INET && family != AF_INET6) continue;

        char *socket = out->sockets[out->socket_count];
        if (socket_info.psi.soi_kind == SOCKINFO_TCP) {
            format_in_socket(&socket_info.psi.soi_proto.pri_tcp.tcpsi_ini,
                             family, family == AF_INET6 ? "TCP6" : "TCP",
                             tcp_state_str(socket_info.psi.soi_proto.pri_tcp.tcpsi_state),
                             socket, sizeof(out->sockets[0]));
            out->socket_count++;
        } else if (socket_info.psi.soi_kind == SOCKINFO_IN) {
            format_in_socket(&socket_info.psi.soi_proto.pri_in, family,
                             family == AF_INET6 ? "UDP6" : "UDP", "UDP",
                             socket, sizeof(out->sockets[0]));
            out->socket_count++;
        }
    }

    free(fds);
}

void proc_inspect_fetch(pid_t pid, ProcDetail *out) {
    memset(out, 0, sizeof(*out));
    out->pid = pid;
    if (pid <= 0) return;

    if (proc_pidpath(pid, out->exec_path, sizeof(out->exec_path)) <= 0) {
        out->exec_path[0] = '\0';
    }
    out->exec_path[sizeof(out->exec_path) - 1] = '\0';

    struct proc_vnodepathinfo vnode_info;
    if (proc_pidinfo(pid, PROC_PIDVNODEPATHINFO, 0,
                     &vnode_info, sizeof(vnode_info)) == (int)sizeof(vnode_info)) {
        strlcpy(out->cwd, vnode_info.pvi_cdir.vip_path, sizeof(out->cwd));
    }

    fetch_cmdline(pid, out->cmdline, sizeof(out->cmdline));
    fetch_sockets(pid, out);
}
