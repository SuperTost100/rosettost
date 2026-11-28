/* The C runtime as a 32-bit MinGW app uses it: startup (argv, envp), printf and scanf with
 * every argument size, stdio streams through msvcrt's 32-byte x86 FILE, errno, qsort and bsearch
 * callbacks, setjmp/longjmp, time, math results on the x87 stack, the heap and atexit order.
 * Built for x86 and x64; both translations must print exactly the same thing. */
#include <errno.h>
#include <locale.h>
#include <math.h>
#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <wchar.h>

static int cmp_int(const void *a, const void *b) {
    int x = *(const int *)a, y = *(const int *)b;
    return (x > y) - (x < y);
}
static void at1(void) { printf("atexit1\n"); }
static void at2(void) { printf("atexit2\n"); }
static jmp_buf jb;
static void __attribute__((noinline)) jumper(int v) { longjmp(jb, v); }

int main(int argc, char **argv, char **envp) {
    printf("argc=%d argv1=%s argv2=%s\n", argc, argv[1], argv[2]);
    int found = 0;
    for (char **e = envp; *e; e++) found += strcmp(*e, "RT_FIXTURE=hello") == 0;
    printf("envp=%d getenv=%s\n", found, getenv("RT_FIXTURE"));
    _putenv("RT_NEW=42");
    printf("putenv=%s\n", getenv("RT_NEW"));

    printf("mix %d %lld %.3f %s %c %5.2f|%-4d|%04x %I64d %e %u\n", -7, -1234567890123LL, 3.14159,
           "str", 'Z', 2.5, 42, 255, 9876543210LL, 12345.678, 4000000000u);
    char buf[128];
    int n = sprintf(buf, "%s-%d-%g", "a", 12, 0.5);
    printf("sprintf=%s n=%d\n", buf, n);
    n = _snprintf(buf, 5, "%s", "truncate");
    printf("snprintf n=%d\n", n);
    int a1 = 0;
    double d1 = 0;
    char s1[16] = "";
    long long ll = 0;
    short sh = 0;
    n = sscanf("17 2.5 word 123456789012 -3", "%d %lf %15s %lld %hd", &a1, &d1, s1, &ll, &sh);
    printf("sscanf n=%d %d %.1f %s %lld %d\n", n, a1, d1, s1, ll, sh);

    char *end;
    long v = strtol("  -0x1fZZ", &end, 16);
    printf("strtol=%ld rest=%s\n", v, end);
    double dd = strtod("1.5e3x", &end);
    printf("strtod=%.1f rest=%s\n", dd, end);

    int arr[] = {5, 3, 9, 1, 7};
    qsort(arr, 5, sizeof(int), cmp_int);
    printf("qsort=%d %d %d %d %d\n", arr[0], arr[1], arr[2], arr[3], arr[4]);
    int key = 7;
    int *hit = bsearch(&key, arr, 5, sizeof(int), cmp_int);
    printf("bsearch=%d\n", hit ? (int)(hit - arr) : -1);

    FILE *f = fopen("x86api_crt.txt", "w+");
    fputs("line one\n", f);
    fprintf(f, "%d %s\n", 2, "two");
    fflush(f);
    printf("ftell=%ld\n", ftell(f));
    fseek(f, 0, SEEK_SET);
    char line[64];
    fgets(line, sizeof line, f);
    printf("fgets=%s", line);
    fseek(f, 0, SEEK_END);
    fwrite("abc", 1, 3, f);
    rewind(f);
    size_t rd = fread(buf, 1, sizeof buf, f);
    printf("fread=%u last=%c eof=%d\n", (unsigned)rd, buf[rd - 1], feof(f) != 0);
    fclose(f);
    remove("x86api_crt.txt");

    errno = 0;
    FILE *g = fopen("does/not/exist", "r");
    printf("errno=%d %s null=%d\n", errno, strerror(errno), g == NULL);
    fprintf(stdout, "stdout-ok\n");
    fputc('!', stdout);
    fputc('\n', stdout);

    int r = setjmp(jb);
    if (r == 0) jumper(5);
    printf("setjmp=%d\n", r);

    time_t t = 86400 * 365 + 3661;
    struct tm *tmv = gmtime(&t);
    strftime(buf, sizeof buf, "%Y-%m-%d %H:%M:%S", tmv);
    printf("gmtime=%s wday=%d yday=%d\n", buf, tmv->tm_wday, tmv->tm_yday);

    volatile double one = 1.0, two = 2.0;
    printf("math=%.6f %.6f %.6f %.6f %.6f\n", sin(one), pow(two, 10.5), sqrt(two), floor(-2.5),
           atan2(one, two));

    unsigned char *ps[200];
    int okm = 1;
    for (int i = 0; i < 200; i++) {
        ps[i] = malloc(i * 37 + 1);
        memset(ps[i], i, i * 37 + 1);
    }
    for (int i = 0; i < 200; i++) okm &= ps[i][i * 37] == (unsigned char)i;
    for (int i = 0; i < 200; i += 2) free(ps[i]);
    for (int i = 1; i < 200; i += 2) {
        ps[i] = realloc(ps[i], 100000);
        okm &= ps[i][0] == (unsigned char)i;
        free(ps[i]);
    }
    char *big = calloc(1, 8 << 20);
    okm &= big && big[(8 << 20) - 1] == 0;
    free(big);
    printf("malloc=%d\n", okm);

    wchar_t w[32];
    _snwprintf(w, 32, L"%d-%ls", 5, L"wide");
    printf("wide=%ls len=%u\n", w, (unsigned)wcslen(w));
    char t1[32] = "Hello";
    strcat(t1, " World");
    printf("str=%s chr=%s rchr=%s cmp=%d dup=%s\n", t1, strchr(t1, 'o'), strrchr(t1, 'o'),
           _stricmp("abc", "ABD"), _strdup("copy"));
    char tok[] = "a,b;c";
    int nt = 0;
    for (char *p = strtok(tok, ",;"); p; p = strtok(NULL, ",;")) nt++;
    printf("strtok=%d\n", nt);
    printf("locale=%s point=%s\n", setlocale(LC_ALL, NULL), localeconv()->decimal_point);

    atexit(at1);
    atexit(at2);
    printf("done\n");
    return 3;
}
