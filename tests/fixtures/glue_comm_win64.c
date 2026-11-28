/* Serial port calls on a terminal: the test runs this fixture on a pseudo-terminal, which
   stands in for a serial device (termios applies to both). */
#include "glue_common.h"

void entry(void) {
    g_out = GetStdHandle(STD_OUTPUT_HANDLE);
    HANDLE tty = CreateFileA("CONIN$", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, NULL, OPEN_EXISTING, 0, NULL);
    check("open_terminal", tty != INVALID_HANDLE_VALUE);

    DCB dcb; zero(&dcb, sizeof(dcb)); dcb.DCBlength = sizeof(dcb);
    check("get_comm_state", GetCommState(tty, &dcb) && dcb.BaudRate > 0 && dcb.ByteSize >= 5);
    DCB saved = dcb;
    dcb.BaudRate = 19200; dcb.ByteSize = 8; dcb.Parity = NOPARITY; dcb.StopBits = TWOSTOPBITS;
    check("set_comm_state", SetCommState(tty, &dcb));
    DCB back; zero(&back, sizeof(back)); back.DCBlength = sizeof(back);
    check("comm_state_round_trip", GetCommState(tty, &back) && back.BaudRate == 19200 && back.ByteSize == 8 && back.Parity == NOPARITY && back.StopBits == TWOSTOPBITS);
    /* 7E1: a real serial line takes it; a pseudo-terminal may refuse. Either way, success must
       mean the line really runs that way. */
    dcb.ByteSize = 7; dcb.Parity = EVENPARITY; dcb.StopBits = ONESTOPBIT;
    SetLastError(0);
    BOOL took = SetCommState(tty, &dcb);
    DWORD took_err = GetLastError();
    zero(&back, sizeof(back)); back.DCBlength = sizeof(back);
    GetCommState(tty, &back);
    check_num("set_comm_state_is_honest", took ? (back.ByteSize == 7 && back.Parity == EVENPARITY) : took_err == ERROR_INVALID_PARAMETER, took_err);
    dcb.Parity = MARKPARITY;
    SetLastError(0);
    check_num("mark_parity_unsupported", !SetCommState(tty, &dcb) && GetLastError() == ERROR_INVALID_PARAMETER, GetLastError());
    COMMTIMEOUTS to = { MAXDWORD, 0, 0, 0, 500 }, to2;
    check("comm_timeouts", SetCommTimeouts(tty, &to) && GetCommTimeouts(tty, &to2) && to2.ReadIntervalTimeout == MAXDWORD && to2.WriteTotalTimeoutConstant == 500);
    DWORD errs = 7; COMSTAT cs;
    check("clear_comm_error", ClearCommError(tty, &errs, &cs) && errs == 0);
    check("purge_comm", PurgeComm(tty, PURGE_RXCLEAR | PURGE_TXCLEAR));
    check("setup_comm", SetupComm(tty, 4096, 4096));
    check("restore_comm_state", SetCommState(tty, &saved));

    DCB built; zero(&built, sizeof(built));
    check("build_dcb_keywords", BuildCommDCBA("baud=19200 parity=E data=7 stop=2", &built) && built.BaudRate == 19200 && built.Parity == EVENPARITY && built.ByteSize == 7 && built.StopBits == TWOSTOPBITS);
    check("build_dcb_mode", BuildCommDCBW(L"9600,n,8,1", &built) && built.BaudRate == 9600 && built.Parity == NOPARITY && built.ByteSize == 8 && built.StopBits == ONESTOPBIT);

    HANDLE f = CreateFileA("not_serial.txt", GENERIC_WRITE, 0, NULL, CREATE_ALWAYS, FILE_FLAG_DELETE_ON_CLOSE, NULL);
    SetLastError(0);
    check_num("file_is_not_serial", !GetCommState(f, &dcb) && GetLastError() == ERROR_INVALID_HANDLE, GetLastError());
    CloseHandle(f);
    CloseHandle(tty);
    finish("glue_comm");
}
