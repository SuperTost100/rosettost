/* File mapping views and VirtualAlloc addresses. */
#include "glue_common.h"

static char first_bytes(HANDLE f, DWORD index) {
    char buf[8] = { 0 };
    DWORD got = 0;
    SetFilePointer(f, 0, NULL, FILE_BEGIN);
    ReadFile(f, buf, 4, &got, NULL);
    return buf[index];
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);

    HANDLE f = CreateFileA("map.bin", GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
    DWORD w = 0;
    WriteFile(f, "AAAA", 4, &w, NULL);
    /* Writes through a FILE_MAP_ALL_ACCESS view reach the file. */
    HANDLE m = CreateFileMappingW(f, NULL, PAGE_READWRITE, 0, 4096, NULL);
    char *v = (char *)MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, 4);
    check("map_all_access_view", v != NULL);
    if (v) { v[0] = 'Z'; FlushViewOfFile(v, 4); UnmapViewOfFile(v); }
    CloseHandle(m);
    check("map_all_access_writes_file", first_bytes(f, 0) == 'Z');
    /* Writes through a FILE_MAP_COPY view stay private. */
    m = CreateFileMappingW(f, NULL, PAGE_WRITECOPY, 0, 0, NULL);
    v = (char *)MapViewOfFile(m, FILE_MAP_COPY, 0, 0, 4);
    check("map_copy_view", v != NULL);
    if (v) { v[1] = 'Q'; check("map_copy_sees_own_write", v[1] == 'Q'); UnmapViewOfFile(v); }
    CloseHandle(m);
    check("map_copy_keeps_file", first_bytes(f, 1) == 'A');
    CloseHandle(f);

    /* Views of a 64 KiB pagefile section: one that starts at the end of the section fails,
       UnmapViewOfFile(NULL) fails after a real unmap, and every view the call hands out can be
       unmapped again. */
    m = CreateFileMappingW(INVALID_HANDLE_VALUE, NULL, PAGE_READWRITE, 0, 65536, NULL);
    check("pagefile_section", m != NULL);
    SetLastError(0);
    v = (char *)MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 65536, 0);
    check_num("view_at_section_end_fails", v == NULL, (ULONG_PTR)v);
    v = (char *)MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, 0);
    check("unmap_view", v != NULL && UnmapViewOfFile(v));
    check("unmap_null_fails", !UnmapViewOfFile(NULL));
    {
        static char *views[200];
        int mapped = 0, unmapped = 0;
        for (int i = 0; i < 200; i++) { views[i] = (char *)MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, 0); if (views[i]) mapped++; }
        for (int i = 0; i < 200; i++) if (views[i] && UnmapViewOfFile(views[i])) unmapped++;
        check_num("every_view_unmaps", mapped > 0 && unmapped == mapped, (unsigned long long)mapped << 32 | (unsigned)unmapped);
    }
    /* VirtualProtect over a view and the unmapped page after it fails and leaves the view
       writable. Two views mapped one after the other usually sit side by side; the upper one is
       unmapped to leave the hole. */
    {
        char *a = (char *)MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, 65536);
        char *b = (char *)MapViewOfFile(m, FILE_MAP_ALL_ACCESS, 0, 0, 65536);
        char *lo = a < b ? a : b, *hi = a < b ? b : a;
        if (a && b && hi == lo + 65536) {
            UnmapViewOfFile(hi);
            DWORD old = 0;
            SetLastError(0);
            BOOL ok = VirtualProtect(lo + 65536 - 4096, 8192, PAGE_READONLY, &old);
            check_num("protect_into_unmapped_fails", !ok && GetLastError() == ERROR_INVALID_ADDRESS, GetLastError());
            lo[65536 - 4096] = 5;
            check("protect_failure_keeps_view_writable", lo[65536 - 4096] == 5);
            UnmapViewOfFile(lo);
        } else {
            check("protect_into_unmapped_fails (views not adjacent, skipped)", 1);
            if (a) UnmapViewOfFile(a);
            if (b) UnmapViewOfFile(b);
        }
    }
    /* A failed PAGE_READWRITE over two read-only views leaves both read-only. The upper view is
       of a file opened only for reading, so the host refuses to make it writable; the lower one
       is of a writable section. Linux places the second mapping just below the first. */
    {
        HANDLE wf = CreateFileA("ro.bin", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
        static char zeros[65536];
        DWORD wr = 0;
        WriteFile(wf, zeros, sizeof(zeros), &wr, NULL);
        CloseHandle(wf);
        HANDLE rf = CreateFileA("ro.bin", GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING, 0, NULL);
        HANDLE rm = CreateFileMappingW(rf, NULL, PAGE_READONLY, 0, 0, NULL);
        char *hi = (char *)MapViewOfFile(rm, FILE_MAP_READ, 0, 0, 65536);
        char *lo = (char *)MapViewOfFile(m, FILE_MAP_READ, 0, 0, 65536);
        if (hi && lo && lo + 65536 == hi) {
            DWORD old = 0;
            BOOL ok = VirtualProtect(lo, 2 * 65536, PAGE_READWRITE, &old);
            MEMORY_BASIC_INFORMATION mbi;
            zero(&mbi, sizeof(mbi));
            VirtualQuery(lo, &mbi, sizeof(mbi));
            check_num("failed_protect_keeps_read_only_view", !ok && mbi.Protect == PAGE_READONLY, mbi.Protect);
        } else {
            check("failed_protect_keeps_read_only_view (views not adjacent, skipped)", 1);
        }
        if (lo) UnmapViewOfFile(lo);
        if (hi) UnmapViewOfFile(hi);
        CloseHandle(rm);
        CloseHandle(rf);
    }
    CloseHandle(m);

    /* Reserve, then commit pages inside the reservation at their own address. */
    char *r = (char *)VirtualAlloc(NULL, 1 << 20, MEM_RESERVE, PAGE_NOACCESS);
    check("reserve", r != NULL);
    check("reserve_on_64k_boundary", ((ULONG_PTR)r & 0xFFFF) == 0);
    char *c = (char *)VirtualAlloc(r + 65536 + 100, 4096, MEM_COMMIT, PAGE_READWRITE);
    check("commit_in_place", c == r + 65536);
    if (c) { c[0] = 7; check("committed_page_writable", c[0] == 7); }
    SetLastError(0);
    char *past = (char *)VirtualAlloc(r + (1 << 20) - 4096, 8192, MEM_COMMIT, PAGE_READWRITE);
    check_num("commit_past_reservation_fails", past == NULL && GetLastError() == ERROR_INVALID_ADDRESS, GetLastError());
    SetLastError(0);
    char *again = (char *)VirtualAlloc(r, 4096, MEM_RESERVE, PAGE_READWRITE);
    check_num("reserve_reserved_fails", again == NULL && GetLastError() == ERROR_INVALID_ADDRESS, GetLastError());
    check("release", VirtualFree(r, 0, MEM_RELEASE));
    SetLastError(0);
    char *unreserved = (char *)VirtualAlloc(r, 4096, MEM_COMMIT, PAGE_READWRITE);
    check_num("commit_unreserved_fails", unreserved == NULL && GetLastError() == ERROR_INVALID_ADDRESS, GetLastError());
    /* A free address asked for by the app is the address it gets. */
    char *chosen = (char *)VirtualAlloc(r + 65536, 65536, MEM_RESERVE | MEM_COMMIT, PAGE_READWRITE);
    check("reserve_at_chosen_address", chosen == r + 65536);
    if (chosen) { chosen[100] = 1; VirtualFree(chosen, 0, MEM_RELEASE); }

    finish("glue_memory");
}
