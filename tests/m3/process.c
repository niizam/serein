// M3 test: processes. fork/wait variants, exit status and signals, SIGCHLD,
// vfork, fork from a secondary thread, execve and posix_spawn (the new image
// is an aarch64 program, run through binfmt_misc), pipes between processes,
// prctl names, exit_group from a thread. Output is deterministic.

#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/prctl.h>
#include <sys/resource.h>
#include <sys/syscall.h>
#include <sys/wait.h>
#include <unistd.h>

extern char** environ;
static const char* self;

static volatile int chld_hits, chld_code, chld_status;
static volatile pid_t chld_pid;

static void ChldHandler(int sig, siginfo_t* info, void* uc) {
  (void)sig;
  (void)uc;
  chld_hits++;
  chld_code = info->si_code;
  chld_pid = info->si_pid;
  chld_status = info->si_status;
}

static void TestFork(void) {
  pid_t parent = getpid();
  int fds[2];
  if (pipe(fds) != 0) return;
  pid_t pid = fork();
  if (pid == 0) {
    close(fds[0]);
    char msg[64];
    int n = snprintf(msg, sizeof(msg), "ppid_ok=%d", getppid() == parent);
    if (write(fds[1], msg, n) != n) _exit(1);
    _exit(3);
  }
  close(fds[1]);
  char buf[64] = {0};
  ssize_t n = read(fds[0], buf, sizeof(buf) - 1);
  close(fds[0]);
  int status;
  pid_t w = waitpid(pid, &status, 0);
  printf("fork: child_says=%.*s waited=%d exited=%d code=%d\n", (int)n, buf, w == pid,
         WIFEXITED(status), WEXITSTATUS(status));

  // wait4 with rusage, waitid with siginfo.
  pid = fork();
  if (pid == 0) _exit(4);
  struct rusage ru;
  w = wait4(pid, &status, 0, &ru);
  pid = fork();
  if (pid == 0) _exit(5);
  siginfo_t si;
  memset(&si, 0, sizeof(si));
  int rc = waitid(P_PID, pid, &si, WEXITED);
  printf("wait: wait4_code=%d waitid_rc=%d cld_exited=%d si_status=%d si_pid_ok=%d\n",
         WEXITSTATUS(status), rc, si.si_code == CLD_EXITED, si.si_status, si.si_pid == pid);

  // Killed by a signal.
  pid = fork();
  if (pid == 0) {
    pause();
    _exit(0);
  }
  kill(pid, SIGTERM);
  waitpid(pid, &status, 0);
  printf("kill: signaled=%d sig=%d\n", WIFSIGNALED(status), WTERMSIG(status));
}

static void TestSigchld(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = ChldHandler;
  sa.sa_flags = SA_SIGINFO | SA_RESTART;
  sigaction(SIGCHLD, &sa, NULL);
  pid_t pid = fork();
  if (pid == 0) _exit(6);
  int status;
  waitpid(pid, &status, 0);
  for (int i = 0; i < 1000 && !chld_hits; i++) usleep(1000);
  printf("sigchld: hits=%d cld_exited=%d pid_ok=%d status=%d\n", (int)chld_hits,
         chld_code == CLD_EXITED, chld_pid == pid, (int)chld_status);
  signal(SIGCHLD, SIG_DFL);
}

static void TestVfork(void) {
  volatile int marker = 1;
  pid_t pid = vfork();
  if (pid == 0) {
    marker = 2;  // shared memory until _exit (allowed for this test)
    _exit(7);
  }
  int status;
  waitpid(pid, &status, 0);
  printf("vfork: code=%d parent_sees_child_write=%d\n", WEXITSTATUS(status), marker == 2);
}

static int fork_result_pipe[2];

static void* ForkingThread(void* arg) {
  (void)arg;
  // Let the main thread settle in its blocking read first. A fork while
  // another thread is inside the emulator can deadlock the child (see
  // docs/arm64-port.md section 8); this test is about the child's state.
  usleep(100 * 1000);
  pid_t pid = fork();
  if (pid == 0) {
    // Only this thread exists in the child.
    _exit(getpid() == (pid_t)syscall(SYS_gettid) ? 8 : 9);
  }
  int status;
  waitpid(pid, &status, 0);
  char code = (char)WEXITSTATUS(status);
  if (write(fork_result_pipe[1], &code, 1) != 1) return NULL;
  return NULL;
}

static void TestForkFromThread(void) {
  if (pipe(fork_result_pipe) != 0) return;
  pthread_t t;
  pthread_create(&t, NULL, ForkingThread, NULL);
  char code = 0;
  if (read(fork_result_pipe[0], &code, 1) != 1) return;
  pthread_join(t, NULL);
  close(fork_result_pipe[0]);
  close(fork_result_pipe[1]);
  printf("thread_fork: child_is_single_thread=%d\n", code == 8);
}

static void TestExec(void) {
  pid_t pid = fork();
  if (pid == 0) {
    char* args[] = {(char*)self, (char*)"exec-child", (char*)"x", NULL};
    execve(self, args, environ);
    _exit(127);
  }
  int status;
  waitpid(pid, &status, 0);
  printf("execve: code=%d\n", WEXITSTATUS(status));

  char* args[] = {(char*)self, (char*)"exec-child", (char*)"yy", NULL};
  pid_t spawned;
  int rc = posix_spawn(&spawned, self, NULL, NULL, args, environ);
  waitpid(spawned, &status, 0);
  printf("posix_spawn: rc=%d code=%d\n", rc, WEXITSTATUS(status));

  int missing = posix_spawn(&spawned, "/nonexistent/m3", NULL, NULL, args, environ);
  printf("posix_spawn: missing=%s\n", missing == ENOENT ? "ENOENT" : "other");
}

static void TestPrctl(void) {
  prctl(PR_SET_NAME, "m3-proc", 0, 0, 0);
  char name[17] = {0};
  prctl(PR_GET_NAME, name, 0, 0, 0);
  char comm[32] = {0};
  FILE* f = fopen("/proc/self/comm", "r");
  if (f && fgets(comm, sizeof(comm), f)) comm[strcspn(comm, "\n")] = 0;
  if (f) fclose(f);
  printf("prctl: name=%s comm=%s main_tid_is_pid=%d\n", name, comm, getpid() == (pid_t)syscall(SYS_gettid));
}

static void* ExitGroupThread(void* arg) {
  (void)arg;
  syscall(SYS_exit_group, 10);
  return NULL;
}

static void TestExitGroup(void) {
  pid_t pid = fork();
  if (pid == 0) {
    pthread_t t;
    pthread_create(&t, NULL, ExitGroupThread, NULL);
    for (;;) pause();
  }
  int status;
  waitpid(pid, &status, 0);
  printf("exit_group: from_thread_code=%d\n", WEXITSTATUS(status));
}

static const struct {
  const char* name;
  void (*fn)(void);
} kSections[] = {
    {"fork", TestFork},  {"sigchld", TestSigchld}, {"vfork", TestVfork},
    {"thread_fork", TestForkFromThread}, {"exec", TestExec}, {"prctl", TestPrctl},
    {"exit_group", TestExitGroup},
};

// Runs every section, or only those named on the command line.
int main(int argc, char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  self = argv[0];
  if (argc == 3 && strcmp(argv[1], "exec-child") == 0) {
    return 20 + (int)strlen(argv[2]);  // the exec'd image: exit code from argv
  }
  for (size_t i = 0; i < sizeof(kSections) / sizeof(kSections[0]); i++) {
    int selected = argc == 1;
    for (int a = 1; a < argc; a++) {
      selected |= strcmp(argv[a], kSections[i].name) == 0;
    }
    if (selected) kSections[i].fn();
  }
  return 42;
}
