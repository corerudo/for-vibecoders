#include "logcat.h"

static pid_t child_pid = -1;
static int out_fd = -1;
static int wake_fd = -1;
static size_t p_length = 0;
static size_t p_scanned = 0;
static char pending[LV_BUF_SIZE];

static pthread_mutex_t g_lock = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_state = PTHREAD_MUTEX_INITIALIZER;

Version lv_version(void) {
  Version version = {0, 1, 0};
  return version;
}

int lv_start(void) {
  int r = LV_OK;
  int fds[2];
  int dn;
  int fl;
  int efd;
  pid_t pid;

  pthread_mutex_lock(&g_lock);
  if (child_pid > 0 && out_fd >= 0 && wake_fd >= 0)
    goto out;

  if (pipe2(fds, O_CLOEXEC) != 0) {
    r = LV_ERR_PIPE;
    goto out;
  }

  efd = eventfd(0, EFD_CLOEXEC | EFD_NONBLOCK);
  if (efd < 0) {
    close(fds[0]);
    close(fds[1]);
    r = LV_ERR_EVENT;
    goto out;
  }

  pid = fork();
  if (pid < 0) {
    close(fds[0]);
    close(fds[1]);
    close(efd);
    r = LV_ERR_FORK;
    goto out;
  }

  if (pid == 0) {
    dup2(fds[1], STDOUT_FILENO);
    close(fds[0]);
    close(fds[1]);
    close(efd);

    dn = open("/dev/null", O_RDWR | O_CLOEXEC);
    if (dn >= 0) {
      dup2(dn, STDERR_FILENO);
      dup2(dn, STDIN_FILENO);
      if (dn > STDERR_FILENO)
        close(dn);
    }
    execl("/system/bin/logcat", "logcat", "-v", "threadtime", (char *)NULL);
    _exit(127);
  }

  close(fds[1]);
  fl = fcntl(fds[0], F_GETFL, 0);
  if (fl >= 0)
    fcntl(fds[0], F_SETFL, fl | O_NONBLOCK);

  pthread_mutex_lock(&g_state);
  out_fd = fds[0];
  wake_fd = efd;
  child_pid = pid;
  p_length = 0;
  p_scanned = 0;
  pthread_mutex_unlock(&g_state);

out:
  pthread_mutex_unlock(&g_lock);
  return r;
}

static int emit(char *out, int out_size, size_t line_len, size_t consume) {
  size_t n =
      line_len < (size_t)(out_size - 1) ? line_len : (size_t)(out_size - 1);
  memcpy(out, pending, n);
  out[n] = '\0';
  memmove(pending, pending + consume, p_length - consume);
  p_length -= consume;
  p_scanned = 0;
  return LV_LINE;
}

static int read_line_locked(int fd, int wfd, char *out, int out_size,
                            int timeout_ms) {
  for (;;) {
    /* Scan only bytes not yet scanned for a newline. */
    char *nl = memchr(pending + p_scanned, '\n', p_length - p_scanned);
    if (nl) {
      size_t len = (size_t)(nl - pending);
      return emit(out, out_size, len, len + 1);
    }
    p_scanned = p_length;
    if (p_length >= LV_LINE_LIMIT)
      return emit(out, out_size, p_length, p_length);

    /* fd is non-blocking: try reading first so buffered output
       costs one syscall instead of poll()+read(). */
    ssize_t r = read(fd, pending + p_length, LV_BUF_SIZE - p_length);
    if (r > 0) {
      p_length += (size_t)r;
      continue;
    }
    if (r == 0) {
      if (p_length > 0)
        return emit(out, out_size, p_length, p_length);
      return LV_ERR_EOF;
    }
    if (errno != EAGAIN && errno != EWOULDBLOCK) {
      if (errno == EINTR)
        continue;
      return LV_ERR_READ;
    }

    struct pollfd pfd[2] = {
        {.fd = fd, .events = POLLIN | POLLHUP},
        {.fd = wfd, .events = POLLIN},
    };
    int pr = poll(pfd, 2, timeout_ms);
    if (pr == 0)
      return LV_TIMEOUT;
    if (pr < 0) {
      if (errno == EINTR)
        continue;
      return LV_ERR_POLL;
    }
    if (pfd[1].revents & POLLIN)
      return LV_ERR_STOPPED;
    if (pfd[0].revents & POLLHUP) {
      /* Drain whatever remains, then report EOF on next round. */
      for (;;) {
        r = read(fd, pending + p_length, LV_BUF_SIZE - p_length);
        if (r > 0) {
          p_length += (size_t)r;
          if (p_length < LV_BUF_SIZE)
            continue;
        } else if (r < 0 && errno == EINTR) {
          continue;
        }
        break;
      }
      if (p_length > 0)
        return emit(out, out_size, p_length, p_length);
      return LV_ERR_EOF;
    }
  }
}

int lv_read_line(char *out, int out_size, int ms) {
  int r;
  if (!out || out_size < 2)
    return LV_ERR_ARGS;
  out[0] = '\0';

  pthread_mutex_lock(&g_lock);
  pthread_mutex_lock(&g_state);
  int fd = out_fd, wfd = wake_fd;
  pthread_mutex_unlock(&g_state);

  r = (fd < 0 || wfd < 0) ? LV_ERR_ARGS
                          : read_line_locked(fd, wfd, out, out_size, ms);
  pthread_mutex_unlock(&g_lock);
  return r;
}

static void reap(pid_t pid) {
  int st;
  for (int i = 0; i < 5; i++) {
    pid_t w = waitpid(pid, &st, WNOHANG);
    if (w == pid || (w < 0 && errno != EINTR))
      return;
    struct timespec ts = {0, 10 * 1000 * 1000};
    nanosleep(&ts, NULL);
  }
  kill(pid, SIGKILL);
  while (waitpid(pid, &st, 0) < 0 && errno == EINTR) {
  }
}

int lv_stop(void) {
  pthread_mutex_lock(&g_state);
  if (wake_fd >= 0) {
    uint64_t one = 1;
    (void)!write(wake_fd, &one, sizeof one);
  }
  pthread_mutex_unlock(&g_state);

  pthread_mutex_lock(&g_lock);
  pthread_mutex_lock(&g_state);
  if (child_pid > 0) {
    kill(child_pid, SIGTERM);
    if (out_fd >= 0) {
      close(out_fd);
      out_fd = -1;
    }
    reap(child_pid);
    child_pid = -1;
  } else if (out_fd >= 0) {
    close(out_fd);
    out_fd = -1;
  }
  if (wake_fd >= 0) {
    close(wake_fd);
    wake_fd = -1;
  }
  p_length = 0;
  p_scanned = 0;
  pthread_mutex_unlock(&g_state);
  pthread_mutex_unlock(&g_lock);
  return 0;
}