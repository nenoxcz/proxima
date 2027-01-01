// Stage 72 (Pipe Hop): a program that starts programs. "ptest.exe" runs the
// checks below, starting itself with a word saying what the child does:
//   child-out N   writes N bytes of a known pattern to its stdout, exit code 42
//   child-echo    copies stdin to stdout in capitals until the end, exit code 7
//   child-args    prints its command line
//   child-sleep   sleeps 30 s (the parent stops it)
#include <windows.h>
#include <process.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int fails, checks;
static void check(int ok, const char* what) {
    checks++;
    if (!ok) fails++;
    printf("%s %s\n", ok ? "ok  " : "FAIL", what);
}
static char self[MAX_PATH];

static HANDLE start(const char* args, HANDLE in, HANDLE out, PROCESS_INFORMATION* pi) {
    char cmd[600];
    snprintf(cmd, sizeof cmd, "\"%s\" %s", self, args);
    STARTUPINFOA si;
    memset(&si, 0, sizeof si);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = in ? in : GetStdHandle(STD_INPUT_HANDLE);
    si.hStdOutput = out ? out : GetStdHandle(STD_OUTPUT_HANDLE);
    si.hStdError = GetStdHandle(STD_ERROR_HANDLE);
    if (!CreateProcessA(NULL, cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, pi)) { printf("     (CreateProcess error %lu)\n", (unsigned long)GetLastError()); return NULL; }
    return pi->hProcess;
}

static int child(int argc, char** argv) {
    if (!strcmp(argv[1], "child-out")) {
        long n = atol(argv[2]);
        char buf[1000];
        HANDLE o = GetStdHandle(STD_OUTPUT_HANDLE);
        for (long i = 0; i < n;) {
            int k = n - i < (long)sizeof buf ? (int)(n - i) : (int)sizeof buf;
            for (int j = 0; j < k; j++) buf[j] = (char)('a' + (i + j) % 26);
            DWORD w;
            if (!WriteFile(o, buf, k, &w, NULL) || (int)w != k) return 3;
            i += k;
        }
        return 42;
    }
    if (!strcmp(argv[1], "child-echo")) {
        int c;
        while ((c = getchar()) != EOF) putchar(c >= 'a' && c <= 'z' ? c - 32 : c);
        fflush(stdout);
        return 7;
    }
    if (!strcmp(argv[1], "child-args")) {
        printf("[%s]", GetCommandLineA());
        for (int i = 2; i < argc; i++) printf("<%s>", argv[i]);
        printf("\n");
        return 0;
    }
    if (!strcmp(argv[1], "child-sleep")) { Sleep(30000); return 0; }
    return 99;
}

int main(int argc, char** argv) {
    if (argc > 1 && !strncmp(argv[1], "child-", 6)) return child(argc, argv);
    GetModuleFileNameA(NULL, self, sizeof self);
    DWORD t0 = GetTickCount();

    // 1. a child's stdout through a pipe: 1 MB, in order, then its exit code
    HANDLE r, w;
    check(CreatePipe(&r, &w, NULL, 0), "CreatePipe");
    PROCESS_INFORMATION pi;
    HANDLE p = start("child-out 1048576", NULL, w, &pi);
    check(p != NULL, "CreateProcess with a pipe for stdout");
    CloseHandle(w);
    long got = 0, bad = 0;
    char buf[4096];
    DWORD n;
    while (ReadFile(r, buf, sizeof buf, &n, NULL) && n) {
        for (DWORD j = 0; j < n; j++) if (buf[j] != (char)('a' + (got + j) % 26)) bad++;
        got += n;
    }
    DWORD err = GetLastError();
    check(got == 1048576 && !bad, "1 MB read back in order");
    check(err == ERROR_BROKEN_PIPE, "the end of the pipe is ERROR_BROKEN_PIPE");
    check(WaitForSingleObject(p, 10000) == WAIT_OBJECT_0, "WaitForSingleObject on the child");
    DWORD code = 0;
    GetExitCodeProcess(p, &code);
    check(code == 42, "exit code 42");
    CloseHandle(pi.hThread); CloseHandle(p); CloseHandle(r);
    DWORD t1 = GetTickCount();
    printf("     1 MB through the pipe and back in %lu ms\n", (unsigned long)(t1 - t0));

    // 2. both ends: text in, capitals out
    HANDLE r1, w1, r2, w2;
    CreatePipe(&r1, &w1, NULL, 0);
    CreatePipe(&r2, &w2, NULL, 0);
    p = start("child-echo", r1, w2, &pi);
    check(p != NULL, "CreateProcess with pipes for stdin and stdout");
    CloseHandle(r1); CloseHandle(w2);
    const char* msg = "hello from the parent\nsecond line\n";
    DWORD wr;
    WriteFile(w1, msg, (DWORD)strlen(msg), &wr, NULL);
    CloseHandle(w1);
    char out[256] = { 0 };
    DWORD total = 0;
    while (total < sizeof out - 1 && ReadFile(r2, out + total, sizeof out - 1 - total, &n, NULL) && n) total += n;
    // (the child's C library writes text mode: \r\n, as on Windows)
    char* q = out;
    for (char* s2 = out; *s2; s2++) if (*s2 != '\r') *q++ = *s2;
    *q = 0;
    check(!strcmp(out, "HELLO FROM THE PARENT\nSECOND LINE\n"), "stdin to stdout through two pipes");
    if (strcmp(out, "HELLO FROM THE PARENT\nSECOND LINE\n")) printf("     (got \"%s\")\n", out);
    WaitForSingleObject(p, 10000);
    GetExitCodeProcess(p, &code);
    check(code == 7, "exit code 7");
    CloseHandle(pi.hThread); CloseHandle(p); CloseHandle(r2);

    // 3. the command line reaches the child
    CreatePipe(&r, &w, NULL, 0);
    p = start("child-args one \"two words\" three", NULL, w, &pi);
    CloseHandle(w);
    memset(out, 0, sizeof out);
    total = 0;
    while (total < sizeof out - 1 && ReadFile(r, out + total, sizeof out - 1 - total, &n, NULL) && n) total += n;
    check(strstr(out, "<one><two words><three>") != NULL, "arguments reach the child");
    WaitForSingleObject(p, 10000);
    CloseHandle(pi.hThread); CloseHandle(p); CloseHandle(r);

    // 4. a child that doesn't end is stopped
    p = start("child-sleep", NULL, NULL, &pi);
    check(WaitForSingleObject(p, 200) == WAIT_TIMEOUT, "WaitForSingleObject times out on a running child");
    GetExitCodeProcess(p, &code);
    check(code == STILL_ACTIVE, "STILL_ACTIVE while it runs");
    check(TerminateProcess(p, 5), "TerminateProcess");
    check(WaitForSingleObject(p, 5000) == WAIT_OBJECT_0, "it ended");
    CloseHandle(pi.hThread); CloseHandle(p);

    // 5. the C library's ways
    char cmd[600];
    snprintf(cmd, sizeof cmd, "\"%s\" child-out 100", self);
    FILE* f = _popen(cmd, "r");
    check(f != NULL, "_popen");
    int k = 0;
    if (f) { while (fgetc(f) != EOF) k++; }
    int pc = f ? _pclose(f) : -1;
    check(k == 100 && pc == 42, "_popen read 100 bytes, _pclose gives 42");
    check(system(cmd) == 42, "system() gives the exit code");
    const char* av[] = { self, "child-out", "5", NULL };
    check(_spawnv(_P_WAIT, self, av) == 42, "_spawnv(_P_WAIT)");
    check(system("no-such-program.exe") == -1, "a missing program fails");

    printf("PTEST done, failures %d of %d\n", fails, checks);
    return fails;
}
