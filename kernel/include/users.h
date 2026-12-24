// User accounts (stage 53, User Hop; sched/users.c)
#ifndef PROXIMA_USERS_H
#define PROXIMA_USERS_H
#include <stdint.h>

#define USER_UID_FIRST 1000     // the first account; 0 is root (the kernel's own console)

// The terminal hands every typed character here first: 1 when a password
// prompt took it (never echoed, never logged)
int users_eat_char(char c);
// A password prompt is waiting: the terminal shows no prompt of its own
int users_prompting(void);
// The terminal's commands for accounts (login, logout, useradd, passwd,
// userdel, users, admin): -1 when cmd is none of them, else 1 done, 0 failed
int users_cmd(const char* cmd, const char* arg);
// Accounts exist and nobody is logged in at the console: only login works
int users_locked(void);
// Any account at all (then su is off: an administrator uses admin)
int users_any(void);
// The home folder of uid ("/HOME/name"), its length; 0 for root or no such user
int users_home(uint32_t uid, char* out, int cap);
// Stage 55: who answers an app's question (consent.c): 0 the console is
// locked; else the console's user and the uid its programs run as now
int users_asker(uint32_t* uid, uint32_t* alt);

// Every key typed at the console comes here first (the keyboard and the
// serial console): passwords, account commands, the lock; the rest goes on
// to terminal_on_char
void users_key(char c);

// terminal.c: who the console session is now; the line typed so far; a line
// that users_key took (prompt: show the shell's prompt after it)
void terminal_set_session(uint32_t uid, uint32_t caps, const char* home);
const char* terminal_line(void);
void terminal_line_taken(int prompt);
#endif
