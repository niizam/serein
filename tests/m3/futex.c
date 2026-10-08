// M3 test: futexes through the raw syscall. WAIT value mismatch and timeout,
// WAKE counts, REQUEUE and CMP_REQUEUE, WAIT_BITSET/WAKE_BITSET, WAKE_OP,
// private and shared variants, PI mutexes and robust mutexes through
// pthreads. Output is deterministic.

#define _GNU_SOURCE
#include <errno.h>
#include <linux/futex.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/syscall.h>
#include <time.h>
#include <unistd.h>

static long Futex(atomic_int* uaddr, int op, int val, const struct timespec* timeout,
                  atomic_int* uaddr2, int val3) {
  return syscall(SYS_futex, uaddr, op, val, timeout, uaddr2, val3);
}

// Wait as a waiter thread: blocks on *word while it's 0, counts wake-ups.
static atomic_int word, word2, waiting, woken;

static void* Waiter(void* arg) {
  int op = (int)(intptr_t)arg;
  atomic_fetch_add(&waiting, 1);
  while (atomic_load(&word) == 0) {
    long rc = op == FUTEX_WAIT_BITSET ? Futex(&word, FUTEX_WAIT_BITSET, 0, NULL, NULL, 0x2)
                                      : Futex(&word, FUTEX_WAIT, 0, NULL, NULL, 0);
    if (rc == 0) {
      atomic_fetch_add(&woken, 1);
      break;
    }
  }
  return NULL;
}

static void StartWaiters(pthread_t* t, int n, int op) {
  atomic_store(&word, 0);
  atomic_store(&waiting, 0);
  atomic_store(&woken, 0);
  for (int i = 0; i < n; i++) pthread_create(&t[i], NULL, Waiter, (void*)(intptr_t)op);
  while (atomic_load(&waiting) < n) usleep(1000);
  usleep(50 * 1000);  // let them reach FUTEX_WAIT
}

static void Release(pthread_t* t, int n) {
  atomic_store(&word, 1);
  Futex(&word, FUTEX_WAKE, n, NULL, NULL, 0);
  Futex(&word2, FUTEX_WAKE, n, NULL, NULL, 0);
  for (int i = 0; i < n; i++) pthread_join(t[i], NULL);
}

static void TestBasics(void) {
  atomic_int w = 5;
  long mismatch = Futex(&w, FUTEX_WAIT_PRIVATE, 4, NULL, NULL, 0);
  int eagain = errno == EAGAIN;
  struct timespec ts = {.tv_sec = 0, .tv_nsec = 20 * 1000 * 1000};
  long timed = Futex(&w, FUTEX_WAIT_PRIVATE, 5, &ts, NULL, 0);
  int etimedout = errno == ETIMEDOUT;
  long none = Futex(&w, FUTEX_WAKE_PRIVATE, 1, NULL, NULL, 0);
  printf("basics: mismatch=%ld eagain=%d timed=%ld etimedout=%d wake_none=%ld\n", mismatch, eagain,
         timed, etimedout, none);

  // Absolute timeout with CLOCK_REALTIME via WAIT_BITSET.
  struct timespec abs;
  clock_gettime(CLOCK_REALTIME, &abs);
  abs.tv_nsec += 20 * 1000 * 1000;
  if (abs.tv_nsec >= 1000000000) {
    abs.tv_sec++;
    abs.tv_nsec -= 1000000000;
  }
  long abs_rc = Futex(&w, FUTEX_WAIT_BITSET | FUTEX_CLOCK_REALTIME, 5, &abs, NULL, FUTEX_BITSET_MATCH_ANY);
  printf("basics: abs_timeout=%ld etimedout=%d\n", abs_rc, errno == ETIMEDOUT);
}

static void TestWake(void) {
  pthread_t t[4];
  StartWaiters(t, 4, FUTEX_WAIT);
  long n1 = Futex(&word, FUTEX_WAKE, 1, NULL, NULL, 0);
  usleep(50 * 1000);
  int after_one = atomic_load(&woken);
  long rest = Futex(&word, FUTEX_WAKE, 100, NULL, NULL, 0);
  usleep(50 * 1000);
  printf("wake: first=%ld woken_after_first=%d rest=%ld woken=%d\n", n1, after_one, rest,
         atomic_load(&woken));
  Release(t, 4);
}

static void TestRequeue(void) {
  pthread_t t[4];
  StartWaiters(t, 4, FUTEX_WAIT);
  // Wake 1, move up to 2 to word2.
  long r = Futex(&word, FUTEX_REQUEUE, 1, (const struct timespec*)(uintptr_t)2, &word2, 0);
  usleep(50 * 1000);
  long on_word2 = Futex(&word2, FUTEX_WAKE, 100, NULL, NULL, 0);
  // CMP_REQUEUE with a wrong expected value fails with EAGAIN.
  long cmp = Futex(&word, FUTEX_CMP_REQUEUE, 0, (const struct timespec*)(uintptr_t)1, &word2, 99);
  int eagain = errno == EAGAIN;
  long last = Futex(&word, FUTEX_WAKE, 100, NULL, NULL, 0);
  usleep(50 * 1000);
  printf("requeue: woken_plus_moved=%ld woken_on_word2=%ld cmp_mismatch=%ld eagain=%d rest=%ld woken=%d\n",
         r, on_word2, cmp, eagain, last, atomic_load(&woken));
  Release(t, 4);
}

static void TestBitset(void) {
  pthread_t t[2];
  StartWaiters(t, 2, FUTEX_WAIT_BITSET);  // waiting with bitset 0x2
  long miss = Futex(&word, FUTEX_WAKE_BITSET, 100, NULL, NULL, 0x1);
  long hit = Futex(&word, FUTEX_WAKE_BITSET, 100, NULL, NULL, 0x2);
  usleep(50 * 1000);
  printf("bitset: wrong_mask=%ld right_mask=%ld woken=%d\n", miss, hit, atomic_load(&woken));
  Release(t, 2);
}

static void TestWakeOp(void) {
  pthread_t t[2];
  StartWaiters(t, 2, FUTEX_WAIT);
  atomic_store(&word2, 10);
  // *word2 += 5; wake 1 on word; if old *word2 == 10, wake 1 on word2 too.
  int op = FUTEX_OP(FUTEX_OP_ADD, 5, FUTEX_OP_CMP_EQ, 10);
  long r = Futex(&word, FUTEX_WAKE_OP, 1, (const struct timespec*)(uintptr_t)1, &word2, op);
  usleep(50 * 1000);
  printf("wake_op: woken=%ld word2=%d\n", r, atomic_load(&word2));
  Release(t, 2);
  atomic_store(&word2, 0);
}

static pthread_mutex_t pi_mutex;
static long pi_counter;

static void* PiWorker(void* arg) {
  (void)arg;
  for (int i = 0; i < 2000; i++) {
    pthread_mutex_lock(&pi_mutex);
    pi_counter++;
    pthread_mutex_unlock(&pi_mutex);
  }
  return NULL;
}

static void TestPi(void) {
  pthread_mutexattr_t attr;
  pthread_mutexattr_init(&attr);
  int rc = pthread_mutexattr_setprotocol(&attr, PTHREAD_PRIO_INHERIT);
  pthread_mutex_init(&pi_mutex, &attr);
  // The PI futex word holds the owner's tid.
  pthread_mutex_lock(&pi_mutex);
  int owner_is_me = (pi_mutex.__data.__lock & FUTEX_TID_MASK) == (int)syscall(SYS_gettid);
  pthread_mutex_unlock(&pi_mutex);
  pthread_t t[4];
  for (int i = 0; i < 4; i++) pthread_create(&t[i], NULL, PiWorker, NULL);
  for (int i = 0; i < 4; i++) pthread_join(t[i], NULL);
  printf("pi: setprotocol=%d owner_is_me=%d counter=%ld\n", rc, owner_is_me, pi_counter);
}

static pthread_mutex_t robust_mutex;

static void* RobustOwner(void* arg) {
  (void)arg;
  pthread_mutex_lock(&robust_mutex);
  return NULL;  // exits holding the lock
}

static void TestRobust(void) {
  pthread_mutexattr_t attr;
  pthread_mutexattr_init(&attr);
  pthread_mutexattr_setrobust(&attr, PTHREAD_MUTEX_ROBUST);
  pthread_mutex_init(&robust_mutex, &attr);
  pthread_t t;
  pthread_create(&t, NULL, RobustOwner, NULL);
  pthread_join(t, NULL);
  int rc = pthread_mutex_lock(&robust_mutex);
  int consistent = pthread_mutex_consistent(&robust_mutex);
  pthread_mutex_unlock(&robust_mutex);
  int again = pthread_mutex_lock(&robust_mutex);
  pthread_mutex_unlock(&robust_mutex);
  printf("robust: lock=%s consistent=%d relock=%d\n", rc == EOWNERDEAD ? "EOWNERDEAD" : "other",
         consistent, again);
}

static const struct {
  const char* name;
  void (*fn)(void);
} kSections[] = {
    {"basics", TestBasics}, {"wake", TestWake}, {"requeue", TestRequeue}, {"bitset", TestBitset},
    {"wake_op", TestWakeOp}, {"pi", TestPi},    {"robust", TestRobust},
};

// Runs every section, or only those named on the command line.
int main(int argc, char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  for (size_t i = 0; i < sizeof(kSections) / sizeof(kSections[0]); i++) {
    int selected = argc == 1;
    for (int a = 1; a < argc; a++) {
      selected |= strcmp(argv[a], kSections[i].name) == 0;
    }
    if (selected) kSections[i].fn();
  }
  return 42;
}
