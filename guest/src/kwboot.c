// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 mizchi
/*
 * kwboot: the steps of boot that were shell scripts, in kwbox (kwbox.c),
 * so that they cost one exec instead of one for each command: under
 * kwemu a fork and exec of a busybox applet is a millisecond or more,
 * and boot ran about a hundred of them.
 *
 *   /init                  the base initramfs's init (kwinit_main below)
 *   /usr/local/sbin/kw-init  a distro image's PID 1 that runs sysv-rc's
 *                          init scripts (Debian's; kwsysv_main, at the end)
 *   kwbox net [background | wait [-- PROG ARG...]]
 *                          the network (/usr/lib/kw/net, a script that execs
 *                          this, describes it)
 *   kwbox rc               the kw layer's rc: what every distro's init runs
 *                          first (/usr/lib/kw/rc, a script that execs this,
 *                          describes it)
 *   kwbox welcome          the welcome line and the base's messages
 *                          (/usr/lib/kw/welcome describes them)
 *   kwbox label LABEL...   for each LABEL, the first kwblk disk (wd*) whose
 *                          ext4 or erofs volume label it is: a line
 *                          "LABEL DEV TYPE" (TYPE ext4 or erofs) on stdout;
 *                          nothing for a LABEL no disk has. The base's /init
 *                          finds the data disk and the distro image so
 *                          (bylabel), reading only the two superblocks: not
 *                          blkid, which tries every format it knows, one of
 *                          them near the end of the device (a request of its
 *                          own on an image read over HTTP)
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <elf.h>
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <glob.h>
#include <grp.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <net/if.h>
#include <sys/file.h>
#include <sys/ioctl.h>
#include <sys/mount.h>
#include <sys/resource.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/syscall.h>
#include <sys/utsname.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

int kw_growfs(const char *dev, const char *dir, FILE *out, FILE *err); /* kwbox.c */

/* The first line of @path (without its newline) in @buf; "" when there is none. */
static char *line(const char *path, char *buf, size_t n)
{
	FILE *f = fopen(path, "re");

	buf[0] = 0;
	if (f) {
		if (!fgets(buf, n, f))
			buf[0] = 0;
		fclose(f);
	}
	buf[strcspn(buf, "\n")] = 0;
	return buf;
}

/* @text into @path (opened for writing, not created); false on failure. */
static int put(const char *path, const char *text)
{
	int fd = open(path, O_WRONLY | O_CLOEXEC), ok;

	if (fd < 0)
		return 0;
	ok = write(fd, text, strlen(text)) == (ssize_t)strlen(text);
	close(fd);
	return ok;
}

/* As busybox's mountpoint -q: a directory on another device than its parent's, or the root. */
static int mountpoint(const char *path)
{
	struct stat a, b;
	char parent[4096];

	if (stat(path, &a) < 0 || !S_ISDIR(a.st_mode))
		return 0;
	snprintf(parent, sizeof(parent), "%s/..", path);
	if (stat(parent, &b) < 0)
		return 0;
	return a.st_dev != b.st_dev || a.st_ino == b.st_ino;
}

/* rc's m(): mount a @type file system at @dir unless something is mounted there. */
static void m(const char *type, const char *dir, unsigned long flags, const char *data)
{
	if (!mountpoint(dir) && mount(type, dir, type, flags, data) < 0)
		fprintf(stderr, "mount: mounting %s on %s failed: %s\n", type, dir, strerror(errno));
}

/* Run @argv (a full path) and wait for it; its exit status, or -1. */
static int run(char *const argv[])
{
	pid_t pid = fork();
	int st;

	if (pid < 0)
		return -1;
	if (!pid) {
		execv(argv[0], argv);
		fprintf(stderr, "%s: %s\n", argv[0], strerror(errno));
		_exit(127);
	}
	while (waitpid(pid, &st, 0) < 0)
		if (errno != EINTR)
			return -1;
	return WIFEXITED(st) ? WEXITSTATUS(st) : -1;
}

/* rc's dev(): the existing nodes of each pattern to group @group (by name) and @mode. */
static void dev(const char *group, mode_t mode, const char *const *pats)
{
	struct group *gr = getgrnam(group);
	glob_t g;

	for (; *pats; pats++) {
		if (glob(*pats, 0, NULL, &g))
			continue;
		for (size_t i = 0; i < g.gl_pathc; i++)
			if (gr && chown(g.gl_pathv[i], -1, gr->gr_gid) == 0)
				chmod(g.gl_pathv[i], mode);
		globfree(&g);
	}
}

/* rc's camera loop: udev's database entry and by-path link of each kwcam node. */
static void cameras(void)
{
	glob_t g;
	char p[4096], name[64], devno[64], idx[32], link[256], up[64];

	if (glob("/sys/class/video4linux/video*", 0, NULL, &g))
		return;
	for (size_t i = 0; i < g.gl_pathc; i++) {
		const char *f = g.gl_pathv[i], *base = strrchr(f, '/') + 1;
		FILE *o;

		snprintf(p, sizeof(p), "%s/name", f);
		line(p, name, sizeof(name));
		snprintf(p, sizeof(p), "%s/dev", f);
		line(p, devno, sizeof(devno));
		snprintf(p, sizeof(p), "%s/index", f);
		if (!*line(p, idx, sizeof(idx)))
			strcpy(idx, "0");
		if (strcmp(name, "kwcam") || !*devno)
			continue;
		snprintf(link, sizeof(link), "v4l/by-path/platform-kwcam-video-index%s", idx);
		mkdir("/run/udev", 0755);
		mkdir("/run/udev/data", 0755);
		mkdir("/dev/v4l", 0755);
		mkdir("/dev/v4l/by-path", 0755);
		snprintf(p, sizeof(p), "/dev/%s", link);
		unlink(p);
		snprintf(name, sizeof(name), "../../%s", base);
		if (symlink(name, p) < 0)
			fprintf(stderr, "ln: %s: %s\n", p, strerror(errno));
		line("/proc/uptime", up, sizeof(up));
		snprintf(p, sizeof(p), "/run/udev/data/c%s", devno);
		o = fopen(p, "we");
		if (!o)
			continue;
		fprintf(o, "S:%s\nI:%lld\nE:ID_V4L_VERSION=2\nE:ID_V4L_PRODUCT=unkernel host camera\n"
			"E:ID_V4L_CAPABILITIES=:capture:\nE:ID_PATH=platform-kwcam\nE:ID_PATH_TAG=platform-kwcam\n"
			"G:uaccess\nQ:uaccess\nV:1\n", link, (long long)(strtod(up, NULL) * 1000000));
		fclose(o);
	}
	globfree(&g);
}

/*
 * Foreign binaries, where the image has /etc/kw-qemu (Alpine's: qemu-user,
 * installed on first use): x86_64, riscv64, i386 (i486-i686 too) and
 * 32-bit arm (armv5-armv7, armhf) little-endian ELF executables, by
 * binfmt_misc (aarch64 is native; the kernel has no AArch32). The
 * magic/mask pairs are the ones from qemu's scripts/qemu-binfmt-conf.sh:
 * 20 bytes, up to e_machine, matching ET_EXEC and ET_DYN. Flag P passes
 * the original argv[0] to the interpreter.
 */
static void qemu_formats(void)
{
	static const char *const formats[][3] = {
		{ "x86_64", "\\x7fELF\\x02\\x01\\x01\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x02\\x00\\x3e\\x00",
		  "\\xff\\xff\\xff\\xff\\xff\\xfe\\xfe\\x00\\xff\\xff\\xff\\xff\\xff\\xff\\xff\\xff\\xfe\\xff\\xff\\xff" },
		{ "riscv64", "\\x7fELF\\x02\\x01\\x01\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x02\\x00\\xf3\\x00",
		  "\\xff\\xff\\xff\\xff\\xff\\xff\\xff\\x00\\xff\\xff\\xff\\xff\\xff\\xff\\xff\\xff\\xfe\\xff\\xff\\xff" },
		{ "i386", "\\x7fELF\\x01\\x01\\x01\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x02\\x00\\x03\\x00",
		  "\\xff\\xff\\xff\\xff\\xff\\xfe\\xfe\\x00\\xff\\xff\\xff\\xff\\xff\\xff\\xff\\xff\\xfe\\xff\\xff\\xff" },
		{ "arm", "\\x7fELF\\x01\\x01\\x01\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x02\\x00\\x28\\x00",
		  "\\xff\\xff\\xff\\xff\\xff\\xff\\xff\\x00\\xff\\xff\\xff\\xff\\xff\\xff\\xff\\xff\\xfe\\xff\\xff\\xff" },
	};
	char p[256], r[512];

	if (access("/etc/kw-qemu", X_OK) < 0 || access("/proc/sys/fs/binfmt_misc/register", F_OK) < 0)
		return;
	for (size_t i = 0; i < sizeof(formats) / sizeof(formats[0]); i++) {
		snprintf(p, sizeof(p), "/proc/sys/fs/binfmt_misc/%s", formats[i][0]);
		if (access(p, F_OK) == 0)
			continue;
		snprintf(r, sizeof(r), ":%s:M::%s:%s:/etc/kw-qemu:P\n", formats[i][0], formats[i][1], formats[i][2]);
		put("/proc/sys/fs/binfmt_misc/register", r);
	}
}

int kwrc_main(int argc, char **argv)
{
	static const char *const video[] = { "/dev/fb[0-9]*", "/dev/dri/card*", "/dev/udmabuf", "/dev/video*", NULL };
	static const char *const input[] = { "/dev/input/event*", "/dev/input/mice", "/dev/input/mouse*", "/dev/input/js*", NULL };
	static const char *const audio[] = { "/dev/dsp*", "/dev/audio*", "/dev/mixer*", "/dev/snd/*", NULL };
	static const char *const dialout[] = { "/dev/ttyACM*", NULL };
	static const char *const fds[][2] = {
		{ "/proc/self/fd", "/dev/fd" }, { "/proc/self/fd/0", "/dev/stdin" },
		{ "/proc/self/fd/1", "/dev/stdout" }, { "/proc/self/fd/2", "/dev/stderr" },
	};
	const char *d = "/proc/sys/fs/binfmt_misc";
	char h[256], c[4096];
	struct stat st;
	glob_t g;

	(void)argc;
	(void)argv;
	m("cgroup2", "/sys/fs/cgroup", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL);
	mkdir("/dev/pts", 0755);
	mkdir("/dev/shm", 0755);
	m("devpts", "/dev/pts", 0, "gid=5,mode=620,ptmxmode=666");
	m("tmpfs", "/dev/shm", MS_NOSUID | MS_NODEV, "mode=1777");
	for (size_t i = 0; i < sizeof(fds) / sizeof(fds[0]); i++)
		if (stat(fds[i][1], &st) < 0)
			symlink(fds[i][0], fds[i][1]);
	if (mkdir("/run/lock", 01777) == 0)
		chmod("/run/lock", 01777);
	line("/etc/hostname", h, sizeof(h));
	if (!*h || !strcmp(h, "localhost") || !strncmp(h, "localhost.", 10))
		strcpy(h, "unkernel");
	if (sethostname(h, strlen(h)) < 0)
		fprintf(stderr, "hostname: %s\n", strerror(errno));
	if (!put("/proc/sys/net/ipv4/ping_group_range", "0 2147483647\n"))
		fprintf(stderr, "rc: ping_group_range: %s\n", strerror(errno));
	if (stat(d, &st) == 0 && S_ISDIR(st.st_mode) &&
	    (mountpoint(d) || mount("binfmt_misc", d, "binfmt_misc", 0, NULL) == 0) &&
	    access("/usr/lib/kw/kwwasi", X_OK) == 0 && access("/proc/sys/fs/binfmt_misc/wasi", F_OK) < 0)
		put("/proc/sys/fs/binfmt_misc/register", ":wasi:M::\\x00asm\\x01\\x00\\x00\\x00::/usr/lib/kw/kwwasi:P\n");
	qemu_formats();
	dev("video", 0660, video);
	dev("input", 0660, input);
	dev("audio", 0660, audio);
	dev("dialout", 0666, dialout);
	chmod("/dev/fuse", 0666);
	if (!glob("/dev/dri/renderD*", 0, NULL, &g)) {
		for (size_t i = 0; i < g.gl_pathc; i++)
			chmod(g.gl_pathv[i], 0666);
		globfree(&g);
	}
	if (access("/usr/bin/kwbox", X_OK) == 0)
		run((char *const[]){ "/usr/bin/kwbox", "hotplug", NULL });
	cameras();
	put("/sys/module/drm/parameters/vblankoffdelay", "100\n");
	snprintf(c, sizeof(c), " ");
	line("/proc/cmdline", c + 1, sizeof(c) - 2);
	strcat(c, " ");
	if (strstr(c, " kw.wayland=1 ") && access("/usr/lib/kw/bin/wland", X_OK) == 0) {
		setenv("PATH", "/run/kw-lower/bin", 1);
		run((char *const[]){ "/usr/lib/kw/bin/wland", "--boot", NULL });
	}
	return 0;
}

/* The value of @key in os-release @f, unquoted, in @buf; "" when absent. */
static char *osrel(FILE *f, const char *key, char *buf, size_t n)
{
	char l[512];
	size_t k = strlen(key);

	buf[0] = 0;
	rewind(f);
	while (fgets(l, sizeof(l), f)) {
		char *v = l + k + 1, *e;

		if (strncmp(l, key, k) || l[k] != '=')
			continue;
		v[strcspn(v, "\n")] = 0;
		if ((*v == '"' || *v == '\'') && (e = strrchr(v + 1, *v))) {
			*e = 0;
			v++;
		}
		snprintf(buf, n, "%s", v);
	}
	return buf;
}

/* @path's text, in @color on a terminal, if it has any. */
static void note(const char *path, const char *color)
{
	char buf[4096];
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t n;
	int tty = isatty(1);

	if (fd < 0)
		return;
	n = read(fd, buf, sizeof(buf) - 1);
	close(fd);
	while (n > 0 && buf[n - 1] == '\n')
		n--;
	if (n <= 0)
		return;
	buf[n] = 0;
	printf("%s%s%s\n", tty ? color : "", buf, tty ? "\033[0m" : "");
}

int kwwelcome_main(int argc, char **argv)
{
	FILE *f = fopen("/etc/os-release", "re");
	char pretty[256];
	struct utsname u;

	(void)argc;
	(void)argv;
	if (f) {
		osrel(f, "PRETTY_NAME", pretty, sizeof(pretty));
		if (!*pretty)
			osrel(f, "NAME", pretty, sizeof(pretty));
		fclose(f);
		if (uname(&u) < 0)
			strcpy(u.machine, "aarch64");
		printf("Welcome to %s on unkernel (%s)\n", pretty, u.machine);
	}
	note("/run/kw-overlay.msg", "\033[33m");
	note("/run/kw-overlay.note", "\033[90m");
	return 0;
}

/* The volume label at @off of @dev (16 bytes, NULs dropped), in @buf. */
static int label_at(int fd, off_t off, char buf[17])
{
	char raw[16];
	int j = 0;

	if (pread(fd, raw, 16, off) != 16)
		return 0;
	for (int i = 0; i < 16; i++)
		if (raw[i])
			buf[j++] = raw[i];
	buf[j] = 0;
	return 1;
}

struct disk { char ext4[17], erofs[17], dev[280]; };

/* The kwblk disks (wd*, in name order) with their ext4 and erofs labels; their count, or -1. */
static int disks(struct disk **out)
{
	struct dirent **ents;
	int n = scandir("/sys/class/block", &ents, NULL, alphasort), nd = 0;
	struct disk *d;

	*out = NULL;
	if (n < 0)
		return -1;
	d = calloc(n ? n : 1, sizeof(*d));
	for (int i = 0; i < n; i++) {
		int fd;

		if (d && !strncmp(ents[i]->d_name, "wd", 2)) {
			snprintf(d[nd].dev, sizeof(d[nd].dev), "/dev/%s", ents[i]->d_name);
			fd = open(d[nd].dev, O_RDONLY | O_CLOEXEC);
			if (fd >= 0) {
				/* ext4: s_volume_name (superblock at 1024, +120); erofs: volume_name (+64). */
				label_at(fd, 1144, d[nd].ext4);
				label_at(fd, 1088, d[nd].erofs);
				close(fd);
				nd++;
			}
		}
		free(ents[i]);
	}
	free(ents);
	*out = d;
	return d ? nd : -1;
}

/* The first of @d's @nd disks labelled @label, and its type in @type; NULL when none is. */
static const char *bylabel(const struct disk *d, int nd, const char *label, const char **type)
{
	for (int i = 0; i < nd; i++) {
		*type = !strcmp(d[i].ext4, label) ? "ext4" : !strcmp(d[i].erofs, label) ? "erofs" : NULL;
		if (*type)
			return d[i].dev;
	}
	return NULL;
}

int kwlabel_main(int argc, char **argv)
{
	struct disk *d;
	int nd = disks(&d);

	if (nd < 0)
		return 1;
	for (int a = 1; a < argc; a++) {
		const char *t, *dev = bylabel(d, nd, argv[a], &t);

		if (dev)
			printf("%s %s %s\n", argv[a], dev, t);
	}
	free(d);
	return 0;
}

/*
 * kwbox init: the base initramfs's /init (a link to kwbox), which finds the
 * distro image, makes the root an overlay of it and execs its init:
 * /usr/local/sbin/kw-init where the image has one (an init of ours, where
 * no package puts files: on Debian a package that pulls in systemd-sysv
 * replaces /sbin/init, and the next boot would be systemd's, which does
 * not come up here), else /sbin/init.
 *
 *   1. devtmpfs, proc, sysfs and a tmpfs on /run; address-space layout
 *      randomisation (ASLR) off, kernel.randomize_va_space 0, unless
 *      kw.aslr=1 turns it on (2, Linux's default): a program then maps at
 *      the same addresses in every run, so kwemu reuses the code an earlier
 *      process of it compiled, and its speed no longer depends on where a
 *      run's layout puts its hot pages in kwemu's direct-mapped data TLB;
 *   2. /data: the data disk (ext4 labelled kwdata), if the host attached one,
 *      its file system grown to the device (kwbox growfs);
 *   3. the distro: the block device labelled kwroot (erofs or ext4), mounted
 *      read-only at /kw/distro; /usr/lib/kw-distro names it. None, one that
 *      does not mount or boot, or kw.root=base: the base shell (busybox
 *      init with /etc/inittab, kw/lib/sysinit);
 *   4. the upper layer: /data/distros/NAME/{upper,work} with a data disk,
 *      else (no data disk, safe mode, kw.root=initramfs) a tmpfs at /kw/tmp;
 *   5. the root: overlay of /kw/layer (the kw tools and runtime, on top) and
 *      /kw/distro under that upper layer, checked (the merged /bin/sh runs,
 *      unless the upper has nothing that could change it; its init is
 *      executable and is not one from before kwbox), then
 *      pivot_root with this root at /run/kw-lower, /dev /proc /sys /run
 *      /data moved along and a tmpfs on /tmp.
 *
 * State of a distro on the data disk, in /data/distros/NAME/:
 *   upper, work          the overlay's upper and work directories
 *   lower                the image id the upper was last used with
 *   history              image changes under the upper
 *   discard              kw-overlay discard on the data upper: at this boot
 *   discarded-TIME/      set-aside changes
 * Safe mode: when the check in 5. fails on the data upper, this boot runs
 * the distro on a tmpfs upper with /data mounted, the data upper left
 * untouched; the next boot checks again. Everything that decides it runs
 * from here or from the read-only image, never from the upper. The page
 * watches the console for "kw-overlay: SAFE MODE:".
 *
 * /run/kw-base describes this boot for kw-overlay and data-stop (name=,
 * image=, upper=data|tmpfs|none, why=, state=, dev=, fstype=).
 * Messages go to /run/kw-overlay.msg, notices (an image update) to
 * /run/kw-overlay.note; /usr/lib/kw/welcome prints them.
 *
 * It was a busybox sh script; as C it costs no fork and exec per mount
 * (about 20 of them) and no shell under kwemu: a third of the boot's time
 * in user space.
 */
static struct {
	char name[256], img[256], st[512], upper[600], work[600], why[1024], bad[128], dev[280];
	const char *fstype, *ut;
	int data;
} b;

static void say(const char *fmt, ...)
{
	FILE *f = fopen("/run/kw-overlay.msg", "ae");
	va_list ap;

	if (!f)
		return;
	va_start(ap, fmt);
	vfprintf(f, fmt, ap);
	va_end(ap);
	fputc('\n', f);
	fclose(f);
}

/* mount(8) as the script ran it: a message on failure unless @quiet. */
static int mnt(const char *src, const char *dir, const char *type, unsigned long flags, const char *data, int quiet)
{
	if (mount(src, dir, type, flags, data) == 0)
		return 0;
	if (!quiet)
		fprintf(stderr, "mount: mounting %s on %s failed: %s\n", src, dir, strerror(errno));
	return -1;
}

/* mkdir -p. */
static int mkdirs(const char *path)
{
	char p[1024];

	snprintf(p, sizeof(p), "%s", path);
	for (char *s = p + 1; *s; s++) {
		if (*s != '/')
			continue;
		*s = 0;
		if (mkdir(p, 0777) < 0 && errno != EEXIST)
			return -1;
		*s = '/';
	}
	return mkdir(p, 0777) < 0 && errno != EEXIST ? -1 : 0;
}

static int rm_one(const char *path, const struct stat *st, int flag, struct FTW *ftw)
{
	(void)st;
	(void)flag;
	(void)ftw;
	remove(path);
	return 0;
}

/* rm -rf. */
static void rmtree(const char *path)
{
	nftw(path, rm_one, 32, FTW_DEPTH | FTW_PHYS);
}

/* @path's contents without the trailing newlines (as $(cat PATH)), in @buf. */
static char *slurp(const char *path, char *buf, size_t n)
{
	int fd = open(path, O_RDONLY | O_CLOEXEC);
	ssize_t r = fd < 0 ? 0 : read(fd, buf, n - 1);

	if (fd >= 0)
		close(fd);
	if (r < 0)
		r = 0;
	while (r > 0 && buf[r - 1] == '\n')
		r--;
	buf[r] = 0;
	return buf;
}

static int exists(const char *path)
{
	struct stat st;

	return stat(path, &st) == 0;
}

static int is_link(const char *path)
{
	struct stat st;

	return lstat(path, &st) == 0 && S_ISLNK(st.st_mode);
}

static int is_chr(const char *path)
{
	struct stat st;

	return stat(path, &st) == 0 && S_ISCHR(st.st_mode);
}

static void state(void)
{
	FILE *f = fopen("/run/kw-base", "we");

	if (!f)
		return;
	fprintf(f, "name=%s\nimage=%s\nupper=%s\nwhy=%s\nstate=%s\ndev=%s\nfstype=%s\n",
		b.name, b.img, b.ut ? b.ut : "", b.why, b.st, b.dev, b.fstype ? b.fstype : "");
	fclose(f);
}

static void timestamp(char *buf, size_t n, const char *fmt)
{
	time_t t = time(NULL);
	struct tm tm;

	localtime_r(&t, &tm);
	strftime(buf, n, fmt, &tm);
}

/* The base shell: busybox init with the base's /etc/inittab. */
static __attribute__((noreturn)) void base_shell(const char *fmt, ...)
{
	va_list ap;

	if (mountpoint("/mnt"))
		umount("/mnt");
	if (mountpoint("/kw/tmp"))
		umount("/kw/tmp");
	b.ut = "none";
	va_start(ap, fmt);
	vsnprintf(b.why, sizeof(b.why), fmt, ap);
	va_end(ap);
	state();
	symlink("/", "/run/kw-lower");
	execl("/bin/busybox", "/bin/busybox", "init", (char *)NULL);
	fprintf(stderr, "init: /bin/busybox: %s\n", strerror(errno));
	_exit(1);
}

static void safe(const char *what)
{
	say("kw-overlay: SAFE MODE: %s", what);
	say("  This boot runs the plain %s image (changes stay in memory). Your", b.name);
	say("  changes to the root are kept, unmounted, in %s/upper; nothing was deleted.", b.st);
	say("  Fix them there and reboot: each boot checks again.");
	say("  kw-overlay status    what happened");
	say("  kw-overlay discard   set them aside and start over from the image");
	snprintf(b.why, sizeof(b.why), "safe mode: %s", what);
	b.upper[0] = 0;
}

static void syncdata(void)
{
	int fd = open(b.st, O_RDONLY | O_DIRECTORY | O_CLOEXEC);

	if (fd < 0 || syncfs(fd) < 0)
		sync();
	if (fd >= 0)
		close(fd);
}

/* The data disk's upper layer for the distro, in b.upper and b.work; b.why when there is none. */
static void data_upper(void)
{
	char p[1024], q[1024], was[256], t[64];
	FILE *f;

	if (mkdirs(b.st) < 0) {
		fprintf(stderr, "mkdir: can't create directory '%s': %s\n", b.st, strerror(errno));
		snprintf(b.why, sizeof(b.why), "cannot create %s", b.st);
		return;
	}
	snprintf(p, sizeof(p), "%s/discard", b.st);
	if (exists(p)) {
		timestamp(t, sizeof(t), "%Y%m%d-%H%M%S");
		snprintf(q, sizeof(q), "%s/discarded-%s", b.st, t);
		for (int i = 2; exists(q); i++) {
			timestamp(t, sizeof(t), "%Y%m%d-%H%M%S");
			snprintf(q, sizeof(q), "%s/discarded-%s-%d", b.st, t, i);
		}
		mkdirs(q);
		for (const char *const *n = (const char *const[]){ "upper", "lower", NULL }; *n; n++) {
			char from[1024], to[1100];

			snprintf(from, sizeof(from), "%s/%s", b.st, *n);
			snprintf(to, sizeof(to), "%s/%s", q, *n);
			rename(from, to);
		}
		snprintf(p, sizeof(p), "%s/work", b.st);
		rmtree(p);
		snprintf(p, sizeof(p), "%s/discard", b.st);
		rmtree(p);
		say("kw-overlay: starting over from the image; the previous changes are in %s", q);
	}
	snprintf(b.upper, sizeof(b.upper), "%s/upper", b.st);
	snprintf(b.work, sizeof(b.work), "%s/work", b.st);
	mkdirs(b.upper);
	mkdirs(b.work);
	b.upper[0] = 0;
	snprintf(p, sizeof(p), "%s/lower", b.st);
	slurp(p, was, sizeof(was));
	if (strcmp(was, b.img)) {
		if (*was) {
			if ((f = fopen("/run/kw-overlay.note", "ae"))) {
				fprintf(f, "%s image updated: %s\n", b.name, b.img);
				fclose(f);
			}
			snprintf(q, sizeof(q), "%s/history", b.st);
			if ((f = fopen(q, "ae"))) {
				timestamp(t, sizeof(t), "%Y-%m-%dT%H:%M:%S%z");
				fprintf(f, "%s %s -> %s\n", t, was, b.img);
				fclose(f);
			}
		}
		if ((f = fopen(p, "we"))) {
			fprintf(f, "%s\n", b.img);
			fclose(f);
		}
		syncdata();
	}
	snprintf(b.upper, sizeof(b.upper), "%s/upper", b.st);
}

static int root(const char *upper, const char *work)
{
	char o[1600];

	snprintf(o, sizeof(o), "lowerdir=/kw/layer:/kw/distro,upperdir=%s,workdir=%s,redirect_dir=off,index=off,xino=off,metacopy=off", upper, work);
	return mnt("overlay", "/mnt", "overlay", 0, o, 0);
}

/* Whether a line of one of @files (up to a #) runs /usr/bin/kwtty; a program counts as none. */
static int kwtty_in(const char *const *files)
{
	char l[4096];

	for (; *files; files++) {
		FILE *f = access(*files, R_OK) == 0 ? fopen(*files, "re") : NULL;

		if (!f)
			continue;
		/* kw-init as kwbox (a link to it: an ELF file) is current. */
		if (fread(l, 1, 4, f) == 4 && !memcmp(l, "\177ELF", 4)) {
			fclose(f);
			continue;
		}
		rewind(f);
		while (fgets(l, sizeof(l), f)) {
			l[strcspn(l, "#")] = 0;
			if (strstr(l, "/usr/bin/kwtty")) {
				fclose(f);
				return 1;
			}
		}
		fclose(f);
	}
	return 0;
}

/* chroot /mnt /bin/sh -c @script 2>/dev/null: whether it exits 0. */
static int in_root(const char *script)
{
	pid_t pid = fork();
	int st;

	if (pid < 0)
		return 0;
	if (!pid) {
		int null = open("/dev/null", O_WRONLY);

		if (null >= 0)
			dup2(null, 2);
		if (chroot("/mnt") < 0 || chdir("/") < 0)
			_exit(125);
		execl("/bin/sh", "/bin/sh", "-c", script, (char *)NULL);
		_exit(127);
	}
	while (waitpid(pid, &st, 0) < 0)
		if (errno != EINTR)
			return 0;
	return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

/*
 * Whether /bin/sh in the root at /mnt could start, without running it: in
 * a chrooted child, it is an AArch64 ELF executable, and so is its
 * program interpreter (the dynamic loader). A #! script is not checked
 * here (its interpreter has a loader too): check() runs it, as it runs
 * the shell when an upper could have changed it. A shell that starts and
 * then fails passes.
 */
static int sh_static(void)
{
	pid_t pid = fork();
	int st;

	if (pid < 0)
		return 0;
	if (!pid) {
		char buf[4096];
		ssize_t n;
		int fd;

		if (chroot("/mnt") < 0 || chdir("/") < 0 || access("/bin/sh", X_OK) < 0 ||
		    (fd = open("/bin/sh", O_RDONLY | O_CLOEXEC)) < 0)
			_exit(1);
		n = pread(fd, buf, sizeof(buf), 0);
		if (n >= (ssize_t)sizeof(Elf64_Ehdr) && !memcmp(buf, ELFMAG, SELFMAG) && buf[EI_CLASS] == ELFCLASS64) {
			Elf64_Ehdr *e = (Elf64_Ehdr *)buf;

			/* Not one the kernel loads: let in_root() find out. */
			if ((e->e_type != ET_EXEC && e->e_type != ET_DYN) || e->e_machine != EM_AARCH64 ||
			    e->e_phentsize != sizeof(Elf64_Phdr) || e->e_phnum == 0)
				_exit(1);
			for (int i = 0; i < e->e_phnum; i++) {
				Elf64_Phdr ph;
				char interp[256];

				if (pread(fd, &ph, sizeof(ph), e->e_phoff + (off_t)i * e->e_phentsize) != sizeof(ph))
					_exit(1);
				if (ph.p_type != PT_INTERP)
					continue;
				if (ph.p_filesz == 0 || ph.p_filesz >= sizeof(interp) ||
				    pread(fd, interp, ph.p_filesz, ph.p_offset) != (ssize_t)ph.p_filesz)
					_exit(1);
				interp[ph.p_filesz] = 0;
				_exit(access(interp, X_OK) == 0 ? 0 : 1);
			}
			_exit(0);	/* static */
		}
		_exit(1);
	}
	while (waitpid(pid, &st, 0) < 0)
		if (errno != EINTR)
			return 0;
	return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

/*
 * Whether the merged root at /mnt can boot: its init is executable (and is
 * not one from before kwbox) and its /bin/sh runs, which is not run when
 * the upper @u (NULL: none) has nothing that could change it: then
 * sh_static() stands in for it (the image's own shell, never run). b.bad
 * says why not.
 */
static int check(const char *u)
{
	static const char *const paths[] = {
		"bin", "sbin", "lib", "usr/bin", "usr/sbin", "usr/lib", "usr/local", "etc/inittab",
		"etc/ld-musl-aarch64.path", "etc/ld.so.cache", "etc/ld.so.preload", NULL,
	};
	char p[1024];

	b.bad[0] = 0;
	if (u) {
		/* A whiteout, or a link that points the paths below elsewhere. */
		snprintf(p, sizeof(p), "%s/usr", u);
		if (is_chr(p) || is_link(p))
			u = NULL;
		snprintf(p, sizeof(p), "%s/etc", u ? u : "");
		if (u && (is_chr(p) || is_link(p)))
			u = NULL;
		for (const char *const *q = paths; u && *q; q++) {
			snprintf(p, sizeof(p), "%s/%s", u, *q);
			if (exists(p) || is_link(p))
				u = NULL;
		}
	}
	if ((u && (access("/mnt/usr/local/sbin/kw-init", X_OK) == 0 || access("/mnt/sbin/init", X_OK) == 0) && sh_static()) ||
	    in_root("[ -x /usr/local/sbin/kw-init ] || [ -x /sbin/init ]")) {
		if (!kwtty_in((const char *const[]){ "/mnt/usr/local/sbin/kw-init", "/mnt/etc/inittab", NULL }))
			return 1;
		snprintf(b.bad, sizeof(b.bad), "its init runs /usr/bin/kwtty, from before kwbox (now /usr/bin/kwbox tty)");
		return 0;
	}
	if (in_root(":"))
		snprintf(b.bad, sizeof(b.bad), "/sbin/init is missing or not executable");
	else if (exists("/mnt/bin/sh") || is_link("/mnt/bin/sh"))
		snprintf(b.bad, sizeof(b.bad), "/bin/sh does not run");
	else
		snprintf(b.bad, sizeof(b.bad), "/bin/sh is missing");
	return 0;
}

int kwinit_main(int argc, char **argv)
{
	char cmd[4096], *save = NULL, mode[64] = "", aslr[64] = "0", p[1024];
	const char *found, *ft;
	struct disk *d;
	struct stat st;
	int nd;

	(void)argc;
	(void)argv;
	setenv("PATH", "/bin", 1);
	umask(022);
	mnt("devtmpfs", "/dev", "devtmpfs", 0, NULL, 0);
	mnt("proc", "/proc", "proc", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL, 0);
	mnt("sysfs", "/sys", "sysfs", MS_NOSUID | MS_NODEV | MS_NOEXEC, NULL, 0);
	mnt("tmpfs", "/run", "tmpfs", MS_NOSUID | MS_NODEV, "mode=755", 0);

	line("/proc/cmdline", cmd, sizeof(cmd));
	for (char *a = strtok_r(cmd, " \t", &save); a; a = strtok_r(NULL, " \t", &save))
		if (!strncmp(a, "kw.root=", 8))
			snprintf(mode, sizeof(mode), "%s", a + 8);
		else if (!strncmp(a, "kw.aslr=", 8))
			snprintf(aslr, sizeof(aslr), "%s", a + 8);
	if (*mode && strcmp(mode, "initramfs") && strcmp(mode, "base")) {
		say("kw-overlay: ignoring kw.root=%s (known: initramfs, base)", mode);
		mode[0] = 0;
	}
	if (strcmp(aslr, "0") && strcmp(aslr, "1"))
		say("kw-aslr: ignoring kw.aslr=%s (known: 0, 1); randomisation stays off", aslr);
	put("/proc/sys/kernel/randomize_va_space", strcmp(aslr, "1") ? "0\n" : "2\n");

	/* The kwblk disks by label (kwbox label): the host attaches no other kind. */
	nd = disks(&d);
	if ((found = bylabel(d, nd, "kwdata", &ft))) {
		char o[64] = "commit=1", g[64];
		size_t gn = 0;
		char *gs = NULL;
		FILE *gf;

		snprintf(p, sizeof(p), "/sys/class/block/%s/queue/discard_max_bytes", found + 5);
		if (strtoull(slurp(p, g, sizeof(g)), NULL, 10) > 0)
			strcat(o, ",discard");
		if (mnt(found, "/data", "ext4", MS_NOATIME, o, 0) == 0) {
			b.data = 1;
			if (stat("/data", &st) == 0 && (st.st_uid || st.st_gid))
				chown("/data", 0, 0);
			if ((gf = open_memstream(&gs, &gn))) {
				kw_growfs(found, "/data", gf, gf);
				fclose(gf);
				while (gn > 0 && gs[gn - 1] == '\n')
					gs[--gn] = 0;
				if (gn)
					say("kw-data: %s", gs);
				free(gs);
			}
			put("/proc/sys/vm/dirty_expire_centisecs", "100\n");
			put("/proc/sys/vm/dirty_writeback_centisecs", "100\n");
		} else {
			say("kw-data: cannot mount %s (LABEL=kwdata) on /data", found);
		}
	}

	if (!strcmp(mode, "base"))
		base_shell("kw.root=base on the kernel command line");
	if (!(found = bylabel(d, nd, "kwroot", &ft)))
		base_shell("no distro image (no disk labelled kwroot)");
	snprintf(b.dev, sizeof(b.dev), "%s", found);
	free(d);
	for (const char *const *t = (const char *const[]){ ft, "erofs", "ext4", NULL }; *t; t++)
		if (mnt(b.dev, "/kw/distro", *t, MS_RDONLY, NULL, 1) == 0) {
			b.fstype = *t;
			break;
		}
	if (!b.fstype)
		base_shell("the distro image %s (LABEL=kwroot) does not mount as erofs or ext4", b.dev);
	line("/kw/distro/usr/lib/kw-distro", b.name, sizeof(b.name));
	if (!*b.name || b.name[strspn(b.name, "abcdefghijklmnopqrstuvwxyz0123456789")]) {
		say("kw-overlay: the image has no valid /usr/lib/kw-distro ('%s'), so its changes cannot be kept", b.name);
		b.name[0] = 0;
	}
	line("/kw/distro/usr/lib/kw-image", b.img, sizeof(b.img));

	if (!b.data) {
		snprintf(b.why, sizeof(b.why), "no data disk");
	} else if (!*b.name) {
		snprintf(b.why, sizeof(b.why), "the image names no distro");
	} else if (!strcmp(mode, "initramfs")) {
		snprintf(b.st, sizeof(b.st), "/data/distros/%s", b.name);
		snprintf(b.why, sizeof(b.why), "kw.root=initramfs");
		say("kw-overlay: kw.root=initramfs: the plain image this time; your root changes stay in %s/upper, unmounted", b.st);
	} else {
		snprintf(b.st, sizeof(b.st), "/data/distros/%s", b.name);
		data_upper();
	}
	if (*b.upper) {
		if (root(b.upper, b.work) < 0) {
			safe("the overlay could not be mounted (see dmesg)");
		} else if (!check(b.upper)) {
			char what[256];

			umount("/mnt");
			snprintf(what, sizeof(what), "%s with your changes (a broken shell, C library or init?)", b.bad);
			safe(what);
		} else {
			b.ut = "data";
		}
	}
	if (!b.ut) {
		b.ut = "tmpfs";
		if (mnt("tmpfs", "/kw/tmp", "tmpfs", 0, "mode=755", 0) < 0 || mkdir("/kw/tmp/upper", 0777) < 0 ||
		    mkdir("/kw/tmp/work", 0777) < 0 || root("/kw/tmp/upper", "/kw/tmp/work") < 0)
			base_shell("the overlay of the %s image could not be mounted (see dmesg)", b.name);
		if (!check(*b.name ? "/kw/tmp/upper" : NULL))
			base_shell("the %s image cannot boot: %s", b.name, b.bad);
	}
	state();

	/* The base stays read-only under the distro, at /run/kw-lower. */
	if (mount("none", "/", NULL, MS_REMOUNT | MS_RDONLY, NULL) < 0)
		say("kw-overlay: cannot make the base root read-only");
	for (const char *const *m = (const char *const[]){ "dev", "proc", "sys", "run", NULL }; *m; m++) {
		snprintf(p, sizeof(p), "/mnt/%s", *m);
		mnt(p + 4, p, NULL, MS_MOVE, NULL, 0);
	}
	if (b.data)
		mnt("/data", "/mnt/data", NULL, MS_MOVE, NULL, 0);
	mnt("tmpfs", "/mnt/tmp", "tmpfs", MS_NOSUID | MS_NODEV, "mode=1777", 0);
	mkdirs("/mnt/run/kw-lower");
	if (chdir("/mnt") < 0 || syscall(SYS_pivot_root, ".", "run/kw-lower") < 0) {
		fprintf(stderr, "pivot_root: %s\n", strerror(errno));
		chdir("/");
		for (const char *const *m = (const char *const[]){ "dev", "proc", "sys", "run", NULL }; *m; m++) {
			snprintf(p, sizeof(p), "/mnt/%s", *m);
			mnt(p, p + 4, NULL, MS_MOVE, NULL, 0);
		}
		if (b.data)
			mnt("/mnt/data", "/data", NULL, MS_MOVE, NULL, 0);
		umount("/mnt/tmp");
		mount("none", "/", NULL, MS_REMOUNT, NULL);
		base_shell("pivot_root into the overlay failed");
	}
	chdir("/");
	setenv("PATH", "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin:/sbin:/bin", 1);
	if (access("/usr/local/sbin/kw-init", X_OK) == 0)
		execl("/usr/local/sbin/kw-init", "/usr/local/sbin/kw-init", (char *)NULL);
	execl("/sbin/init", "/sbin/init", (char *)NULL);
	fprintf(stderr, "init: /sbin/init: %s\n", strerror(errno));
	return 1;
}

/* ip link set @ifname up. */
static int link_up(const char *ifname)
{
	struct ifreq ifr = { 0 };
	int fd = socket(AF_INET, SOCK_DGRAM | SOCK_CLOEXEC, 0), ok;

	if (fd < 0)
		return -1;
	snprintf(ifr.ifr_name, sizeof(ifr.ifr_name), "%s", ifname);
	ok = ioctl(fd, SIOCGIFFLAGS, &ifr) == 0;
	if (ok && !(ifr.ifr_flags & IFF_UP)) {
		ifr.ifr_flags |= IFF_UP;
		ok = ioctl(fd, SIOCSIFFLAGS, &ifr) == 0;
	}
	if (!ok)
		fprintf(stderr, "ip: SIOCSIFFLAGS %s: %s\n", ifname, strerror(errno));
	close(fd);
	return ok ? 0 : -1;
}

/* udhcpc on eth0 (its output dropped), its lease applied by /usr/lib/kw/udhcpc: whether it got one. */
static int dhcp(void)
{
	static char *const argv[] = { "/run/kw-lower/bin/udhcpc", "-i", "eth0", "-s", "/usr/lib/kw/udhcpc", "-q", "-n", "-t", "3", "-T", "1", NULL };
	pid_t pid = fork();
	int st, null;

	if (pid < 0)
		return 0;
	if (!pid) {
		if ((null = open("/dev/null", O_RDWR)) >= 0) {
			dup2(null, 1);
			dup2(null, 2);
		}
		execv(argv[0], argv);
		_exit(127);
	}
	while (waitpid(pid, &st, 0) < 0)
		if (errno != EINTR)
			return 0;
	return WIFEXITED(st) && WEXITSTATUS(st) == 0;
}

#define NET_LOCK "/run/kw-net.lock"
#define NET_MSG "/run/kw-net.msg"
#define NET_FAIL "kw-net: no DHCP lease on eth0\n"

int kwnet_main(int argc, char **argv)
{
	int bg = argc >= 2 && !strcmp(argv[1], "background");
	int fd, null;

	if (argc >= 2 && !strcmp(argv[1], "wait")) {
		char m[512];
		int then = argc >= 4 && !strcmp(argv[2], "--");

		if ((fd = open(NET_LOCK, O_RDONLY | O_CLOEXEC)) >= 0) {
			while (flock(fd, LOCK_SH) < 0 && errno == EINTR)
				;
			close(fd);
		}
		slurp(NET_MSG, m, sizeof(m));
		if (then) {
			execv(argv[3], argv + 3);
			fprintf(stderr, "%s: %s\n", argv[3], strerror(errno));
			return 127;
		}
		if (!*m)
			return 0;
		fprintf(stderr, "%s\n", m);
		return 1;
	}
	setenv("PATH", "/run/kw-lower/bin", 1);
	link_up("lo");
	if (access("/sys/class/net/eth0", F_OK) < 0)
		return 0;
	link_up("eth0");
	if (!bg) {
		if (!dhcp())
			fputs(NET_FAIL, stdout);
		return 0;
	}
	/*
	 * The job holds the lock (taken before this returns) until it ends,
	 * at a low priority: on one CPU it would otherwise share it with the
	 * console's shell, which the boot waits for.
	 */
	if ((fd = open(NET_LOCK, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666)) < 0 || flock(fd, LOCK_EX) < 0) {
		fprintf(stderr, "net: %s: %s\n", NET_LOCK, strerror(errno));
		return 1;
	}
	switch (fork()) {
	case -1:
		close(fd);
		return 1;
	case 0:
		null = open("/dev/null", O_RDWR);
		for (int i = 0; null >= 0 && i < 3; i++)
			dup2(null, i);
		setpriority(PRIO_PROCESS, 0, 10);
		if (!dhcp()) {
			FILE *f = fopen(NET_MSG, "we");

			if (f) {
				fputs(NET_FAIL, f);
				fclose(f);
			}
		}
		_exit(0);
	}
	/* The job's lock alone (kw-init calls this in PID 1, which goes on). */
	close(fd);
	return 0;
}

/*
 * kw-init: PID 1 of a distro image that runs sysv-rc's init scripts
 * (Debian's: /usr/local/sbin/kw-init, a link to kwbox, which /sbin/init
 * links to). The kw layer's rc, binfmt_misc's x86 formats (box64),
 * welcome and the network (in the background); runlevel 2 once the
 * network is done, when /etc/rc2.d starts something; then a login shell on
 * hvc0 (kwtty login) and kwtty serve, each respawned, until poweroff, halt
 * or reboot (/usr/local/sbin) signal it (SIGUSR1, SIGUSR2): runlevel 0 or
 * 6, every process stopped, the layer's shutdown, reboot(2) through the
 * base's busybox. The image's build.sh describes the rest. In C rather
 * than bash: bash's start as PID 1 is about 30 ms of boot under kwemu.
 */
#define BOX64_BINFMT "/usr/local/libexec/kw-binfmt"
#define INIT_PATH "/usr/local/sbin:/usr/local/bin:/usr/sbin:/usr/bin"

static sigset_t init_sigs;

static void init_signal(int sig)
{
	(void)sig;
}

/* Fork a child with no signal blocked; 0 in the child, as fork(). */
static pid_t init_fork(void)
{
	pid_t pid = fork();

	if (!pid) {
		sigset_t none;

		sigemptyset(&none);
		sigprocmask(SIG_SETMASK, &none, NULL);
	}
	return pid;
}

static void init_wait(pid_t pid)
{
	while (pid > 0 && waitpid(pid, NULL, 0) < 0 && errno == EINTR)
		;
}

/*
 * sysv-rc's rc for a runlevel change from @prev to @level, only when that
 * level's directory has a script to run (a boot without services starts
 * no shell for it): at boot a start link (a disabled service has K links
 * in rc2.d), after the network is done, at the end any. No /etc/init.d/rc
 * (a disk where a package had apt replace sysv-rc): no services.
 * /usr/sbin/runlevel reports the level from /run/kw-runlevel.
 */
static void init_rc(const char *prev, const char *level)
{
	char p[64], text[16];
	glob_t g;
	int none;
	pid_t pid;

	snprintf(text, sizeof(text), "%s %s\n", prev, level);
	if ((none = open("/run/kw-runlevel", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)) >= 0) {
		if (write(none, text, strlen(text)) < 0)
			;
		close(none);
	}
	snprintf(p, sizeof(p), "/etc/rc%s.d/%s[0-9][0-9]*", level, strcmp(prev, "N") ? "[SK]" : "S");
	none = glob(p, GLOB_NOSORT, NULL, &g);
	if (!none)
		globfree(&g);
	if (none || access("/etc/init.d/rc", X_OK) < 0)
		return;
	if (!strcmp(prev, "N"))
		kwnet_main(2, (char *[]){ "net", "wait", NULL });
	fflush(NULL);
	if (!(pid = init_fork())) {
		setenv("RUNLEVEL", level, 1);
		setenv("PREVLEVEL", prev, 1);
		execl("/etc/init.d/rc", "/etc/init.d/rc", level, (char *)NULL);
		fprintf(stderr, "/etc/init.d/rc: %s\n", strerror(errno));
		_exit(127);
	}
	init_wait(pid);
}

/* The console's login shell, in a session of its own with hvc0 as its controlling terminal. */
static pid_t init_console(void)
{
	pid_t pid = init_fork();
	int fd;

	if (pid)
		return pid;
	setsid();
	if ((fd = open("/dev/hvc0", O_RDWR)) < 0) {
		fprintf(stderr, "kw-init: /dev/hvc0: %s\n", strerror(errno));
		_exit(1);
	}
	for (int i = 0; i < 3; i++)
		dup2(fd, i);
	if (fd > 2)
		close(fd);
	ioctl(0, TIOCSCTTY, 1);
	execl("/usr/bin/kwbox", "/usr/bin/kwbox", "tty", "login", (char *)NULL);
	fprintf(stderr, "kw-init: /usr/bin/kwbox: %s\n", strerror(errno));
	_exit(127);
}

/* kwtty serve once the network is done (it sleeps when there is no vsock device). */
static pid_t init_kwtty(void)
{
	pid_t pid = init_fork();
	int null, err;

	if (pid)
		return pid;
	if ((null = open("/dev/null", O_RDWR)) >= 0) {
		dup2(null, 0);
		err = dup(2);
		dup2(null, 2);
		kwnet_main(2, (char *[]){ "net", "wait", NULL });
		if (err >= 0)
			dup2(err, 2);
	}
	execl("/usr/bin/kwbox", "/usr/bin/kwbox", "tty", "serve", (char *)NULL);
	fprintf(stderr, "kw-init: /usr/bin/kwbox: %s\n", strerror(errno));
	_exit(127);
}

/*
 * D-Bus's machine id, once per machine (the image has none, else every
 * machine would share it; dbus-daemon's postinst makes it on a Debian
 * system), a second after boot: made at once, it delays the prompt.
 */
static void init_machine_id(void)
{
	struct stat st;
	char id[64], hex[40];
	size_t n = 0;
	FILE *f;

	if (stat("/var/lib/dbus", &st) < 0 || !S_ISDIR(st.st_mode) ||
	    (stat("/var/lib/dbus/machine-id", &st) == 0 && st.st_size) ||
	    (stat("/etc/machine-id", &st) == 0 && st.st_size) || init_fork())
		return;
	sleep(1);
	line("/proc/sys/kernel/random/uuid", id, sizeof(id));
	for (char *c = id; *c && n < sizeof(hex) - 1; c++)
		if (*c != '-')
			hex[n++] = *c;
	hex[n] = 0;
	if (n && (f = fopen("/var/lib/dbus/machine-id", "we"))) {
		fprintf(f, "%s\n", hex);
		fclose(f);
	}
	_exit(0);
}

static double init_now(void)
{
	struct timespec t;

	clock_gettime(CLOCK_MONOTONIC, &t);
	return t.tv_sec + t.tv_nsec / 1e9;
}

int kwsysv_main(int argc, char **argv)
{
	static const char *const formats[][3] = {
		{ "x86_64", "\\x7fELF\\x02\\x01\\x01\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x02\\x00\\x3e\\x00",
		  "\\xff\\xff\\xff\\xff\\xff\\xfe\\xfe\\x00\\xff\\xff\\xff\\xff\\xff\\xff\\xff\\xff\\xfe\\xff\\xff\\xff" },
		{ "i386", "\\x7fELF\\x01\\x01\\x01\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x00\\x02\\x00\\x03\\x00",
		  "\\xff\\xff\\xff\\xff\\xff\\xfe\\xfe\\x00\\xff\\xff\\xff\\xff\\xff\\xff\\xff\\xff\\xfe\\xff\\xff\\xff" },
	};
	/* The two children it respawns: pid (0: due at @due), when it started. */
	struct { pid_t pid; double start, due; pid_t (*spawn)(void); } kids[] = {
		{ 0, 0, 0, init_console }, { 0, 0, 0, init_kwtty },
	};
	const char *action = NULL;
	char p[256], r[512];
	int fd;

	(void)argc;
	(void)argv;
	if (getpid() != 1) {
		fprintf(stderr, "kw-init: not PID 1\n");
		return 1;
	}
	/* Signals wait in sigtimedwait() below; the children get none blocked. */
	sigemptyset(&init_sigs);
	sigaddset(&init_sigs, SIGCHLD);
	sigaddset(&init_sigs, SIGUSR1);
	sigaddset(&init_sigs, SIGUSR2);
	sigprocmask(SIG_BLOCK, &init_sigs, NULL);
	/* Handlers, not SIG_DFL, which the kernel drops for PID 1 once unblocked. */
	signal(SIGCHLD, init_signal);
	signal(SIGUSR1, init_signal);
	signal(SIGUSR2, init_signal);
	setenv("PATH", INIT_PATH, 1);
	kwrc_main(1, (char *[]){ "rc", NULL });
	/*
	 * x86 binaries: x86_64 and i386 (i486-i686 too) ELF executables to
	 * box64, as qemu_formats() (the same magic and mask), without flag P.
	 */
	for (size_t i = 0; access("/proc/sys/fs/binfmt_misc/register", F_OK) == 0 && i < sizeof(formats) / sizeof(formats[0]); i++) {
		snprintf(p, sizeof(p), "/proc/sys/fs/binfmt_misc/%s", formats[i][0]);
		if (access(p, F_OK) == 0)
			continue;
		snprintf(r, sizeof(r), ":%s:M::%s:%s:" BOX64_BINFMT ":\n", formats[i][0], formats[i][1], formats[i][2]);
		put("/proc/sys/fs/binfmt_misc/register", r);
	}
	kwwelcome_main(1, (char *[]){ "welcome", NULL });
	fflush(NULL);
	kwnet_main(2, (char *[]){ "net", "background", NULL });
	setenv("PATH", INIT_PATH, 1);
	init_rc("N", "2");

	if ((fd = open("/run/kw-init", O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0644)) >= 0)
		close(fd);
	setenv("HOME", "/root", 1);
	if (chdir("/root") < 0)
		fprintf(stderr, "kw-init: /root: %s\n", strerror(errno));
	for (size_t i = 0; i < 2; i++) {
		kids[i].start = init_now();
		kids[i].pid = kids[i].spawn();
	}
	init_machine_id();
	while (!action) {
		struct timespec t = { 3600, 0 };
		double now = init_now(), next = 0;
		siginfo_t si;
		pid_t pid;
		int sig;

		/* Respawn a child that is due; one that died at once waits a second. */
		for (size_t i = 0; i < 2; i++) {
			if (kids[i].pid > 0)
				continue;
			if (kids[i].due <= now) {
				kids[i].start = now;
				kids[i].pid = kids[i].spawn();
				if (kids[i].pid < 0)
					kids[i].due = now + 1;
			}
			if (kids[i].pid <= 0 && (!next || kids[i].due < next))
				next = kids[i].due;
		}
		if (next) {
			t.tv_sec = (time_t)(next - now);
			t.tv_nsec = (long)((next - now - t.tv_sec) * 1e9);
		}
		sig = sigtimedwait(&init_sigs, &si, &t);
		if (sig == SIGUSR1)
			action = "poweroff";
		else if (sig == SIGUSR2)
			action = "reboot";
		/* Reap every child: ours, and the orphans that end up here. */
		while ((pid = waitpid(-1, NULL, WNOHANG)) > 0) {
			now = init_now();
			for (size_t i = 0; i < 2; i++) {
				if (pid != kids[i].pid)
					continue;
				kids[i].pid = 0;
				kids[i].due = now - kids[i].start >= 1 ? now : now + 1;
			}
		}
	}

	init_rc("2", strcmp(action, "reboot") ? "0" : "6");
	kill(-1, SIGTERM);
	nanosleep(&(struct timespec){ 0, 200000000 }, NULL);
	kill(-1, SIGKILL);
	for (size_t i = 0; i < 2; i++)
		init_wait(kids[i].pid);
	while (waitpid(-1, NULL, WNOHANG) > 0)
		;
	fflush(NULL);
	run((char *const[]){ "/usr/lib/kw/shutdown", NULL });
	execl("/run/kw-lower/bin/busybox", "busybox", action, "-f", (char *)NULL);
	fprintf(stderr, "kw-init: /run/kw-lower/bin/busybox: %s\n", strerror(errno));
	return 1;
}
