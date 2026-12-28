// SPDX-FileCopyrightText: 2026 Brando Giuffrida
// SPDX-License-Identifier: GPL-3.0-or-later

// A configuration file that exists but cannot be opened or read to the end is
// never rewritten from what was read (docs/memory-allocation-policy.md,
// "Existing defects", 1). Runs under getline_fail_preload.so (CMake sets
// LD_PRELOAD), which makes getline fail partway through a chosen file.

#include "test_check.h"
#include "config.h"
#include "../../common/configlock.h"
#include "desktop_conf.h"
#include "output_config.h"

#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/resource.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

static char root[256];
static char dir[512];

static void path_of(const char *name, char *out, size_t size)
{
    snprintf(out, size, "%s/%s", dir, name);
}

static void write_file(const char *name, const char *text)
{
    char path[640];
    path_of(name, path, sizeof(path));
    int fd = open(path, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC | O_NOFOLLOW, 0600);
    CHECK(fd >= 0);
    size_t length = strlen(text);
    CHECK(write(fd, text, length) == (ssize_t)length);
    CHECK(close(fd) == 0);
}

// Takes every permission away from the file, through a descriptor (the
// path is never looked up twice). Returns it for give_back().
static int take_permissions(const char *name)
{
    char path[640];
    path_of(name, path, sizeof(path));
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW);
    CHECK(fd >= 0);
    CHECK(fchmod(fd, 0) == 0);
    return fd;
}

static void give_back(int fd)
{
    CHECK(fchmod(fd, 0600) == 0);
    CHECK(close(fd) == 0);
}

// The file's whole content, or "<missing>".
static char *read_file(const char *name)
{
    char path[640];
    path_of(name, path, sizeof(path));
    int fd = open(path, O_RDONLY | O_CLOEXEC);
    if (fd < 0) {
        return strdup("<missing>");
    }
    char *text = calloc(1, 65536);
    CHECK(text);
    ssize_t n = read(fd, text, 65535);
    close(fd);
    CHECK(n >= 0);
    return text;
}

static void expect_content(const char *name, const char *expected)
{
    char *text = read_file(name);
    if (strcmp(text, expected) != 0) {
        fprintf(stderr, "%s is\n---\n%s---\nexpected\n---\n%s---\n", name, text, expected);
        exit(EXIT_FAILURE);
    }
    free(text);
}

static void remove_file(const char *name)
{
    char path[640];
    path_of(name, path, sizeof(path));
    unlink(path);
}

static void fail_getline(const char *name, int line, const char *error)
{
    char spec[128];
    snprintf(spec, sizeof(spec), "%s %d %s", name, line, error);
    CHECK(setenv("VELA_TEST_GETLINE_FAIL", spec, 1) == 0);
}

static void no_getline_failure(void)
{
    unsetenv("VELA_TEST_GETLINE_FAIL");
}

// Runs `operation` in a child whose descriptors are exhausted: any new open
// fails with EMFILE. Returns its result.
static bool with_no_free_descriptor(bool (*operation)(void))
{
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        int highest = 2;
        for (int fd = 3; fd < 1024; ++fd) {
            if (fcntl(fd, F_GETFD) >= 0) {
                highest = fd;
            }
        }
        // Only the soft limit: Valgrind refuses to move the hard one.
        struct rlimit limit;
        CHECK(getrlimit(RLIMIT_NOFILE, &limit) == 0);
        limit.rlim_cur = (rlim_t)highest + 1;
        if (setrlimit(RLIMIT_NOFILE, &limit) != 0 || open("/dev/null", O_RDONLY) >= 0 || errno != EMFILE) {
            _exit(2); // the setup itself failed
        }
        _exit(operation() ? 1 : 0);
    }
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid && WIFEXITED(status));
    CHECK(WEXITSTATUS(status) != 2);
    return WEXITSTATUS(status) == 1;
}

static bool write_setting(void)
{
    return vela_config_write_checked("screen-off", "5");
}

static const struct vela_output_config_entry output = {
    .key = "Maker Model 1", .enabled = true, .width = 1920, .height = 1080, .refresh_mhz = 60000,
    .scale = 1.0f, .transform = 0, .x = 0, .y = 0,
};

static bool save_output(void)
{
    return vela_output_config_save(&output, 1);
}

static void expect_open_content(const char *path)
{
    bool missing = true;
    FILE *file = vela_config_open(path, &missing);
    CHECK(file && !missing);
    CHECK((fcntl(fileno(file), F_GETFD) & FD_CLOEXEC) != 0);
    char content[32];
    CHECK(fgets(content, sizeof(content), file));
    CHECK(strcmp(content, "read-target\n") == 0);
    CHECK(fclose(file) == 0);
}

static void test_file_open_boundary(void)
{
    char path[640];
    write_file("read-target.conf", "read-target\n");
    path_of("read-target.conf", path, sizeof(path));
    expect_open_content(path);
    CHECK(snprintf(path, sizeof(path), "%s//./read-target.conf", dir) < (int)sizeof(path));
    expect_open_content(path);

    // Dotfile-manager aliases, including a linked parent, retain their usual
    // meaning. The regular-file check is on the opened inode, not the link.
    path_of("read-link.conf", path, sizeof(path));
    CHECK(symlink("read-target.conf", path) == 0);
    expect_open_content(path);
    char alias[640];
    CHECK(snprintf(alias, sizeof(alias), "%s/alias", root) < (int)sizeof(alias));
    CHECK(symlink(dir, alias) == 0);
    CHECK(snprintf(path, sizeof(path), "%s/read-target.conf", alias) < (int)sizeof(path));
    expect_open_content(path);

    bool missing = false;
    path_of("absent.conf", path, sizeof(path));
    CHECK(!vela_config_open(path, &missing) && missing && errno == ENOENT);
    // These paths would resolve to an existing file with an unchecked open.
    CHECK(snprintf(path, sizeof(path), "%s/../vela/read-target.conf", dir) < (int)sizeof(path));
    CHECK(!vela_config_open(path, &missing) && !missing && errno == EINVAL);
    path_of("control\nname", path, sizeof(path));
    CHECK(!vela_config_open(path, &missing) && !missing && errno == EINVAL);
    CHECK(!vela_config_open(dir, &missing) && !missing && errno == EINVAL);

    // The FIFO must be refused without waiting for a writer. A regression
    // that opens it in blocking mode fails promptly instead of hanging CI.
    path_of("read-fifo", path, sizeof(path));
    CHECK(mkfifo(path, 0600) == 0);
    alarm(3);
    CHECK(!vela_config_open(path, &missing) && !missing && errno == EINVAL);
    alarm(0);
    char values[1][256];
    static const char *const keys[] = { "Key" };
    CHECK(!vela_ini_read(path, "Section", keys, values, 1) && !values[0][0]);
}

static const char settings[] = "# mine\nscreen-off=10\ntheme=dark\nlanguage=it\n";

static void test_vela_conf(bool root_user)
{
    // A missing file is an empty one: the write creates it.
    remove_file("vela.conf");
    CHECK(vela_config_write_checked("screen-off", "5"));
    expect_content("vela.conf", "# Vela settings (written by the Settings app)\nscreen-off=5\n");

    // A readable file keeps everything else.
    write_file("vela.conf", settings);
    int lock = vela_config_lock_directory(dir);
    CHECK(lock >= 0);
    CHECK(!vela_config_write_checked("screen-off", "5"));
    expect_content("vela.conf", settings);
    CHECK(close(lock) == 0);
    CHECK(vela_config_write_checked("screen-off", "5"));
    expect_content("vela.conf", "# mine\nscreen-off=5\ntheme=dark\nlanguage=it\n");

    // A read error partway through. No memory for a line is not one: it
    // aborts (test_read_line_out_of_memory).
    write_file("vela.conf", settings);
    fail_getline("vela.conf", 3, "EIO");
    CHECK(!vela_config_write_checked("screen-off", "5"));
    no_getline_failure();
    expect_content("vela.conf", settings);

    // Exists but cannot be opened: descriptors exhausted.
    write_file("vela.conf", settings);
    CHECK(!with_no_free_descriptor(write_setting));
    expect_content("vela.conf", settings);

    // Exists but cannot be opened: no permission (root ignores it).
    if (!root_user) {
        int fd = take_permissions("vela.conf");
        CHECK(!vela_config_write_checked("screen-off", "5"));
        give_back(fd);
        expect_content("vela.conf", settings);
    }

    // The startup migration does not rewrite a file it could not read.
    write_file("vela.conf", "spegni-schermo=10\ntheme=dark\n");
    fail_getline("vela.conf", 2, "EIO");
    vela_config_migrate();
    no_getline_failure();
    expect_content("vela.conf", "spegni-schermo=10\ntheme=dark\n");

    // Reading for settings falls back to the defaults, without a crash:
    // the setting read before the error is dropped too, not mixed in.
    write_file("vela.conf", settings);
    fail_getline("vela.conf", 3, "EIO"); // after screen-off
    struct vela_config config;
    vela_config_read(&config);
    no_getline_failure();
    CHECK(config.count == 0);
    vela_config_finish(&config);
}

static const char outputs[] = "# Vela's outputs\n\n[Other Monitor 2]\nenabled=yes\nmode=2560x1440@180.000\n"
                              "scale=1.25\n";
static const char legacy[] = "[Other Monitor 2]\nattivo=si\nmodo=1280x1024@60.000\n";

static void test_outputs_conf(bool root_user)
{
    // A read error partway through: the other monitor's settings survive.
    write_file("outputs.conf", outputs);
    fail_getline("outputs.conf", 4, "EIO");
    CHECK(!vela_output_config_save(&output, 1));
    no_getline_failure();
    expect_content("outputs.conf", outputs);

    // Loading after the same kind of error: no saved output, not the part
    // of the section read before it.
    fail_getline("outputs.conf", 5, "EIO"); // after enabled, before mode
    struct vela_saved_output partial;
    CHECK(!vela_output_config_load("Other Monitor 2", &partial));
    no_getline_failure();

    // outputs.conf exists but cannot be opened: neither rewritten, nor
    // replaced by the stale legacy schermi.conf, which also stays.
    write_file("outputs.conf", outputs);
    write_file("schermi.conf", legacy);
    CHECK(!with_no_free_descriptor(save_output));
    expect_content("outputs.conf", outputs);
    expect_content("schermi.conf", legacy);
    if (!root_user) {
        int fd = take_permissions("outputs.conf");
        struct vela_saved_output saved;
        CHECK(!vela_output_config_load("Other Monitor 2", &saved)); // not the legacy values
        CHECK(!vela_output_config_save(&output, 1));
        give_back(fd);
        expect_content("outputs.conf", outputs);
        expect_content("schermi.conf", legacy);
    }

    // Only a missing outputs.conf reads the legacy file (as before), and the
    // first save replaces it.
    remove_file("outputs.conf");
    CHECK(vela_output_config_save(&output, 1));
    char *text = read_file("outputs.conf");
    CHECK(strstr(text, "[Other Monitor 2]") && strstr(text, "mode=1280x1024@60.000"));
    CHECK(strstr(text, "[Maker Model 1]"));
    free(text);
    expect_content("schermi.conf", "<missing>");
}

// ini sections (icons.c, text.c): a partial read gives no values at all.
static void test_ini(void)
{
    static const char *const keys[] = { "Name", "Icon" };
    char values[2][256];
    char path[640];
    path_of("app.desktop", path, sizeof(path));
    write_file("app.desktop", "[Other]\nName=Wrong\n[Desktop Entry]\nName=Files\nIcon=folder\n[Last]\n");
    CHECK(vela_ini_read(path, "Desktop Entry", keys, values, 2));
    CHECK(strcmp(values[0], "Files") == 0 && strcmp(values[1], "folder") == 0);
    CHECK(vela_ini_read(path, "Missing", keys, values, 2));
    CHECK(!values[0][0] && !values[1][0]);

    fail_getline("app.desktop", 5, "EIO"); // after Name, before Icon
    CHECK(!vela_ini_read(path, "Desktop Entry", keys, values, 2));
    no_getline_failure();
    CHECK(!values[0][0] && !values[1][0]); // not a mix

    // CRLF line ends: the section header and the values lose the "\r" too.
    write_file("app.desktop", "[Desktop Entry]\r\nName=Files\r\nIcon=folder\r\n");
    CHECK(vela_ini_read(path, "Desktop Entry", keys, values, 2));
    CHECK(strcmp(values[0], "Files") == 0 && strcmp(values[1], "folder") == 0);

    remove_file("app.desktop");
    CHECK(!vela_ini_read(path, "Desktop Entry", keys, values, 2));
    CHECK(!values[0][0] && !values[1][0]);
}

struct desktops {
    char names[8][64];
    int count;
    char sticky[8][64];
    int sticky_count;
};

static void on_desktop(void *data, const char *name)
{
    struct desktops *d = data;
    snprintf(d->names[d->count++], sizeof(d->names[0]), "%s", name);
}

static void on_sticky(void *data, const char *app_id)
{
    struct desktops *d = data;
    snprintf(d->sticky[d->sticky_count++], sizeof(d->sticky[0]), "%s", app_id);
}

static bool read_desktops(void)
{
    char path[640];
    path_of("desktop.conf", path, sizeof(path));
    struct desktops d = { 0 };
    const struct vela_desktop_conf_reader reader = { on_desktop, on_sticky, &d };
    return vela_desktop_conf_read(path, &reader);
}

static void test_desktop_conf(void)
{
    char path[640];
    path_of("desktop.conf", path, sizeof(path));
    struct desktops d = { 0 };
    const struct vela_desktop_conf_reader reader = { on_desktop, on_sticky, &d };

    // Missing: no desktops, and safe to write later.
    remove_file("desktop.conf");
    CHECK(vela_desktop_conf_read(path, &reader) && d.count == 0);

    write_file("desktop.conf", "# mine\ndesktop=Work\ndesktop=\nsticky-app=org.kde.konsole\n"
                               "app-ovunque=old.name\nsticky-app=\n");
    CHECK(vela_desktop_conf_read(path, &reader));
    CHECK(d.count == 2 && strcmp(d.names[0], "Work") == 0 && d.names[1][0] == '\0');
    CHECK(d.sticky_count == 2 && strcmp(d.sticky[0], "org.kde.konsole") == 0
        && strcmp(d.sticky[1], "old.name") == 0); // the empty one is skipped

    memset(&d, 0, sizeof(d));
    fail_getline("desktop.conf", 3, "EIO");
    CHECK(!vela_desktop_conf_read(path, &reader));
    no_getline_failure();
    CHECK(d.count == 1); // what was read before the failure, and false

    // Exists but cannot be opened.
    CHECK(!with_no_free_descriptor(read_desktops));
}

// Coverage builds (VELA_TEST_COVERAGE from CMake) flush their counters at
// exit, which an abort skips: the aborting child flushes them from its
// SIGABRT handler, and abort() still ends it with SIGABRT.
#ifdef VELA_TEST_COVERAGE
extern void __gcov_dump(void);
#endif

static void flush_coverage(int signal_number)
{
    (void)signal_number;
#ifdef VELA_TEST_COVERAGE
    __gcov_dump();
#endif
}

// A failed allocation in getline is fatal (docs/memory-allocation-policy.md,
// "getline"): vela_read_line aborts through vela_oom instead of reporting a
// read error. Runs in a child and checks its signal and its stderr line.
static void test_read_line_out_of_memory(void)
{
    char probe[640];
    path_of("probe.conf", probe, sizeof(probe));
    int out[2];
    CHECK(pipe(out) == 0);
    fflush(NULL);
    pid_t pid = fork();
    CHECK(pid >= 0);
    if (pid == 0) {
        close(out[0]);
        if (dup2(out[1], STDERR_FILENO) < 0) {
            _exit(EXIT_FAILURE);
        }
        struct rlimit no_core = { 0, 0 };
        setrlimit(RLIMIT_CORE, &no_core);
        signal(SIGABRT, flush_coverage);
        fail_getline("probe.conf", 2, "ENOMEM");
        FILE *file = fopen(probe, "re");
        char *line = NULL;
        size_t capacity = 0;
        ssize_t length = 0;
        if (!file || vela_read_line(file, &line, &capacity, &length) != 1) {
            _exit(EXIT_FAILURE);
        }
        vela_read_line(file, &line, &capacity, &length);
        _exit(EXIT_SUCCESS); // not reached: the read must abort
    }
    close(out[1]);
    char text[1024] = { 0 };
    size_t used = 0;
    for (;;) {
        ssize_t n = read(out[0], text + used, sizeof(text) - 1 - used);
        if (n <= 0) {
            break;
        }
        used += (size_t)n;
    }
    close(out[0]);
    int status = 0;
    CHECK(waitpid(pid, &status, 0) == pid);
    if (!WIFSIGNALED(status) || WTERMSIG(status) != SIGABRT) {
        fprintf(stderr, "vela_read_line on ENOMEM did not abort (status %d): %s\n", status, text);
        exit(EXIT_FAILURE);
    }
    CHECK(strstr(text, "vela: out of memory (") && strstr(text, "config.c:"));
}

static void test_crlf_and_symlink(void)
{
    write_file("vela.conf", "touchpad-tap=yes\r\nlock-on-idle=no\r\nscreen-off=5\r\n");
    struct vela_config config;
    vela_config_read(&config);
    CHECK(vela_config_flag(&config, "touchpad-tap", false));
    CHECK(!vela_config_flag(&config, "lock-on-idle", true));
    CHECK(strcmp(vela_config_get(&config, "screen-off", ""), "5") == 0);
    vela_config_finish(&config);

    // A symlinked vela.conf (dotfile manager) must stay a symlink after writes.
    char target[640];
    char link_path[640];
    snprintf(target, sizeof(target), "%s/dotfiles-vela.conf", root);
    path_of("vela.conf", link_path, sizeof(link_path));
    remove_file("vela.conf");
    int fd = open(target, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0600);
    CHECK(fd >= 0);
    CHECK(write(fd, "night-light=no\n", 15) == 15);
    CHECK(close(fd) == 0);
    CHECK(symlink(target, link_path) == 0);
    CHECK(vela_config_write_checked("night-light", "yes"));
    struct stat st;
    CHECK(lstat(link_path, &st) == 0 && S_ISLNK(st.st_mode));
    vela_config_read(&config);
    CHECK(vela_config_flag(&config, "night-light", false));
    vela_config_finish(&config);
    unlink(link_path);
    unlink(target);
}

static int remove_entry(const char *path, const struct stat *info, int type, struct FTW *walk)
{
    (void)info;
    (void)walk;
    return type == FTW_DP ? rmdir(path) : unlink(path);
}

int main(void)
{
    no_getline_failure();
    // A private directory under the test's own working directory (the build
    // tree), never in a publicly writable one.
    char cwd[192];
    CHECK(getcwd(cwd, sizeof(cwd)));
    snprintf(root, sizeof(root), "%s/vela-config-read-XXXXXX", cwd);
    CHECK(mkdtemp(root));
    CHECK(setenv("XDG_CONFIG_HOME", root, 1) == 0);
    snprintf(dir, sizeof(dir), "%s/vela", root);
    CHECK(mkdir(dir, 0700) == 0);
    bool root_user = geteuid() == 0;

    // The shim must really be loaded, or the read-error cases prove nothing.
    write_file("probe.conf", "one\ntwo\n");
    fail_getline("probe.conf", 1, "EIO");
    char probe[640];
    path_of("probe.conf", probe, sizeof(probe));
    FILE *file = fopen(probe, "re");
    CHECK(file);
    char *line = NULL;
    size_t capacity = 0;
    ssize_t length = 0;
    CHECK(vela_read_line(file, &line, &capacity, &length) == -1);
    fclose(file);
    no_getline_failure();
    file = fopen(probe, "re");
    CHECK(file);
    CHECK(vela_read_line(file, &line, &capacity, &length) == 1 && length == 4);
    CHECK(vela_read_line(file, &line, &capacity, &length) == 1);
    CHECK(vela_read_line(file, &line, &capacity, &length) == 0);
    fclose(file);
    free(line);
    // The shim replaces an existing buffer before returning EIO.
    fail_getline("probe.conf", 2, "EIO");
    struct vela_reader reader = vela_reader_open(probe);
    CHECK(reader.file && vela_reader_next(&reader));
    size_t previous = reader.capacity;
    CHECK(!vela_reader_next(&reader) && reader.capacity > previous);
    CHECK(!vela_reader_finish(&reader));
    no_getline_failure();
    test_read_line_out_of_memory();
    remove_file("probe.conf");

    test_file_open_boundary();
    test_vela_conf(root_user);
    test_crlf_and_symlink();
    test_outputs_conf(root_user);
    test_ini();
    test_desktop_conf();

    CHECK(nftw(root, remove_entry, 8, FTW_DEPTH | FTW_PHYS) == 0);
    puts("configuration reads passed");
    return 0;
}
