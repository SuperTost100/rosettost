/* kernel32 and advapi32 as a 32-bit app uses them: files and directories, file mappings in the
 * 2 GiB address space, VirtualAlloc/VirtualQuery, structures whose x86 layout differs
 * (STARTUPINFO, PROCESS_INFORMATION, MEMORYSTATUS, SYSTEM_INFO, SECURITY_ATTRIBUTES, out-pointers
 * such as GetFullPathName's file part), FormatMessage, text conversion and a child process
 * through a pipe. Prints one line per check. */
#include <stdio.h>
#include <string.h>
#include <windows.h>

static void file_checks(void) {
    CreateDirectoryA("x86sys_dir", NULL);
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    HANDLE f = CreateFileA("x86sys_dir\\a.txt", GENERIC_READ | GENERIC_WRITE, 0, &sa, CREATE_ALWAYS, 0, NULL);
    DWORD put = 0, got = 0;
    WriteFile(f, "0123456789", 10, &put, NULL);
    LARGE_INTEGER pos = {{4, 0}}, now = {{0, 0}};
    SetFilePointerEx(f, pos, &now, FILE_BEGIN);
    char buf[16] = {0};
    ReadFile(f, buf, 3, &got, NULL);
    LARGE_INTEGER size;
    GetFileSizeEx(f, &size);
    BY_HANDLE_FILE_INFORMATION info;
    GetFileInformationByHandle(f, &info);
    printf("file put=%lu pos=%lld got=%s size=%lld links=%lu\n", put, now.QuadPart, buf, size.QuadPart, info.nNumberOfLinks);
    CloseHandle(f);
    CopyFileA("x86sys_dir\\a.txt", "x86sys_dir\\b.txt", FALSE);
    WIN32_FIND_DATAA fd;
    HANDLE h = FindFirstFileA("x86sys_dir\\*.txt", &fd);
    int n = 0;
    if (h != INVALID_HANDLE_VALUE) {
        do n++;
        while (FindNextFileA(h, &fd));
        FindClose(h);
    }
    WIN32_FILE_ATTRIBUTE_DATA ad;
    GetFileAttributesExA("x86sys_dir\\b.txt", GetFileExInfoStandard, &ad);
    printf("find=%d size=%lu dir=%d\n", n, ad.nFileSizeLow, (GetFileAttributesA("x86sys_dir") & FILE_ATTRIBUTE_DIRECTORY) != 0);
    char full[MAX_PATH], *part = NULL;
    DWORD len = GetFullPathNameA("x86sys_dir\\b.txt", MAX_PATH, full, &part);
    printf("fullpath part=%s inside=%d len_ok=%d\n", part, part > full && part < full + len, len == strlen(full));
    MoveFileA("x86sys_dir\\b.txt", "x86sys_dir\\c.txt");
    printf("move=%d\n", GetFileAttributesA("x86sys_dir\\c.txt") != INVALID_FILE_ATTRIBUTES);

    HANDLE mf = CreateFileA("x86sys_dir\\a.txt", GENERIC_READ | GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    HANDLE map = CreateFileMappingA(mf, NULL, PAGE_READWRITE, 0, 0, NULL);
    char *view = MapViewOfFile(map, FILE_MAP_WRITE, 0, 0, 0);
    MEMORY_BASIC_INFORMATION mbi;
    VirtualQuery(view, &mbi, sizeof(mbi));
    printf("view=%c%c mapped=%d below2g=%d\n", view[0], view[9], mbi.Type == MEM_MAPPED, (UINT_PTR)view < 0x80000000u);
    view[0] = 'X';
    UnmapViewOfFile(view);
    CloseHandle(map);
    char first = 0;
    SetFilePointer(mf, 0, NULL, FILE_BEGIN);
    ReadFile(mf, &first, 1, &got, NULL);
    CloseHandle(mf);
    printf("mapped_write=%c\n", first);
    DeleteFileA("x86sys_dir\\a.txt");
    DeleteFileA("x86sys_dir\\c.txt");
    printf("rmdir=%d\n", RemoveDirectoryA("x86sys_dir"));
}

static void memory_checks(void) {
    char *res = VirtualAlloc(NULL, 1 << 20, MEM_RESERVE, PAGE_READWRITE);
    MEMORY_BASIC_INFORMATION mbi;
    VirtualQuery(res, &mbi, sizeof(mbi));
    int reserved = mbi.State == MEM_RESERVE && mbi.RegionSize == (1 << 20);
    char *com = VirtualAlloc(res + 0x2000, 0x3000, MEM_COMMIT, PAGE_READWRITE);
    com[0] = 1;
    VirtualQuery(res + 0x2000, &mbi, sizeof(mbi));
    int committed = mbi.State == MEM_COMMIT && mbi.RegionSize == 0x3000 && mbi.AllocationBase == res;
    printf("virtual aligned=%d reserved=%d committed=%d zero=%d\n", ((UINT_PTR)res & 0xFFFF) == 0, reserved, committed, com[1] == 0);
    printf("release=%d\n", VirtualFree(res, 0, MEM_RELEASE));
    VirtualQuery(res, &mbi, sizeof(mbi));
    printf("free_after=%d\n", mbi.State == MEM_FREE);
    MEMORYSTATUS ms = {sizeof(ms)};
    GlobalMemoryStatus(&ms);
    printf("memstatus len=%lu total_virtual=%lx phys=%d\n", ms.dwLength, (unsigned long)ms.dwTotalVirtual, ms.dwTotalPhys > 0);
    SYSTEM_INFO si;
    GetSystemInfo(&si);
    printf("sysinfo page=%lu gran=%lu max=%p cpus=%d\n", si.dwPageSize, si.dwAllocationGranularity, si.lpMaximumApplicationAddress, si.dwNumberOfProcessors > 0);
    STARTUPINFOA st;
    GetStartupInfoA(&st);
    printf("startupinfo cb=%lu\n", st.cb);
    HANDLE heap = GetProcessHeap();
    int *blk = HeapAlloc(heap, HEAP_ZERO_MEMORY, 1000);
    blk = HeapReAlloc(heap, 0, blk, 5000);
    printf("heap size=%lu zero=%d\n", (unsigned long)HeapSize(heap, 0, blk), blk[100] == 0);
    HeapFree(heap, 0, blk);
}

static void text_checks(void) {
    WCHAR w[32];
    int wn = MultiByteToWideChar(CP_UTF8, 0, "h\xc3\xa9llo", -1, w, 32);
    char back[32];
    int bn = WideCharToMultiByte(CP_UTF8, 0, w, -1, back, sizeof(back), NULL, NULL);
    printf("utf8 wn=%d e=%04x bn=%d same=%d\n", wn, w[1], bn, strcmp(back, "h\xc3\xa9llo") == 0);
    char *msg = NULL;
    DWORD_PTR args[2] = {(DWORD_PTR) "abc", 42};
    DWORD mn = FormatMessageA(FORMAT_MESSAGE_ALLOCATE_BUFFER | FORMAT_MESSAGE_FROM_STRING | FORMAT_MESSAGE_ARGUMENT_ARRAY,
                              "%1 and %2!d!", 0, 0, (LPSTR)&msg, 0, (va_list *)args);
    printf("format=%s n=%lu\n", msg, mn);
    LocalFree(msg);
    SetEnvironmentVariableA("X86SYS_VAR", "value1");
    char env[32];
    DWORD en = GetEnvironmentVariableA("X86SYS_VAR", env, sizeof(env));
    printf("env=%s n=%lu\n", env, en);
    char name[MAX_PATH];
    GetModuleFileNameA(NULL, name, sizeof(name));
    printf("module_named=%d\n", strstr(name, "x86api_system") != NULL);
}

static void process_checks(void) {
    SECURITY_ATTRIBUTES sa = {sizeof(sa), NULL, TRUE};
    HANDLE rd, wr;
    CreatePipe(&rd, &wr, &sa, 0);
    SetHandleInformation(rd, HANDLE_FLAG_INHERIT, 0);
    STARTUPINFOA si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdOutput = wr;
    si.hStdError = wr;
    si.hStdInput = GetStdHandle(STD_INPUT_HANDLE);
    PROCESS_INFORMATION pi;
    memset(&pi, 0xCC, sizeof(pi));
    char cmd[] = "echo child-output";
    BOOL ok = CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi);
    CloseHandle(wr);
    char out[64] = {0};
    DWORD got = 0, total = 0;
    while (ReadFile(rd, out + total, sizeof(out) - 1 - total, &got, NULL) && got) total += got;
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 99;
    GetExitCodeProcess(pi.hProcess, &code);
    printf("process ok=%d pid=%d out=%.*s exit=%lu\n", ok, pi.dwProcessId != 0 && pi.dwProcessId != 0xCCCCCCCC, (int)strcspn(out, "\r\n"), out, code);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    CloseHandle(rd);
}

/* A system DLL loaded at run time: its handle and a function found by name in it. */
static void module_checks(void) {
    HMODULE ws = LoadLibraryA("ws2_32.dll");
    HMODULE again = GetModuleHandleA("WS2_32");
    FARPROC p = ws ? GetProcAddress(ws, "WSAStartup") : NULL;
    SetLastError(0);
    FARPROC none = ws ? GetProcAddress(ws, "NoSuchFunction") : NULL;
    DWORD err = GetLastError();
    printf("modules ws=%d same=%d proc=%d none=%d err=%lu free=%d\n", ws != NULL, again == ws, p != NULL, none == NULL, err,
           ws ? FreeLibrary(ws) : 0);
}

int main(void) {
    module_checks();
    file_checks();
    memory_checks();
    text_checks();
    process_checks();
    printf("system=ok\n");
    return 0;
}
