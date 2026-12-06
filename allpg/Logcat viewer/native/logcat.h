#ifndef LOGCAT_H
#define LOGCAT_H

#define _GNU_SOURCE

#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <string.h>
#include <sys/eventfd.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#define LV_BUF_SIZE 0x10000
#define LV_MIN_FREE 0x2000
#define LV_LINE_LIMIT (LV_BUF_SIZE - LV_MIN_FREE)
#define LV_LINE 1
#define LV_TIMEOUT 0
#define LV_ERR_ARGS (-1)
#define LV_ERR_POLL (-2)
#define LV_ERR_EOF (-3)
#define LV_ERR_READ (-4)
#define LV_ERR_STOPPED (-5)
#define LV_OK 0
#define LV_ERR_PIPE (-1)
#define LV_ERR_FORK (-2)
#define LV_ERR_EVENT (-3)

typedef struct {
  int major;
  int minor;
  int patch;
} Version;

Version lv_version(void);
int lv_start(void);
int lv_read_line(char *out, int out_size, int ms);
int lv_stop(void);

#endif
