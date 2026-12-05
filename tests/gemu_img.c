/* gemu-img: sizes read as qemu-img reads them (its results, recorded from
 * qemu-img 11.1), sector rounding, -chs, -type, the two formats. Images go
 * in the run directory. */
#include <stdarg.h>
#define main gemu_img_main
#include "../src/gemu_img.c"
#undef main

static unsigned checks;
#define CHECK(expr) do { checks++; if (!(expr)) { \
    fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #expr); exit(1); \
} } while (0)

static int run(const char *a0, ...) {
    char *argv[16] = { "gemu-img" };
    int argc = 1;
    va_list ap;
    va_start(ap, a0);
    for (const char *a = a0; a && argc < 15; a = va_arg(ap, const char *)) argv[argc++] = (char *)a;
    va_end(ap);
    argv[argc] = NULL;
    return gemu_img_main(argc, argv);
}

static long long file_size(const char *p) {
    struct stat st;
    return stat(p, &st) == 0 ? (long long)st.st_size : -1;
}

int main(void) {
    /* qemu-img's sizes: what it accepts, and the bytes it reports */
    static const struct { const char *s; long long bytes; } ok[] = {
        { "10G", 10737418240LL }, { "1000", 1000 }, { "1.5G", 1610612736LL }, { "1k", 1024 },
        { "0", 0 }, { "0x1000", 4096 }, { "10g", 10737418240LL }, { "3T", 3298534883328LL },
        { "7b", 7 }, { "1.5k", 1536 }, { "512B", 512 }, { "1.0001k", 1024 },
        { "9223372036854775807", INT64_MAX }, { "1.", 1 }, { ".5k", 512 }, { "1.0b", 1 },
        { ".0", 0 }, { "1.k", 1024 }, { "00012", 12 }, { "+5", 5 }, { " 5", 5 },
    };
    for (size_t i = 0; i < sizeof ok / sizeof *ok; i++) {
        uint64_t v = 1;
        CHECK(parse_size(ok[i].s, &v) && v == (uint64_t)ok[i].bytes);
    }
    static const char *const bad[] = { "1e3", "1.5", "0x10k", "10KB", "10E", "", "1.5b", "-5",
                                       "18446744073709551615", "0x", ".", ".k", "1.5B" };
    for (size_t i = 0; i < sizeof bad / sizeof *bad; i++) {
        uint64_t v;
        CHECK(!parse_size(bad[i], &v));
    }
    uint64_t chs[3];
    CHECK(parse_chs("1024,16,63", chs) && chs[0] == 1024 && chs[1] == 16 && chs[2] == 63);
    CHECK(!parse_chs("1024,16", chs) && !parse_chs("0,1,1", chs) && !parse_chs("1,1,1,", chs));

    /* the BIOS types: IBM's figure 4-2 */
    CHECK(disk_types[1].cyls == 306 && disk_types[1].heads == 4);
    CHECK(disk_types[2].cyls == 615 && disk_types[9].heads == 15 && disk_types[19].cyls == 1024);
    CHECK(disk_types[28].cyls == 976 && disk_types[33].cyls == 614 && N_DISK_TYPES == 34);
    CHECK(disk_types[15].cyls == 0);
    for (int i = 1; i < N_DISK_TYPES; i++)
        CHECK(i == 15 || (disk_types[i].cyls && disk_types[i].heads && disk_types[i].heads <= 15));

    /* create: rounded to sectors; geometry; types */
    CHECK(run("create", "-f", "file", "a.img", "1000", NULL) == 0 && file_size("a.img") == 1024);
    CHECK(run("create", "-f", "raw", "b.img", "-ss", "512", "-chs", "1024,16,63", NULL) == 0 &&
          file_size("b.img") == 1024LL * 16 * 63 * 512);
    CHECK(run("create", "c.img", "-type", "1", NULL) == 0 && file_size("c.img") == 306LL * 4 * 17 * 512);
    CHECK(run("create", "d.img", "10M", "-ss", "4096", NULL) == 0 && file_size("d.img") == 10485760);
    CHECK(run("create", "e.img", "10653696", "-type", "1", NULL) == 0);     /* agreeing */
    CHECK(run("create", "f.img", "5M", "-type", "1", NULL) == 1 && file_size("f.img") == -1);
    CHECK(run("create", "f.img", "-type", "15", NULL) == 1 && run("create", "f.img", "-type", "34", NULL) == 1);
    CHECK(run("create", "f.img", "-type", "1", "-chs", "1,1,1", NULL) == 1);
    CHECK(run("create", "f.img", "-type", "1", "-ss", "4096", NULL) == 1);
    CHECK(run("create", "f.img", "-f", "qcow2", "1M", NULL) == 1 && run("create", "f.img", NULL) == 1);
    CHECK(run("create", "f.img", "1M", "extra", NULL) == 1 && file_size("f.img") == -1);
    /* an existing file is overwritten, as qemu-img does */
    CHECK(run("create", "a.img", "512", NULL) == 0 && file_size("a.img") == 512);
#ifdef __linux__
    /* raw is allocated, file is sparse (where the file system can be) */
    CHECK(run("create", "-f", "raw", "r.img", "4M", NULL) == 0);
    CHECK(run("create", "-f", "file", "s.img", "4M", NULL) == 0);
    struct stat r, s;
    CHECK(stat("r.img", &r) == 0 && stat("s.img", &s) == 0);
    CHECK((long long)r.st_blocks * 512 >= 4 << 20);
    CHECK((long long)s.st_blocks * 512 < 4 << 20);
#endif
    printf("gemu_img: %u checks passed\n", checks);
    return 0;
}
