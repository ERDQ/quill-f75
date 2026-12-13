/* usbq5: host side of the v107 bulk probe, plain usbfs (no kernel module, no libusb).
 *   usbq5 reset BUS DEV        USB reset of the keyboard, so it is enumerated again
 *   usbq5 read  BUS DEV SECS   keep 32 bulk IN requests queued on 0x85 (interface 4) for SECS seconds
 * Build: gcc -O2 -Wall -o usbq5 usbq5.c       Run with sudo (usbfs needs it). */
#include <errno.h>
#include <fcntl.h>
#include <linux/usbdevice_fs.h>
#include <poll.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/ioctl.h>
#include <time.h>
#include <unistd.h>

#define NURB 32
static double now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return t.tv_sec + t.tv_nsec / 1e9; }

int main(int argc, char **argv)
{
    if (argc < 4) { fprintf(stderr, "usage: usbq5 reset|read BUS DEV [SECS]\n"); return 2; }
    char path[64];
    snprintf(path, sizeof path, "/dev/bus/usb/%03d/%03d", atoi(argv[2]), atoi(argv[3]));
    int fd = open(path, O_RDWR);
    if (fd < 0) { perror(path); return 1; }
    if (!strcmp(argv[1], "reset")) {
        int r = ioctl(fd, USBDEVFS_RESET, 0);     /* a changed configuration makes the kernel enumerate it again */
        printf("reset: %s\n", r == 0 || errno == ENODEV ? "ok, enumerating again" : strerror(errno));
        close(fd); return 0;
    }
    double secs = argc > 4 ? atof(argv[4]) : 3;
    if (secs <= 0 || secs > 30) secs = 3;
    unsigned int ifc = 4;
    if (ioctl(fd, USBDEVFS_CLAIMINTERFACE, &ifc) < 0) {
        fprintf(stderr, "claim interface 4: %s (is the 5-interface configuration active?)\n", strerror(errno));
        close(fd); return 1;
    }
    static struct usbdevfs_urb urb[NURB];
    static unsigned char buf[NURB][64];
    int live = 0;
    for (int i = 0; i < NURB; i++) {
        memset(&urb[i], 0, sizeof urb[i]);
        urb[i].type = USBDEVFS_URB_TYPE_BULK; urb[i].endpoint = 0x85;
        urb[i].buffer = buf[i]; urb[i].buffer_length = 64;
        if (ioctl(fd, USBDEVFS_SUBMITURB, &urb[i]) == 0) live++;
        else { fprintf(stderr, "submit: %s\n", strerror(errno)); break; }
    }
    long done = 0, errs = 0, bytes = 0; double t0 = now(), t1 = 0;
    while (live && now() - t0 < secs) {
        struct pollfd p = { fd, POLLOUT, 0 };
        if (poll(&p, 1, 100) <= 0) continue;
        struct usbdevfs_urb *u;
        while (ioctl(fd, USBDEVFS_REAPURBNDELAY, &u) == 0) {
            if (u->status == 0) { if (!done) t1 = now(); done++; bytes += u->actual_length; }
            else if (++errs > 100) { fprintf(stderr, "too many errors (last %d), stopping\n", u->status); secs = 0; }
            if (secs > 0 && ioctl(fd, USBDEVFS_SUBMITURB, u) == 0) continue;
            live--;
        }
    }
    double dt = now() - (t1 ? t1 : t0);
    for (int i = 0; i < NURB; i++) ioctl(fd, USBDEVFS_DISCARDURB, &urb[i]);
    for (double te = now(); live > 0 && now() - te < 2; ) {
        struct usbdevfs_urb *u;
        if (ioctl(fd, USBDEVFS_REAPURBNDELAY, &u) == 0) live--; else usleep(1000);
    }
    ioctl(fd, USBDEVFS_RELEASEINTERFACE, &ifc);
    close(fd);
    printf("host: %ld packets, %ld bytes, %ld errors, %.0f packets/s\n", done, bytes, errs, done / (dt > 0 ? dt : 1));
    return 0;
}
