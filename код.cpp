#include <errno.h>
#include <limits.h>
#include <pthread.h>

#include <time.h>
#include <unistd.h>

enum { MAX_THREADS = 1024, MAX_SIZE = 1 << 24, VALUE_COUNT = 1 << 16 };
static unsigned histogram[VALUE_COUNT];

struct Sort {
    int *values;
    unsigned length;
    unsigned threads;
    int cancelled;
    pthread_mutex_t gate;
    pthread_barrier_t stage;
};

struct Worker {
    Sort *sort;
    unsigned id;
};

struct Line {
    char data[256];
    unsigned length;
};

static void append(Line *line, const char *s)
{
    while (*s) line->data[line->length++] = *s++;
}

static void number(Line *line, unsigned long long value)
{
    char reversed[24];
    unsigned count = 0;
    do {
        reversed[count++] = '0' + value % 10;
        value /= 10;
    } while (value);
    while (count) line->data[line->length++] = reversed[--count];
}

static void emit(int fd, const Line *line)
{
    unsigned sent = 0;
    while (sent < line->length) {
        ssize_t bytes = write(fd, line->data + sent, line->length - sent);
        if (bytes < 0 && errno == EINTR) continue;
        if (bytes <= 0) break;
        sent += (unsigned)bytes;
    }
}

static int fail(const char *message)
{
    Line line{};
    append(&line, message);
    append(&line, "\n");
    emit(STDERR_FILENO, &line);
    return 1;
}

static int equal(const char *a, const char *b)
{
    while (*a && *a == *b) { ++a; ++b; }
    return *a == *b;
}

static int parse(const char *s, unsigned limit, unsigned *out)
{
    unsigned value = 0;
    if (!*s) return 0;
    for (; *s; ++s) {
        if (*s < '0' || *s > '9') return 0;
        unsigned digit = (unsigned)(*s - '0');
        if (value > limit / 10 || (value == limit / 10 && digit > limit % 10))
            return 0;
        value = value * 10 + digit;
    }
    *out = value;
    return 1;
}

static void compare_layer(int *values, unsigned half, unsigned stride,
                          unsigned begin, unsigned end)
{
    while (begin < end) {
        unsigned group = begin / stride;
        unsigned offset = begin % stride;
        unsigned count = stride - offset;
        if (count > end - begin) count = end - begin;

        unsigned left = 2 * group * stride + offset;
        if (stride < half) left += stride;
        if (left / (2 * half) == (left + stride) / (2 * half)) {
            for (unsigned i = left; i < left + count; ++i) {
                int &a = values[i];
                int &b = values[i + stride];
                if (a > b) {
                    int temp = a;
                    a = b;
                    b = temp;
                }
            }
        }
        begin += count;
    }
}

static void sort_range(Sort &sort, unsigned id)
{
    unsigned pairs = sort.length / 2;
    unsigned parts = sort.threads ? sort.threads : 1;
    unsigned begin = static_cast<unsigned long long>(pairs) * id / parts;
    unsigned end = static_cast<unsigned long long>(pairs) * (id + 1) / parts;

    for (unsigned half = 1; half < sort.length; half *= 2) {
        for (unsigned stride = half; stride > 0; stride /= 2) {
            compare_layer(sort.values, half, stride, begin, end);
            if (sort.threads > 1) pthread_barrier_wait(&sort.stage);
        }
    }
}

static void *worker_main(void *arg)
{
    auto *worker = static_cast<Worker *>(arg);
    Sort *sort = worker->sort;
    pthread_mutex_lock(&sort->gate);
    int cancelled = sort->cancelled;
    pthread_mutex_unlock(&sort->gate);
    if (!cancelled) sort_range(*sort, worker->id);
    return nullptr;
}

static int parallel(Sort *sort, unsigned hold)
{
    pthread_t workers[MAX_THREADS - 1];
    Worker args[MAX_THREADS - 1];
    if (pthread_mutex_init(&sort->gate, 0)) return 0;
    if (pthread_barrier_init(&sort->stage, 0, sort->threads)) {
        pthread_mutex_destroy(&sort->gate);
        return 0;
    }

    pthread_mutex_lock(&sort->gate);
    unsigned created = 0;
    for (; created + 1 < sort->threads; ++created) {
        args[created] = Worker{ sort, created + 1 };
        if (pthread_create(&workers[created], 0, worker_main, &args[created])) break;
    }
    sort->cancelled = created + 1 != sort->threads;
    if (!sort->cancelled && hold) {
        Line line{};
        append(&line, "PID ");
        number(&line, (unsigned)getpid());
        append(&line, "\n");
        emit(STDERR_FILENO, &line);
        while ((hold = sleep(hold)) != 0) {}
    }
    pthread_mutex_unlock(&sort->gate);

    if (!sort->cancelled) sort_range(*sort, 0);
    for (unsigned i = 0; i < created; ++i) pthread_join(workers[i], 0);
    pthread_barrier_destroy(&sort->stage);
    pthread_mutex_destroy(&sort->gate);
    return !sort->cancelled;
}

static int usage()
{
    return fail("Usage: batcher [-n 1..16777216] [-t 0..1024] [-s NONZERO] [--hold 1..120]");
}

int main(int argc, char **argv)
{
    unsigned n = 1 << 20, threads = 0, seed = 42, hold = 0;
    for (int i = 1; i < argc; i += 2) {
        unsigned *target, limit;
        if (i + 1 == argc) return usage();
        if (equal(argv[i], "-n")) { target = &n; limit = MAX_SIZE; }
        else if (equal(argv[i], "-t")) { target = &threads; limit = MAX_THREADS; }
        else if (equal(argv[i], "-s")) { target = &seed; limit = UINT_MAX; }
        else if (equal(argv[i], "--hold")) { target = &hold; limit = 120; }
        else return usage();
        if (!parse(argv[i + 1], limit, target)) return usage();
    }
    if (!n || !seed || (hold && !threads)) return usage();

    unsigned length = 1;
    while (length < n) length <<= 1;
    int *values = new int[length];
    unsigned state = seed;
    for (unsigned i = 0; i < n; ++i) {
        state ^= state << 13;
        state ^= state >> 17;
        state ^= state << 5;
        unsigned index = state & (VALUE_COUNT - 1);
        ++histogram[index];
        values[i] = (int)index - VALUE_COUNT / 2;
    }
    for (unsigned i = n; i < length; ++i) values[i] = INT_MAX;

    Sort sort{};
    sort.values = values;
    sort.length = length;
    sort.threads = threads;
    struct timespec start, end;
    if (clock_gettime(CLOCK_MONOTONIC, &start)) return fail("clock_gettime failed");
    if (threads) {
        if (!parallel(&sort, hold)) return fail("pthread initialization or creation failed");
    } else {
        sort_range(sort, 0);
    }
    if (clock_gettime(CLOCK_MONOTONIC, &end)) return fail("clock_gettime failed");

    unsigned position = 0;
    for (unsigned index = 0; index < VALUE_COUNT; ++index) {
        for (unsigned count = 0; count < histogram[index]; ++count) {
            if (values[position++] != (int)index - VALUE_COUNT / 2)
                return fail("sort verification failed");
        }
    }
    for (; position < length; ++position)
        if (values[position] != INT_MAX) return fail("padding verification failed");
    delete[] values;

    long long nanoseconds = (end.tv_sec - start.tv_sec) * 1000000000LL
                          + end.tv_nsec - start.tv_nsec;
    unsigned long long micros = (unsigned long long)(nanoseconds + 500) / 1000;
    Line line{};
    number(&line, n);
    append(&line, ",");
    number(&line, seed);
    append(&line, ",");
    number(&line, threads);
    append(&line, ",");
    number(&line, micros / 1000);
    append(&line, ".");
    if (micros % 1000 < 100) append(&line, "0");
    if (micros % 1000 < 10) append(&line, "0");
    number(&line, micros % 1000);
    append(&line, ",OK\n");
    emit(STDOUT_FILENO, &line);
    return 0;
}
