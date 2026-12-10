/* msvcrt files: FILE streams, low-level descriptors, stat, directories, _findfirst, rename and
   remove rules, tmpfile, ccs=UTF-8 streams and the guest-visible _iob table. Runs in an empty
   scratch folder (the harness's current directory). */
#include "crt_common.h"
#include <io.h>
#include <fcntl.h>
#include <direct.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <share.h>
#include <sys/locking.h>
#include <windows.h>

static long file_size(const char *path) {
    struct _stat64 st;
    return _stat64(path, &st) == 0 ? (long)st.st_size : -1;
}

int main(void) {
    char buf[256];

    /* stdin/stdout/stderr are slots 0-2 of the guest's _iob table. */
    check("stdout is _iob[1]", stdout == &__iob_func()[1]);
    check_int("_fileno(stdin)", _fileno(stdin), 0);
    check_int("_fileno(stdout)", _fileno(stdout), 1);
    check_int("_fileno(stderr)", _fileno(stderr), 2);

    /* Streams. Text mode does not turn "\n" into "\r\n": converted apps write Mac text files. */
    FILE *f = fopen("a.txt", "w");
    check("fopen for writing", f != NULL);
    check_int("fputs", fputs("line one\n", f), 0);
    check_int("fprintf", fprintf(f, "line %s\n", "two"), 9);
    check_int("fputc", fputc('x', f), 'x');
    check_int("fwrite", (long long)fwrite("yz\n", 1, 3, f), 3);
    check_int("fclose", fclose(f), 0);
    check_int("text mode keeps \\n", file_size("a.txt"), 22);

    f = fopen("a.txt", "r");
    check("fopen for reading", f != NULL);
    check_str("fgets 1", fgets(buf, sizeof(buf), f), "line one\n");
    check_int("ftell", ftell(f), 9);
    check_str("fgets 2", fgets(buf, sizeof(buf), f), "line two\n");
    check_int("fgetc", fgetc(f), 'x');
    check_int("ungetc", ungetc('Q', f), 'Q');
    check_int("fgetc after ungetc", fgetc(f), 'Q');
    check_int("fread", (long long)fread(buf, 1, sizeof(buf), f), 3);
    check("feof after reading past the end", feof(f) != 0);
    check_int("fgetc at end", fgetc(f), EOF);
    clearerr(f);
    check("clearerr", feof(f) == 0 && ferror(f) == 0);
    check_int("fseek", fseek(f, 5, SEEK_SET), 0);
    check_str("fgets after fseek", fgets(buf, sizeof(buf), f), "one\n");
    fpos_t pos;
    check_int("fgetpos", fgetpos(f, &pos), 0);
    fgets(buf, sizeof(buf), f);
    check_int("fsetpos", fsetpos(f, &pos), 0);
    check_str("fgets after fsetpos", fgets(buf, sizeof(buf), f), "line two\n");
    rewind(f);
    check_int("_filbuf reads the next byte", _filbuf(f), 'l');
    _fseeki64(f, 0, SEEK_END);
    check("_ftelli64", _ftelli64(f) == 22);
    fclose(f);

    errno = 0;
    check("fopen of a missing file", fopen("missing.txt", "r") == NULL && errno == ENOENT);
    errno = 0;
    check("fopen with a bad mode", fopen("a.txt", "q") == NULL && errno == EINVAL);
    f = fopen("a.txt", "a+");
    check("fopen append", f != NULL);
    fputs("tail\n", f);
    fclose(f);
    check_int("append grew the file", file_size("a.txt"), 27);

    /* rename never replaces a file on Windows; remove refuses folders. */
    f = fopen("b.txt", "w");
    fclose(f);
    errno = 0;
    check_int("rename onto an existing file", rename("a.txt", "b.txt"), -1);
    check_int("rename onto an existing file errno", errno, EACCES);
    check_int("remove", remove("b.txt"), 0);
    check_int("rename", rename("a.txt", "b.txt"), 0);
    errno = 0;
    check("remove a missing file", remove("a.txt") == -1 && errno == ENOENT);

    /* Low-level descriptors. */
    int fd = _open("c.bin", _O_CREAT | _O_RDWR | _O_BINARY | _O_TRUNC, _S_IREAD | _S_IWRITE);
    check("_open", fd >= 0);
    check_int("_write", _write(fd, "0123456789", 10), 10);
    check_int("_tell", _tell(fd), 10);
    check_int("_lseek", _lseek(fd, 2, SEEK_SET), 2);
    check_int("_read", _read(fd, buf, 4), 4);
    check("_read data", memcmp(buf, "2345", 4) == 0);
    check_int("_eof not yet", _eof(fd), 0);
    check_int("_filelength", _filelength(fd), 10);
    check_int("_chsize", _chsize(fd, 6), 0);
    check_int("_filelength after _chsize", _filelength(fd), 6);
    check("_lseeki64", _lseeki64(fd, 0, SEEK_END) == 6);
    check_int("_eof at end", _eof(fd), 1);
    int fd2 = _dup(fd);
    check("_dup", fd2 >= 0 && fd2 != fd);
    check_int("_dup2 returns 0", _dup2(fd, fd2), 0);
    check_int("_close dup", _close(fd2), 0);
    errno = 0;
    check("_close twice fails", _close(fd2) == -1 && errno == EBADF);
    {
        struct _stat64 st;
        check_int("_fstat64", _fstat64(fd, &st), 0);
        check("_fstat64 values", st.st_size == 6 && (st.st_mode & _S_IFMT) == _S_IFREG);
    }
    check("_get_osfhandle", _get_osfhandle(fd) != (intptr_t)-1);
    check_int("_setmode returns the old mode", _setmode(fd, _O_TEXT), _O_BINARY);
    FILE *fs = _fdopen(fd, "r+b");
    check("_fdopen", fs != NULL);
    if (fs) {
        check_int("_fdopen stream reads the descriptor", (int)(fseek(fs, 0, SEEK_SET) == 0 && fgetc(fs) == '0'), 1);
        check_int("_fileno of _fdopen stream", _fileno(fs), fd);
        fclose(fs);
    }
    errno = 0;
    check("_open with _O_EXCL on an existing file", _open("c.bin", _O_CREAT | _O_EXCL | _O_WRONLY, _S_IWRITE) == -1 && errno == EEXIST);

    /* stat */
    {
        struct _stat64 st;
        check_int("_stat64 file", _stat64("c.bin", &st), 0);
        check("_stat64 file mode", (st.st_mode & _S_IFMT) == _S_IFREG && (st.st_mode & _S_IREAD) && st.st_size == 6);
        check_int("_stat64 folder", _stat64(".", &st), 0);
        check("_stat64 folder mode", (st.st_mode & _S_IFMT) == _S_IFDIR);
        errno = 0;
        check("_stat64 missing", _stat64("nope", &st) == -1 && errno == ENOENT);
        struct _stat st32;
        check_int("_stat", _stat("c.bin", &st32), 0);
        check("_stat size", st32.st_size == 6);
        check_int("_access exists", _access("c.bin", 0), 0);
        check("_access missing", _access("nope", 0) == -1 && errno == ENOENT);
        check_int("_chmod read-only", _chmod("c.bin", _S_IREAD), 0);
        check("_access write on read-only", _access("c.bin", 2) == -1 && errno == EACCES);
        _chmod("c.bin", _S_IREAD | _S_IWRITE);
        check_int("_access write again", _access("c.bin", 2), 0);
    }
    _close(fd);

    /* Folders and the current directory, which the guest sees in Windows form. */
    check_int("_mkdir", _mkdir("sub"), 0);
    errno = 0;
    check("_mkdir existing", _mkdir("sub") == -1 && errno == EEXIST);
    {
        char cwd[512], full[512];
        check("_getcwd", _getcwd(cwd, sizeof(cwd)) != NULL && cwd[1] == ':' && cwd[2] == '\\');
        check("_fullpath", _fullpath(full, "sub\\x.txt", sizeof(full)) != NULL);
        size_t n = strlen(cwd);
        check("_fullpath result", strncmp(full, cwd, n) == 0 && strcmp(full + n, "\\sub\\x.txt") == 0);
        check_int("_chdir", _chdir("sub"), 0);
        char cwd2[512];
        _getcwd(cwd2, sizeof(cwd2));
        check("_chdir moved", strncmp(cwd2, cwd, n) == 0 && strcmp(cwd2 + n, "\\sub") == 0);
        f = fopen("in_sub.dat", "w");
        fclose(f);
        f = fopen("two.dat", "w");
        fclose(f);
        f = fopen("other.txt", "w");
        fclose(f);
        _chdir("..");
        errno = 0;
        check("_chdir missing", _chdir("nope") == -1 && errno == ENOENT);
        char *dyn = _getcwd(NULL, 0);
        check("_getcwd allocates", dyn && strcmp(dyn, cwd) == 0);
        free(dyn);
    }
    {
        struct _finddata_t fdata;
        intptr_t h = _findfirst("sub\\*.dat", &fdata);
        int count = 0;
        if (h != -1) {
            do count++; while (_findnext(h, &fdata) == 0);
            _findclose(h);
        }
        check_int("_findfirst *.dat", count, 2);
        errno = 0;
        check("_findfirst no match", _findfirst("sub\\*.none", &fdata) == -1 && errno == ENOENT);
    }
    remove("sub\\in_sub.dat");
    remove("sub\\two.dat");
    errno = 0;
    check("_rmdir non-empty", _rmdir("sub") == -1 && errno == ENOTEMPTY);
    remove("sub\\other.txt");
    check_int("_rmdir", _rmdir("sub"), 0);

    /* tmpfile */
    f = tmpfile();
    check("tmpfile", f != NULL);
    if (f) {
        fputs("scratch", f);
        rewind(f);
        check_str("tmpfile read back", fgets(buf, sizeof(buf), f), "scratch");
        fclose(f);
    }

    /* ccs=UTF-8 streams write a BOM and UTF-8; ccs=UTF-16LE writes UTF-16. */
    f = _wfopen(L"w8.txt", L"w, ccs=UTF-8");
    check("_wfopen ccs=UTF-8", f != NULL);
    if (f) {
        fputws(L"hé", f);
        fclose(f);
        f = fopen("w8.txt", "rb");
        size_t n = fread(buf, 1, sizeof(buf), f);
        fclose(f);
        check("ccs=UTF-8 bytes", n == 6 && memcmp(buf, "\xEF\xBB\xBFh\xC3\xA9", 6) == 0);
        f = _wfopen(L"w8.txt", L"r, ccs=UTF-8");
        wchar_t wb[8];
        check("ccs=UTF-8 read back", fgetws(wb, 8, f) != NULL && wsame(wb, L"hé"));
        fclose(f);
    }
    f = _wfopen(L"w16.txt", L"w, ccs=UTF-16LE");
    if (f) {
        fputwc(L'A', f);
        fclose(f);
        f = fopen("w16.txt", "rb");
        size_t n = fread(buf, 1, sizeof(buf), f);
        fclose(f);
        check("ccs=UTF-16LE bytes", n == 4 && memcmp(buf, "\xFF\xFE" "A\0", 4) == 0);
    }

    /* Sharing: a _SH_DENYRW open keeps fopen from truncating the file. */
    {
        int sh = _sopen("sh.txt", _O_CREAT | _O_RDWR | _O_BINARY, _SH_DENYRW, _S_IREAD | _S_IWRITE);
        check("_sopen _SH_DENYRW", sh >= 0);
        _write(sh, "data", 4);
        errno = 0;
        check("fopen against _SH_DENYRW fails", fopen("sh.txt", "w") == NULL && errno == EACCES);
        check_int("the denied open did not truncate", file_size("sh.txt"), 4);
        _close(sh);
        f = fopen("sh.txt", "w");
        check("fopen after _close", f != NULL);
        if (f) fclose(f);
    }
    /* A CreateFile handle given to _open_osfhandle releases its sharing record on _close. */
    {
        HANDLE hf = CreateFileA("ex.txt", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, NULL);
        check("CreateFile exclusive", hf != INVALID_HANDLE_VALUE);
        int xfd = _open_osfhandle((intptr_t)hf, 0);
        check("_open_osfhandle", xfd >= 0);
        check_int("_close of the handle's descriptor", _close(xfd), 0);
        HANDLE again = CreateFileA("ex.txt", GENERIC_WRITE, 0, NULL, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
        check("CreateFile after _close", again != INVALID_HANDLE_VALUE);
        if (again != INVALID_HANDLE_VALUE) CloseHandle(again);
    }
    /* freopen gives the stream the new access mode. */
    {
        f = fopen("fr.txt", "w");
        fputs("xyz", f);
        FILE *g = freopen("fr.txt", "r", f);
        check("freopen", g == f);
        char rb[8] = { 0 };
        check_int("fread after freopen for reading", g ? (long long)fread(rb, 1, 3, g) : -1, 3);
        check_str("freopen read data", rb, "xyz");
        if (g) fclose(g);
    }
    /* freopen with "w+" truncates an existing file and creates a missing one. */
    {
        f = fopen("frw.txt", "w");
        fputs("old contents", f);
        fclose(f);
        f = fopen("fr_other.txt", "w");
        FILE *g = freopen("frw.txt", "w+", f);
        check("freopen w+", g == f);
        check_int("freopen w+ truncates", file_size("frw.txt"), 0);
        if (g) fclose(g);
        remove("frw_new.txt");
        f = fopen("fr_other.txt", "w");
        g = freopen("frw_new.txt", "w+", f);
        check("freopen w+ creates", g == f && file_size("frw_new.txt") == 0);
        if (g) fclose(g);
    }
    /* freopen_s onto a file another descriptor denies fails and closes the original stream. */
    {
        int sh = _sopen("deny.txt", _O_CREAT | _O_RDWR | _O_BINARY, _SH_DENYRW, _S_IREAD | _S_IWRITE);
        f = fopen("orig.txt", "w");
        int ofd = f ? _fileno(f) : -1;
        FILE *g = (FILE *)1;
        check("freopen_s against _SH_DENYRW fails", f && freopen_s(&g, "deny.txt", "w", f) != 0 && g == NULL);
        errno = 0;
        check("freopen_s failure closes the original", ofd >= 0 && _write(ofd, "x", 1) == -1 && errno == EBADF);
        check_int("the original file is not written", file_size("orig.txt"), 0);
        _close(sh);
    }
    /* _dup2 over a descriptor drops the sharing record of the file it closed. */
    {
        int a = _sopen("dupa.txt", _O_CREAT | _O_RDWR | _O_BINARY, _SH_DENYWR, _S_IREAD | _S_IWRITE);
        int b = _open("dupb.txt", _O_CREAT | _O_RDWR | _O_BINARY, _S_IREAD | _S_IWRITE);
        check_int("_dup2 over a _SH_DENYWR descriptor", _dup2(b, a), 0);
        f = fopen("dupa.txt", "w");
        check("fopen after _dup2 closed the denying descriptor", f != NULL);
        if (f) fclose(f);
        _close(a);
        _close(b);
    }
    /* Seeking drops wide pushback. */
    {
        f = fopen("wp.txt", "w+");
        fputs("abc", f);
        rewind(f);
        check("fgetwc", fgetwc(f) == L'a');
        ungetwc(L'Q', f);
        fseek(f, 2, SEEK_SET);
        check("fseek drops ungetwc pushback", fgetwc(f) == L'c');
        fclose(f);
    }
    /* _O_U8TEXT descriptors take UTF-16 from _write and give UTF-16 to _read, UTF-8 on disk. */
    {
        int u = _open("u8.txt", _O_CREAT | _O_WRONLY | _O_TRUNC | _O_BINARY, _S_IREAD | _S_IWRITE);
        _setmode(u, _O_U8TEXT);
        check_int("_write in _O_U8TEXT", _write(u, L"hé", 4), 4);
        _close(u);
        f = fopen("u8.txt", "rb");
        size_t n = fread(buf, 1, sizeof(buf), f);
        fclose(f);
        check("_O_U8TEXT bytes on disk", n == 3 && memcmp(buf, "h\xC3\xA9", 3) == 0);
        u = _open("u8.txt", _O_RDONLY | _O_BINARY);
        _setmode(u, _O_U8TEXT);
        wchar_t wr[8] = { 0 };
        check_int("_read in _O_U8TEXT", _read(u, wr, sizeof(wr) - 2), 4);
        check("_O_U8TEXT read data", wr[0] == L'h' && wr[1] == 0xE9);
        _close(u);
    }
    /* _locking: two descriptors of one process don't share a locked range. */
    {
        int l1 = _open("lk.txt", _O_CREAT | _O_RDWR | _O_BINARY, _S_IREAD | _S_IWRITE);
        int l2 = _open("lk.txt", _O_RDWR | _O_BINARY);
        _write(l1, "0123456789", 10);
        _lseek(l1, 0, SEEK_SET);
        _lseek(l2, 0, SEEK_SET);
        check_int("_locking first descriptor", _locking(l1, _LK_NBLCK, 10), 0);
        errno = 0;
        check("_locking second descriptor is refused", _locking(l2, _LK_NBLCK, 10) == -1 && errno == EACCES);
        check_int("_locking unlock", _locking(l1, _LK_UNLCK, 10), 0);
        check_int("_locking after unlock", _locking(l2, _LK_NBLCK, 10), 0);
        _locking(l2, _LK_UNLCK, 10);
        _close(l1);
        _close(l2);
    }
    /* tmpnam fits msvcrt's L_tmpnam buffer; _wmktemp keeps the characters before XXXXXX. */
    {
        struct { char name[L_tmpnam]; char guard[16]; } t;
        memset(t.guard, 'G', sizeof(t.guard));
        check("tmpnam", tmpnam(t.name) == t.name && strlen(t.name) < L_tmpnam);
        check("tmpnam stays inside L_tmpnam", t.guard[0] == 'G' && t.guard[15] == 'G');
        wchar_t tmpl[] = L"caféXXXXXX";
        wchar_t *r = _wmktemp(tmpl);
        check("_wmktemp", r == tmpl && wcslen(tmpl) == 10 && wcsncmp(tmpl, L"café", 4) == 0 && tmpl[4] != L'X');
    }

    check_int("setvbuf", setvbuf(stdout, NULL, _IONBF, 0), 0);
    return finish("crt_stdio");
}
