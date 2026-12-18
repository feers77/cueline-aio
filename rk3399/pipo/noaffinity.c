/* noaffinity.so -- LD_PRELOAD for rbp-pi on the Pipo.
 * The firmware (ui_chg_cpu_affinity) keeps moving its own threads between cores with
 * pthread_setaffinity_np, for the core layout of the original unit. On the Pipo the launcher pins
 * gui_task to a big core from outside (taskset); every time the firmware moved it back to a small
 * core the picture stuttered until the watcher noticed (up to 5 s). Here the firmware's own
 * requests are accepted and ignored. taskset from outside uses the syscall and is not affected.
 * Build: arm-linux-gnueabi-gcc -w -shared -fPIC -O2 -fno-builtin -nostdlib -o noaffinity.so noaffinity.c
 */
int pthread_setaffinity_np(unsigned long th, unsigned sz, const void *set) { return 0; }
