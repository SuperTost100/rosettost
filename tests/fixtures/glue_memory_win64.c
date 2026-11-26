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

    HANDLE f = CreateFileA("C:\\map.bin", GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, 0, NULL);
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
