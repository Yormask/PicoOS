// Files and folders, stored in the last megabyte of the flash chip with littlefs.
#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include "os.h"

lfs_t lfs;
bool fs_ready;
char cwd[PATH_LEN] = "/";

const char *fs_error(int code) {
    switch (code) {
        case LFS_ERR_NOENT: return "no such file or folder";
        case LFS_ERR_EXIST: return "already exists";
        case LFS_ERR_NOTDIR: return "not a folder";
        case LFS_ERR_ISDIR: return "is a folder";
        case LFS_ERR_NOTEMPTY: return "folder is not empty";
        case LFS_ERR_NOSPC: return "disk is full";
        case LFS_ERR_NOMEM: return "out of memory";
        case LFS_ERR_NAMETOOLONG: return "name is too long";
        case LFS_ERR_CORRUPT: return "data is damaged";
        default: return "disk error";
    }
}

// "../a//b/." -> "/a/b", starting from the current folder
bool fs_path(const char *name, char *full) {
    char work[PATH_LEN];
    size_t n = 0;
    if (!fs_ready) { err("The disk isn't working. 'format yes' erases it and starts fresh.\n"); return false; }
    if (name[0] == '~' && (!name[1] || name[1] == '/')) { name++; work[0] = 0; }
    else if (name[0] == '/' || !strcmp(cwd, "/")) work[0] = 0;
    else { strcpy(work, cwd); n = strlen(work); }
    while (*name) {
        size_t part = strcspn(name, "/");
        if (part == 2 && !strncmp(name, "..", 2)) {
            while (n && work[--n] != '/') {}
            work[n] = 0;
        } else if (part && !(part == 1 && *name == '.')) {
            if (n + part + 2 > sizeof work) { err("path is too long\n"); return false; }
            work[n++] = '/';
            memcpy(work + n, name, part);
            n += part;
            work[n] = 0;
        }
        name += part;
        if (*name) name++;
    }
    strcpy(full, n ? work : "/");
    return true;
}

// Is path the folder itself, or something inside it?
static bool inside(const char *path, const char *folder) {
    size_t n = strlen(folder);
    return !strcmp(folder, "/") || (!strncmp(path, folder, n) && (!path[n] || path[n] == '/'));
}

static int kind(const char *path) {
    struct lfs_info info;
    int e = lfs_stat(&lfs, path, &info);
    return e ? e : info.type;
}

char *fs_load(const char *path, int max, int *len) {
    lfs_file_t f;
    char *text = NULL;
    int e = lfs_file_open(&lfs, &f, path, LFS_O_RDONLY);
    if (!e) {
        int size = (int)lfs_file_size(&lfs, &f);
        if (size > max) {
            err("%s: too big (%d bytes, the limit is %d)\n", path, size, max);
            lfs_file_close(&lfs, &f);
            return NULL;
        }
        text = malloc((size_t)size + 1);
        e = text ? (int)lfs_file_read(&lfs, &f, text, (lfs_size_t)size) : LFS_ERR_NOMEM;
        lfs_file_close(&lfs, &f);
        if (e >= 0) {
            text[e] = 0;
            *len = e;
            return text;
        }
    }
    free(text);
    err("%s: %s\n", path, fs_error(e));
    return NULL;
}

// The old contents stay until the new file is completely written.
bool fs_save(const char *path, const char *data, int len) {
    lfs_file_t f;
    int e = lfs_file_open(&lfs, &f, path, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    if (!e) {
        lfs_ssize_t n = lfs_file_write(&lfs, &f, data, (lfs_size_t)len);
        e = lfs_file_close(&lfs, &f);
        if (n < 0) e = (int)n;
    }
    return e == 0;
}

bool fs_usage(int *used_kb, int *total_kb) {
    lfs_ssize_t blocks = fs_ready ? lfs_fs_size(&lfs) : -1;
    if (blocks < 0) return false;
    int kb = (int)hal_disk.block_size / 1024;
    *total_kb = (int)hal_disk.block_count * kb;
    *used_kb = (int)blocks * kb;
    if (*used_kb > *total_kb) *used_kb = *total_kb;
    return true;
}

static bool make_disk(void) {
    static const char WELCOME[] =
        "Welcome to picoos!\n"
        "\n"
        "Files here stay when you unplug the Pico.\n"
        "\n"
        "Try these:\n"
        "  sh demo.sh                       run a script\n"
        "  edit notes.txt                   write something\n"
        "  every 500 led toggle             blink in the background\n"
        "  every 5000 temp >> temp.txt      log the temperature\n"
        "  jobs                             see what is running\n"
        "\n"
        "A file called /boot.sh runs by itself at power-on.\n";
    static const char DEMO[] =
        "# Flashes the LED on the board. Change it with: edit demo.sh\n"
        "echo Watch the LED!\n"
        "repeat 5 \"led on; sleep 100; led off; sleep 100\"\n"
        "led on\n"
        "echo Done.\n";
    if (lfs_format(&lfs, &hal_disk) || lfs_mount(&lfs, &hal_disk)) return false;
    fs_ready = true;
    fs_save("/welcome.txt", WELCOME, sizeof WELCOME - 1);
    fs_save("/demo.sh", DEMO, sizeof DEMO - 1);
    return true;
}

void fs_start(void) {
    fs_ready = lfs_mount(&lfs, &hal_disk) == 0;
    if (fs_ready) return;
    // Only erase by ourselves if there has never been a disk here.
    for (lfs_block_t b = 0; b < 2; b++) {
        char magic[8];
        hal_disk.read(&hal_disk, b, 8, magic, sizeof magic);
        if (!memcmp(magic, "littlefs", 8)) return;
    }
    make_disk();
}

// ---------------------------------------------------------------- commands

static void cmd_pwd(int argc, char **argv) {
    (void)argc; (void)argv;
    out("%s\n", cwd);
}

static void cmd_cd(int argc, char **argv) {
    char path[PATH_LEN];
    if (!fs_path(argc > 1 ? argv[1] : "/", path)) return;
    int k = kind(path);
    if (k == LFS_TYPE_DIR) strcpy(cwd, path);
    else err("%s: %s\n", argv[1], fs_error(k < 0 ? k : LFS_ERR_NOTDIR));
}

static void cmd_ls(int argc, char **argv) {
    char path[PATH_LEN];
    struct lfs_info info;
    lfs_dir_t dir;
    const char *name = argc > 1 ? argv[1] : ".";
    if (!fs_path(name, path)) return;
    int e = lfs_stat(&lfs, path, &info);
    if (!e && info.type == LFS_TYPE_REG) {
        out("%7lu  %s\n", (unsigned long)info.size, info.name);
        return;
    }
    if (!e) e = lfs_dir_open(&lfs, &dir, path);
    if (e) { err("%s: %s\n", name, fs_error(e)); return; }
    while ((e = lfs_dir_read(&lfs, &dir, &info)) > 0) {
        if (!strcmp(info.name, ".") || !strcmp(info.name, "..")) continue;
        if (info.type == LFS_TYPE_DIR) out("    dir  %s/\n", info.name);
        else out("%7lu  %s\n", (unsigned long)info.size, info.name);
    }
    lfs_dir_close(&lfs, &dir);
    if (e < 0) err("%s: %s\n", name, fs_error(e));
}

static void cmd_cat(int argc, char **argv) {
    for (int i = 1; i < argc && !stopped(); i++) {
        char path[PATH_LEN], buf[128], last = '\n';
        lfs_file_t f;
        if (!fs_path(argv[i], path)) return;
        int e = lfs_file_open(&lfs, &f, path, LFS_O_RDONLY);
        if (e) { err("%s: %s\n", argv[i], fs_error(e)); continue; }
        lfs_ssize_t n;
        while ((n = lfs_file_read(&lfs, &f, buf, sizeof buf)) > 0 && !stopped()) {
            out_write(buf, (int)n);
            last = buf[n - 1];
        }
        lfs_file_close(&lfs, &f);
        if (n < 0) err("%s: %s\n", argv[i], fs_error((int)n));
        if (last != '\n') say("\n");    // keeps the prompt on its own line
    }
}

static void cmd_touch(int argc, char **argv) {
    (void)argc;
    char path[PATH_LEN];
    lfs_file_t f;
    if (!fs_path(argv[1], path)) return;
    int e = lfs_file_open(&lfs, &f, path, LFS_O_WRONLY | LFS_O_CREAT);
    if (!e) e = lfs_file_close(&lfs, &f);
    if (e) err("%s: %s\n", argv[1], fs_error(e));
}

static void cmd_mkdir(int argc, char **argv) {
    (void)argc;
    char path[PATH_LEN];
    if (!fs_path(argv[1], path)) return;
    int e = lfs_mkdir(&lfs, path);
    if (e) err("%s: %s\n", argv[1], fs_error(e));
}

// Empties and removes a folder. path is used as scratch space and restored.
static int remove_tree(char *path) {
    size_t n = strlen(path);
    while (true) {
        lfs_dir_t dir;
        struct lfs_info info;
        int e = lfs_dir_open(&lfs, &dir, path);
        if (e) return e;
        do e = lfs_dir_read(&lfs, &dir, &info);
        while (e > 0 && (!strcmp(info.name, ".") || !strcmp(info.name, "..")));
        lfs_dir_close(&lfs, &dir);
        if (e < 0) return e;
        if (!e) return lfs_remove(&lfs, path);
        if (n + strlen(info.name) + 2 > PATH_LEN) return LFS_ERR_NAMETOOLONG;
        path[n] = '/';
        strcpy(path + n + 1, info.name);
        e = info.type == LFS_TYPE_DIR ? remove_tree(path) : lfs_remove(&lfs, path);
        path[n] = 0;
        if (e) return e;
    }
}

static void cmd_rm(int argc, char **argv) {
    bool all = !strcmp(argv[1], "-r") || !strcmp(argv[1], "-rf");
    if (all && argc < 3) { err("usage: rm [-r] NAME...\n"); return; }
    for (int i = all ? 2 : 1; i < argc; i++) {
        char path[PATH_LEN];
        if (!fs_path(argv[i], path)) return;
        int k = kind(path);
        if (k < 0) err("%s: %s\n", argv[i], fs_error(k));
        else if (k == LFS_TYPE_DIR && !all) err("%s: is a folder, use rm -r\n", argv[i]);
        else if (!strcmp(path, "/")) err("That is the whole disk. Use 'format yes' if you mean it.\n");
        else if (inside(cwd, path)) err("%s: you are inside that folder. 'cd /' first.\n", argv[i]);
        else {
            int e = k == LFS_TYPE_DIR ? remove_tree(path) : lfs_remove(&lfs, path);
            if (e) err("%s: %s\n", argv[i], fs_error(e));
        }
    }
}

// Works out both paths of cp and mv. If the target is a folder, the file goes into it.
static bool two_paths(char **argv, char *from, char *to) {
    if (!fs_path(argv[1], from) || !fs_path(argv[2], to)) return false;
    int k = kind(from);
    if (k < 0) { err("%s: %s\n", argv[1], fs_error(k)); return false; }
    if (kind(to) == LFS_TYPE_DIR && strcmp(from, to)) {
        const char *base = strrchr(from, '/');
        size_t n = strcmp(to, "/") ? strlen(to) : 0;
        if (n + strlen(base) + 1 > PATH_LEN) { err("path is too long\n"); return false; }
        strcpy(to + n, base);
        if (kind(to) == LFS_TYPE_DIR) { err("%s: %s\n", to, fs_error(LFS_ERR_EXIST)); return false; }
    }
    if (!strcmp(from, to)) { err("%s: that is the same file\n", argv[1]); return false; }
    return true;
}

static void cmd_mv(int argc, char **argv) {
    (void)argc;
    char from[PATH_LEN], to[PATH_LEN];
    if (!two_paths(argv, from, to)) return;
    if (inside(to, from)) { err("%s: can't move a folder into itself\n", argv[1]); return; }
    if (inside(cwd, from)) { err("%s: you are inside that folder. 'cd /' first.\n", argv[1]); return; }
    int e = lfs_rename(&lfs, from, to);
    if (e) err("%s: %s\n", argv[2], fs_error(e));
}

static void cmd_cp(int argc, char **argv) {
    (void)argc;
    char from[PATH_LEN], to[PATH_LEN], buf[256];
    lfs_file_t in, dst;
    if (!two_paths(argv, from, to)) return;
    int e = lfs_file_open(&lfs, &in, from, LFS_O_RDONLY);
    if (e) { err("%s: %s\n", argv[1], fs_error(e)); return; }
    bool existed = kind(to) >= 0;
    e = lfs_file_open(&lfs, &dst, to, LFS_O_WRONLY | LFS_O_CREAT | LFS_O_TRUNC);
    if (!e) {
        lfs_ssize_t n;
        while ((n = lfs_file_read(&lfs, &in, buf, sizeof buf)) > 0) {
            n = lfs_file_write(&lfs, &dst, buf, (lfs_size_t)n);
            if (n < 0) break;
        }
        e = lfs_file_close(&lfs, &dst);
        if (n < 0) e = (int)n;
        if (e && !existed) lfs_remove(&lfs, to);    // don't leave half a copy
    }
    lfs_file_close(&lfs, &in);
    if (e) err("%s: %s\n", argv[2], fs_error(e));
}

static void cmd_df(int argc, char **argv) {
    (void)argc; (void)argv;
    int used, total;
    if (fs_usage(&used, &total)) out("%d KB used, %d KB free, %d KB total\n", used, total - used, total);
    else err("The disk isn't working\n");
}

static void cmd_format(int argc, char **argv) {
    if (argc < 2 || strcmp(argv[1], "yes")) {
        err("This erases ALL your files. Type 'format yes' to do it.\n");
        return;
    }
    if (redirected()) { err("format can't be used with >\n"); return; }
    if (fs_ready) lfs_unmount(&lfs);
    fs_ready = false;
    strcpy(cwd, "/");
    if (make_disk()) say("Done, the disk is empty again\n");
    else err("Formatting failed\n");
}

static const command_t FILE_CMDS[] = {
    {"ls",     0, 0, 0, cmd_ls,    "ls [FOLDER]",    "list files"},
    {"cat",    1, 0, 0, cmd_cat,   "cat FILE...",    "show a file"},
    {"edit",   1, 0, NO_JOB | NO_BOOT | NO_PHONE, cmd_edit, "edit FILE", "text editor, Ctrl+S saves, Ctrl+X exits"},
    {"cp",     2, 0, 0, cmd_cp,    "cp FROM TO",     "copy a file"},
    {"mv",     2, 0, 0, cmd_mv,    "mv FROM TO",     "move or rename"},
    {"rm",     1, 0, 0, cmd_rm,    "rm [-r] NAME...", "delete, -r for folders"},
    {"mkdir",  1, 0, 0, cmd_mkdir, "mkdir FOLDER",   "make a folder"},
    {"cd",     0, 0, 0, cmd_cd,    "cd [FOLDER]",    "go to a folder"},
    {"pwd",    0, 0, 0, cmd_pwd,   "pwd",            "show the current folder"},
    {"touch",  1, 0, 0, cmd_touch, "touch FILE",     "make an empty file"},
    {"df",     0, 0, 0, cmd_df,    "df",             "disk space"},
    // Not in jobs or from a phone: the command they interrupt could have a file open.
    {"format", 0, 0, NO_JOB | NO_BOOT | NO_PHONE, cmd_format, "format yes", "erase all files"},
};
const group_t FILE_GROUP = GROUP("FILES", FILE_CMDS);
