// Exercise the same worker and token socket used by Concentrate.
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

static double now(void) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return t.tv_sec + t.tv_nsec / 1e9;
}

static void receive(int fd, void *buffer, size_t length) {
    char *p = buffer;
    while (length) {
        ssize_t n = read(fd, p, length);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { fprintf(stderr, "Worker disconnected\n"); exit(1); }
        length -= n;
        p += n;
    }
}

int main(int argc, char **argv) {
    if (argc < 3 || argc > 4) {
        fprintf(stderr, "Usage: %s WORKER MODEL [REPETITIONS]\n", argv[0]);
        return 2;
    }
    int pair[2], reps = argc == 4 ? atoi(argv[3]) : 5;
    if (reps < 1 || reps > 100 || socketpair(AF_UNIX, SOCK_STREAM, 0, pair)) return 2;
    pid_t child = fork();
    if (child < 0) return 1;
    if (!child) {
        close(pair[0]);
        if (dup2(pair[1], STDIN_FILENO) < 0) _exit(1);
        close(pair[1]);
        execl(argv[1], argv[1], argv[2], (char *)NULL);
        perror("exec worker");
        _exit(1);
    }
    close(pair[1]);
    int fd = pair[0];
    int32_t size;
    receive(fd, &size, sizeof size);
    if (size) return 1;
    const char request[] =
        "{\"messages\":[{\"role\":\"user\",\"content\":\"List all integers from 1 to 2000 in order, "
        "one per line. Output numbers only.\"}],\"limit\":256}\n";
    static char reference[262144], output[262144];
    size_t reference_size = 0;
    double rates[100];
    for (int run = 0; run <= reps; ++run) {
        if (send(fd, request, sizeof request - 1, MSG_NOSIGNAL) != sizeof request - 1) return 1;
        double first = 0;
        size_t total = 0;
        int tokens = 0;
        while (1) {
            receive(fd, &size, sizeof size);
            if (size <= 0) break;
            if ((size_t)size > sizeof output - total) return 1;
            receive(fd, output + total, size);
            total += size;
            if (++tokens == 1) first = now();
        }
        double seconds = now() - first;
        if (tokens != 256 || size != -2) {
            fprintf(stderr, "Expected 256 tokens, got %d (status %d)\n", tokens, size);
            return 1;
        }
        if (!run) {
            memcpy(reference, output, total);
            reference_size = total;
            if (fwrite(reference, 1, total, stdout) != total || fflush(stdout)) return 1;
            continue;
        }
        if (reference_size != total || memcmp(reference, output, total)) {
            fprintf(stderr, "Output differs from warmup\n");
            return 1;
        }
        double rate = (tokens - 1) / seconds;
        int i = run - 1;
        while (i && rates[i-1] > rate) { rates[i] = rates[i-1]; --i; }
        rates[i] = rate;
        fprintf(stderr, "Run %d: %.3f tokens/s at socket\n", run, rate);
    }
    close(fd);
    int status;
    if (waitpid(child, &status, 0) < 0 || status) return 1;
    fprintf(stderr, "Median %.3f tokens/s, range %.3f to %.3f, output identical\n",
            (rates[(reps-1)/2] + rates[reps/2])/2, rates[0], rates[reps-1]);
    return 0;
}
