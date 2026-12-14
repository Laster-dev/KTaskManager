#define _GNU_SOURCE
#include <arpa/inet.h>
#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/file.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#ifndef AF_VSOCK
#define AF_VSOCK 40
#endif
#ifndef VMADDR_CID_ANY
#define VMADDR_CID_ANY (~0U)
#endif
struct sockaddr_vm {
    unsigned short svm_family;
    unsigned short svm_reserved1;
    unsigned int svm_port;
    unsigned int svm_cid;
    unsigned char svm_zero[sizeof(struct sockaddr) - sizeof(unsigned short) - sizeof(unsigned short) - sizeof(unsigned int) - sizeof(unsigned int)];
};

/*
 * Compact binary/line protocol over AF_VSOCK (AF_HYPERV from Windows host).
 *
 * Commands from host (newline terminated):
 *   S\n                -> Snapshot (MEM + CPU + PROCS + END)
 *   K <pid> <sig>\n    -> Kill single pid with signal
 *   T <pid> <sig>\n    -> Kill process tree rooted at pid
 *   Q\n                -> Shutdown agent
 *
 * Snapshot response format (all single-line ASCII/UTF-8 safe, tab-separated):
 *   MEM\t<total_kb>\t<avail_kb>\t<free_kb>\t<buffers_kb>\t<cached_kb>\t<sreclaim_kb>\t<swap_total_kb>\t<swap_free_kb>\n
 *   CPU\t<total_ticks>\t<idle_ticks>\n
 *   NS\t<mnt_ns_inode>\t<distro_name>\n   (optional hints discovered from init-systemd/init)
 *   P\t<pid>\t<ppid>\t<pgid>\t<uid>\t<state>\t<threads>\t<cpu_ticks>\t<rss_kb>\t<vsize_kb>\t<io_read>\t<io_write>\t<mnt_ns>\t<comm>\t<cmdline>\n
 *   END\n
 */

static int g_port = 50050;
static volatile sig_atomic_t g_running = 1;

static void on_sig(int s) {
    (void)s;
    g_running = 0;
}

static void sanitize_field(char* s) {
    for (; *s; ++s) {
        unsigned char c = (unsigned char)*s;
        if (c == '\t' || c == '\n' || c == '\r' || c < 0x20) {
            *s = ' ';
        }
    }
}

static int read_small_file(const char* path, char* buf, size_t cap) {
    int fd = open(path, O_RDONLY);
    if (fd < 0) return -1;
    ssize_t n = read(fd, buf, cap - 1);
    close(fd);
    if (n < 0) return -1;
    buf[n] = '\0';
    return (int)n;
}

typedef struct {
    int pid;
    int ppid;
    int pgid;
    uid_t uid;
    char state;
    long threads;
    unsigned long long cpu_ticks;
    unsigned long long rss_kb;
    unsigned long long vsize_kb;
    unsigned long long io_read;
    unsigned long long io_write;
    unsigned long long mnt_ns;
    char comm[128];
    char username[64];
    char cmdline[512];
} ProcEntry;

typedef struct {
    unsigned int uid;
    char name[48];
} UidName;

typedef struct {
    unsigned long long mnt_ns;
    int valid;
    size_t count;
    UidName entries[128];
} PasswdCache;

static PasswdCache g_passwd_cache[16];
static size_t g_passwd_cache_count = 0;

static void load_passwd_for_ns(int pid, unsigned long long mnt_ns, PasswdCache* cache) {
    memset(cache, 0, sizeof(*cache));
    cache->mnt_ns = mnt_ns;
    cache->valid = 1;

    char path[96];
    snprintf(path, sizeof(path), "/proc/%d/root/etc/passwd", pid);
    FILE* f = fopen(path, "r");
    if (!f) return;

    char line[512];
    while (fgets(line, sizeof(line), f) && cache->count < 128) {
        char* c1 = strchr(line, ':');
        if (!c1) continue;
        *c1 = '\0';
        char* c2 = strchr(c1 + 1, ':');
        if (!c2) continue;
        char* c3 = strchr(c2 + 1, ':');
        if (!c3) continue;
        *c3 = '\0';

        unsigned int uid = (unsigned int)strtoul(c2 + 1, NULL, 10);
        UidName* un = &cache->entries[cache->count++];
        un->uid = uid;
        snprintf(un->name, sizeof(un->name), "%.47s", line);
        sanitize_field(un->name);
    }
    fclose(f);
}

static void resolve_username(int pid, unsigned long long mnt_ns, uid_t uid, char* out, size_t cap) {
    if (uid == 0) {
        snprintf(out, cap, "root");
        return;
    }
    PasswdCache* found = NULL;
    for (size_t i = 0; i < g_passwd_cache_count; ++i) {
        if (g_passwd_cache[i].valid && g_passwd_cache[i].mnt_ns == mnt_ns) {
            found = &g_passwd_cache[i];
            break;
        }
    }
    if (!found && mnt_ns != 0 && g_passwd_cache_count < 16) {
        found = &g_passwd_cache[g_passwd_cache_count++];
        load_passwd_for_ns(pid, mnt_ns, found);
    }
    if (found) {
        for (size_t i = 0; i < found->count; ++i) {
            if (found->entries[i].uid == (unsigned int)uid) {
                snprintf(out, cap, "%s", found->entries[i].name);
                return;
            }
        }
    }
    snprintf(out, cap, "%u", (unsigned int)uid);
}

static unsigned long long get_mnt_ns(int pid) {
    char path[64], target[128];
    snprintf(path, sizeof(path), "/proc/%d/ns/mnt", pid);
    ssize_t n = readlink(path, target, sizeof(target) - 1);
    if (n <= 0) return 0;
    target[n] = '\0';
    // Format: mnt:[4026531841]
    char* lb = strchr(target, '[');
    if (!lb) return 0;
    return strtoull(lb + 1, NULL, 10);
}

static int parse_proc_entry(int pid, ProcEntry* out, long page_kb) {
    memset(out, 0, sizeof(*out));
    out->pid = pid;

    char path[64];
    char buf[4096];

    snprintf(path, sizeof(path), "/proc/%d/stat", pid);
    int n = read_small_file(path, buf, sizeof(buf));
    if (n <= 0) return -1;

    char* lp = strchr(buf, '(');
    char* rp = strrchr(buf, ')');
    if (!lp || !rp || rp <= lp) return -1;

    size_t clen = (size_t)(rp - lp - 1);
    if (clen >= sizeof(out->comm)) clen = sizeof(out->comm) - 1;
    memcpy(out->comm, lp + 1, clen);
    out->comm[clen] = '\0';
    sanitize_field(out->comm);

    // Fields after ") ": state(3), ppid(4), pgrp(5), session(6), tty(7), tpgid(8),
    // flags(9), minflt(10), cminflt(11), majflt(12), cmajflt(13), utime(14), stime(15),
    // cutime(16), cstime(17), priority(18), nice(19), num_threads(20), itrealvalue(21),
    // starttime(22), vsize(23), rss(24)
    if (rp[1] == '\0' || rp[2] == '\0') return -1;
    const char* p = rp + 2;
    char state = 'S';
    int ppid = 0, pgid = 0;
    unsigned long long utime = 0, stime = 0, vsize = 0;
    long threads = 1;
    long long rss = 0;

    int field = 3;
    while (*p && field <= 24) {
        while (*p == ' ') ++p;
        if (!*p) break;
        if (field == 3) {
            state = *p;
        } else if (field == 4) {
            ppid = atoi(p);
        } else if (field == 5) {
            pgid = atoi(p);
        } else if (field == 14) {
            utime = strtoull(p, NULL, 10);
        } else if (field == 15) {
            stime = strtoull(p, NULL, 10);
        } else if (field == 20) {
            threads = strtol(p, NULL, 10);
        } else if (field == 23) {
            vsize = strtoull(p, NULL, 10);
        } else if (field == 24) {
            rss = strtoll(p, NULL, 10);
            break;
        }
        while (*p && *p != ' ') ++p;
        ++field;
    }

    out->state = state;
    out->ppid = ppid;
    out->pgid = pgid;
    out->threads = threads > 0 ? threads : 1;
    out->cpu_ticks = utime + stime;
    out->vsize_kb = vsize / 1024ULL;
    out->rss_kb = (rss > 0) ? ((unsigned long long)rss * (unsigned long long)page_kb) : 0ULL;

    struct stat st;
    snprintf(path, sizeof(path), "/proc/%d", pid);
    if (stat(path, &st) == 0) {
        out->uid = st.st_uid;
    }

    out->mnt_ns = get_mnt_ns(pid);
    resolve_username(pid, out->mnt_ns, out->uid, out->username, sizeof(out->username));

    // cmdline (NUL-separated)
    snprintf(path, sizeof(path), "/proc/%d/cmdline", pid);
    int fd = open(path, O_RDONLY);
    if (fd >= 0) {
        ssize_t cn = read(fd, out->cmdline, sizeof(out->cmdline) - 1);
        close(fd);
        if (cn > 0) {
            for (ssize_t i = 0; i < cn - 1; ++i) {
                if (out->cmdline[i] == '\0') out->cmdline[i] = ' ';
            }
            out->cmdline[cn] = '\0';
            sanitize_field(out->cmdline);
        }
    }

    // io (best-effort)
    snprintf(path, sizeof(path), "/proc/%d/io", pid);
    if (read_small_file(path, buf, sizeof(buf)) > 0) {
        char* r = strstr(buf, "read_bytes:");
        if (r) out->io_read = strtoull(r + 11, NULL, 10);
        char* w = strstr(buf, "write_bytes:");
        if (w) out->io_write = strtoull(w + 12, NULL, 10);
    }

    return 0;
}

static void send_all(int fd, const char* data, size_t len) {
    if (fd == STDOUT_FILENO) {
        size_t sent = 0;
        while (sent < len) {
            ssize_t n = write(fd, data + sent, len - sent);
            if (n <= 0) break;
            sent += (size_t)n;
        }
        return;
    }
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = send(fd, data + sent, len - sent, MSG_NOSIGNAL);
        if (n <= 0) break;
        sent += (size_t)n;
    }
}

typedef struct {
    char* data;
    size_t len;
    size_t cap;
} StrBuf;

static void sb_append(StrBuf* sb, const char* s, size_t n) {
    if (sb->len + n + 1 > sb->cap) {
        size_t ncap = sb->cap ? sb->cap * 2 : 65536;
        while (ncap < sb->len + n + 1) ncap *= 2;
        char* nd = (char*)realloc(sb->data, ncap);
        if (!nd) return;
        sb->data = nd;
        sb->cap = ncap;
    }
    memcpy(sb->data + sb->len, s, n);
    sb->len += n;
    sb->data[sb->len] = '\0';
}

static void handle_snapshot(int client_fd) {
    StrBuf sb = {0};
    char line[1024];

    // 1. /proc/meminfo
    char membuf[4096];
    unsigned long long mem_total = 0, mem_free = 0, mem_avail = 0;
    unsigned long long buffers = 0, cached = 0, sreclaim = 0;
    unsigned long long swap_total = 0, swap_free = 0;
    if (read_small_file("/proc/meminfo", membuf, sizeof(membuf)) > 0) {
        char* saveptr = NULL;
        for (char* tok = strtok_r(membuf, "\n", &saveptr); tok; tok = strtok_r(NULL, "\n", &saveptr)) {
            unsigned long long val = 0;
            if (sscanf(tok, "MemTotal: %llu kB", &val) == 1) mem_total = val;
            else if (sscanf(tok, "MemFree: %llu kB", &val) == 1) mem_free = val;
            else if (sscanf(tok, "MemAvailable: %llu kB", &val) == 1) mem_avail = val;
            else if (sscanf(tok, "Buffers: %llu kB", &val) == 1) buffers = val;
            else if (sscanf(tok, "Cached: %llu kB", &val) == 1) cached = val;
            else if (sscanf(tok, "SReclaimable: %llu kB", &val) == 1) sreclaim = val;
            else if (sscanf(tok, "SwapTotal: %llu kB", &val) == 1) swap_total = val;
            else if (sscanf(tok, "SwapFree: %llu kB", &val) == 1) swap_free = val;
        }
    }
    int ln = snprintf(line, sizeof(line),
                      "MEM\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\n",
                      mem_total, mem_avail, mem_free, buffers, cached, sreclaim, swap_total, swap_free);
    if (ln > 0) sb_append(&sb, line, (size_t)ln);

    // 2. /proc/stat CPU
    char statbuf[2048];
    unsigned long long total_ticks = 0, idle_ticks = 0;
    if (read_small_file("/proc/stat", statbuf, sizeof(statbuf)) > 0) {
        unsigned long long user = 0, nice = 0, sys = 0, idle = 0, iowait = 0, irq = 0, softirq = 0, steal = 0;
        if (sscanf(statbuf, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
                   &user, &nice, &sys, &idle, &iowait, &irq, &softirq, &steal) >= 4) {
            total_ticks = user + nice + sys + idle + iowait + irq + softirq + steal;
            idle_ticks = idle + iowait;
        }
    }
    long clk_tck = sysconf(_SC_CLK_TCK);
    if (clk_tck <= 0) clk_tck = 100;
    long ncpu = sysconf(_SC_NPROCESSORS_ONLN);
    if (ncpu <= 0) ncpu = 1;
    ln = snprintf(line, sizeof(line), "CPU\t%llu\t%llu\t%ld\t%ld\n",
                  total_ticks, idle_ticks, clk_tck, ncpu);
    if (ln > 0) sb_append(&sb, line, (size_t)ln);

    // 3. /proc entries
    long page_kb = sysconf(_SC_PAGESIZE) / 1024;
    if (page_kb <= 0) page_kb = 4;

    DIR* dir = opendir("/proc");
    if (dir) {
        struct dirent* ent;
        ProcEntry pe;
        while ((ent = readdir(dir)) != NULL) {
            if (!isdigit((unsigned char)ent->d_name[0])) continue;
            int pid = atoi(ent->d_name);
            if (pid <= 0) continue;
            if (parse_proc_entry(pid, &pe, page_kb) != 0) continue;

            // Emit distro hint if init-systemd(<distro>) or WSLGd
            if (strncmp(pe.comm, "init-systemd(", 13) == 0 && pe.mnt_ns != 0) {
                char dname[128];
                snprintf(dname, sizeof(dname), "%.114s", pe.comm + 13);
                char* rp = strrchr(dname, ')');
                if (rp) *rp = '\0';
                ln = snprintf(line, sizeof(line), "NS\t%llu\t%s\n", pe.mnt_ns, dname);
                if (ln > 0) sb_append(&sb, line, (size_t)ln);
            } else if ((strcmp(pe.comm, "WSLGd") == 0 || strcmp(pe.comm, "weston") == 0) && pe.mnt_ns != 0) {
                ln = snprintf(line, sizeof(line), "NS\t%llu\tWSLg\n", pe.mnt_ns);
                if (ln > 0) sb_append(&sb, line, (size_t)ln);
            }

            ln = snprintf(line, sizeof(line),
                          "P\t%d\t%d\t%d\t%u\t%c\t%ld\t%llu\t%llu\t%llu\t%llu\t%llu\t%llu\t%s\t%s\t%s\n",
                          pe.pid, pe.ppid, pe.pgid, (unsigned)pe.uid, pe.state, pe.threads,
                          pe.cpu_ticks, pe.rss_kb, pe.vsize_kb, pe.io_read, pe.io_write,
                          pe.mnt_ns, pe.comm, pe.username, pe.cmdline);
            if (ln > 0) sb_append(&sb, line, (size_t)ln);
        }
        closedir(dir);
    }

    sb_append(&sb, "END\n", 4);
    if (sb.data && sb.len > 0) {
        send_all(client_fd, sb.data, sb.len);
    }
    free(sb.data);
}

static int kill_tree_rec(int root_pid, int sig) {
    DIR* dir = opendir("/proc");
    if (!dir) return -1;

    int* children = NULL;
    size_t count = 0, cap = 0;

    struct dirent* ent;
    char path[64], buf[1024];
    while ((ent = readdir(dir)) != NULL) {
        if (!isdigit((unsigned char)ent->d_name[0])) continue;
        int pid = atoi(ent->d_name);
        if (pid <= 1 || pid == root_pid) continue;
        snprintf(path, sizeof(path), "/proc/%d/stat", pid);
        if (read_small_file(path, buf, sizeof(buf)) <= 0) continue;
        char* rp = strrchr(buf, ')');
        if (!rp || rp[1] == '\0' || rp[2] == '\0') continue;
        char st = 'S';
        int ppid = 0;
        if (sscanf(rp + 2, "%c %d", &st, &ppid) == 2 && ppid == root_pid) {
            if (count == cap) {
                cap = cap ? cap * 2 : 32;
                children = (int*)realloc(children, cap * sizeof(int));
            }
            if (children) children[count++] = pid;
        }
    }
    closedir(dir);

    for (size_t i = 0; i < count; ++i) {
        kill_tree_rec(children[i], sig);
    }
    free(children);
    return kill(root_pid, sig);
}

static void handle_client(int client_fd) {
    char buf[256];
    size_t used = 0;

    while (g_running) {
        struct pollfd pfd = {client_fd, POLLIN, 0};
        int pr = poll(&pfd, 1, 60000);
        if (pr <= 0) break; // timeout or error

        ssize_t n = recv(client_fd, buf + used, sizeof(buf) - 1 - used, 0);
        if (n <= 0) break;
        used += (size_t)n;
        buf[used] = '\0';

        char* nl;
        while ((nl = strchr(buf, '\n')) != NULL) {
            *nl = '\0';
            if (buf[0] == 'S') {
                handle_snapshot(client_fd);
            } else if (buf[0] == 'K') {
                int pid = 0, sig = SIGTERM;
                if (sscanf(buf + 1, "%d %d", &pid, &sig) >= 1 && pid > 1) {
                    if (kill(pid, sig) == 0) send_all(client_fd, "OK\n", 3);
                    else {
                        char err[64];
                        int el = snprintf(err, sizeof(err), "ERR %d\n", errno);
                        if (el > 0) send_all(client_fd, err, (size_t)el);
                    }
                } else {
                    send_all(client_fd, "ERR 22\n", 7);
                }
            } else if (buf[0] == 'T') {
                int pid = 0, sig = SIGTERM;
                if (sscanf(buf + 1, "%d %d", &pid, &sig) >= 1 && pid > 1) {
                    if (kill_tree_rec(pid, sig) == 0) send_all(client_fd, "OK\n", 3);
                    else {
                        char err[64];
                        int el = snprintf(err, sizeof(err), "ERR %d\n", errno);
                        if (el > 0) send_all(client_fd, err, (size_t)el);
                    }
                } else {
                    send_all(client_fd, "ERR 22\n", 7);
                }
            } else if (buf[0] == 'D') {
                sync();
                int dfd = open("/proc/sys/vm/drop_caches", O_WRONLY);
                if (dfd >= 0) {
                    ssize_t wn = write(dfd, "3\n", 2);
                    int saved_err = errno;
                    close(dfd);
                    if (wn == 2) send_all(client_fd, "OK\n", 3);
                    else {
                        char err[64];
                        int el = snprintf(err, sizeof(err), "ERR %d\n", saved_err);
                        if (el > 0) send_all(client_fd, err, (size_t)el);
                    }
                } else {
                    char err[64];
                    int el = snprintf(err, sizeof(err), "ERR %d\n", errno);
                    if (el > 0) send_all(client_fd, err, (size_t)el);
                }
            } else if (buf[0] == 'V') {
                send_all(client_fd, "2\n", 2);
            } else if (buf[0] == 'Q') {
                send_all(client_fd, "OK\n", 3);
                g_running = 0;
                break;
            }
            size_t rest = used - (size_t)(nl + 1 - buf);
            memmove(buf, nl + 1, rest);
            used = rest;
            buf[used] = '\0';
        }
    }
}

int main(int argc, char** argv) {
    int oneshot = 0;
    int is_daemon = 0;
    for (int i = 1; i < argc; ++i) {
        if (strcmp(argv[i], "--vsock") == 0 && i + 1 < argc) {
            g_port = atoi(argv[++i]);
        } else if (strcmp(argv[i], "--oneshot") == 0) {
            oneshot = 1;
        } else if (strcmp(argv[i], "--daemon") == 0) {
            is_daemon = 1;
        }
    }
    if (oneshot) {
        handle_snapshot(STDOUT_FILENO);
        return 0;
    }

    signal(SIGTERM, on_sig);
    signal(SIGINT, on_sig);
    signal(SIGPIPE, SIG_IGN);

    int lock_fd = open("/run/ktm_wsl_agent.lock", O_CREAT | O_RDWR, 0644);
    if (lock_fd >= 0) {
        if (flock(lock_fd, LOCK_EX | LOCK_NB) != 0) {
            close(lock_fd);
            return 0; // Another instance is already serving
        }
    }

    int srv = socket(AF_VSOCK, SOCK_STREAM, 0);
    if (srv < 0) {
        if (lock_fd >= 0) close(lock_fd);
        return 1;
    }

    int opt = 1;
    setsockopt(srv, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt));

    struct sockaddr_vm addr;
    memset(&addr, 0, sizeof(addr));
    addr.svm_family = AF_VSOCK;
    addr.svm_cid = VMADDR_CID_ANY;
    addr.svm_port = (unsigned int)g_port;

    if (bind(srv, (struct sockaddr*)&addr, sizeof(addr)) != 0) {
        close(srv);
        if (lock_fd >= 0) close(lock_fd);
        return 2;
    }

    if (listen(srv, 4) != 0) {
        close(srv);
        if (lock_fd >= 0) close(lock_fd);
        return 3;
    }

    if (is_daemon) {
        if (daemon(0, 0) != 0) {
            close(srv);
            if (lock_fd >= 0) close(lock_fd);
            return 4;
        }
    }

    while (g_running) {
        struct pollfd pfd = {srv, POLLIN, 0};
        // Exit automatically after 60s of no active connections
        int pr = poll(&pfd, 1, 60000);
        if (pr == 0) {
            break;
        }
        if (pr < 0) {
            if (errno == EINTR) continue;
            break;
        }
        int cli = accept(srv, NULL, NULL);
        if (cli >= 0) {
            handle_client(cli);
            close(cli);
        }
    }

    close(srv);
    if (lock_fd >= 0) close(lock_fd);
    return 0;
}
