/* Messages between the sensor processes and crop_guard (Mechanism E).
 *
 * One text line per message, '\n'-terminated, over pipes. Times are
 * CLOCK_MONOTONIC nanoseconds, which is system-wide, so a child's timestamps
 * compare directly with the parent's.
 *
 * child -> parent (stdout):
 *   hello <sensor> pid=<n>
 *   ev <motion_start|motion_end|distance> t=<ns> lat=<ns|-1> [cm=<f> ok=<0|1>]
 *   hb t=<ns> events=<n>
 *   err <reason> <free text>          (just before a deliberate exit)
 * parent -> child (stdin):
 *   range on | range off              (HC-SR04 process only)
 * EOF on stdin means the parent is gone: the child exits. */
#ifndef IPC_H
#define IPC_H

#include "event.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#define IPC_LINE_MAX 256

typedef enum { IPC_BAD = 0, IPC_HELLO, IPC_EVENT, IPC_HEARTBEAT, IPC_ERR, IPC_RANGE } ipc_type;

typedef struct {
    ipc_type     type;
    char         sensor[16]; /* hello */
    long         pid;        /* hello */
    event_record ev;         /* event: t_mono_ns, kind, distance_cm, echo_ok, latency_ns */
    uint64_t     t_ns;       /* heartbeat */
    uint64_t     events;     /* heartbeat */
    char         reason[32]; /* err */
    char         text[160];  /* err */
    bool         range_on;   /* range */
} ipc_msg;

/* Each returns the line length (with '\n'), or -1 if it does not fit. */
int ipc_format_hello(char *dst, size_t n, const char *sensor, long pid);
int ipc_format_event(char *dst, size_t n, const event_record *r); /* not EV_THREAT */
int ipc_format_heartbeat(char *dst, size_t n, uint64_t t_ns, uint64_t events);
int ipc_format_err(char *dst, size_t n, const char *reason, const char *text);
int ipc_format_range(char *dst, size_t n, bool on);

/* Parses one line (with or without its '\n'). Returns m->type; IPC_BAD for
 * anything malformed (unknown word, missing or non-numeric field). */
ipc_type ipc_parse(const char *line, ipc_msg *m);

/* Line assembly from a non-blocking fd: append what read() returned, then
 * take complete lines. A line longer than IPC_LINE_MAX is dropped (and
 * counted) rather than split. */
typedef struct {
    char     buf[IPC_LINE_MAX * 4];
    size_t   len;
    size_t   cur;        /* length of the incomplete last line */
    bool     discarding;
    uint64_t dropped;
} ipc_reader;

void ipc_reader_init(ipc_reader *r);
void ipc_reader_feed(ipc_reader *r, const char *data, size_t n);
/* Copies the next complete line (without '\n') into out; returns true, or
 * false if none is complete yet. */
bool ipc_reader_next(ipc_reader *r, char *out, size_t cap);

#endif
