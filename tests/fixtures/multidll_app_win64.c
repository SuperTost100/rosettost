#include <stdint.h>
#include <windows.h>

__declspec(dllimport) int helper_add(int a, int b);
__declspec(dllimport) int helper_read_magic(void);
__declspec(dllimport) int helper_bump_counter(int delta);
__declspec(dllimport) extern int g_exported_counter;

static void write_str(HANDLE h, const char *s) {
    DWORD len = 0;
    while (s[len]) len++;
    DWORD written = 0;
    WriteFile(h, s, len, &written, NULL);
}

static void write_int(HANDLE h, int v) {
    char buf[32];
    int i = 0;
    if (v == 0) {
        buf[i++] = '0';
    } else {
        unsigned int u = (v < 0) ? (unsigned int)(-v) : (unsigned int)v;
        if (v < 0) write_str(h, "-");
        char rev[32];
        int r = 0;
        while (u > 0) {
            rev[r++] = (char)('0' + (u % 10));
            u /= 10;
        }
        while (r > 0) buf[i++] = rev[--r];
    }
    buf[i] = '\0';
    write_str(h, buf);
}

typedef int (*add_fn_t)(int, int);

void entry(void) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);

    int magic = helper_read_magic();
    int sum = helper_add(19, 23);
    int initial_counter = g_exported_counter;
    int bumped = helper_bump_counter(9);

    HMODULE hmod = LoadLibraryA("math_helper.dll");
    int dyn_sum = 0;
    int addr_match = 0;
    if (hmod) {
        add_fn_t dyn_add = (add_fn_t)GetProcAddress(hmod, "helper_add");
        if (dyn_add) {
            dyn_sum = dyn_add(100, 23);
            HMODULE owner = NULL;
            if (GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, (LPCWSTR)dyn_add, &owner) && owner == hmod) {
                addr_match = 1;
            }
        }
    }

    WCHAR mod_path[260];
    DWORD path_len = GetModuleFileNameW(NULL, mod_path, 260);
    int has_exe_name = 0;
    if (path_len >= 15) {
        for (DWORD i = 0; i + 11 <= path_len; i++) {
            if (mod_path[i] == 'm' && mod_path[i + 1] == 'u' && mod_path[i + 2] == 'l' &&
                mod_path[i + 3] == 't' && mod_path[i + 4] == 'i' && mod_path[i + 5] == 'd' &&
                mod_path[i + 6] == 'l' && mod_path[i + 7] == 'l') {
                has_exe_name = 1;
                break;
            }
        }
    }

    const char *cmd = GetCommandLineA();
    int saw_arg = 0;
    if (cmd) {
        for (int i = 0; cmd[i]; i++) {
            if (cmd[i] == 'p' && cmd[i + 1] == 'i' && cmd[i + 2] == 'n' && cmd[i + 3] == 'g') {
                saw_arg = 1;
                break;
            }
        }
    }

    write_str(out, "magic=");
    write_int(out, magic);
    write_str(out, " sum=");
    write_int(out, sum);
    write_str(out, " ctr=");
    write_int(out, initial_counter);
    write_str(out, "->");
    write_int(out, bumped);
    write_str(out, " dyn=");
    write_int(out, dyn_sum);
    write_str(out, " addr=");
    write_int(out, addr_match);
    write_str(out, " exe=");
    write_int(out, has_exe_name);
    write_str(out, " arg=");
    write_int(out, saw_arg);
    write_str(out, "\n");

    ExitProcess(saw_arg ? 7 : 0);
}
