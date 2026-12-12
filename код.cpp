#define _POSIX_C_SOURCE 200809L
#include <pthread.h>
#include <time.h>
#include <unistd.h>
#include <stdio.h>
#include <limits.h>
#include <stdint.h>

#define MAX_N (1 << 22)
static int a[MAX_N];

static void merge(int lo, int n, int step)
{
    int next = 2 * step;
    if (next < n) {
        merge(lo, n, next);
        merge(lo + step, n, next);
    }
    int first;
    if (next < n) {
        first = lo + step;
    } else {
        first = lo;
    }
    for (int i = first; i + step < lo + n; i += next) {
        if (a[i] > a[i + step]) {
            int tmp = a[i];
            a[i] = a[i + step];
            a[i + step] = tmp;
        }
    }
}

static void sequential(int lo, int n)
{
    if (n < 2) return;
    sequential(lo, n / 2);
    sequential(lo + n / 2, n / 2);
    merge(lo, n, 1);
}

struct task { int lo, n, threads; };

static void *parallel(void *arg)
{
    struct task t = *(struct task *)arg;
    if (t.threads == 1 || t.n < 2) {
        sequential(t.lo, t.n);
        return NULL;
    }
    int half = t.n / 2;
    struct task left = {t.lo, half, t.threads / 2};
    struct task right = {t.lo + half, half, t.threads - left.threads};
    pthread_t id;
    if (pthread_create(&id, NULL, parallel, &left) != 0) {
        dprintf(2, "pthread_create failed\n");
        _exit(1);
    }
    parallel(&right);
    if (pthread_join(id, NULL) != 0) _exit(1);
    merge(t.lo, t.n, 1);
    return NULL;
}

static int number(const char *s)
{
    int neg = (*s == '-');
    if (neg) ++s;

    int64_t v = 0;
    int64_t limit = (int64_t)INT_MAX + neg;

    while (1) {
        if (*s < '0' || *s > '9') break;

        v = 10 * v + (*s - '0');
        if (v > limit) break;

        ++s;
        if (*s == '\0') return (int)(neg ? -v : v);
    }

    dprintf(2, "Invalid integer\n");
    _exit(2);
}

static double milliseconds(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return 1000.0 * t.tv_sec + t.tv_nsec / 1000000.0;
}

int main(int argc, char **argv)
{
    int pos = 1, threads = 0;
    if (argc > 2 && argv[1][0] == '-' && argv[1][1] == 't' && !argv[1][2]) {
        threads = number(argv[2]);
        if (threads < 1) return 2;
        pos = 3;
    }
    int generated = argc > pos && argv[pos][0] == '-' &&
                    argv[pos][1] == 'n' && !argv[pos][2];
    if (argc <= pos || (generated && argc != pos + 2)) {
        dprintf(2, "Usage: main [-t threads] -n size | main [-t threads] values...\n");
        return 2;
    }
    int n = generated ? number(argv[pos + 1]) : argc - pos;
    if (n < 1 || n > MAX_N) {
        dprintf(2, "Size must be in [1, %d]\n", MAX_N);
        return 2;
    }
    uint32_t seed = 1;
    for (int i = 0; i < n; ++i) {
        seed = 1664525u * seed + 1013904223u;
        a[i] = generated ? (int)(seed >> 1) : number(argv[pos + i]);
    }
    int size = 1;
    while (size < n) size *= 2;
    for (int i = n; i < size; ++i) a[i] = INT_MAX;

    struct task root = {0, size, threads};
    double start = milliseconds();
    if (threads) parallel(&root);
    else sequential(0, size);
    double elapsed = milliseconds() - start;

    for (int i = 1; i < n; ++i)
        if (a[i - 1] > a[i]) return 1;
    if (!generated) {
        for (int i = 0; i < n; ++i)
            dprintf(1, "%d%c", a[i], i + 1 == n ? '\n' : ' ');
    }
    dprintf(1, "n=%d time_ms=%.3f OK\n", n, elapsed);
    return 0;
}
