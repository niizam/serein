// M3 test: guest signals. Handlers with and without SA_SIGINFO, sa_mask and
// SA_NODEFER, SA_RESETHAND, blocking and sigpending, sigaltstack, signals to
// other threads, EINTR from a blocking syscall, POSIX timers (sigevent),
// siglongjmp out of a handler, and register state handed to and taken back
// from a handler's ucontext. Output is deterministic.

#define _GNU_SOURCE
#include <errno.h>
#include <pthread.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <sys/time.h>
#include <time.h>
#include <ucontext.h>
#include <unistd.h>

static volatile sig_atomic_t hits;
static volatile int last_signo, last_code, last_value;
static volatile int blocked_in_handler;

static void Handler(int sig) {
  hits++;
  last_signo = sig;
}

static void InfoHandler(int sig, siginfo_t* info, void* uc) {
  hits++;
  last_signo = sig;
  last_code = info->si_code;
  last_value = info->si_value.sival_int;
  sigset_t cur;
  sigprocmask(SIG_BLOCK, NULL, &cur);
  blocked_in_handler = (sigismember(&cur, SIGUSR1) ? 1 : 0) | (sigismember(&cur, SIGUSR2) ? 2 : 0);
  (void)uc;
}

static void Install(int sig, void (*h)(int), int flags) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_handler = h;
  sa.sa_flags = flags;
  sigaction(sig, &sa, NULL);
}

static void InstallInfo(int sig, int flags, int mask_sig) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = InfoHandler;
  sa.sa_flags = SA_SIGINFO | flags;
  sigemptyset(&sa.sa_mask);
  if (mask_sig) sigaddset(&sa.sa_mask, mask_sig);
  sigaction(sig, &sa, NULL);
}

static void TestBasic(void) {
  hits = 0;
  Install(SIGUSR1, Handler, 0);
  raise(SIGUSR1);
  printf("basic: hits=%d signo=%d\n", (int)hits, (int)last_signo);

  struct sigaction old;
  sigaction(SIGUSR1, NULL, &old);
  printf("basic: query handler_is_ours=%d\n", old.sa_handler == Handler);
}

static void TestSiginfoAndMask(void) {
  hits = 0;
  InstallInfo(SIGUSR1, 0, SIGUSR2);
  raise(SIGUSR1);
  printf("siginfo: hits=%d signo=%d code_is_tkill=%d blocked_in_handler=%d\n", (int)hits,
         (int)last_signo, last_code == SI_TKILL, (int)blocked_in_handler);

  InstallInfo(SIGUSR1, SA_NODEFER, 0);
  raise(SIGUSR1);
  printf("nodefer: blocked_in_handler=%d\n", (int)blocked_in_handler);

  sigqueue(getpid(), SIGUSR1, (union sigval){.sival_int = 1234});
  printf("sigqueue: code_is_queue=%d value=%d\n", last_code == SI_QUEUE, (int)last_value);
}

static void TestResethand(void) {
  hits = 0;
  Install(SIGUSR2, Handler, SA_RESETHAND);
  raise(SIGUSR2);
  struct sigaction old;
  sigaction(SIGUSR2, NULL, &old);
  printf("resethand: hits=%d now_default=%d\n", (int)hits, old.sa_handler == SIG_DFL);
}

static void TestBlockPending(void) {
  hits = 0;
  Install(SIGUSR1, Handler, 0);
  sigset_t set, old, pending;
  sigemptyset(&set);
  sigaddset(&set, SIGUSR1);
  sigprocmask(SIG_BLOCK, &set, &old);
  raise(SIGUSR1);
  raise(SIGUSR1);  // standard signals don't queue
  sigpending(&pending);
  int before = hits;
  sigprocmask(SIG_SETMASK, &old, NULL);
  printf("pending: is_pending=%d hits_before=%d hits_after=%d\n", sigismember(&pending, SIGUSR1),
         before, (int)hits);
}

static char altstack[64 * 1024];
static volatile int on_altstack;

static void AltHandler(int sig) {
  (void)sig;
  char local;
  on_altstack = &local >= altstack && &local < altstack + sizeof(altstack);
  stack_t ss;
  sigaltstack(NULL, &ss);
  on_altstack |= (ss.ss_flags & SS_ONSTACK) ? 2 : 0;
}

static void TestAltstack(void) {
  stack_t ss = {.ss_sp = altstack, .ss_size = sizeof(altstack), .ss_flags = 0};
  int rc = sigaltstack(&ss, NULL);
  stack_t small = {.ss_sp = altstack, .ss_size = 1024, .ss_flags = 0};
  int rc_small = sigaltstack(&small, NULL);
  int err_small = errno;
  Install(SIGUSR2, AltHandler, SA_ONSTACK);
  raise(SIGUSR2);
  stack_t cur;
  sigaltstack(NULL, &cur);
  printf("altstack: rc=%d small_rc=%d small_enomem=%d on_altstack=%d flags_after=%d\n", rc,
         rc_small, err_small == ENOMEM, (int)on_altstack, cur.ss_flags);
  ss.ss_flags = SS_DISABLE;
  sigaltstack(&ss, NULL);
}

static volatile pid_t handler_tid;

static void TidHandler(int sig) {
  (void)sig;
  handler_tid = (pid_t)syscall(SYS_gettid);
}

static pid_t worker_tid;
static volatile int worker_go;

static void* Worker(void* arg) {
  (void)arg;
  worker_tid = (pid_t)syscall(SYS_gettid);
  sigset_t set;
  sigemptyset(&set);
  sigaddset(&set, SIGUSR1);
  pthread_sigmask(SIG_UNBLOCK, &set, NULL);
  while (!worker_go) usleep(1000);
  return NULL;
}

static void TestThreadSignal(void) {
  Install(SIGUSR1, TidHandler, 0);
  pthread_t t;
  pthread_create(&t, NULL, Worker, NULL);
  while (!worker_tid) usleep(1000);
  handler_tid = 0;
  pthread_kill(t, SIGUSR1);
  for (int i = 0; i < 2000 && !handler_tid; i++) usleep(1000);
  int ran_in_worker = handler_tid == worker_tid;
  worker_go = 1;
  pthread_join(t, NULL);
  printf("thread: handler_ran_in_target=%d\n", ran_in_worker);
}

static void TestEintr(void) {
  Install(SIGALRM, Handler, 0);  // no SA_RESTART
  hits = 0;
  struct itimerval it = {.it_value = {.tv_usec = 20000}};
  setitimer(ITIMER_REAL, &it, NULL);
  int fds[2];
  if (pipe(fds) != 0) return;
  char c;
  ssize_t n = read(fds[0], &c, 1);  // blocks until SIGALRM
  int err = errno;
  printf("eintr: read=%zd eintr=%d hits=%d\n", n, err == EINTR, (int)hits);

  Install(SIGALRM, Handler, SA_RESTART);
  setitimer(ITIMER_REAL, &it, NULL);
  struct timespec ts = {.tv_sec = 0, .tv_nsec = 100 * 1000 * 1000};
  int rc = nanosleep(&ts, &ts);  // nanosleep is never restarted
  printf("eintr: nanosleep=%d eintr=%d\n", rc, errno == EINTR);
  close(fds[0]);
  close(fds[1]);
}

static void TestTimer(void) {
  hits = 0;
  last_value = 0;
  InstallInfo(SIGRTMIN, 0, 0);
  struct sigevent sev;
  memset(&sev, 0, sizeof(sev));
  sev.sigev_notify = SIGEV_SIGNAL;
  sev.sigev_signo = SIGRTMIN;
  sev.sigev_value.sival_int = 77;
  timer_t timer;
  int rc = timer_create(CLOCK_MONOTONIC, &sev, &timer);
  struct itimerspec its = {.it_value = {.tv_nsec = 10 * 1000 * 1000}};
  timer_settime(timer, 0, &its, NULL);
  for (int i = 0; i < 2000 && !hits; i++) usleep(1000);
  timer_delete(timer);
  printf("timer: rc=%d hits=%d signo_is_rtmin=%d code_is_timer=%d value=%d\n", rc, (int)hits,
         last_signo == SIGRTMIN, last_code == SI_TIMER, (int)last_value);
}

static sigjmp_buf jump_buf;

static void JumpHandler(int sig) {
  siglongjmp(jump_buf, sig);
}

static void TestSiglongjmp(void) {
  Install(SIGUSR2, JumpHandler, 0);
  int r = sigsetjmp(jump_buf, 1);
  if (r == 0) {
    raise(SIGUSR2);
    printf("siglongjmp: not taken\n");
    return;
  }
  sigset_t cur;
  sigprocmask(SIG_BLOCK, NULL, &cur);
  printf("siglongjmp: returned=%d usr2_unblocked=%d\n", r, !sigismember(&cur, SIGUSR2));
}

// The handler sees the interrupted thread's registers and can change them.
// x19-x28 are callee-saved, so the compiler keeps them across raise().
static volatile uint64_t seen_x19;
static volatile int has_fpsimd;

static void ContextHandler(int sig, siginfo_t* info, void* p) {
  (void)sig;
  (void)info;
  ucontext_t* uc = (ucontext_t*)p;
  seen_x19 = uc->uc_mcontext.regs[19];
  struct _aarch64_ctx* head = (struct _aarch64_ctx*)uc->uc_mcontext.__reserved;
  has_fpsimd = head->magic == FPSIMD_MAGIC && head->size == sizeof(struct fpsimd_context);
  uc->uc_mcontext.regs[19] = 0x1234;
}

static void TestContext(void) {
  struct sigaction sa;
  memset(&sa, 0, sizeof(sa));
  sa.sa_sigaction = ContextHandler;
  sa.sa_flags = SA_SIGINFO;
  sigaction(SIGUSR1, &sa, NULL);
  register uint64_t x19 asm("x19") = 0xabcdef;
  asm volatile(
      "mov x0, %[pid]\n"
      "mov x1, %[tid]\n"
      "mov x2, %[sig]\n"
      "mov x8, %[nr]\n"
      "svc #0\n"
      : "+r"(x19)
      : [pid] "r"((uint64_t)getpid()), [tid] "r"((uint64_t)syscall(SYS_gettid)),
        [sig] "r"((uint64_t)SIGUSR1), [nr] "i"(SYS_tgkill)
      : "x0", "x1", "x2", "x8", "memory");
  printf("context: seen_x19=0x%llx after=0x%llx fpsimd=%d\n", (unsigned long long)seen_x19,
         (unsigned long long)x19, (int)has_fpsimd);
}

int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
  TestBasic();
  TestSiginfoAndMask();
  TestResethand();
  TestBlockPending();
  TestAltstack();
  TestThreadSignal();
  TestEintr();
  TestTimer();
  TestSiglongjmp();
  TestContext();
  return 42;
}
