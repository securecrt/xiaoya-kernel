/* ramprobe: phase-1 RAM-staging probe for Xiaoya Mini.
 * Allocates anonymous memory, finds longest physically contiguous run
 * via /proc/self/pagemap, reports it. Touches only its own memory.
 * No reboot, no /dev/mem. */
#define _GNU_SOURCE
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdint.h>
#include <unistd.h>
#include <fcntl.h>
#include <errno.h>
#include <sys/mman.h>
#include <signal.h>

#define ALLOC_MB   96
#define NEED_MB    11
#define SAFE_END   0x0E000000ULL   /* stay below U-Boot relocation zone */
#define MAGIC      "XIAOYA-RAM-STAGE-MAGIC"
#define MAGIC_LEN  22

struct run { uint64_t phys; uint64_t pages; size_t idx; };

static volatile sig_atomic_t stop;
static void on_sig(int s) { (void)s; stop = 1; }

int main(void)
{
    long ps = sysconf(_SC_PAGESIZE);
    size_t size = (size_t)ALLOC_MB * 1024 * 1024;
    size_t npages = size / (size_t)ps;

    printf("ramprobe phase1: page=%ld alloc=%dMB pages=%zu\n",
           ps, ALLOC_MB, npages);
    fflush(stdout);

    char *buf = mmap(NULL, size, PROT_READ | PROT_WRITE,
                     MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
    if (buf == MAP_FAILED) {
        printf("mmap failed: %s\n", strerror(errno));
        return 1;
    }
    if (mlock(buf, size) != 0)
        printf("mlock failed (continuing): %s\n", strerror(errno));

    for (size_t i = 0; i < size; i += (size_t)ps)
        buf[i] = (char)(i / (size_t)ps & 0xff);

    int fd = open("/proc/self/pagemap", O_RDONLY);
    if (fd < 0) {
        printf("open pagemap failed: %s\n", strerror(errno));
        return 1;
    }

    uint64_t *pfn = calloc(npages, sizeof(uint64_t));
    if (!pfn) { printf("calloc failed\n"); return 1; }

    uint64_t vpn0 = (uint64_t)(uintptr_t)buf / (uint64_t)ps;
    size_t present = 0, zero_pfn = 0;
    for (size_t i = 0; i < npages; i++) {
        uint64_t e = 0;
        off_t off = (off_t)((vpn0 + i) * 8);
        if (pread(fd, &e, 8, off) != 8) { pfn[i] = 0; continue; }
        if (!(e & (1ULL << 63))) { pfn[i] = 0; continue; }  /* not present */
        present++;
        pfn[i] = e & ((1ULL << 55) - 1);
        if (pfn[i] == 0) zero_pfn++;
    }
    close(fd);
    printf("present pages: %zu/%zu, zero-PFN present pages: %zu\n",
           present, npages, zero_pfn);
    if (present > 0 && zero_pfn == present) {
        printf("PFNs are zeroed (kptr_restrict / no CAP_SYS_ADMIN?).\n");
        printf("Run as root; if already root, kernel hides PFNs and\n");
        printf("this approach needs another phys-addr source.\n");
        return 2;
    }

    /* collect contiguous runs */
    struct run top[5] = {{0,0,0}};
    size_t i = 0;
    while (i < npages) {
        if (pfn[i] == 0) { i++; continue; }
        size_t j = i;
        while (j + 1 < npages && pfn[j + 1] == pfn[j] + 1) j++;
        struct run r = { pfn[i] * (uint64_t)ps, (uint64_t)(j - i + 1), i };
        for (int k = 0; k < 5; k++) {
            if (r.pages > top[k].pages) {
                memmove(&top[k + 1], &top[k], (4 - k) * sizeof(struct run));
                top[k] = r;
                break;
            }
        }
        i = j + 1;
    }

    printf("top contiguous runs:\n");
    for (int k = 0; k < 5 && top[k].pages; k++) {
        uint64_t bytes = top[k].pages * (uint64_t)ps;
        printf("  #%d phys=0x%08llx end=0x%08llx size=%llu pages (%.2f MB)\n",
               k + 1,
               (unsigned long long)top[k].phys,
               (unsigned long long)(top[k].phys + bytes),
               (unsigned long long)top[k].pages,
               bytes / 1048576.0);
    }

    struct run *b = &top[0];
    uint64_t bytes = b->pages * (uint64_t)ps;
    int big = bytes >= (uint64_t)NEED_MB * 1024 * 1024;
    int safe = (b->phys + bytes) <= SAFE_END;
    printf("longest run: phys=0x%08llx size=%.2f MB  >=%dMB: %s  end<0x%08llx: %s\n",
           (unsigned long long)b->phys, bytes / 1048576.0, NEED_MB,
           big ? "YES" : "NO",
           (unsigned long long)SAFE_END, safe ? "YES" : "NO");

    if (!big) {
        printf("RESULT: no run >= %d MB in %d MB alloc. "
               "Try again after drop_caches / stopping services, "
               "or larger alloc.\n", NEED_MB, ALLOC_MB);
        return 3;
    }

    char *start = buf + b->idx * (size_t)ps;
    memcpy(start, MAGIC, MAGIC_LEN);
    memcpy(start + bytes - MAGIC_LEN, MAGIC, MAGIC_LEN);
    __sync_synchronize();
    printf("magic written at phys 0x%08llx and 0x%08llx\n",
           (unsigned long long)b->phys,
           (unsigned long long)(b->phys + bytes - MAGIC_LEN));
    printf("RESULT: %s run found. holding memory, Ctrl-C to exit\n",
           safe ? "SUITABLE" : "BIG-BUT-HIGH (U-Boot may clobber)");
    fflush(stdout);

    signal(SIGINT, on_sig);
    signal(SIGTERM, on_sig);
    while (!stop) pause();
    printf("exiting, memory released\n");
    return 0;
}
