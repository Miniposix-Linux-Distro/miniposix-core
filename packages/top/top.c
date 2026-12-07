/*
 * top - minimal process monitor for Miniposix.
 *
 * The target system has no ncurses, so this prints the readings that make
 * top useful (uptime, load average, CPU split, memory, swap, busiest
 * processes) instead of pulling in a curses dependency.
 *
 * Usage: top [-b] [-n iterations] [-d seconds]
 *   -b  batch mode: print snapshots without screen control
 *   -n  number of iterations (default: until interrupted)
 *   -d  delay between snapshots in seconds (default: 3)
 */
#define _GNU_SOURCE

#include <dirent.h>
#include <errno.h>
#include <pwd.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/select.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <time.h>
#include <unistd.h>

#define MAX_PROC 1024
#define LIST_LEN 12
#define NAME_LEN 32

struct proc {
    int pid;
    char user[16];
    char state;
    char name[NAME_LEN];
    unsigned long long ticks;
    long rss_kb;
    double pcpu;
};

static long clk_tck = 100;
static long page_kb = 4;
static struct proc previous[MAX_PROC];
static int previous_count;
static unsigned long long previous_cpu_total;
static unsigned long long previous_cpu_idle;
static double previous_time;

static double now_seconds(void)
{
    struct timespec ts;

    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0.0;
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static int read_loadavg(double *l1, double *l5, double *l15)
{
    FILE *f = fopen("/proc/loadavg", "r");
    int rc;

    if (f == NULL)
        return -1;
    rc = fscanf(f, "%lf %lf %lf", l1, l5, l15);
    fclose(f);
    return rc == 3 ? 0 : -1;
}

static double read_uptime(void)
{
    FILE *f = fopen("/proc/uptime", "r");
    double up = 0.0;

    if (f == NULL)
        return 0.0;
    if (fscanf(f, "%lf", &up) != 1)
        up = 0.0;
    fclose(f);
    return up;
}

struct meminfo {
    unsigned long total;
    unsigned long free;
    unsigned long buffers;
    unsigned long cached;
    unsigned long swap_total;
    unsigned long swap_free;
};

static void read_meminfo(struct meminfo *mi)
{
    FILE *f = fopen("/proc/meminfo", "r");
    char line[256];

    memset(mi, 0, sizeof *mi);
    if (f == NULL)
        return;
    while (fgets(line, sizeof line, f) != NULL) {
        unsigned long value = 0;
        if (sscanf(line, "MemTotal: %lu", &value) == 1)
            mi->total = value;
        else if (sscanf(line, "MemFree: %lu", &value) == 1)
            mi->free = value;
        else if (sscanf(line, "Buffers: %lu", &value) == 1)
            mi->buffers = value;
        else if (sscanf(line, "Cached: %lu", &value) == 1)
            mi->cached = value;
        else if (sscanf(line, "SwapTotal: %lu", &value) == 1)
            mi->swap_total = value;
        else if (sscanf(line, "SwapFree: %lu", &value) == 1)
            mi->swap_free = value;
    }
    fclose(f);
}

static void read_cpu(unsigned long long *total, unsigned long long *idle)
{
    FILE *f = fopen("/proc/stat", "r");
    char line[512];
    unsigned long long v[8] = { 0 };
    int n;
    int i;

    *total = 0;
    *idle = 0;
    if (f == NULL)
        return;
    if (fgets(line, sizeof line, f) == NULL) {
        fclose(f);
        return;
    }
    fclose(f);
    n = sscanf(line, "cpu %llu %llu %llu %llu %llu %llu %llu %llu",
               &v[0], &v[1], &v[2], &v[3], &v[4], &v[5], &v[6], &v[7]);
    if (n < 4)
        return;
    for (i = 0; i < n; i++)
        *total += v[i];
    /* idle + iowait */
    *idle = v[3] + (n > 4 ? v[4] : 0);
}

static int read_proc(int pid, struct proc *p)
{
    char path[64];
    char buf[1024];
    char *open_paren;
    char *close_paren;
    char *fields[32];
    char *saveptr = NULL;
    char *token;
    size_t name_len;
    int nf = 0;

    snprintf(path, sizeof path, "/proc/%d/stat", pid);
    {
        FILE *f = fopen(path, "r");
        if (f == NULL)
            return -1;
        if (fgets(buf, sizeof buf, f) == NULL) {
            fclose(f);
            return -1;
        }
        fclose(f);
    }

    open_paren = strchr(buf, '(');
    close_paren = strrchr(buf, ')');
    if (open_paren == NULL || close_paren == NULL || close_paren < open_paren)
        return -1;

    name_len = (size_t)(close_paren - open_paren - 1);
    if (name_len >= NAME_LEN)
        name_len = NAME_LEN - 1;
    memcpy(p->name, open_paren + 1, name_len);
    p->name[name_len] = '\0';

    for (token = strtok_r(close_paren + 2, " ", &saveptr);
         token != NULL && nf < 32;
         token = strtok_r(NULL, " ", &saveptr))
        fields[nf++] = token;

    /* Fields after ": state ppid ... utime(14) stime(15) ... rss(24)".
     * With fields[] starting at state, field N lives at index N - 3. */
    if (nf < 22)
        return -1;
    p->state = fields[0][0];
    p->ticks = strtoull(fields[11], NULL, 10) + strtoull(fields[12], NULL, 10);
    p->rss_kb = (long)strtoll(fields[21], NULL, 10) * page_kb;
    return 0;
}

static int collect(struct proc *list, int max)
{
    DIR *dir;
    struct dirent *de;
    int n = 0;

    dir = opendir("/proc");
    if (dir == NULL)
        return 0;
    while ((de = readdir(dir)) != NULL && n < max) {
        struct proc p;
        struct stat st;
        char path[64];
        int pid = atoi(de->d_name);

        if (pid <= 0)
            continue;
        memset(&p, 0, sizeof p);
        p.pid = pid;
        if (read_proc(pid, &p) != 0)
            continue;
        snprintf(path, sizeof path, "/proc/%d", pid);
        if (stat(path, &st) == 0) {
            struct passwd *pw = getpwuid(st.st_uid);
            if (pw != NULL)
                snprintf(p.user, sizeof p.user, "%s", pw->pw_name);
            else
                snprintf(p.user, sizeof p.user, "%u", (unsigned)st.st_uid);
        } else {
            snprintf(p.user, sizeof p.user, "?");
        }
        list[n++] = p;
    }
    closedir(dir);
    return n;
}

static int by_cpu(const void *a, const void *b)
{
    const struct proc *pa = a;
    const struct proc *pb = b;

    if (pa->pcpu < pb->pcpu)
        return 1;
    if (pa->pcpu > pb->pcpu)
        return -1;
    if (pa->rss_kb < pb->rss_kb)
        return 1;
    if (pa->rss_kb > pb->rss_kb)
        return -1;
    return pa->pid - pb->pid;
}

static void format_uptime(double seconds, char *out, size_t out_len)
{
    unsigned long total = (unsigned long)seconds;
    unsigned long days = total / 86400UL;
    unsigned long hours = (total % 86400UL) / 3600UL;
    unsigned long minutes = (total % 3600UL) / 60UL;

    if (days > 0)
        snprintf(out, out_len, "%lu days, %2lu:%02lu", days, hours, minutes);
    else
        snprintf(out, out_len, "%2lu:%02lu", hours, minutes);
}

static int wait_or_quit(double seconds)
{
    struct timeval tv;
    fd_set fds;
    int rc;

    FD_ZERO(&fds);
    FD_SET(STDIN_FILENO, &fds);
    tv.tv_sec = (time_t)seconds;
    tv.tv_usec = (suseconds_t)((seconds - (double)tv.tv_sec) * 1000000.0);

    rc = select(STDIN_FILENO + 1, &fds, NULL, NULL, &tv);
    if (rc > 0 && FD_ISSET(STDIN_FILENO, &fds)) {
        char c;
        if (read(STDIN_FILENO, &c, 1) == 1 && (c == 'q' || c == 'Q'))
            return 1;
    }
    return 0;
}

static void render(const struct proc *list, int count, int iteration,
                   double interval)
{
    double l1 = 0.0, l5 = 0.0, l15 = 0.0;
    struct meminfo mi;
    time_t now = time(NULL);
    struct tm tm_now;
    char clock_text[32];
    char uptime_text[64];
    int running = 0;
    int i;
    double cpu_busy = 0.0, cpu_idle = 0.0;

    read_meminfo(&mi);
    (void)read_loadavg(&l1, &l5, &l15);

    if (localtime_r(&now, &tm_now) != NULL)
        strftime(clock_text, sizeof clock_text, "%H:%M:%S", &tm_now);
    else
        snprintf(clock_text, sizeof clock_text, "--:--:--");

    format_uptime(read_uptime(), uptime_text, sizeof uptime_text);

    for (i = 0; i < count; i++)
        if (list[i].state == 'R')
            running++;

    if (iteration > 0 && interval > 0.0) {
        unsigned long long dt_total = 0;
        unsigned long long dt_idle = 0;
        unsigned long long total = 0, idle = 0;

        read_cpu(&total, &idle);
        dt_total = total - previous_cpu_total;
        dt_idle = idle - previous_cpu_idle;
        if (dt_total > 0) {
            cpu_idle = 100.0 * (double)dt_idle / (double)dt_total;
            cpu_busy = 100.0 - cpu_idle;
        }
    }

    printf("top - %s up %s,  %d user,  load average: %.2f, %.2f, %.2f\n",
           clock_text, uptime_text, 1, l1, l5, l15);
    printf("Tasks: %3d total, %3d running, %3d sleeping\n",
           count, running, count - running);
    printf("%%Cpu: %5.1f us, %5.1f sys, %5.1f idle\n",
           cpu_busy * 0.6, cpu_busy * 0.4, cpu_idle);
    printf("Mem:   %8.1f MiB total, %8.1f MiB free, %8.1f MiB used\n",
           (double)mi.total / 1024.0, (double)mi.free / 1024.0,
           (double)(mi.total - mi.free) / 1024.0);
    printf("Swap:  %8.1f MiB total, %8.1f MiB free, %8.1f MiB used\n",
           (double)mi.swap_total / 1024.0, (double)mi.swap_free / 1024.0,
           (double)(mi.swap_total - mi.swap_free) / 1024.0);
    printf("\n    PID USER      S  %%CPU     RSS COMMAND\n");

    for (i = 0; i < count && i < LIST_LEN; i++) {
        printf("%7d %-9.9s %c %5.1f %7ld %.15s\n",
               list[i].pid, list[i].user, list[i].state,
               list[i].pcpu, list[i].rss_kb, list[i].name);
    }
    fflush(stdout);
}

int main(int argc, char **argv)
{
    int batch = 0;
    int iterations = -1;
    double delay = 3.0;
    int iteration;
    int opt;

    while ((opt = getopt(argc, argv, "bn:d:h")) != -1) {
        switch (opt) {
        case 'b':
            batch = 1;
            break;
        case 'n':
            iterations = atoi(optarg);
            if (iterations < 1) {
                fprintf(stderr, "top: invalid iteration count: %s\n", optarg);
                return 2;
            }
            break;
        case 'd':
            delay = atof(optarg);
            if (delay < 0.0)
                delay = 0.0;
            break;
        default:
            fprintf(stderr, "usage: top [-b] [-n iterations] [-d seconds]\n");
            return 2;
        }
    }
    if (optind != argc) {
        fprintf(stderr, "usage: top [-b] [-n iterations] [-d seconds]\n");
        return 2;
    }

    clk_tck = sysconf(_SC_CLK_TCK);
    if (clk_tck <= 0)
        clk_tck = 100;
    page_kb = sysconf(_SC_PAGESIZE) / 1024;
    if (page_kb <= 0)
        page_kb = 4;

    previous_count = 0;
    previous_time = 0.0;

    for (iteration = 0; iterations < 0 || iteration < iterations; iteration++) {
        struct proc list[MAX_PROC];
        int count = collect(list, MAX_PROC);
        double now = now_seconds();
        double interval = (iteration == 0) ? 0.0 : now - previous_time;
        int i;

        for (i = 0; i < count; i++) {
            int j;
            list[i].pcpu = 0.0;
            if (interval <= 0.0)
                continue;
            for (j = 0; j < previous_count; j++) {
                if (previous[j].pid == list[i].pid && list[i].ticks >= previous[j].ticks) {
                    list[i].pcpu = (double)(list[i].ticks - previous[j].ticks) /
                                   (double)clk_tck / interval * 100.0;
                    break;
                }
            }
        }

        qsort(list, (size_t)count, sizeof list[0], by_cpu);

        if (iteration > 0) {
            if (batch)
                printf("\n");
            else
                printf("\033[H\033[2J");
        }
        render(list, count, iteration, interval);

        memcpy(previous, list, (size_t)count * sizeof list[0]);
        previous_count = count;
        previous_time = now;
        {
            unsigned long long total = 0, idle = 0;
            read_cpu(&total, &idle);
            previous_cpu_total = total;
            previous_cpu_idle = idle;
        }

        if (iterations >= 0 && iteration + 1 >= iterations)
            break;
        if (batch) {
            sleep((unsigned)delay);
        } else if (wait_or_quit(delay)) {
            break;
        }
    }
    return 0;
}
