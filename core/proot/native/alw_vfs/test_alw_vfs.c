#define _GNU_SOURCE
#include <assert.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

/* Host unit-test harness run under LD_PRELOAD=libalw_vfs.so */
int main(void) {
    const char *prefix = getenv("ALW_VFS_PREFIXES");
    assert(prefix && prefix[0]);

    char target_file[PATH_MAX];
    snprintf(target_file, sizeof(target_file), "%s/hello.txt", prefix);
    int fd = open(target_file, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    assert(fd >= 0);
    assert(write(fd, "VFS_OK", 6) == 6);
    close(fd);

    char link1[PATH_MAX], link2[PATH_MAX];
    snprintf(link1, sizeof(link1), "%s/sub/link_hello", prefix);
    char sub[PATH_MAX];
    snprintf(sub, sizeof(sub), "%s/sub", prefix);
    mkdir(sub, 0755);

    /* 1. symlink + readlink + lstat */
    assert(symlink("../hello.txt", link1) == 0);
    char rl[PATH_MAX];
    ssize_t n = readlink(link1, rl, sizeof(rl) - 1);
    assert(n == 12);
    rl[n] = '\0';
    assert(strcmp(rl, "../hello.txt") == 0);

    struct stat lst;
    assert(lstat(link1, &lst) == 0);
    assert(S_ISLNK(lst.st_mode));
    assert(lst.st_size == 12);

    /* 2. open/stat follow through virtual symlink */
    char rbuf[16] = {0};
    int rfd = open(link1, O_RDONLY);
    assert(rfd >= 0);
    assert(read(rfd, rbuf, sizeof(rbuf)) == 6);
    close(rfd);
    assert(strcmp(rbuf, "VFS_OK") == 0);

    /* 3. rename updates LUT + WAL */
    snprintf(link2, sizeof(link2), "%s/sub/link_renamed", prefix);
    assert(rename(link1, link2) == 0);
    assert(lstat(link2, &lst) == 0);
    assert(S_ISLNK(lst.st_mode));

    /* 4. ELOOP detection (cycle) */
    char cyc_a[PATH_MAX], cyc_b[PATH_MAX];
    snprintf(cyc_a, sizeof(cyc_a), "%s/cyc_a", prefix);
    snprintf(cyc_b, sizeof(cyc_b), "%s/cyc_b", prefix);
    assert(symlink(cyc_b, cyc_a) == 0);
    assert(symlink(cyc_a, cyc_b) == 0);
    errno = 0;
    assert(open(cyc_a, O_RDONLY) < 0);
    assert(errno == ELOOP);

    /* 5. unlink removes entry */
    assert(unlink(cyc_a) == 0);
    assert(unlink(cyc_b) == 0);

    printf("TEST_ALW_VFS_PASS\n");
    return 0;
}
