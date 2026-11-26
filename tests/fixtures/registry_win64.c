#include <stdint.h>
#include <windows.h>

static void write_str(HANDLE h, const char *s) {
    DWORD len = 0;
    while (s[len]) len++;
    DWORD w = 0;
    WriteFile(h, s, len, &w, NULL);
}

static void write_u32(HANDLE h, uint32_t v) {
    char buf[16];
    int i = 0;
    if (v == 0) buf[i++] = '0';
    else {
        char rev[16]; int r = 0;
        while (v > 0) { rev[r++] = (char)('0' + (v % 10)); v /= 10; }
        while (r > 0) buf[i++] = rev[--r];
    }
    buf[i] = '\0';
    write_str(h, buf);
}

void entry(void) {
    HANDLE out = GetStdHandle(STD_OUTPUT_HANDLE);
    HKEY key = NULL;
    DWORD disp = 0;
    const char *sub = "Software\\RosettostTest\\Prefs";

    /* Mode check via command line: "read" verifies persistence from a previous run. */
    const char *cmd = GetCommandLineA();
    int read_only = 0;
    if (cmd) {
        for (int i = 0; cmd[i]; i++) {
            if (cmd[i] == 'r' && cmd[i+1] == 'e' && cmd[i+2] == 'a' && cmd[i+3] == 'd') {
                read_only = 1;
                break;
            }
        }
    }

    if (!read_only) {
        /* Opening non-existent key must fail with ERROR_FILE_NOT_FOUND (2). */
        HKEY missing = NULL;
        LSTATUS st_miss = RegOpenKeyExA(HKEY_CURRENT_USER, "Software\\RosettostTest\\DoesNotExist", 0, KEY_READ, &missing);
        if (st_miss != ERROR_FILE_NOT_FOUND) ExitProcess(10);

        LSTATUS st = RegCreateKeyExA(HKEY_CURRENT_USER, sub, 0, NULL, 0, KEY_ALL_ACCESS, NULL, &key, &disp);
        if (st != ERROR_SUCCESS || !key) ExitProcess(11);

        const char *greeting = "NativeMacPrefs";
        DWORD greeting_len = 15;
        if (RegSetValueExA(key, "Greeting", 0, REG_SZ, (const BYTE*)greeting, greeting_len) != ERROR_SUCCESS) ExitProcess(12);

        DWORD num = 2026;
        if (RegSetValueExA(key, "Year", 0, REG_DWORD, (const BYTE*)&num, sizeof(num)) != ERROR_SUCCESS) ExitProcess(13);

        /* Verify ERROR_MORE_DATA when buffer is too small. */
        char tiny[4];
        DWORD tiny_sz = sizeof(tiny);
        DWORD ty = 0;
        if (RegQueryValueExA(key, "Greeting", NULL, &ty, (BYTE*)tiny, &tiny_sz) != ERROR_MORE_DATA || tiny_sz != 15) ExitProcess(14);

        /* Verify cross-API UTF-16 read via RegQueryValueExW. */
        WCHAR wbuf[64];
        DWORD wcb = sizeof(wbuf);
        if (RegQueryValueExW(key, L"Greeting", NULL, &ty, (BYTE*)wbuf, &wcb) != ERROR_SUCCESS || wbuf[0] != L'N' || wbuf[6] != L'M') ExitProcess(15);

        /* Set and delete a temporary value. */
        DWORD tmp = 99;
        if (RegSetValueExA(key, "TempVal", 0, REG_DWORD, (const BYTE*)&tmp, sizeof(tmp)) != ERROR_SUCCESS) ExitProcess(16);
        if (RegDeleteValueA(key, "TempVal") != ERROR_SUCCESS) ExitProcess(17);
        DWORD check_cb = sizeof(tmp);
        if (RegQueryValueExA(key, "TempVal", NULL, NULL, (BYTE*)&tmp, &check_cb) != ERROR_FILE_NOT_FOUND) ExitProcess(18);

        RegCloseKey(key);
        write_str(out, "reg_write=ok\n");
        ExitProcess(0);
    }

    if (RegOpenKeyExA(HKEY_CURRENT_USER, sub, 0, KEY_READ, &key) != ERROR_SUCCESS) ExitProcess(20);
    char sbuf[64];
    DWORD scb = sizeof(sbuf);
    DWORD sty = 0;
    if (RegQueryValueExA(key, "Greeting", NULL, &sty, (BYTE*)sbuf, &scb) != ERROR_SUCCESS || sty != REG_SZ) ExitProcess(21);

    DWORD year = 0;
    DWORD ycb = sizeof(year);
    DWORD yty = 0;
    if (RegQueryValueExA(key, "Year", NULL, &yty, (BYTE*)&year, &ycb) != ERROR_SUCCESS || yty != REG_DWORD) ExitProcess(22);

    RegCloseKey(key);
    write_str(out, "reg_read=");
    write_str(out, sbuf);
    write_str(out, ":");
    write_u32(out, year);
    write_str(out, "\n");
    ExitProcess(0);
}
