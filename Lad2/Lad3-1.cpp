/*
 * process_status.c - ตรวจสอบสถานะ process ในระบบ Linux จาก /proc
 *
 * การใช้งาน:
 *   ./process_status            แสดง process ทั้งหมดเป็นตาราง
 *   ./process_status <pid>      แสดงรายละเอียดของ process ตาม PID
 *   ./process_status -p <pid>   เหมือนด้านบน
 *   ./process_status -h         แสดงวิธีใช้งาน
 *
 * คอมไพล์:
 *   gcc -std=c11 -Wall -Wextra -O2 process_status.c -o process_status
 */

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <pwd.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>
#include <unistd.h>

#define MAX_PATH 256
#define MAX_LINE 512

typedef struct {
    pid_t pid;
    pid_t ppid;
    uid_t uid;
    char name[64];
    char cmd[128];
    char state;
    char state_desc[48];
    char user[32];
    unsigned long vsz_kb;
    unsigned long rss_kb;
    int threads;
} ProcInfo;

/* แปลงรหัสสถานะ process (จาก /proc/<pid>/status) ให้เป็นข้อความอ่านง่าย */
static const char *state_text(char code) {
    switch (code) {
        case 'R': return "Running";
        case 'S': return "Sleeping (interruptible)";
        case 'D': return "Disk sleep (uninterruptible)";
        case 'T': return "Stopped";
        case 't': return "Tracing stop";
        case 'Z': return "Zombie";
        case 'X': return "Dead";
        case 'I': return "Idle";
        default:  return "Unknown";
    }
}

/* ตรวจว่า string เป็นตัวเลขล้วน (ใช้กรองชื่อโฟลเดอร์ PID) */
static int is_number(const char *s) {
    if (s == NULL || *s == '\0') return 0;
    while (*s) {
        if (!isdigit((unsigned char)*s)) return 0;
        s++;
    }
    return 1;
}

/* อ่าน /proc/meminfo เพื่อหา RAM ทั้งหมด (หน่วย kB) ใช้คำนวณ %MEM */
static unsigned long mem_total_kb(void) {
    FILE *fp = fopen("/proc/meminfo", "r");
    char line[MAX_LINE];
    unsigned long kb = 0;

    if (fp == NULL) return 0;
    while (fgets(line, sizeof(line), fp) != NULL) {
        if (sscanf(line, "MemTotal: %lu kB", &kb) == 1) break;
    }
    fclose(fp);
    return kb;
}

/* อ่าน command line เต็มจาก /proc/<pid>/cmdline (คั่นด้วย '\0') */
static void read_cmdline(pid_t pid, char *out, size_t out_size) {
    char path[MAX_PATH];
    FILE *fp;
    size_t n = 0;
    int c;

    if (out_size == 0) return;
    out[0] = '\0';

    snprintf(path, sizeof(path), "/proc/%d/cmdline", (int)pid);
    fp = fopen(path, "rb");
    if (fp == NULL) return;

    while ((c = fgetc(fp)) != EOF && n + 1 < out_size) {
        if (c == '\0') {
            out[n++] = ' ';
        } else if (isprint((unsigned char)c) || c == '\t') {
            out[n++] = (char)c;
        }
    }
    fclose(fp);

    while (n > 0 && out[n - 1] == ' ') n--;
    out[n] = '\0';
}

/* อ่านข้อมูลสำคัญของ process หนึ่งตัวจาก /proc/<pid>/status และ cmdline */
static int read_proc_info(pid_t pid, ProcInfo *info) {
    char path[MAX_PATH];
    char line[MAX_LINE];
    FILE *fp;
    uid_t uid = (uid_t)-1;

    memset(info, 0, sizeof(*info));
    info->pid = pid;
    info->state = '?';
    snprintf(info->name, sizeof(info->name), "?");
    snprintf(info->user, sizeof(info->user), "-");

    snprintf(path, sizeof(path), "/proc/%d/status", (int)pid);
    fp = fopen(path, "r");
    if (fp == NULL) return -1;

    while (fgets(line, sizeof(line), fp) != NULL) {
        if (strncmp(line, "Name:", 5) == 0) {
            sscanf(line + 5, "%63s", info->name);
        } else if (strncmp(line, "State:", 6) == 0) {
            /* รูปแบบ: State:\tS (sleeping) */
            char *p = line + 6;
            char *l;
            char *r;

            while (*p == ' ' || *p == '\t') p++;
            info->state = *p;

            l = strchr(p, '(');
            r = strchr(p, ')');
            if (l != NULL && r != NULL && r > l &&
                (size_t)(r - l - 1) < sizeof(info->state_desc)) {
                size_t n = (size_t)(r - l - 1);
                memcpy(info->state_desc, l + 1, n);
                info->state_desc[n] = '\0';
            }
        } else if (strncmp(line, "PPid:", 5) == 0) {
            int v;
            if (sscanf(line + 5, "%d", &v) == 1) info->ppid = (pid_t)v;
        } else if (strncmp(line, "Uid:", 4) == 0) {
            unsigned int real_uid = 0;
            if (sscanf(line + 4, "%u", &real_uid) == 1) uid = (uid_t)real_uid;
        } else if (strncmp(line, "VmSize:", 7) == 0) {
            sscanf(line + 7, "%lu", &info->vsz_kb);
        } else if (strncmp(line, "VmRSS:", 6) == 0) {
            sscanf(line + 6, "%lu", &info->rss_kb);
        } else if (strncmp(line, "Threads:", 8) == 0) {
            sscanf(line + 8, "%d", &info->threads);
        }
    }
    fclose(fp);

    info->uid = uid;
    if (uid != (uid_t)-1) {
        struct passwd *pw = getpwuid(uid);
        if (pw != NULL) {
            snprintf(info->user, sizeof(info->user), "%s", pw->pw_name);
        } else {
            snprintf(info->user, sizeof(info->user), "%u", (unsigned)uid);
        }
    }

    read_cmdline(pid, info->cmd, sizeof(info->cmd));
    if (info->cmd[0] == '\0') {
        snprintf(info->cmd, sizeof(info->cmd), "[%s]", info->name);
    }

    return 0;
}

/* พิมพ์หนึ่งแถวของตารางแบบ key/value (ใช้ในหน้ารายละเอียด) */
static void print_kv(const char *key, const char *fmt, ...) {
    char value[256];
    va_list ap;

    va_start(ap, fmt);
    vsnprintf(value, sizeof(value), fmt, ap);
    va_end(ap);

    printf("| %-18s | %-58.58s |\n", key, value);
}

/* แสดงรายละเอียดของ process ตาม PID */
static int show_process_status(pid_t pid) {
    ProcInfo info;
    unsigned long total_kb;
    double mem_pct;

    if (read_proc_info(pid, &info) != 0) {
        fprintf(stderr, "ไม่พบ process PID %d (อาจจบไปแล้ว หรือไม่มีสิทธิ์อ่าน): %s\n",
                (int)pid, strerror(errno));
        return -1;
    }

    total_kb = mem_total_kb();
    mem_pct = (total_kb > 0) ? (double)info.rss_kb * 100.0 / (double)total_kb : 0.0;

    printf("=== Process Status (PID %d) ===\n\n", (int)pid);
    printf("+--------------------+------------------------------------------------------------+\n");
    printf("| %-18s | %-58s |\n", "Field", "Value");
    printf("+--------------------+------------------------------------------------------------+\n");
    print_kv("PID", "%d", (int)info.pid);
    print_kv("Name", "%s", info.name);
    print_kv("Command", "%s", info.cmd);
    if (info.state_desc[0] != '\0') {
        print_kv("State", "%c (%s) [%s]", info.state,
                 state_text(info.state), info.state_desc);
    } else {
        print_kv("State", "%c (%s)", info.state, state_text(info.state));
    }
    print_kv("PPID", "%d", (int)info.ppid);
    print_kv("UID / User", "%u (%s)", (unsigned)info.uid,
             info.user[0] ? info.user : "-");
    print_kv("Threads", "%d", info.threads);
    print_kv("VmSize", "%lu kB (%.1f MB)", info.vsz_kb,
             (double)info.vsz_kb / 1024.0);
    print_kv("VmRSS", "%lu kB (%.1f MB)", info.rss_kb,
             (double)info.rss_kb / 1024.0);
    print_kv("%MEM", "%.2f %%", mem_pct);
    printf("+--------------------+------------------------------------------------------------+\n");

    return 0;
}

/* เรียงลำดับ process ตาม PID จากน้อยไปมาก */
static int cmp_pid(const void *a, const void *b) {
    const ProcInfo *pa = (const ProcInfo *)a;
    const ProcInfo *pb = (const ProcInfo *)b;

    if (pa->pid < pb->pid) return -1;
    if (pa->pid > pb->pid) return 1;
    return 0;
}

/* แสดง process ทั้งหมดเป็นตาราง พร้อมสรุปจำนวนตามสถานะ */
static void list_all_processes(void) {
    DIR *dir;
    struct dirent *ent;
    ProcInfo *list = NULL;
    size_t count = 0;
    size_t cap = 0;
    unsigned long total_kb;
    unsigned long rss_sum = 0;
    int n_running = 0, n_sleep = 0, n_disk = 0;
    int n_stopped = 0, n_zombie = 0, n_other = 0;
    size_t i;

    dir = opendir("/proc");
    if (dir == NULL) {
        perror("ไม่สามารถเปิด /proc");
        return;
    }

    while ((ent = readdir(dir)) != NULL) {
        pid_t pid;

        if (!is_number(ent->d_name)) continue;
        pid = (pid_t)atoi(ent->d_name);

        if (count == cap) {
            size_t new_cap = (cap == 0) ? 128 : cap * 2;
            ProcInfo *tmp = realloc(list, new_cap * sizeof(*list));
            if (tmp == NULL) {
                fprintf(stderr, "หน่วยความจำไม่พอ (realloc)\n");
                break;
            }
            list = tmp;
            cap = new_cap;
        }

        /* process อาจจบไปแล้ว หรือไม่มีสิทธิ์อ่าน -> ข้าม */
        if (read_proc_info(pid, &list[count]) == 0) {
            count++;
        }
    }
    closedir(dir);

    qsort(list, count, sizeof(*list), cmp_pid);
    total_kb = mem_total_kb();

    printf("=== รายการ Process ในระบบ (%zu process) ===\n\n", count);
    printf("%-7s %-7s %-10s %-2s %-4s %10s %6s  %s\n",
           "PID", "PPID", "USER", "ST", "THR", "RSS(KB)", "%MEM", "COMMAND");
    printf("--------------------------------------------------------------------------------------\n");

    for (i = 0; i < count; i++) {
        const ProcInfo *p = &list[i];
        double mem_pct = (total_kb > 0)
                             ? (double)p->rss_kb * 100.0 / (double)total_kb
                             : 0.0;

        rss_sum += p->rss_kb;
        switch (p->state) {
            case 'R': n_running++; break;
            case 'S': n_sleep++;   break;
            case 'D': n_disk++;    break;
            case 'T':
            case 't': n_stopped++; break;
            case 'Z': n_zombie++;  break;
            default:  n_other++;   break;
        }

        printf("%-7d %-7d %-10.10s %-2c %-4d %10lu %5.1f%%  %-28.28s\n",
               (int)p->pid, (int)p->ppid, p->user, p->state + 0,
               p->threads, p->rss_kb, mem_pct, p->cmd);
    }

    printf("--------------------------------------------------------------------------------------\n");
    printf("รวม %zu process | RSS รวม %.1f MB\n", count, (double)rss_sum / 1024.0);
    printf("สถานะ: Running=%d  Sleeping=%d  Disk sleep=%d  Stopped=%d  Zombie=%d  อื่น ๆ=%d\n",
           n_running, n_sleep, n_disk, n_stopped, n_zombie, n_other);
    printf("ST: R=Running  S=Sleeping  D=Disk sleep  T=Stopped  t=Tracing\n");
    printf("    Z=Zombie   X=Dead      I=Idle\n");

    free(list);
}

static void print_usage(const char *prog) {
    printf("Usage:\n");
    printf("  %s              แสดง process ทั้งหมดเป็นตาราง\n", prog);
    printf("  %s <pid>        แสดงรายละเอียดของ process ตาม PID\n", prog);
    printf("  %s -p <pid>     เหมือนด้านบน\n", prog);
    printf("  %s -h|--help    แสดงวิธีใช้งาน\n", prog);
}

/* แปลง argument เป็น PID พร้อมตรวจสอบความถูกต้อง */
static int parse_pid(const char *s, pid_t *out) {
    char *end = NULL;
    long v;

    if (!is_number(s)) return 0;

    errno = 0;
    v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v <= 0 || v > 4194304) {
        return 0;
    }

    *out = (pid_t)v;
    return 1;
}

int main(int argc, char *argv[]) {
    const char *pid_arg = NULL;
    pid_t pid;

    if (argc >= 2 &&
        (strcmp(argv[1], "-h") == 0 || strcmp(argv[1], "--help") == 0)) {
        print_usage(argv[0]);
        return 0;
    }

    if (argc == 3 && strcmp(argv[1], "-p") == 0) {
        pid_arg = argv[2];
    } else if (argc == 2) {
        pid_arg = argv[1];
    } else if (argc != 1) {
        print_usage(argv[0]);
        return 1;
    }

    if (pid_arg == NULL) {
        list_all_processes();
        return 0;
    }

    if (!parse_pid(pid_arg, &pid)) {
        fprintf(stderr, "PID ไม่ถูกต้อง: %s\n", pid_arg);
        print_usage(argv[0]);
        return 1;
    }

    return (show_process_status(pid) == 0) ? 0 : 1;
}
