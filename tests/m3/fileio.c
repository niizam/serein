// M3 test: file I/O and file-system syscalls. open flags whose values differ
// between arm64 and x86-64 (O_DIRECTORY, O_NOFOLLOW, O_DIRECT, O_LARGEFILE,
// O_TMPFILE), read/write variants, stat family, directories, links, fcntl
// (flags, fd flags, record locks), dup, pipes, and /proc/self. Works in a
// fresh directory under /tmp. Output is deterministic.

#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/uio.h>
#include <sys/wait.h>
#include <unistd.h>

static char dir[64];

static const char* P(const char* name) {
  static char buf[4][128];
  static int i;
  i = (i + 1) % 4;
  snprintf(buf[i], sizeof(buf[i]), "%s/%s", dir, name);
  return buf[i];
}

static void TestReadWrite(void) {
  int fd = open(P("a"), O_CREAT | O_EXCL | O_RDWR | O_TRUNC, 0640);
  ssize_t w = write(fd, "hello, world", 12);
  int excl = open(P("a"), O_CREAT | O_EXCL | O_RDWR, 0640) == -1 && errno == EEXIST;
  off_t end = lseek(fd, 0, SEEK_CUR);
  char buf[32] = {0};
  ssize_t pr = pread(fd, buf, 5, 7);
  ssize_t pw = pwrite(fd, "W", 1, 7);
  lseek(fd, 0, SEEK_SET);
  struct iovec iov[2] = {{buf, 6}, {buf + 16, 6}};
  ssize_t rv = readv(fd, iov, 2);
  buf[6] = buf[22] = 0;
  printf("rw: write=%zd excl_eexist=%d pos=%ld pread=%zd pwrite=%zd readv=%zd [%s|%s]\n", w, excl,
         (long)end, pr, pw, rv, buf, buf + 16);

  struct iovec wv[2] = {{"ab", 2}, {"cd", 2}};
  lseek(fd, 0, SEEK_END);
  ssize_t wvn = writev(fd, wv, 2);
  ftruncate(fd, 14);
  struct stat st;
  fstat(fd, &st);
  close(fd);

  int afd = open(P("a"), O_WRONLY | O_APPEND);
  lseek(afd, 0, SEEK_SET);
  ssize_t aw = write(afd, "Z", 1);
  close(afd);
  stat(P("a"), &st);
  printf("rw: writev=%zd size_after_truncate_and_append=%ld mode=%o regular=%d\n", wvn,
         (long)st.st_size, st.st_mode & 0777, S_ISREG(st.st_mode));
  (void)aw;
}

static void TestFlags(void) {
  int nodir = open(P("a"), O_RDONLY | O_DIRECTORY);
  int enotdir = nodir == -1 && errno == ENOTDIR;
  int isdir = open(dir, O_RDONLY | O_DIRECTORY);
  symlink("a", P("link"));
  int nofollow = open(P("link"), O_RDONLY | O_NOFOLLOW);
  int eloop = nofollow == -1 && errno == ELOOP;
  int follow = open(P("link"), O_RDONLY);
  // Reported flags come back in the guest's encoding.
  int fl = fcntl(follow, F_GETFL);
  // glibc's O_LARGEFILE is 0 on aarch64, but the kernel forces the flag for
  // 64-bit opens and reports it with the arm64 value.
  const int kArm64OLargefile = 0400000;
  int largefile = open(P("a"), O_RDONLY);
  int lf_flags = fcntl(largefile, F_GETFL);
  printf("flags: o_directory_on_file_enotdir=%d o_directory_ok=%d o_nofollow_eloop=%d accmode=%d "
         "getfl_has_largefile=%d\n",
         enotdir, isdir >= 0, eloop, fl & O_ACCMODE, (lf_flags & kArm64OLargefile) != 0);
  fcntl(follow, F_SETFL, O_NONBLOCK | O_APPEND);
  fl = fcntl(follow, F_GETFL);
  int cloexec_before = fcntl(follow, F_GETFD);
  fcntl(follow, F_SETFD, FD_CLOEXEC);
  int cloexec_after = fcntl(follow, F_GETFD);
  printf("fcntl: nonblock=%d append=%d cloexec=%d->%d\n", (fl & O_NONBLOCK) != 0, (fl & O_APPEND) != 0,
         cloexec_before, cloexec_after);
  close(isdir);
  close(follow);
  close(largefile);

  // O_TMPFILE includes O_DIRECTORY's bits; the file is unnamed until linked.
  int tmp = open(dir, O_TMPFILE | O_RDWR, 0600);
  int linked = -1;
  if (tmp >= 0) {
    write(tmp, "tmp", 3);
    char proc[64];
    snprintf(proc, sizeof(proc), "/proc/self/fd/%d", tmp);
    linked = linkat(AT_FDCWD, proc, AT_FDCWD, P("from_tmpfile"), AT_SYMLINK_FOLLOW);
    close(tmp);
  }
  struct stat st;
  int exists = stat(P("from_tmpfile"), &st) == 0 && st.st_size == 3;
  printf("tmpfile: opened=%d linked=%d size_ok=%d\n", tmp >= 0, linked, exists);

  // O_DIRECT: accepted on tmpfs-less filesystems or rejected with EINVAL;
  // either way it must not turn into another flag.
  int direct = open(P("a"), O_RDONLY | O_DIRECT);
  int direct_flags = direct >= 0 ? fcntl(direct, F_GETFL) : O_DIRECT;
  printf("direct: reported_back=%d\n", (direct_flags & O_DIRECT) != 0);
  if (direct >= 0) close(direct);
}

static int CompareNames(const void* a, const void* b) {
  return strcmp(*(const char* const*)a, *(const char* const*)b);
}

static void TestDirectories(void) {
  mkdir(P("sub"), 0755);
  close(open(P("sub/x"), O_CREAT | O_WRONLY, 0644));
  close(open(P("sub/y"), O_CREAT | O_WRONLY, 0644));
  int rmdir_nonempty = rmdir(P("sub")) == -1 && errno == ENOTEMPTY;
  rename(P("sub/y"), P("sub/z"));

  DIR* d = opendir(P("sub"));
  char* names[8];
  int n = 0;
  struct dirent* e;
  while ((e = readdir(d)) != NULL && n < 8) names[n++] = strdup(e->d_name);
  closedir(d);
  qsort(names, n, sizeof(names[0]), CompareNames);
  printf("dir: rmdir_nonempty_enotempty=%d entries=", rmdir_nonempty);
  for (int i = 0; i < n; i++) printf("%s%s", i ? "," : "", names[i]);
  printf("\n");

  char cwd[PATH_MAX];
  char before[PATH_MAX];
  getcwd(before, sizeof(before));
  chdir(P("sub"));
  getcwd(cwd, sizeof(cwd));
  int in_sub = strcmp(cwd + strlen(cwd) - 4, "/sub") == 0;
  int rel = access("x", F_OK) == 0 && faccessat(AT_FDCWD, "z", R_OK, 0) == 0;
  chdir(before);

  struct stat lst, st;
  lstat(P("link"), &lst);
  stat(P("link"), &st);
  char target[64] = {0};
  ssize_t tl = readlink(P("link"), target, sizeof(target));
  link(P("a"), P("hard"));
  struct stat hst;
  stat(P("hard"), &hst);
  unlink(P("sub/x"));
  unlink(P("sub/z"));
  int removed = rmdir(P("sub")) == 0;
  printf("dir: chdir_ok=%d relative_ok=%d lstat_is_link=%d stat_is_reg=%d readlink=%.*s nlink=%ld "
         "rmdir=%d\n",
         in_sub, rel, S_ISLNK(lst.st_mode), S_ISREG(st.st_mode), (int)tl, target,
         (long)hst.st_nlink, removed);
}

static void TestLocksAndDup(void) {
  int fd = open(P("a"), O_RDWR);
  struct flock fl = {.l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = 2, .l_len = 4};
  int set = fcntl(fd, F_SETLK, &fl);
  fflush(stdout);
  pid_t pid = fork();
  if (pid == 0) {
    // Another process sees the lock, with our pid and the range.
    int cfd = open(P("a"), O_RDWR);
    struct flock q = {.l_type = F_WRLCK, .l_whence = SEEK_SET, .l_start = 0, .l_len = 10};
    fcntl(cfd, F_GETLK, &q);
    int blocked = fcntl(cfd, F_SETLK, &q) == -1 && (errno == EAGAIN || errno == EACCES);
    _exit((q.l_type == F_WRLCK && q.l_pid == getppid() && q.l_start == 2 && q.l_len == 4 ? 1 : 0) |
          (blocked ? 2 : 0));
  }
  int status;
  waitpid(pid, &status, 0);
  printf("lock: setlk=%d child_saw_lock=%d child_blocked=%d\n", set, (WEXITSTATUS(status) & 1) != 0,
         (WEXITSTATUS(status) & 2) != 0);

  int d1 = dup(fd);
  int d2 = dup2(fd, 50);
  int d3 = dup3(fd, 51, O_CLOEXEC);
  int d3_cloexec = fcntl(d3, F_GETFD) & FD_CLOEXEC;
  lseek(fd, 3, SEEK_SET);
  int shared_offset = lseek(d1, 0, SEEK_CUR) == 3;
  printf("dup: dup2_fd=%d dup3_fd=%d dup3_cloexec=%d shared_offset=%d\n", d2, d3, d3_cloexec != 0,
         shared_offset);
  close(d1);
  close(d2);
  close(d3);
  close(fd);

  int p[2];
  int rc = pipe2(p, O_CLOEXEC | O_NONBLOCK);
  char c;
  int eagain = read(p[0], &c, 1) == -1 && errno == EAGAIN;
  write(p[1], "q", 1);
  int got = read(p[0], &c, 1) == 1 && c == 'q';
  printf("pipe2: rc=%d nonblock_eagain=%d data=%d cloexec=%d\n", rc, eagain, got,
         (fcntl(p[0], F_GETFD) & FD_CLOEXEC) != 0);
  close(p[0]);
  close(p[1]);
}

static const char* g_argv0;

static void TestProcSelf(void) {
  const char* argv0 = g_argv0;
  char exe[PATH_MAX] = {0};
  ssize_t n = readlink("/proc/self/exe", exe, sizeof(exe) - 1);
  char real[PATH_MAX];
  int same = n > 0 && realpath(argv0, real) && strcmp(exe, real) == 0;
  struct stat a, b;
  int stat_same = stat("/proc/self/exe", &a) == 0 && stat(argv0, &b) == 0 && a.st_ino == b.st_ino;

  FILE* f = fopen("/proc/self/status", "r");
  char line[256];
  int pid_ok = 0;
  while (f && fgets(line, sizeof(line), f)) {
    if (strncmp(line, "Pid:", 4) == 0) pid_ok = atoi(line + 4) == getpid();
  }
  if (f) fclose(f);
  printf("proc: exe_is_guest=%d stat_exe_is_guest=%d status_pid=%d\n", same, stat_same, pid_ok);
}

static void Cleanup(void) {
  unlink(P("a"));
  unlink(P("hard"));
  unlink(P("link"));
  unlink(P("from_tmpfile"));
  rmdir(dir);
}

static const struct {
  const char* name;
  void (*fn)(void);
} kSections[] = {
    {"rw", TestReadWrite},      {"flags", TestFlags}, {"dir", TestDirectories},
    {"locks", TestLocksAndDup}, {"proc", TestProcSelf},
};

// Runs every section, or only those named on the command line. Later
// sections use files created by earlier ones, so "rw" always runs.
int main(int argc, char** argv) {
  setvbuf(stdout, NULL, _IONBF, 0);
  g_argv0 = argv[0];
  strcpy(dir, "/tmp/m3_fileio_XXXXXX");
  if (!mkdtemp(dir)) return 1;
  for (size_t i = 0; i < sizeof(kSections) / sizeof(kSections[0]); i++) {
    int selected = argc == 1 || i == 0;
    for (int a = 1; a < argc; a++) {
      selected |= strcmp(argv[a], kSections[i].name) == 0;
    }
    if (selected) kSections[i].fn();
  }
  Cleanup();
  return 42;
}
