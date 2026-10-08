// M3 smoke test: guest threads. pthread_create/join (clone, CLONE_SETTLS,
// CLONE_CHILD_CLEARTID + futex wake), per-thread TLS through TPIDR_EL0,
// mutex and condition variable contention (futex), atomics across threads,
// thread return values and pthread_exit. Output is deterministic.

#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>
#include <sys/syscall.h>

#define kThreads 8
#define kIters 2000

static __thread int tls_value = -1;
static __thread char tls_buf[32];

static pthread_mutex_t mutex = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t cond = PTHREAD_COND_INITIALIZER;
static long locked_counter;
static atomic_long atomic_counter;
static int started;
static int go;
static pid_t tids[kThreads];

static void* Worker(void* arg) {
  int id = (int)(intptr_t)arg;
  tls_value = id * 100;
  snprintf(tls_buf, sizeof(tls_buf), "thread-%d", id);
  tids[id] = (pid_t)syscall(SYS_gettid);

  // Barrier: wait until all workers are up, so the counters below contend.
  pthread_mutex_lock(&mutex);
  started++;
  pthread_cond_broadcast(&cond);
  while (!go) pthread_cond_wait(&cond, &mutex);
  pthread_mutex_unlock(&mutex);

  for (int i = 0; i < kIters; i++) {
    pthread_mutex_lock(&mutex);
    locked_counter++;
    pthread_mutex_unlock(&mutex);
    atomic_fetch_add(&atomic_counter, 1);
  }

  // TLS must have survived the other threads running.
  int ok = tls_value == id * 100 && strncmp(tls_buf, "thread-", 7) == 0 && tls_buf[7] == '0' + id;
  if (id == kThreads - 1) pthread_exit((void*)(intptr_t)(ok ? 1000 + id : -1));
  return (void*)(intptr_t)(ok ? 1000 + id : -1);
}

int main(void) {
  tls_value = 7;
  pthread_t threads[kThreads];
  for (int i = 0; i < kThreads; i++) {
    if (pthread_create(&threads[i], NULL, Worker, (void*)(intptr_t)i) != 0) {
      printf("pthread_create failed\n");
      return 1;
    }
  }

  pthread_mutex_lock(&mutex);
  while (started < kThreads) pthread_cond_wait(&cond, &mutex);
  go = 1;
  pthread_cond_broadcast(&cond);
  pthread_mutex_unlock(&mutex);

  long sum = 0;
  for (int i = 0; i < kThreads; i++) {
    void* ret;
    pthread_join(threads[i], &ret);
    sum += (intptr_t)ret;
  }

  int distinct = 1;
  pid_t main_tid = (pid_t)syscall(SYS_gettid);
  for (int i = 0; i < kThreads; i++) {
    if (tids[i] == main_tid || tids[i] == 0) distinct = 0;
    for (int j = 0; j < i; j++) {
      if (tids[i] == tids[j]) distinct = 0;
    }
  }

  printf("threads=%d locked=%ld atomic=%ld rets=%ld distinct_tids=%d main_tls=%d\n",
         kThreads, locked_counter, (long)atomic_counter, sum, distinct, tls_value);
  return 42;
}
