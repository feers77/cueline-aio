/* Presentador rx3 para el Pipo: copia el framebuffer del firmware (archivo de
 * 1280x800 BGRX) a /dev/fb0 del kernel (1200x1920 XRGB, vertical), girado 90 o
 * 270 grados y escalado x1.5 (800x1280 -> 1200x1920 exacto).
 * Uso: present_fb ARCHIVO_FB [90|270] [/dev/fb0]
 * Compilar: arm-linux-gnueabi-gcc -static -O2 -o present_fb present_fb.c */
#include <fcntl.h>
#include <linux/fb.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <time.h>
#include <unistd.h>

#define SW 1280
#define SH 800

int main(int argc, char **argv)
{
    const char *src = argc > 1 ? argv[1] : "/tmp/fw/root/dev/fb0";
    int rot = argc > 2 ? atoi(argv[2]) : 90;
    const char *dst = argc > 3 ? argv[3] : "/dev/fb0";
    struct fb_var_screeninfo v;
    struct fb_fix_screeninfo f;
    int fd = open(dst, O_RDWR);
    if (fd < 0 || ioctl(fd, FBIOGET_VSCREENINFO, &v) || ioctl(fd, FBIOGET_FSCREENINFO, &f)) {
        perror(dst);
        return 1;
    }
    if (v.bits_per_pixel != 32) {
        fprintf(stderr, "fb de %d bpp: solo 32\n", v.bits_per_pixel);
        return 1;
    }
    /* El kernel de fabrica deja el logo del cargador hasta que alguien pide fb0. */
    v.xoffset = v.yoffset = 0;
    ioctl(fd, FBIOPAN_DISPLAY, &v);
    v.activate = FB_ACTIVATE_NOW | FB_ACTIVATE_FORCE;
    ioctl(fd, FBIOPUT_VSCREENINFO, &v);
    ioctl(fd, FBIOBLANK, FB_BLANK_UNBLANK);

    int W = v.xres, H = v.yres, stride = f.line_length;
    size_t dlen = (size_t)stride * H;
    uint8_t *d = mmap(NULL, dlen, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
    if (d == MAP_FAILED) {
        perror("mmap fb");
        return 1;
    }
    int sfd = -1;
    while ((sfd = open(src, O_RDONLY)) < 0)
        sleep(1);
    uint32_t *s = mmap(NULL, SW * SH * 4, PROT_READ, MAP_SHARED, sfd, 0);
    if (s == MAP_FAILED) {
        perror("mmap origen");
        return 1;
    }
    /* mapa destino -> origen; la imagen girada mide SH x SW y se ajusta a W x H */
    uint32_t *map = malloc((size_t)W * H * 4);
    for (int y = 0; y < H; y++) {
        int vv = (int)((long)y * SW / H);
        for (int x = 0; x < W; x++) {
            int u = (int)((long)x * SH / W);
            int sx, sy;
            if (rot == 270) { sx = SW - 1 - vv; sy = u; }
            else            { sx = vv;          sy = SH - 1 - u; }
            map[(size_t)y * W + x] = (uint32_t)(sy * SW + sx);
        }
    }
    fprintf(stderr, "present_fb: %s -> %s %dx%d stride %d rot %d\n", src, dst, W, H, stride, rot);
    uint32_t *line = malloc((size_t)W * 4);
    struct timespec ts = {0, 33000000};
    for (;;) {
        for (int y = 0; y < H; y++) {
            uint32_t *m = map + (size_t)y * W;
            for (int x = 0; x < W; x++)
                line[x] = s[m[x]];
            memcpy(d + (size_t)y * stride, line, (size_t)W * 4);
        }
        nanosleep(&ts, NULL);
    }
}
