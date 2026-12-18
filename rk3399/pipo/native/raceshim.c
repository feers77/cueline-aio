/* raceshim.so — LD_PRELOAD ahead of fbshim.
 * rbp-pi is non-PIE: these addresses are the live ones (nm on rbp-pi-bin).
 * juce::InternalTimerThread starts before juce::MessageManager::instance
 * exists and then NULL-derefs. Hold only that thread. Other threads,
 * including the one that publishes the instance, run immediately.
 * glibc: dlsym(-1) is RTLD_NEXT, same as fbshim.c.
 */
extern void *dlsym(void *, const char *);
extern void *malloc(unsigned);
extern void free(void *);
extern int usleep(unsigned);
extern int write(int, const void *, unsigned);

#define THREAD_ENTRY 0x003b6068u /* juce::Thread::threadEntryPoint */
#define TIMER_VPTR   0x004e4180u /* vtable for InternalTimerThread + 8 */
#define MM_INSTANCE  0x02687574u /* juce::MessageManager::instance */

struct box {
    void *(*fn)(void *);
    void *arg;
};

static int (*real_create)(unsigned long *, const void *, void *(*)(void *), void *);

static void note(const char *s) {
    unsigned n = 0;
    while (s[n]) n++;
    write(2, s, n);
}

static void *hold_timer(void *p) {
    struct box *b = p;
    void *(*fn)(void *) = b->fn;
    void *arg = b->arg;
    volatile void **mm = (volatile void **)MM_INSTANCE;
    int i;
    free(b);
    note("RX3 raceshim: timer wait\n");
    for (i = 0; i < 80 && !*mm; i++) usleep(100000);
    note("RX3 raceshim: timer go\n");
    return fn(arg);
}

/* ui::IUiObjManager::getPcController() lee *(*(0x026867c0)+0x9c) sin mirar
 * si el gestor de UI ya existe. En qemu, NetworkMonitor::timerCallback la
 * llama antes (NULL+0x9c). El llamador ya acepta 0, así que se desvía la
 * función a una versión que devuelve 0 mientras el gestor sea NULL. */
#define GETPC_FN  0x0031df64u
#define UI_MGR    0x026867c0u
extern int mprotect(void *, unsigned, int);

static void *safe_get_pc(void) {
    char *m = *(char *volatile *)UI_MGR;
    return m ? *(void **)(m + 0x9c) : 0;
}

static void flush(unsigned a, unsigned b) {
    register unsigned r0 asm("r0") = a, r1 asm("r1") = b, r2 asm("r2") = 0, r7 asm("r7") = 0xf0002;
    asm volatile("svc 0" : "+r"(r0) : "r"(r1), "r"(r2), "r"(r7) : "memory");
}

__attribute__((constructor)) static void patch_getpc(void) {
    unsigned *p = (unsigned *)GETPC_FN;
    if (p[0] != 0xe30636b0u) { /* movw r3,#0x66b0: otra versión, no tocar */
        note("RX3 raceshim: getPcController distinto, sin parche\n");
        return;
    }
    if (mprotect((void *)(GETPC_FN & ~0xfffu), 0x2000, 7) != 0) {
        note("RX3 raceshim: mprotect falló\n");
        return;
    }
    p[0] = 0xe51ff004u;              /* ldr pc, [pc, #-4] */
    p[1] = (unsigned)safe_get_pc;
    mprotect((void *)(GETPC_FN & ~0xfffu), 0x2000, 5);
    flush(GETPC_FN, GETPC_FN + 8);
    note("RX3 raceshim: getPcController protegido\n");
}

int pthread_create(unsigned long *thread, const void *attr,
                    void *(*fn)(void *), void *arg) {
    struct box *b;
    unsigned long vt;
    if (!real_create)
        real_create = dlsym((void *)-1, "pthread_create");
    if ((unsigned long)fn == THREAD_ENTRY && arg) {
        vt = *(unsigned long *)arg;
        if (vt == TIMER_VPTR) {
            b = malloc(sizeof *b);
            if (b) {
                b->fn = fn;
                b->arg = arg;
                return real_create(thread, attr, hold_timer, b);
            }
        }
    }
    {
        /* acre_tsk pide SCHED_FIFO/RR explícito. Sin permiso de tiempo real
         * (usuario sin ulimit -r) devuelve EPERM y el firmware entra en
         * CmnFunc_Error UniNo=0x0d. Reintentar heredando la prioridad. */
        static int warned;
        extern int pthread_attr_setinheritsched(void *, int);
        int rc = real_create(thread, attr, fn, arg);
        if (rc == 1 && attr) {
            pthread_attr_setinheritsched((void *)attr, 0); /* PTHREAD_INHERIT_SCHED */
            rc = real_create(thread, attr, fn, arg);
            if (!warned++) note("RX3 raceshim: sin tiempo real, hilos con prioridad normal\n");
        }
        return rc;
    }
}
