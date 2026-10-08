// M3 test: memory mapping. Anonymous and file mappings, MAP_FIXED and
// MAP_FIXED_NOREPLACE, partial munmap, mremap, mprotect, madvise, brk, and
// code in mappings: write, make executable, run, rewrite, run again.
// Output is deterministic.

#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <setjmp.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>

static long page;
static sigjmp_buf jump;

static void SegvHandler(int sig) {
  siglongjmp(jump, sig);
}

// 1 if reading/writing p faults.
static int Faults(volatile char* p, int write) {
  if (sigsetjmp(jump, 1) == 0) {
    if (write) {
      *p = 1;
    } else {
      (void)*p;
    }
    return 0;
  }
  return 1;
}

static void TestAnonymous(void) {
  char* p = mmap(NULL, 3 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  int zero = p[0] == 0 && p[3 * page - 1] == 0;
  memset(p, 0xab, 3 * page);
  // Unmap the middle page only; the neighbours stay. (Whether the hole faults
  // isn't checked: an emulator sharing the address space may reuse it for its
  // own allocations, see docs/arm64-port.md section 8.)
  munmap(p + page, page);
  int kept = !Faults(p, 1) && !Faults(p + 2 * page, 0) && (unsigned char)p[2 * page + 7] == 0xab;
  munmap(p, page);
  munmap(p + 2 * page, page);
  printf("anon: zero=%d neighbours_kept=%d\n", zero, kept);

  // MAP_FIXED replacing a live mapping, MAP_FIXED_NOREPLACE over a used page.
  p = mmap(NULL, 2 * page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  memset(p, 0xcd, 2 * page);
  char* q = mmap(p + page, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED, -1, 0);
  char* r = mmap(p, page, PROT_READ, MAP_PRIVATE | MAP_ANONYMOUS | MAP_FIXED_NOREPLACE, -1, 0);
  int eexist = r == MAP_FAILED && errno == EEXIST;
  printf("fixed: at_addr=%d replaced_zero=%d other_kept=%d noreplace_eexist=%d\n", q == p + page,
         q[5] == 0, (unsigned char)p[5] == 0xcd, eexist);
  munmap(p, 2 * page);
}

static void TestProtect(void) {
  char* p = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  p[0] = 5;
  mprotect(p, page, PROT_READ);
  int ro = !Faults(p, 0) && Faults(p, 1) && p[0] == 5;
  mprotect(p, page, PROT_NONE);
  int none = Faults(p, 0);
  mprotect(p, page, PROT_READ | PROT_WRITE);
  int rw = !Faults(p, 1) && p[0] == 1;
  printf("mprotect: read_only=%d none=%d rw_again=%d\n", ro, none, rw);

  // madvise(DONTNEED) on private anonymous memory gives zero pages back.
  memset(p, 0x5a, page);
  madvise(p, page, MADV_DONTNEED);
  printf("madvise: dontneed_zero=%d\n", p[100] == 0);
  munmap(p, page);
}

static void TestRemap(void) {
  char* p = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  for (int i = 0; i < page; i++) p[i] = (char)i;
  char* q = mremap(p, page, 16 * page, MREMAP_MAYMOVE);
  int same = 1;
  for (int i = 0; i < page; i++) same &= q[i] == (char)i;
  q[16 * page - 1] = 3;
  char* s = mremap(q, 16 * page, 2 * page, 0);
  printf("mremap: grown=%d content=%d shrunk_in_place=%d tail_gone=%d\n", q != MAP_FAILED, same,
         s == q, Faults(q + 4 * page, 0));
  munmap(s, 2 * page);
}

static void TestFile(void) {
  char path[] = "/tmp/m3_mmap_XXXXXX";
  int fd = mkstemp(path);
  unlink(path);
  if (ftruncate(fd, 2 * page) != 0) return;
  if (pwrite(fd, "file-data", 9, page) != 9) return;

  char* shared = mmap(NULL, 2 * page, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
  char* priv = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE, fd, page);
  int sees_file = memcmp(shared + page, "file-data", 9) == 0 && memcmp(priv, "file-data", 9) == 0;

  memcpy(shared + page, "SHARED", 6);  // visible to read() and to the private mapping (not yet COWed)
  msync(shared, 2 * page, MS_SYNC);
  char buf[10] = {0};
  if (pread(fd, buf, 9, page) != 9) return;
  int write_through = memcmp(buf, "SHAREData", 9) == 0;

  priv[0] = 'p';  // COW: neither the file nor the shared mapping change
  int cow = shared[page] == 'S' && priv[0] == 'p';
  if (pread(fd, buf, 1, page) != 1) return;
  cow &= buf[0] == 'S';

  // Offset mapping: page-aligned offsets only.
  char* bad = mmap(NULL, page, PROT_READ, MAP_PRIVATE, fd, 100);
  int einval = bad == MAP_FAILED && errno == EINVAL;
  printf("file: sees_file=%d write_through=%d cow=%d unaligned_offset_einval=%d\n", sees_file,
         write_through, cow, einval);
  munmap(shared, 2 * page);
  munmap(priv, page);
  close(fd);
}

typedef int (*Fn)(void);

static void TestCode(void) {
  // mov w0, #7 ; ret
  static const uint32_t kCode[] = {0x528000e0, 0xd65f03c0};
  uint32_t* p = mmap(NULL, page, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  memcpy(p, kCode, sizeof(kCode));
  mprotect(p, page, PROT_READ | PROT_EXEC);
  __builtin___clear_cache((char*)p, (char*)p + sizeof(kCode));
  int first = ((Fn)p)();

  // Rewrite in place: mov w0, #9.
  mprotect(p, page, PROT_READ | PROT_WRITE);
  p[0] = 0x52800120;
  mprotect(p, page, PROT_READ | PROT_EXEC);
  __builtin___clear_cache((char*)p, (char*)p + sizeof(kCode));
  int second = ((Fn)p)();

  // RWX mapping, modified while executable: mov w0, #11, then #13.
  uint32_t* w = mmap(NULL, page, PROT_READ | PROT_WRITE | PROT_EXEC, MAP_PRIVATE | MAP_ANONYMOUS, -1, 0);
  w[0] = 0x52800160;
  w[1] = 0xd65f03c0;
  __builtin___clear_cache((char*)w, (char*)w + 8);
  int third = ((Fn)w)();
  w[0] = 0x528001a0;
  __builtin___clear_cache((char*)w, (char*)w + 8);
  int fourth = ((Fn)w)();
  printf("code: first=%d rewritten=%d rwx=%d rwx_rewritten=%d\n", first, second, third, fourth);
  munmap(p, page);
  munmap(w, page);
}

static void TestBrk(void) {
  char* start = sbrk(0);
  char* old = sbrk(4 * page);
  memset(old, 0x11, 4 * page);
  char* end = sbrk(0);
  int grew = old == start && end == start + 4 * page;
  sbrk(-(4 * page));
  printf("brk: grew=%d shrunk=%d\n", grew, sbrk(0) == start);
}

static void TestLarge(void) {
  // Reserve 256 MiB, touch one byte per MiB.
  size_t size = 256u << 20;
  char* p = mmap(NULL, size, PROT_READ | PROT_WRITE, MAP_PRIVATE | MAP_ANONYMOUS | MAP_NORESERVE, -1, 0);
  long sum = 0;
  for (size_t off = 0; off < size; off += 1u << 20) {
    p[off] = (char)(off >> 20);
    sum += p[off];
  }
  printf("large: mapped=%d sum=%ld\n", p != MAP_FAILED, sum);
  munmap(p, size);
}

int main(void) {
  setvbuf(stdout, NULL, _IONBF, 0);
  page = sysconf(_SC_PAGESIZE);
  signal(SIGSEGV, SegvHandler);
  TestAnonymous();
  TestProtect();
  TestRemap();
  TestFile();
  TestCode();
  TestBrk();
  TestLarge();
  return 42;
}
