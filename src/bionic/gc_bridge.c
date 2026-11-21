// The Android Boehm collector stops a thread with pthread_kill. Horizon has
// no process signals, so pause the thread and record the same stack roots and
// epoch that the original handler would publish.
#include "port/bionic_fs.h"
#include "port/bionic_thread.h"
#include "port/so_loader.h"

#include <stdatomic.h>
#include <stdio.h>

enum { suspend_signal = 30, resume_signal = 24, thread_buckets = 256 };

struct collector_thread {
    struct collector_thread *next;
    b_pthread_t id;
    uint32_t epoch;
    uint32_t stack;
};

_Static_assert(sizeof(struct collector_thread) == 16, "32-bit Boehm thread record");

static struct collector_thread **threads;
static uint32_t *stop_epoch;
static uint32_t *retry_signals;
static b_sem_t *ack;
static atomic_int collector_pauses, other_pause;
volatile uint32_t b_gc_suspends;

int b_gc_pause_begin(void)
{
    atomic_store(&other_pause, 1);
    if (atomic_load(&collector_pauses) == 0) return 1;
    atomic_store(&other_pause, 0);
    return 0;
}

void b_gc_pause_end(void)
{
    atomic_store(&other_pause, 0);
}

int b_gc_bridge_init(const so_module *module)
{
    // Recognize the suspension handler, both publication stores, and the
    // restart handler before using offsets into the shipped libil2cpp image.
    static const uint32_t instructions[][2] = {
        {0x1e622c, 0xe92d4830}, {0x1e632c, 0xe586100c},
        {0x1e633c, 0xe5865008}, {0x1e6398, 0xe5860008},
        {0x1e63d0, 0xe59f1028},
    };
    if (module->span < 0x997e18 + sizeof(b_sem_t)) return -1;
    for (unsigned i = 0; i < sizeof instructions / sizeof instructions[0]; ++i) {
        if (*(const uint32_t *)(module->load + instructions[i][0]) != instructions[i][1]) {
            fprintf(stderr, "Unsupported IL2CPP collector build\n");
            return -1;
        }
    }
    threads = (struct collector_thread **)(module->base + 0x91bd38);
    stop_epoch = (uint32_t *)(module->base + 0x91bd28);
    retry_signals = (uint32_t *)(module->base + 0x902b80);
    ack = (b_sem_t *)(module->base + 0x997e18);
    return 0;
}

static struct collector_thread *lookup(b_pthread_t id)
{
    uintptr_t value = (uintptr_t)id;
    unsigned bucket = (value ^ (value >> 8) ^ (value >> 16)) & (thread_buckets - 1);
    struct collector_thread *thread = threads[bucket];
    while (thread && thread->id != id)
        thread = thread->next;
    return thread;
}

int b_gc_signal(b_pthread_t id, int signal)
{
    if (!threads || (signal != suspend_signal && signal != resume_signal))
        return B_ENOSYS;
    struct collector_thread *thread = lookup(id);
    if (!thread) return B_ESRCH;
    uint32_t epoch = *stop_epoch;

    if (signal == resume_signal) {
        if (thread->epoch != epoch) return 0;
        int notify = *retry_signals != 0;
        if (notify) thread->epoch = epoch | 1u;
        b_thread_unpause(id);
        atomic_fetch_sub(&collector_pauses, 1);
        if (notify) b_sem_post(ack);
        return 0;
    }
    if ((thread->epoch & ~1u) == epoch) return 0;

    atomic_fetch_add(&collector_pauses, 1);
    while (atomic_load(&other_pause)) b_sched_yield();

    uint32_t regs[16];
    b_thread_pause(id, regs);
    uintptr_t sp = (uintptr_t)b_thread_blocked_sp(id);
    if (!sp && regs[13]) {
        // The target is stopped. ARM uses no red zone below its stack pointer.
        sp = (regs[13] - sizeof regs) & ~7u;
        uint32_t *spill = (uint32_t *)sp;
        for (unsigned i = 0; i < sizeof regs / sizeof regs[0]; ++i)
            spill[i] = regs[i];
    }
    if (!sp) {
        b_thread_unpause(id);
        atomic_fetch_sub(&collector_pauses, 1);
        fprintf(stderr, "IL2CPP collector could not read a suspended stack\n");
        return B_EINVAL;
    }
    thread->stack = (uint32_t)sp;
    atomic_thread_fence(memory_order_release);
    thread->epoch = epoch;
    ++b_gc_suspends;
    b_sem_post(ack);
    return 0;
}

int b_tkill(int id, int signal)
{
    b_pthread_t thread = b_thread_by_id((uint32_t)(id - 1000));
    int result = thread ? b_gc_signal(thread, signal) : B_ESRCH;
    if (result == 0) return 0;
    *b_errno() = result;
    return -1;
}
