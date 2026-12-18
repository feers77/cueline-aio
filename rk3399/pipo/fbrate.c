/* fbrate: mide cuantas veces por segundo CAMBIA la imagen que dibuja el firmware (su fps real),
 * mirando el framebuffer falso (archivo fb0 de 1280x800 RGB32) sin tocarlo.
 * El presentador siempre copia a 60 fps; esto dice cuantas imagenes NUEVAS produce el firmware.
 * Uso: fbrate /ruta/fb0 [segundos]   (por defecto 10). Una linea por segundo:
 *   total = cambios en cualquier parte; arriba / medio / abajo = por tercio de pantalla
 *   (las ondas grandes van en la franja del medio).
 * Compilar: arm-linux-gnueabi-gcc -static -O2 -o fbrate fbrate.c */
#include <fcntl.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#define W 1280
#define H 800

static uint32_t band_sum(const uint32_t *fb, int y0, int y1) {
    uint32_t s = 0;
    for (int y = y0; y < y1; y += 3)
        for (int x = (y % 7); x < W; x += 11)
            s = s * 31 + fb[y * W + x];
    return s;
}

int main(int argc, char **argv) {
    if (argc < 2) { fprintf(stderr, "uso: fbrate fb0 [segundos]\n"); return 2; }
    int secs = argc > 2 ? atoi(argv[2]) : 10;
    int fd = open(argv[1], O_RDONLY);
    if (fd < 0) { perror("open"); return 1; }
    struct stat st;
    fstat(fd, &st);
    if (st.st_size < (off_t)W * H * 4) { fprintf(stderr, "fb0 chico: %ld bytes\n", (long)st.st_size); return 1; }
    const uint32_t *fb = mmap(0, (size_t)W * H * 4, PROT_READ, MAP_SHARED, fd, 0);
    if (fb == MAP_FAILED) { perror("mmap"); return 1; }
    uint32_t last[3] = {0, 0, 0};
    int cnt[3] = {0, 0, 0}, total = 0, sec = 0;
    struct timespec t0, t;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    while (sec < secs) {
        int any = 0;
        for (int b = 0; b < 3; b++) {
            uint32_t s = band_sum(fb, b * H / 3, (b + 1) * H / 3);
            if (s != last[b]) { last[b] = s; cnt[b]++; any = 1; }
        }
        total += any;
        clock_gettime(CLOCK_MONOTONIC, &t);
        if ((t.tv_sec - t0.tv_sec) * 1000000000LL + (t.tv_nsec - t0.tv_nsec) >= 1000000000LL) {
            printf("fbrate: total %d  arriba %d  medio %d  abajo %d\n", total, cnt[0], cnt[1], cnt[2]);
            fflush(stdout);
            cnt[0] = cnt[1] = cnt[2] = total = 0;
            t0 = t;
            sec++;
        }
        usleep(1500);
    }
    return 0;
}
