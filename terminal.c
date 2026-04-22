#include "terminal.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(_WIN32)
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>
#endif

/* Bound terminal memory and per-frame read so huge output cannot stall the UI */
#define TERM_OUT_HIGH ((size_t)400 * 1024)
#define TERM_OUT_LOW ((size_t)280 * 1024)
#define TERM_POLL_BUDGET ((size_t)96 * 1024)

struct TermPane {
    char *out;
    size_t out_len;
    size_t out_cap;
    int alive;
#if defined(_WIN32)
    HANDLE hProc;
    HANDLE hInWr;
    HANDLE hOutRd;
#else
    pid_t pid;
    int fd_in;
    int fd_out;
#endif
};

static void out_reserve(TermPane *t, size_t add) {
    size_t need = t->out_len + add + 1;
    if (need <= t->out_cap)
        return;
    size_t ncap = t->out_cap ? t->out_cap : 4096;
    while (ncap < need)
        ncap *= 2;
    char *n = (char *)realloc(t->out, ncap);
    if (!n)
        return;
    t->out = n;
    t->out_cap = ncap;
}

static void out_trim_if_needed(TermPane *t) {
    if (!t->out || t->out_len <= TERM_OUT_HIGH)
        return;
    size_t drop = t->out_len - TERM_OUT_LOW;
    if (drop == 0)
        return;
    memmove(t->out, t->out + drop, t->out_len - drop + 1);
    t->out_len -= drop;
}

static void out_append(TermPane *t, const char *s, size_t n) {
    if (n == 0)
        return;
    out_reserve(t, n);
    if (t->out_len + n >= t->out_cap)
        return;
    memcpy(t->out + t->out_len, s, n);
    t->out_len += n;
    t->out[t->out_len] = '\0';
    out_trim_if_needed(t);
}

void term_init(TermPane **out) {
    TermPane *t = (TermPane *)calloc(1, sizeof(TermPane));
#if !defined(_WIN32)
    t->fd_in = -1;
    t->fd_out = -1;
#endif
    *out = t;
}

void term_free(TermPane *t) {
    if (!t)
        return;
    term_stop(t);
    free(t->out);
    free(t);
}

void term_clear_output(TermPane *t) {
    t->out_len = 0;
    if (t->out)
        t->out[0] = '\0';
}

void term_append_log(TermPane *t, const char *s, size_t n) {
    if (t && s && n)
        out_append(t, s, n);
}

const char *term_get_output(const TermPane *t) { return t->out ? t->out : ""; }

size_t term_get_output_len(const TermPane *t) { return t->out_len; }

int term_is_alive(const TermPane *t) { return t->alive; }

#if defined(_WIN32)

void term_stop(TermPane *t) {
    if (!t->alive)
        return;
    if (t->hProc) {
        TerminateProcess(t->hProc, 1);
        CloseHandle(t->hProc);
        t->hProc = NULL;
    }
    if (t->hInWr) {
        CloseHandle(t->hInWr);
        t->hInWr = NULL;
    }
    if (t->hOutRd) {
        CloseHandle(t->hOutRd);
        t->hOutRd = NULL;
    }
    t->alive = 0;
}

void term_start_cmd(TermPane *t, const char *cmd) {
    if (t->alive)
        return;
    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof(sa));
    sa.nLength = sizeof(sa);
    sa.bInheritHandle = TRUE;
    HANDLE hInRd = NULL, hInWr = NULL;
    HANDLE hOutRd = NULL, hOutWr = NULL;
    if (!CreatePipe(&hOutRd, &hOutWr, &sa, 0))
        return;
    if (!CreatePipe(&hInRd, &hInWr, &sa, 0)) {
        CloseHandle(hOutRd);
        CloseHandle(hOutWr);
        return;
    }
    SetHandleInformation(hOutRd, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(hInWr, HANDLE_FLAG_INHERIT, 0);

    STARTUPINFOW si;
    memset(&si, 0, sizeof(si));
    si.cb = sizeof(si);
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = hInRd;
    si.hStdOutput = hOutWr;
    si.hStdError = hOutWr;

    PROCESS_INFORMATION pi;
    memset(&pi, 0, sizeof(pi));
    
    wchar_t wcmd[1024];
    if (cmd) {
        MultiByteToWideChar(CP_UTF8, 0, cmd, -1, wcmd, 1024);
    } else {
        wcscpy(wcmd, L"C:\\Windows\\System32\\cmd.exe");
    }

    if (!CreateProcessW(NULL, wcmd, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &si, &pi)) {
        CloseHandle(hInRd);
        CloseHandle(hInWr);
        CloseHandle(hOutRd);
        CloseHandle(hOutWr);
        out_append(t, "[cub] CreateProcess(cmd) failed\r\n", 34);
        return;
    }
    CloseHandle(hInRd);
    CloseHandle(hOutWr);
    CloseHandle(pi.hThread);
    t->hProc = pi.hProcess;
    t->hInWr = hInWr;
    t->hOutRd = hOutRd;
    t->alive = 1;
    if (cmd) {
        out_append(t, "[cub] process started\r\n", 23);
    } else {
        out_append(t, "[cub] cmd.exe\r\n", 15);
    }
}

void term_start(TermPane *t) {
    term_start_cmd(t, NULL);
}

void term_poll(TermPane *t) {
    if (!t->alive || !t->hOutRd)
        return;
    size_t got = 0;
    for (;;) {
        if (got >= TERM_POLL_BUDGET)
            break;
        DWORD avail = 0;
        if (!PeekNamedPipe(t->hOutRd, NULL, 0, NULL, &avail, NULL) || avail == 0)
            break;
        char buf[4096];
        DWORD toread = avail > sizeof(buf) ? (DWORD)sizeof(buf) : avail;
        if (got + toread > TERM_POLL_BUDGET)
            toread = (DWORD)(TERM_POLL_BUDGET - got);
        if (toread == 0)
            break;
        DWORD rd = 0;
        if (!ReadFile(t->hOutRd, buf, toread, &rd, NULL) || rd == 0)
            break;
        out_append(t, buf, (size_t)rd);
        got += (size_t)rd;
    }
}

int term_send_bytes(TermPane *t, const void *data, size_t n) {
    if (!t->alive || !t->hInWr || !data || n == 0)
        return -1;
    const char *p = (const char *)data;
    size_t off = 0;
    while (off < n) {
        DWORD wr = 0;
        if (!WriteFile(t->hInWr, p + off, (DWORD)(n - off), &wr, NULL) || wr == 0)
            return -1;
        off += (size_t)wr;
    }
    return 0;
}

#else

void term_stop(TermPane *t) {
    if (!t->alive)
        return;
    if (t->fd_in >= 0) {
        close(t->fd_in);
        t->fd_in = -1;
    }
    if (t->fd_out >= 0) {
        close(t->fd_out);
        t->fd_out = -1;
    }
    if (t->pid > 0) {
        kill(t->pid, SIGTERM);
        waitpid(t->pid, NULL, WNOHANG);
        t->pid = 0;
    }
    t->alive = 0;
}

void term_start_cmd(TermPane *t, const char *cmd) {
    if (t->alive)
        return;
    int pin[2], pout[2];
    if (pipe(pin) != 0 || pipe(pout) != 0)
        return;
    pid_t pid = fork();
    if (pid < 0) {
        close(pin[0]);
        close(pin[1]);
        close(pout[0]);
        close(pout[1]);
        return;
    }
    if (pid == 0) {
        close(pin[1]);
        close(pout[0]);
        dup2(pin[0], 0);
        dup2(pout[1], 1);
        dup2(pout[1], 2);
        close(pin[0]);
        close(pout[1]);
        if (cmd) {
            execl("/bin/sh", "sh", "-c", cmd, (char *)NULL);
        } else {
            const char *sh = getenv("SHELL");
            if (sh && sh[0])
                execl(sh, sh, "-i", (char *)NULL);
            execl("/bin/sh", "sh", "-i", (char *)NULL);
        }
        _exit(127);
    }
    close(pin[0]);
    close(pout[1]);
    fcntl(pout[0], F_SETFL, fcntl(pout[0], F_GETFL) | O_NONBLOCK);
    t->fd_in = pin[1];
    t->fd_out = pout[0];
    t->pid = pid;
    t->alive = 1;
    if (cmd) {
        out_append(t, "[cub] process started\n", 22);
    } else {
        out_append(t, "[cub] shell\n", 12);
    }
}

void term_start(TermPane *t) {
    term_start_cmd(t, NULL);
}

void term_poll(TermPane *t) {
    if (!t->alive || t->fd_out < 0)
        return;
    size_t got = 0;
    for (;;) {
        if (got >= TERM_POLL_BUDGET)
            break;
        char buf[4096];
        size_t chunk = sizeof buf;
        if (got + chunk > TERM_POLL_BUDGET)
            chunk = TERM_POLL_BUDGET - got;
        if (chunk == 0)
            break;
        ssize_t rd = read(t->fd_out, buf, chunk);
        if (rd > 0) {
            out_append(t, buf, (size_t)rd);
            got += (size_t)rd;
        } else if (rd < 0 && errno == EINTR)
            continue;
        else
            break;
    }
}

int term_send_bytes(TermPane *t, const void *data, size_t n) {
    if (!t->alive || t->fd_in < 0 || !data || n == 0)
        return -1;
    const char *p = (const char *)data;
    size_t off = 0;
    while (off < n) {
        ssize_t wr = write(t->fd_in, p + off, n - off);
        if (wr <= 0)
            return -1;
        off += (size_t)wr;
    }
    return 0;
}

#endif
