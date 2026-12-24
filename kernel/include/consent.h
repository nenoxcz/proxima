// Ask Hop (stage 55): an app asks the person at the console before it gets
// the network, a device or a folder outside its own (sched/consent.c)
#ifndef PROXIMA_CONSENT_H
#define PROXIMA_CONSENT_H
#include <stdint.h>

struct process;
struct appid;

// What is asked for (SYS_ASK's first argument, handle.h)
#define ASK_NET   1     // the network (an app entitled to it asks first)
#define ASK_DIR   2     // a folder outside its own: a folder handle
#define ASK_DEV   3     // a device: keys, pointer or screen

// A decision kept for later: 1 always yes, -1 always no, 0 none (ask)
int consent_lookup(uint32_t uid, const struct appid* a, int kind, const char* path, uint32_t arg);
// Ask now (the caller is the program, in its system call): 1 yes, 0 no. A
// kept decision answers at once; nobody to ask (locked console, another
// user's program, no answer in 60 s) is a no.
int consent_ask(struct process* g, const struct appid* a, int kind, const char* path, uint32_t arg);

// The keys: every typed key comes here first while a question is up
extern volatile uint32_t consent_asking;
int consent_key(char c);                 // 1 when the question took the key

// The console's `consent` command (list, forget N, forget all)
void consent_cmd(const char* arg);
// A user is gone: their decisions go too (uids are given out again)
void consent_forget_uid(uint32_t uid);
#endif
