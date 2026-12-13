/* gport: per-thread CPU log for finding what keeps the GPU waiting (SPARTAN_THREAD_PROFILE=1, or
 * SPARTAN_GPU_PROFILE=1: run-bionic.sh's GPU profiling switch turns both on). Every 100 ms it notes
 * the core each thread of this process last ran on; every 5 s it prints the busiest threads: their
 * CPU use (100% = one core fully busy) and the cores they ran on. At start it prints every core's
 * maximum clock, which tells the fast cores from the others. Linux/Android only; reads /proc. */
#define _GNU_SOURCE
#if defined(__linux__)
#include <dirent.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

#define MAX_THREADS 256
#define MAX_CPUS 16
#define SAMPLE_MS 100
#define REPORT_SAMPLES 50 /* 5 s */

typedef struct {
    int tid;
    char name[20];
    unsigned long long ticks, start_ticks; /* utime + stime */
    unsigned on_cpu[MAX_CPUS];             /* samples seen on each core */
    int seen;                              /* alive in the latest sample */
} ThreadStat;

static ThreadStat threads[MAX_THREADS];
static int thread_count;

/* utime+stime (clock ticks), the last CPU and the name of one thread; 0 when it is gone. */
static int read_stat(int tid, unsigned long long *ticks, int *cpu, char *name, size_t name_size) {
    char path[64], buf[1024];
    snprintf(path, sizeof(path), "/proc/self/task/%d/stat", tid);
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    const size_t n = fread(buf, 1, sizeof(buf) - 1, f);
    fclose(f);
    buf[n] = 0;
    char *open = strchr(buf, '('), *close = strrchr(buf, ')');
    if (!open || !close || close < open) return 0;
    size_t len = (size_t)(close - open - 1);
    if (len >= name_size) len = name_size - 1;
    memcpy(name, open + 1, len);
    name[len] = 0;
    /* Fields after the name, from 3 (state): utime is 14, stime 15, processor 39. */
    char *p = close + 2;
    unsigned long long utime = 0, stime = 0;
    int processor = -1;
    for (int field = 3; field <= 39 && *p; ++field) {
        if (field == 14) utime = strtoull(p, NULL, 10);
        if (field == 15) stime = strtoull(p, NULL, 10);
        if (field == 39) processor = atoi(p);
        while (*p && *p != ' ') ++p;
        while (*p == ' ') ++p;
    }
    *ticks = utime + stime;
    *cpu = processor;
    return 1;
}

static ThreadStat *find_or_add(int tid) {
    for (int i = 0; i < thread_count; ++i)
        if (threads[i].tid == tid) return &threads[i];
    if (thread_count == MAX_THREADS) return NULL;
    ThreadStat *t = &threads[thread_count++];
    memset(t, 0, sizeof(*t));
    t->tid = tid;
    return t;
}

static void sample(void) {
    for (int i = 0; i < thread_count; ++i) threads[i].seen = 0;
    DIR *dir = opendir("/proc/self/task");
    if (!dir) return;
    for (struct dirent *e; (e = readdir(dir));) {
        const int tid = atoi(e->d_name);
        if (tid <= 0) continue;
        unsigned long long ticks;
        int cpu;
        char name[20];
        if (!read_stat(tid, &ticks, &cpu, name, sizeof(name))) continue;
        ThreadStat *t = find_or_add(tid);
        if (!t) continue;
        if (!t->ticks && !t->start_ticks) t->start_ticks = ticks;
        t->ticks = ticks;
        snprintf(t->name, sizeof(t->name), "%s", name);
        if (cpu >= 0 && cpu < MAX_CPUS) ++t->on_cpu[cpu];
        t->seen = 1;
    }
    closedir(dir);
}

static int by_usage(const void *a, const void *b) {
    const ThreadStat *x = a, *y = b;
    const unsigned long long ux = x->ticks - x->start_ticks, uy = y->ticks - y->start_ticks;
    return ux < uy ? 1 : ux > uy ? -1 : 0;
}

static void report(double seconds, long hz) {
    /* Sort a copy: the running totals stay in place. */
    static ThreadStat sorted[MAX_THREADS];
    memcpy(sorted, threads, sizeof(ThreadStat) * (size_t)thread_count);
    qsort(sorted, (size_t)thread_count, sizeof(ThreadStat), by_usage);
    printf("Thread profile: %.1f s, the busiest threads (100%% = one core):\n", seconds);
    for (int i = 0; i < thread_count && i < 14; ++i) {
        const ThreadStat *t = &sorted[i];
        const double percent = (double)(t->ticks - t->start_ticks) * 100.0 / ((double)hz * seconds);
        if (percent < 1.0) break;
        unsigned total = 0;
        for (int c = 0; c < MAX_CPUS; ++c) total += t->on_cpu[c];
        char cores[160] = "";
        size_t used = 0;
        for (int c = 0; c < MAX_CPUS && total; ++c) {
            if (!t->on_cpu[c]) continue;
            const int share = (int)(t->on_cpu[c] * 100u / total);
            if (share < 5) continue;
            const int w = snprintf(cores + used, sizeof(cores) - used, " cpu%d:%d%%", c, share);
            if (w > 0 && (size_t)w < sizeof(cores) - used) used += (size_t)w;
        }
        printf("  %5.1f%%  %-16s tid %-6d%s\n", percent, t->name, t->tid, cores);
    }
    /* The next window starts from here; threads that ended leave the table. */
    int kept = 0;
    for (int i = 0; i < thread_count; ++i) {
        if (!threads[i].seen) continue;
        threads[kept] = threads[i];
        threads[kept].start_ticks = threads[kept].ticks;
        memset(threads[kept].on_cpu, 0, sizeof(threads[kept].on_cpu));
        ++kept;
    }
    thread_count = kept;
    fflush(stdout);
}

static void print_cores(void) {
    char line[512] = "Thread profile: core max clocks (MHz):";
    size_t used = strlen(line);
    for (int c = 0; c < MAX_CPUS; ++c) {
        char path[96];
        snprintf(path, sizeof(path), "/sys/devices/system/cpu/cpu%d/cpufreq/cpuinfo_max_freq", c);
        FILE *f = fopen(path, "r");
        if (!f) continue;
        long khz = 0;
        if (fscanf(f, "%ld", &khz) == 1) {
            const int w = snprintf(line + used, sizeof(line) - used, " cpu%d=%ld", c, khz / 1000);
            if (w > 0 && (size_t)w < sizeof(line) - used) used += (size_t)w;
        }
        fclose(f);
    }
    puts(line);
}

static void *profile_thread(void *arg) {
    (void)arg;
    pthread_setname_np(pthread_self(), "gport:threadprof");
    const long hz = sysconf(_SC_CLK_TCK) > 0 ? sysconf(_SC_CLK_TCK) : 100;
    print_cores();
    struct timespec start, now;
    clock_gettime(CLOCK_MONOTONIC, &start);
    for (int n = 1;; ++n) {
        const struct timespec pause = {0, SAMPLE_MS * 1000000L};
        nanosleep(&pause, NULL);
        sample();
        if (n % REPORT_SAMPLES == 0) {
            clock_gettime(CLOCK_MONOTONIC, &now);
            report((double)(now.tv_sec - start.tv_sec) + (double)(now.tv_nsec - start.tv_nsec) / 1e9, hz);
            start = now;
        }
    }
    return NULL;
}

/* Started before main(), only when asked for: costs nothing otherwise. */
__attribute__((constructor)) static void start_thread_profile(void) {
    const char *thread = getenv("SPARTAN_THREAD_PROFILE"), *gpu = getenv("SPARTAN_GPU_PROFILE");
    if (!(thread && thread[0] == '1') && !(gpu && gpu[0] == '1')) return;
    pthread_t id;
    pthread_attr_t attr;
    pthread_attr_init(&attr);
    pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED);
    if (pthread_create(&id, &attr, profile_thread, NULL) == 0)
        puts("Thread profile: on (every 5 s)");
    pthread_attr_destroy(&attr);
}
#else
typedef int runtime_threadprof_unused; /* not Linux: nothing here */
#endif
