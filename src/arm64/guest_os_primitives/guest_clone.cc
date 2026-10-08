// Guest threads (clone with CLONE_VM | CLONE_THREAD) backed by host pthreads.
//
// Upstream's CloneGuestThread (guest_os_primitives/guest_thread_clone.cc)
// starts the host side of a guest thread with a raw clone() that leaves out
// CLONE_SETTLS, so every guest thread shares the parent's host TLS (upstream
// TODO b/280551726). On a glibc host that breaks quickly:
//   - glibc still believes the process is single-threaded and uses its
//     single-thread lock fast path: unlock without futex wake, so host mutex
//     waiters (e.g. TranslationCache) sleep forever;
//   - errno and the malloc tcache are shared between concurrently running
//     threads.
// Like qemu-user, we instead give each guest thread a host pthread of its own
// and emulate the clone side effects the kernel would perform:
//   CLONE_SETTLS          guest TLS register (TPIDR_EL0), as upstream
//   CLONE_PARENT_SETTID   child tid stored before clone returns to the parent
//   CLONE_CHILD_SETTID    child tid stored before the child runs guest code
//   CLONE_CHILD_CLEARTID  on guest exit: store 0 and FUTEX_WAKE, after the
//                         thread has stopped using guest memory
// Guest exit (the exit syscall) longjmps back to the start routine, which
// detaches the GuestThread and returns, so glibc tears the pthread down
// normally.
//
// vfork (CLONE_VM | CLONE_VFORK without CLONE_THREAD) is ours too: upstream
// clears LR in the child whenever a stack is passed, but glibc's aarch64 vfork
// passes the current SP and the child returns with `br x30`; the kernel leaves
// LR alone. As the parent stays suspended until the child exits or execs, the
// parent then drops the child's GuestThread and its entry in the (shared)
// thread map, which upstream leaves behind.
//
// Everything else (fork-like clones without CLONE_VM, CLONE_VM without
// CLONE_VFORK or CLONE_THREAD, unusual flag combinations) still goes to
// upstream's implementation, which is compiled with CloneGuestThread renamed
// (see CMakeLists.txt). The upstream exit syscall is renamed the same way and
// used for threads not started here.

#include <linux/futex.h>
#include <pthread.h>
#include <sched.h>
#include <semaphore.h>
#include <sys/syscall.h>
#include <unistd.h>

#include <cerrno>
#include <csetjmp>
#include <cstdint>

#include "berberis/base/checks.h"
#include "berberis/base/gettid.h"
#include "berberis/base/host_signal.h"
#include "berberis/base/tracing.h"
#include "berberis/guest_os_primitives/guest_thread.h"
#include "berberis/guest_os_primitives/scoped_pending_signals.h"
#include "berberis/guest_state/guest_addr.h"
#include "berberis/guest_state/guest_state_opaque.h"
#include "berberis/kernel_api/runtime_bridge.h"
#include "berberis/runtime/execute_guest.h"

// Upstream private headers (third_party/berberis/guest_os_primitives).
#include "guest_thread_manager_impl.h"  // InsertCurrentThread, DetachCurrentThread
#include "guest_thread_map.h"
#include "scoped_signal_blocker.h"

namespace berberis {

// Upstream implementations, renamed at compile time.
pid_t CloneGuestThreadSharedHostTls(GuestThread* thread,
                                    int flags,
                                    GuestAddr guest_stack_top,
                                    GuestAddr parent_tid,
                                    GuestAddr new_tls,
                                    GuestAddr child_tid);
long RunGuestSyscall___NR_exit_SharedHostTls(long code);

namespace {

// What a pthread already shares with its creator.
constexpr int kHostPthreadFlags =
    CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD | CLONE_SYSVSEM;
// What we emulate on top. CLONE_DETACHED is ignored by the kernel.
constexpr int kEmulatedFlags = CLONE_SETTLS | CLONE_PARENT_SETTID | CLONE_CHILD_SETTID |
                               CLONE_CHILD_CLEARTID | CLONE_DETACHED;

// Host stack for the interpreter, syscall emulation and nested guest calls
// (signal handlers save a ~5 KiB context per nesting level).
constexpr size_t kHostStackSize = 1024 * 1024;

struct HostPthreadCloneInfo {
  GuestThread* thread;
  int flags;
  GuestAddr parent_tid;
  GuestAddr child_tid;
  HostSigset mask;
  sem_t sem;
  pid_t tid;
};

// Set while the current host thread runs a guest thread started here.
struct HostPthreadExit {
  bool active;
  GuestAddr clear_child_tid;
  jmp_buf buf;
};
thread_local HostPthreadExit t_exit;

bool CanUseHostPthread(int flags, GuestAddr guest_stack_top) {
  return (flags & kHostPthreadFlags) == kHostPthreadFlags &&
         (flags & ~(kHostPthreadFlags | kEmulatedFlags)) == 0 &&  // also: exit signal 0
         guest_stack_top != kNullGuestAddr;
}

void StoreTid(GuestAddr addr, pid_t tid) {
  __atomic_store_n(ToHostAddr<pid_t>(addr), tid, __ATOMIC_RELEASE);
}

void* RunHostPthreadGuestThread(void* arg) {
  auto* info = static_cast<HostPthreadCloneInfo*>(arg);
  GuestThread* thread = info->thread;
  pid_t tid = GettidSyscall();

  if (info->flags & CLONE_CHILD_SETTID) {
    StoreTid(info->child_tid, tid);
  }
  if (info->flags & CLONE_PARENT_SETTID) {
    StoreTid(info->parent_tid, tid);
  }
  t_exit.clear_child_tid = (info->flags & CLONE_CHILD_CLEARTID) ? info->child_tid : 0;
  info->tid = tid;

  InsertCurrentThread(thread, false);

  if (setjmp(t_exit.buf) == 0) {
    t_exit.active = true;
    // ExecuteGuest requires pending signals enabled.
    ScopedPendingSignalsEnabler scoped_pending_signals_enabler(thread);
    // Host signals were blocked by the parent around pthread_create.
    RTSigprocmaskSyscallOrDie(SIG_SETMASK, &info->mask, nullptr);
    // After this the parent may return and dispose of info.
    CHECK_EQ(0, sem_post(&info->sem));
    ExecuteGuest(thread->state());
    LOG_ALWAYS_FATAL("guest thread %d didn't exit", tid);
  }

  // Back from RunGuestSyscall___NR_exit. The frames skipped by longjmp hold no
  // resources beyond the GuestThread, which goes away here.
  t_exit.active = false;
  DetachCurrentThread();

  if (t_exit.clear_child_tid != kNullGuestAddr) {
    // As the kernel does at thread exit (mm_release): a shared futex wake.
    StoreTid(t_exit.clear_child_tid, 0);
    syscall(SYS_futex, ToHostAddr<void>(t_exit.clear_child_tid), FUTEX_WAKE, 1, nullptr, nullptr, 0);
  }
  TRACE("guest thread %d exited", tid);
  return nullptr;
}

bool IsVfork(int flags) {
  return (flags & (CLONE_VM | CLONE_VFORK | CLONE_THREAD)) == (CLONE_VM | CLONE_VFORK);
}

struct VforkInfo {
  GuestThread* thread;
  HostSigset mask;
};

int RunVforkChild(void* arg) {
  // Runs on the child's own host stack, in the parent's address space, while
  // the parent is suspended. The info lives on the parent's stack.
  auto* info = static_cast<VforkInfo*>(arg);
  GuestThread* thread = info->thread;
  InsertCurrentThread(thread, false);
  ScopedPendingSignalsEnabler scoped_pending_signals_enabler(thread);
  RTSigprocmaskSyscallOrDie(SIG_SETMASK, &info->mask, nullptr);
  ExecuteGuest(thread->state());
  LOG_ALWAYS_FATAL("vfork child didn't exit or exec");
  return 0;
}

pid_t CloneVfork(GuestThread* thread,
                 int flags,
                 GuestAddr guest_stack_top,
                 GuestAddr parent_tid,
                 GuestAddr new_tls,
                 GuestAddr child_tid) {
  VforkInfo info{};
  info.thread = GuestThread::CreateClone(thread, (flags & CLONE_SIGHAND) != 0);
  if (info.thread == nullptr) {
    errno = EAGAIN;
    return -1;
  }
  ThreadState& clone_state = *info.thread->state();
  CPUState& clone_cpu = GetCPUState(clone_state);
  if (flags & CLONE_SETTLS) {
    SetTlsAddr(clone_state, new_tls);
  }
  AdvanceInsnAddrBeyondSyscall(clone_cpu);
  SetReturnValueRegister(clone_cpu, 0);
  if (guest_stack_top != kNullGuestAddr) {
    SetStackRegister(clone_cpu, guest_stack_top);
  }
  SetPendingSignalsStatusAtomic(clone_state, kPendingSignalsEnabled);
  SetResidence(clone_state, kOutsideGeneratedCode);

  long pid;
  {
    ScopedSignalBlocker signal_blocker;
    info.mask = *signal_blocker.old_mask();
    // Returns once the child has exited or exec'd (CLONE_VFORK). The child
    // shares this thread's host TLS, which is safe while we're suspended.
    pid = clone(RunVforkChild,
                info.thread->GetHostStackTop(),
                flags & ~CLONE_SETTLS,
                &info,
                ToHostAddr<pid_t>(parent_tid),
                nullptr,
                ToHostAddr<pid_t>(child_tid));
  }
  int error = errno;
  if (pid != -1 && GuestThreadMap::GetInstance()->FindThread(static_cast<pid_t>(pid)) != nullptr) {
    GuestThreadMap::GetInstance()->RemoveThread(static_cast<pid_t>(pid));
  }
  GuestThread::Destroy(info.thread);
  errno = error;
  return static_cast<pid_t>(pid);
}

}  // namespace

pid_t CloneGuestThread(GuestThread* thread,
                       int flags,
                       GuestAddr guest_stack_top,
                       GuestAddr parent_tid,
                       GuestAddr new_tls,
                       GuestAddr child_tid) {
  if (IsVfork(flags)) {
    return CloneVfork(thread, flags, guest_stack_top, parent_tid, new_tls, child_tid);
  }
  if (!CanUseHostPthread(flags, guest_stack_top)) {
    return CloneGuestThreadSharedHostTls(
        thread, flags, guest_stack_top, parent_tid, new_tls, child_tid);
  }

  HostPthreadCloneInfo info{};
  info.flags = flags;
  info.parent_tid = parent_tid;
  info.child_tid = child_tid;
  info.thread = GuestThread::CreateClone(thread, /* share_signal_actions */ true);
  if (info.thread == nullptr) {
    errno = EAGAIN;
    return -1;
  }

  // The child continues after the svc with X0 = 0 on its new stack; other
  // registers are inherited, as the kernel does.
  ThreadState& clone_state = *info.thread->state();
  CPUState& clone_cpu = GetCPUState(clone_state);
  if (flags & CLONE_SETTLS) {
    SetTlsAddr(clone_state, new_tls);
  }
  AdvanceInsnAddrBeyondSyscall(clone_cpu);
  SetReturnValueRegister(clone_cpu, 0);
  SetStackRegister(clone_cpu, guest_stack_top);

  // Thread must start with pending signals while it's executing runtime code.
  SetPendingSignalsStatusAtomic(clone_state, kPendingSignalsEnabled);
  SetResidence(clone_state, kOutsideGeneratedCode);

  CHECK_EQ(0, sem_init(&info.sem, 0, 0));

  pthread_attr_t attr;
  CHECK_EQ(0, pthread_attr_init(&attr));
  CHECK_EQ(0, pthread_attr_setdetachstate(&attr, PTHREAD_CREATE_DETACHED));
  CHECK_EQ(0, pthread_attr_setstacksize(&attr, kHostStackSize));

  int error;
  {
    // The child starts with all signals blocked and installs the guest mask
    // once it's registered as a guest thread.
    ScopedSignalBlocker signal_blocker;
    info.mask = *signal_blocker.old_mask();
    pthread_t host_thread;
    error = pthread_create(&host_thread, &attr, RunHostPthreadGuestThread, &info);
    if (error == 0) {
      // Wait with blocked signals to avoid EINTR.
      CHECK_EQ(0, sem_wait(&info.sem));
    }
  }
  pthread_attr_destroy(&attr);
  sem_destroy(&info.sem);

  if (error != 0) {
    GuestThread::Destroy(info.thread);
    errno = error;
    return -1;
  }
  return info.tid;
}

long RunGuestSyscall___NR_exit(long code) {
  if (t_exit.active) {
    longjmp(t_exit.buf, 1);
  }
  // Main thread, or a thread started by upstream's clone path.
  return RunGuestSyscall___NR_exit_SharedHostTls(code);
}

}  // namespace berberis
