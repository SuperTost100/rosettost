/* I/O completion ports and the pipes real console apps build on them: ninja's overlapped named
   pipe reads, the unnamed pipes Rust's std makes with NtCreateNamedPipeFile and NtOpenFile, and
   CompareObjectHandles. Prints "ok <check>" or "FAIL <check>", then "glue_iocp=ok". */
#include "glue_common.h"
#include <winternl.h>

NTSTATUS NTAPI NtOpenFile(PHANDLE, ACCESS_MASK, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, ULONG, ULONG);
NTSTATUS NTAPI NtCreateNamedPipeFile(PHANDLE, ULONG, POBJECT_ATTRIBUTES, PIO_STATUS_BLOCK, ULONG, ULONG, ULONG, ULONG, ULONG, ULONG, ULONG, ULONG, ULONG, PLARGE_INTEGER);

static HANDLE g_port;
static volatile LONG g_waiter_got;
static HANDLE g_late_writer;

static DWORD WINAPI late_write(LPVOID arg) {
    (void)arg;
    Sleep(400);
    DWORD w;
    WriteFile(g_late_writer, "late", 4, &w, NULL);
    return 0;
}

static DWORD WINAPI waiter(LPVOID arg) {
    (void)arg;
    DWORD n = 0; ULONG_PTR key = 0; LPOVERLAPPED ov = NULL;
    if (GetQueuedCompletionStatus(g_port, &n, &key, &ov, 5000) && n == 99 && key == 7) g_waiter_got = 1;
    return 0;
}

static void completion_ports(void) {
    g_port = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 0);
    check("create_port", g_port != NULL);

    DWORD n = 1; ULONG_PTR key = 1; LPOVERLAPPED ov = (LPOVERLAPPED)1;
    SetLastError(0);
    check_num("empty_port_times_out", !GetQueuedCompletionStatus(g_port, &n, &key, &ov, 0) && GetLastError() == WAIT_TIMEOUT && ov == NULL, GetLastError());

    check("post", PostQueuedCompletionStatus(g_port, 7, 0x1234, (LPOVERLAPPED)0x5678));
    check("post_second", PostQueuedCompletionStatus(g_port, 8, 0x99, NULL));
    check("dequeue_first", GetQueuedCompletionStatus(g_port, &n, &key, &ov, 0) && n == 7 && key == 0x1234 && ov == (LPOVERLAPPED)0x5678);
    check("dequeue_in_order", GetQueuedCompletionStatus(g_port, &n, &key, &ov, 0) && n == 8 && key == 0x99 && ov == NULL);

    for (DWORD i = 0; i < 3; i++) PostQueuedCompletionStatus(g_port, 100 + i, i, NULL);
    OVERLAPPED_ENTRY e[2]; ULONG got = 0;
    zero(e, sizeof(e));
    check("dequeue_ex_two", GetQueuedCompletionStatusEx(g_port, e, 2, &got, 0, FALSE) && got == 2
          && e[0].dwNumberOfBytesTransferred == 100 && e[1].lpCompletionKey == 1);
    check("dequeue_ex_rest", GetQueuedCompletionStatusEx(g_port, e, 2, &got, 0, FALSE) && got == 1 && e[0].dwNumberOfBytesTransferred == 102);
    got = 5;
    SetLastError(0);
    check_num("dequeue_ex_times_out", !GetQueuedCompletionStatusEx(g_port, e, 2, &got, 20, FALSE) && got == 0 && GetLastError() == WAIT_TIMEOUT, GetLastError());

    /* A thread blocked on the port wakes up when a packet arrives. */
    HANDLE t = CreateThread(NULL, 0, waiter, NULL, 0, NULL);
    Sleep(50);
    PostQueuedCompletionStatus(g_port, 99, 7, NULL);
    WaitForSingleObject(t, 5000);
    CloseHandle(t);
    check("waiting_thread_wakes", g_waiter_got == 1);
}

/* ninja's subprocess pipes: an overlapped inbound named pipe associated with the port. */
static void named_pipe_on_port(void) {
    char name[64] = "\\\\.\\pipe\\rt_iocp_";
    DWORD pid = GetCurrentProcessId(), len = slen(name);
    do { name[len++] = (char)('0' + pid % 10); pid /= 10; } while (pid);
    name[len] = 0;
    HANDLE pipe = CreateNamedPipeA(name, PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE, PIPE_UNLIMITED_INSTANCES, 0, 0, INFINITE, NULL);
    check("named_pipe", pipe != INVALID_HANDLE_VALUE);
    check("associate", CreateIoCompletionPort(pipe, g_port, 42, 0) == g_port);
    SetLastError(0);
    check_num("associate_twice_fails", CreateIoCompletionPort(pipe, g_port, 43, 0) == NULL && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());

    OVERLAPPED conn; zero(&conn, sizeof(conn));
    SetLastError(0);
    BOOL c = ConnectNamedPipe(pipe, &conn);
    check_num("connect_pending", !c && GetLastError() == ERROR_IO_PENDING, GetLastError());
    HANDLE client = CreateFileA(name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    check("client_opens", client != INVALID_HANDLE_VALUE);
    DWORD n = 0; ULONG_PTR key = 0; LPOVERLAPPED ov = NULL;
    check("connect_completes_on_port", GetQueuedCompletionStatus(g_port, &n, &key, &ov, 5000) && key == 42 && ov == &conn);

    DWORD w;
    WriteFile(client, "hello", 5, &w, NULL);
    char buf[64];
    OVERLAPPED rd; zero(&rd, sizeof(rd));
    BOOL r = ReadFile(pipe, buf, sizeof(buf), NULL, &rd);
    check("read_returns", r || GetLastError() == ERROR_IO_PENDING);
    check("read_completes_on_port", GetQueuedCompletionStatus(g_port, &n, &key, &ov, 5000) && key == 42 && ov == &rd && n == 5 && buf[0] == 'h' && buf[4] == 'o');

    /* The low bit of hEvent asks for no packet; the event is still set. */
    HANDLE ev = CreateEventA(NULL, TRUE, FALSE, NULL);
    check("handles_are_multiples_of_4", ((ULONG_PTR)ev & 3) == 0 && ((ULONG_PTR)g_port & 3) == 0);
    WriteFile(client, "ab", 2, &w, NULL);
    zero(&rd, sizeof(rd));
    rd.hEvent = (HANDLE)((ULONG_PTR)ev | 1);
    r = ReadFile(pipe, buf, sizeof(buf), NULL, &rd);
    DWORD bytes = 0;
    check("read_with_event_bit", (r || GetLastError() == ERROR_IO_PENDING) && GetOverlappedResult(pipe, &rd, &bytes, TRUE) && bytes == 2);
    check("event_bit_sets_event", WaitForSingleObject(ev, 0) == WAIT_OBJECT_0);
    SetLastError(0);
    check_num("event_bit_queues_nothing", !GetQueuedCompletionStatus(g_port, &n, &key, &ov, 0) && GetLastError() == WAIT_TIMEOUT, GetLastError());

    /* FILE_SKIP_COMPLETION_PORT_ON_SUCCESS: a read that completes at once queues nothing. */
    check("skip_mode", SetFileCompletionNotificationModes(pipe, FILE_SKIP_COMPLETION_PORT_ON_SUCCESS));
    WriteFile(client, "x", 1, &w, NULL);
    zero(&rd, sizeof(rd));
    r = ReadFile(pipe, buf, sizeof(buf), &bytes, &rd);
    check("skip_mode_read", r && bytes == 1 && buf[0] == 'x');
    SetLastError(0);
    check_num("skip_mode_queues_nothing", !GetQueuedCompletionStatus(g_port, &n, &key, &ov, 0) && GetLastError() == WAIT_TIMEOUT, GetLastError());

    /* A read that fails at once (the writer is gone) queues nothing either. */
    CloseHandle(client);
    zero(&rd, sizeof(rd));
    SetLastError(0);
    r = ReadFile(pipe, buf, sizeof(buf), NULL, &rd);
    check_num("read_after_close_broken_pipe", !r && GetLastError() == ERROR_BROKEN_PIPE, GetLastError());
    check("failed_read_queues_nothing", !GetQueuedCompletionStatus(g_port, &n, &key, &ov, 0));
    CloseHandle(ev);
    CloseHandle(pipe);

    /* The same on a pipe without FILE_SKIP_COMPLETION_PORT_ON_SUCCESS, as ninja reads a child's
       output until the child exits. */
    name[len++] = 'b'; name[len] = 0;
    pipe = CreateNamedPipeA(name, PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE, PIPE_UNLIMITED_INSTANCES, 0, 0, INFINITE, NULL);
    SetLastError(0);
    HANDLE assoc = CreateIoCompletionPort(pipe, g_port, 77, 0);
    check_num("second_associate", assoc == g_port, GetLastError());
    zero(&conn, sizeof(conn));
    ConnectNamedPipe(pipe, &conn);
    client = CreateFileA(name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    check("second_connect_on_port", GetQueuedCompletionStatus(g_port, &n, &key, &ov, 5000) && key == 77 && ov == &conn);
    CloseHandle(client);
    zero(&rd, sizeof(rd));
    SetLastError(0);
    r = ReadFile(pipe, buf, sizeof(buf), NULL, &rd);
    check_num("eof_read_broken_pipe", !r && GetLastError() == ERROR_BROKEN_PIPE, GetLastError());
    SetLastError(0);
    check_num("eof_read_queues_nothing", !GetQueuedCompletionStatus(g_port, &n, &key, &ov, 0) && GetLastError() == WAIT_TIMEOUT, GetLastError());
    CloseHandle(pipe);

    /* A read on an overlapped pipe with no data returns ERROR_IO_PENDING at once and completes
       through the port when data arrives, so one quiet child doesn't stall ninja's loop. */
    name[len - 1] = 'c';
    pipe = CreateNamedPipeA(name, PIPE_ACCESS_INBOUND | FILE_FLAG_OVERLAPPED, PIPE_TYPE_BYTE, PIPE_UNLIMITED_INSTANCES, 0, 0, INFINITE, NULL);
    CreateIoCompletionPort(pipe, g_port, 88, 0);
    zero(&conn, sizeof(conn));
    ConnectNamedPipe(pipe, &conn);
    client = CreateFileA(name, GENERIC_WRITE, 0, NULL, OPEN_EXISTING, 0, NULL);
    check("third_connect_on_port", GetQueuedCompletionStatus(g_port, &n, &key, &ov, 5000) && key == 88 && ov == &conn);
    g_late_writer = client;
    HANDLE writer = CreateThread(NULL, 0, late_write, NULL, 0, NULL);
    zero(&rd, sizeof(rd));
    ULONGLONG t0 = GetTickCount64();
    SetLastError(0);
    r = ReadFile(pipe, buf, sizeof(buf), NULL, &rd);
    DWORD err = GetLastError();
    ULONGLONG took = GetTickCount64() - t0;
    check_num("empty_pipe_read_pending", !r && err == ERROR_IO_PENDING, err);
    check_num("empty_pipe_read_returns_at_once", took < 200, took);
    check("pending_read_not_done", !GetOverlappedResult(pipe, &rd, &bytes, FALSE) && GetLastError() == ERROR_IO_INCOMPLETE);
    check("pending_read_completes_on_port", GetQueuedCompletionStatus(g_port, &n, &key, &ov, 5000) && key == 88 && ov == &rd && n == 4 && buf[0] == 'l' && buf[3] == 'e');
    WaitForSingleObject(writer, 5000);
    CloseHandle(writer);

    /* CancelIoEx ends a pending read with ERROR_OPERATION_ABORTED and queues that packet. */
    ev = CreateEventA(NULL, TRUE, TRUE, NULL);
    zero(&rd, sizeof(rd));
    rd.hEvent = ev;
    SetLastError(0);
    r = ReadFile(pipe, buf, sizeof(buf), NULL, &rd);
    check_num("second_read_pending", !r && GetLastError() == ERROR_IO_PENDING, GetLastError());
    check("pending_read_resets_event", WaitForSingleObject(ev, 0) == WAIT_TIMEOUT);
    check("cancel_pending_read", CancelIoEx(pipe, &rd));
    SetLastError(0);
    check_num("cancelled_read_result", !GetOverlappedResult(pipe, &rd, &bytes, TRUE) && GetLastError() == ERROR_OPERATION_ABORTED, GetLastError());
    check("cancelled_read_sets_event", WaitForSingleObject(ev, 0) == WAIT_OBJECT_0);
    SetLastError(0);
    BOOL cq = GetQueuedCompletionStatus(g_port, &n, &key, &ov, 5000);
    check_num("cancelled_read_packet", !cq && GetLastError() == ERROR_OPERATION_ABORTED && key == 88 && ov == &rd, GetLastError());
    CloseHandle(ev);
    CloseHandle(client);
    CloseHandle(pipe);
    check("close_port", CloseHandle(g_port));
}

/* Associations hold the port object: a port that reuses a closed port's handle number gets
   none of its packets. Duplicates share the association, and completion modes only add up. */
static void association_lifetime(void) {
    HANDLE rp, wp;
    check("anon_pipe", CreatePipe(&rp, &wp, NULL, 0));
    HANDLE port_a = CreateIoCompletionPort(rp, NULL, 1, 0);
    check("associate_new_port", port_a != NULL);
    CloseHandle(port_a);
    HANDLE port_b = CreateIoCompletionPort(INVALID_HANDLE_VALUE, NULL, 0, 0);
    DWORD w, n = 0, bytes = 0; ULONG_PTR key = 0; LPOVERLAPPED ov = NULL;
    char buf[8];
    OVERLAPPED rd;
    WriteFile(wp, "x", 1, &w, NULL);
    zero(&rd, sizeof(rd));
    check("read_for_closed_port", ReadFile(rp, buf, sizeof(buf), &bytes, &rd) && bytes == 1);
    SetLastError(0);
    check_num("closed_port_packet_not_redirected", !GetQueuedCompletionStatus(port_b, &n, &key, &ov, 0) && GetLastError() == WAIT_TIMEOUT, key);

    HANDLE rp2, wp2;
    CreatePipe(&rp2, &wp2, NULL, 0);
    check("associate_second_pipe", CreateIoCompletionPort(rp2, port_b, 2, 0) == port_b);
    HANDLE dup = NULL;
    DuplicateHandle(GetCurrentProcess(), rp2, GetCurrentProcess(), &dup, 0, FALSE, DUPLICATE_SAME_ACCESS);
    WriteFile(wp2, "y", 1, &w, NULL);
    zero(&rd, sizeof(rd));
    ReadFile(dup, buf, sizeof(buf), &bytes, &rd);
    check("duplicate_shares_association", GetQueuedCompletionStatus(port_b, &n, &key, &ov, 1000) && key == 2 && ov == &rd && n == 1);

    check("skip_port_mode", SetFileCompletionNotificationModes(rp2, FILE_SKIP_COMPLETION_PORT_ON_SUCCESS));
    check("skip_event_mode", SetFileCompletionNotificationModes(rp2, FILE_SKIP_SET_EVENT_ON_HANDLE));
    WriteFile(wp2, "z", 1, &w, NULL);
    zero(&rd, sizeof(rd));
    ReadFile(rp2, buf, sizeof(buf), &bytes, &rd);
    SetLastError(0);
    check_num("modes_add_up", !GetQueuedCompletionStatus(port_b, &n, &key, &ov, 0) && GetLastError() == WAIT_TIMEOUT, key);
    CloseHandle(dup); CloseHandle(rp2); CloseHandle(wp2); CloseHandle(rp); CloseHandle(wp); CloseHandle(port_b);
}

/* Rust's std: NtOpenFile on the pipe file system, an unnamed pipe made under it, then its other
   end opened relative to it. */
static void unnamed_nt_pipe(void) {
    static WCHAR fs_name[] = L"\\??\\PIPE\\";
    UNICODE_STRING us = { sizeof(fs_name) - 2, sizeof(fs_name), fs_name };
    UNICODE_STRING empty = { 0, 0, NULL };
    OBJECT_ATTRIBUTES oa; zero(&oa, sizeof(oa));
    oa.Length = sizeof(oa);
    oa.ObjectName = &us;
    IO_STATUS_BLOCK iosb;
    HANDLE fs = NULL, ours = NULL, theirs = NULL;
    NTSTATUS st = NtOpenFile(&fs, SYNCHRONIZE | GENERIC_READ, &oa, &iosb, FILE_SHARE_READ | FILE_SHARE_WRITE, 0x20 /* FILE_SYNCHRONOUS_IO_NONALERT */);
    check_num("open_pipe_fs", st == 0 && fs != NULL, (unsigned long)st);

    oa.ObjectName = &empty;
    oa.RootDirectory = fs;
    LARGE_INTEGER timeout; timeout.QuadPart = -50 * 10000;
    zero(&iosb, sizeof(iosb));
    st = NtCreateNamedPipeFile(&ours, SYNCHRONIZE | GENERIC_READ | FILE_READ_ATTRIBUTES | FILE_WRITE_ATTRIBUTES, &oa, &iosb,
                               FILE_SHARE_WRITE, 2 /* FILE_CREATE */, 0, 0, 0, 0, 1, 65536, 65536, &timeout);
    check_num("create_unnamed_pipe", st == 0 && ours != NULL && iosb.Information == 2 /* FILE_CREATED */, (unsigned long)st);

    oa.RootDirectory = ours;
    st = NtOpenFile(&theirs, SYNCHRONIZE | GENERIC_WRITE | FILE_READ_ATTRIBUTES, &oa, &iosb, 0, 0x40 | 0x20 /* NON_DIRECTORY, SYNCHRONOUS_IO_NONALERT */);
    check_num("open_other_end", st == 0 && theirs != NULL, (unsigned long)st);
    HANDLE again = NULL;
    st = NtOpenFile(&again, SYNCHRONIZE | GENERIC_WRITE, &oa, &iosb, 0, 0x20);
    check_num("other_end_opens_once", st == (NTSTATUS)0xC00000AC /* STATUS_PIPE_NOT_AVAILABLE */, (unsigned long)st);

    DWORD w = 0, r = 0;
    char buf[16];
    check("write_their_end", WriteFile(theirs, "rust", 4, &w, NULL) && w == 4);
    check("read_our_end", ReadFile(ours, buf, sizeof(buf), &r, NULL) && r == 4 && buf[0] == 'r' && buf[3] == 't');
    CloseHandle(theirs);
    SetLastError(0);
    check_num("read_after_writer_closed", !ReadFile(ours, buf, sizeof(buf), &r, NULL) && GetLastError() == ERROR_BROKEN_PIPE, GetLastError());
    CloseHandle(ours);

    /* A pipe closed before its other end was opened takes that end with it. */
    HANDLE first = NULL, after_r = NULL, after_w = NULL;
    oa.RootDirectory = fs;
    for (int i = 0; i < 300; i++) {
        HANDLE p = NULL;
        NtCreateNamedPipeFile(&p, SYNCHRONIZE | GENERIC_READ, &oa, &iosb, FILE_SHARE_WRITE, 2, 0x20, 0, 0, 0, 1, 4096, 4096, &timeout);
        if (i == 0) first = p;
        CloseHandle(p);
    }
    /* With the other ends leaked, the next descriptors would come after 300 of them. */
    CreatePipe(&after_r, &after_w, NULL, 0);
    check_num("abandoned_pipes_release_their_other_end", first && after_w && (ULONG_PTR)after_w - (ULONG_PTR)first < 16, (ULONG_PTR)after_w - (ULONG_PTR)first);
    CloseHandle(after_r); CloseHandle(after_w);
    CloseHandle(fs);
}

static void compare_object_handles(void) {
    typedef BOOL (WINAPI *CompareFn)(HANDLE, HANDLE);
    CompareFn cmp = (CompareFn)GetProcAddress(GetModuleHandleA("kernelbase.dll"), "CompareObjectHandles");
    check("compare_found", cmp != NULL);
    if (!cmp) return;
    HANDLE a = CreateEventA(NULL, TRUE, FALSE, NULL), b = CreateEventA(NULL, TRUE, FALSE, NULL), dup = NULL;
    DuplicateHandle(GetCurrentProcess(), a, GetCurrentProcess(), &dup, 0, FALSE, DUPLICATE_SAME_ACCESS);
    check("compare_duplicate_event", cmp(a, dup));
    check("compare_other_event", !cmp(a, b));
    HANDLE f = CreateFileA("iocp_cmp.txt", GENERIC_READ | GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL), fdup = NULL;
    DuplicateHandle(GetCurrentProcess(), f, GetCurrentProcess(), &fdup, 0, FALSE, DUPLICATE_SAME_ACCESS);
    check("compare_duplicate_file", f != INVALID_HANDLE_VALUE && cmp(f, fdup));
    check("compare_file_and_event", !cmp(f, a));
    CloseHandle(fdup); CloseHandle(f); CloseHandle(dup); CloseHandle(a); CloseHandle(b);
}

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    completion_ports();
    named_pipe_on_port();
    association_lifetime();
    unnamed_nt_pipe();
    compare_object_handles();
    finish("glue_iocp");
}
