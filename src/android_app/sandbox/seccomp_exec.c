// SPDX-License-Identifier: GPL-3.0-or-later
// Fork-safe, heap-free (mmap-backed) seccomp-trap execve/execveat built-in
// shell emulation, modeled on sanbuff-cpp vdesk_seccomp_exec.c & vdesk_shell_buf.c.
#include "seccomp_internal.h"
#include <stdio.h>
#include <sys/mman.h>
#include <sys/utsname.h>

enum { SC_SHELL_MAX_OUT = 512 * 1024 };

struct sc_buf {
    char *data;
    size_t len;
    size_t cap;
};

struct sc_linux_dirent64 {
    uint64_t d_ino;
    int64_t d_off;
    unsigned short d_reclen;
    unsigned char d_type;
    char d_name[];
};

static char *sc_mmap_anon(size_t bytes) {
    long addr = raw_svc(__NR_mmap, 0, (long)bytes, PROT_READ | PROT_WRITE,
                        MAP_PRIVATE | MAP_ANONYMOUS, -1L, 0);
    uintptr_t v = (uintptr_t)addr;
    return (v >= 0x1000UL && v < 0xfffffffffffff000UL) ? (char *)addr : NULL;
}

static void sc_buf_free(struct sc_buf *b) {
    if (b && b->data && b->cap > 0) {
        (void)raw_svc(__NR_munmap, (long)b->data, (long)b->cap, 0, 0, 0, 0);
    }
    if (b) {
        b->data = NULL;
        b->len = 0;
        b->cap = 0;
    }
}

static int sc_buf_reserve(struct sc_buf *b, size_t extra) {
    if (!b) return -1;
    if (extra > SC_SHELL_MAX_OUT || b->len > SC_SHELL_MAX_OUT - extra - 1U) return -1;
    size_t need = b->len + extra + 1U;
    if (b->data && b->cap >= need) return 0;
    size_t new_cap = b->cap ? b->cap * 2U : 4096U;
    while (new_cap < need && new_cap < SC_SHELL_MAX_OUT) new_cap *= 2U;
    if (new_cap > SC_SHELL_MAX_OUT) new_cap = SC_SHELL_MAX_OUT;
    if (new_cap < need) return -1;
    char *next = sc_mmap_anon(new_cap);
    if (!next) return -1;
    if (b->data && b->len > 0) memcpy(next, b->data, b->len);
    next[b->len] = '\0';
    if (b->data && b->cap > 0) {
        (void)raw_svc(__NR_munmap, (long)b->data, (long)b->cap, 0, 0, 0, 0);
    }
    b->data = next;
    b->cap = new_cap;
    return 0;
}

static void sc_buf_append(struct sc_buf *b, const char *src, size_t n) {
    if (!b || !src || n == 0) return;
    if (sc_buf_reserve(b, n) != 0) return;
    memcpy(b->data + b->len, src, n);
    b->len += n;
    b->data[b->len] = '\0';
}

static void sc_buf_append_str(struct sc_buf *b, const char *s) {
    if (s) sc_buf_append(b, s, strlen(s));
}

static void sc_trim(char *s) {
    if (!s) return;
    char *p = s;
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') ++p;
    if (p != s) memmove(s, p, strlen(p) + 1U);
    size_t len = strlen(s);
    while (len > 0 && (s[len - 1] == ' ' || s[len - 1] == '\t' ||
                       s[len - 1] == '\r' || s[len - 1] == '\n')) {
        s[--len] = '\0';
    }
}

static char *sc_strip_outer_quotes(char *s) {
    if (!s) return s;
    size_t len = strlen(s);
    if (len >= 2 && ((s[0] == '\'' && s[len - 1] == '\'') ||
                     (s[0] == '"' && s[len - 1] == '"'))) {
        s[len - 1] = '\0';
        return s + 1;
    }
    return s;
}

static char *sc_next_token(char **cursor) {
    char *p = *cursor;
    while (*p == ' ' || *p == '\t') ++p;
    if (*p == '\0') {
        *cursor = p;
        return NULL;
    }
    char quote = '\0';
    char *start = p;
    if (*p == '\'' || *p == '"') {
        quote = *p++;
        start = p;
        while (*p && *p != quote) ++p;
        if (*p == quote) *p++ = '\0';
    } else {
        while (*p && *p != ' ' && *p != '\t') ++p;
        if (*p) *p++ = '\0';
    }
    *cursor = p;
    return start;
}

static char *sc_find_unquoted_sep(char *s, char sep) {
    char quote = '\0';
    for (char *p = s; *p != '\0'; ++p) {
        if (quote != '\0') {
            if (*p == quote) quote = '\0';
        } else if (*p == '\'' || *p == '"') {
            quote = *p;
        } else if (*p == sep) {
            return p;
        }
    }
    return NULL;
}

static int sc_read_file_to_buf(const char *path, struct sc_buf *out) {
    if (!path || !out || path[0] == '\0') return -1;
    char mapped[SC_BUF_MAX];
    const char *target = rewrite_save_path((unsigned long)path, mapped) ? mapped : path;
    long fd = raw_svc(__NR_openat, AT_FDCWD, (long)target, O_RDONLY | O_CLOEXEC, 0, 0, 0);
    if (fd < 0) return -1;
    char chunk[2048];
    for (;;) {
        if (out->len >= SC_SHELL_MAX_OUT - 1U) break;
        long n = raw_svc(__NR_read, fd, (long)chunk, (long)sizeof(chunk), 0, 0, 0);
        if (n <= 0) break;
        sc_buf_append(out, chunk, (size_t)n);
    }
    (void)raw_svc(__NR_close, fd, 0, 0, 0, 0, 0);
    return 0;
}

static char sc_tolower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c + ('a' - 'A')) : c;
}

static int sc_contains(const char *line, size_t line_len, const char *pat, size_t pat_len, int icase) {
    if (pat_len == 0) return 1;
    if (pat_len > line_len) return 0;
    size_t limit = line_len - pat_len;
    for (size_t i = 0; i <= limit; ++i) {
        size_t j = 0;
        while (j < pat_len) {
            char a = icase ? sc_tolower(line[i + j]) : line[i + j];
            char b = icase ? sc_tolower(pat[j]) : pat[j];
            if (a != b) break;
            ++j;
        }
        if (j == pat_len) return 1;
    }
    return 0;
}

static void sc_grep_buffer(const char *data, size_t len, const char *pat,
                           int icase, int invert, struct sc_buf *out) {
    size_t pat_len = strlen(pat);
    size_t pos = 0;
    while (pos < len) {
        size_t end = pos;
        while (end < len && data[end] != '\n') ++end;
        size_t line_len = end - pos;
        if (line_len > 0 && data[end - 1] == '\r') --line_len;
        int hit = sc_contains(data + pos, line_len, pat, pat_len, icase);
        if (invert ? !hit : hit) {
            sc_buf_append(out, data + pos, line_len);
            sc_buf_append(out, "\n", 1);
        }
        pos = (end < len) ? end + 1U : len;
    }
}

static void sc_format_uid_name(int id, char *buf, size_t cap) {
    if (id >= 99000) snprintf(buf, cap, "u0_i%d", id - 99000);
    else if (id >= 10000) snprintf(buf, cap, "u0_a%d", id - 10000);
    else snprintf(buf, cap, "u%d", id);
}

static int sc_cmd_id(struct sc_buf *out) {
    char context[256];
    context[0] = '\0';
    struct sc_buf attr = {0, 0, 0};
    if (sc_read_file_to_buf("/proc/self/attr/current", &attr) == 0 && attr.data && attr.len > 0) {
        size_t n = attr.len;
        while (n > 0 && (attr.data[n - 1] == '\n' || attr.data[n - 1] == '\r' || attr.data[n - 1] == '\0')) --n;
        if (n >= sizeof(context)) n = sizeof(context) - 1U;
        memcpy(context, attr.data, n);
        context[n] = '\0';
    }
    sc_buf_free(&attr);
    int uid = (int)raw_svc(__NR_getuid, 0, 0, 0, 0, 0, 0);
    int gid = (int)raw_svc(__NR_getgid, 0, 0, 0, 0, 0, 0);
    char uname[32], gname[32];
    sc_format_uid_name(uid, uname, sizeof(uname));
    sc_format_uid_name(gid, gname, sizeof(gname));
    char line[512];
    int n = snprintf(line, sizeof(line), "uid=%d(%s) gid=%d(%s) groups=%d(%s) context=%s\n",
                     uid, uname, gid, gname, gid, gname, context);
    if (n > 0) sc_buf_append(out, line, (size_t)n < sizeof(line) ? (size_t)n : sizeof(line) - 1U);
    return 0;
}

static int sc_cmd_uname(const char *args, struct sc_buf *out) {
    struct utsname uts;
    memset(&uts, 0, sizeof(uts));
    if (raw_svc(__NR_uname, (long)&uts, 0, 0, 0, 0, 0) != 0) return 1;
    enum { F_S = 1, F_N = 2, F_R = 4, F_V = 8, F_M = 16, F_ALL = 31 };
    unsigned int flags = 0;
    const char *p = args;
    while (p && *p) {
        while (*p == ' ' || *p == '\t') ++p;
        if (!*p) break;
        const char *tok = p;
        while (*p && *p != ' ' && *p != '\t') ++p;
        size_t len = (size_t)(p - tok);
        if (len >= 2 && tok[0] == '-' && tok[1] == '-') {
            if (len == 5 && strncmp(tok, "--all", 5) == 0) flags |= F_ALL;
            else if (len == 13 && strncmp(tok, "--kernel-name", 13) == 0) flags |= F_S;
            else if (len == 10 && strncmp(tok, "--nodename", 10) == 0) flags |= F_N;
            else if (len == 16 && strncmp(tok, "--kernel-release", 16) == 0) flags |= F_R;
            else if (len == 16 && strncmp(tok, "--kernel-version", 16) == 0) flags |= F_V;
            else if (len == 9 && strncmp(tok, "--machine", 9) == 0) flags |= F_M;
        } else if (len >= 2 && tok[0] == '-') {
            for (size_t i = 1; i < len; ++i) {
                if (tok[i] == 'a') flags |= F_ALL;
                else if (tok[i] == 's') flags |= F_S;
                else if (tok[i] == 'n') flags |= F_N;
                else if (tok[i] == 'r') flags |= F_R;
                else if (tok[i] == 'v') flags |= F_V;
                else if (tok[i] == 'm' || tok[i] == 'p' || tok[i] == 'i') flags |= F_M;
            }
        }
    }
    if (!flags) flags = F_S;
    const struct { unsigned int bit; const char *val; } parts[5] = {
        {F_S, uts.sysname}, {F_N, uts.nodename}, {F_R, uts.release},
        {F_V, uts.version}, {F_M, uts.machine},
    };
    int emitted = 0;
    for (size_t i = 0; i < 5; ++i) {
        if (!(flags & parts[i].bit)) continue;
        if (emitted) sc_buf_append(out, " ", 1);
        sc_buf_append_str(out, parts[i].val);
        emitted = 1;
    }
    sc_buf_append(out, "\n", 1);
    return 0;
}

static int sc_cmd_pwd(struct sc_buf *out) {
    char raw[SC_BUF_MAX];
    long rc = raw_svc(__NR_getcwd, (long)raw, (long)sizeof(raw), 0, 0, 0, 0);
    if (rc <= 0) return 1;
    raw[sizeof(raw) - 1U] = '\0';
    char rev[SC_BUF_MAX];
    int rev_len = reverse_translate_path(raw, strlen(raw), rev);
    sc_buf_append_str(out, rev_len > 0 ? rev : raw);
    sc_buf_append(out, "\n", 1);
    return 0;
}

static int sc_cmd_cat(char *args, const char *stdin_buf, size_t stdin_len, struct sc_buf *out) {
    if (!args || *args == '\0') {
        if (stdin_buf && stdin_len > 0) sc_buf_append(out, stdin_buf, stdin_len);
        return 0;
    }
    char *cur = args;
    char *tok;
    int any = 0;
    while ((tok = sc_next_token(&cur)) != NULL) {
        if (strcmp(tok, "-") == 0) {
            if (stdin_buf && stdin_len > 0) sc_buf_append(out, stdin_buf, stdin_len);
            any = 1;
            continue;
        }
        any = 1;
        (void)sc_read_file_to_buf(tok, out);
    }
    if (!any && stdin_buf && stdin_len > 0) sc_buf_append(out, stdin_buf, stdin_len);
    return 0;
}

static int sc_cmd_grep(char *args, const char *stdin_buf, size_t stdin_len, struct sc_buf *out) {
    if (!args) return 0;
    int icase = 0, invert = 0;
    char *cur = args;
    char *pat = NULL;
    char *tok;
    while ((tok = sc_next_token(&cur)) != NULL) {
        if (tok[0] == '-' && tok[1] != '\0' && strcmp(tok, "--") != 0) {
            for (const char *f = tok + 1; *f; ++f) {
                if (*f == 'i') icase = 1;
                else if (*f == 'v') invert = 1;
            }
            continue;
        }
        pat = tok;
        break;
    }
    if (!pat) return 0;
    int had_file = 0;
    while ((tok = sc_next_token(&cur)) != NULL) {
        had_file = 1;
        struct sc_buf file_buf = {0, 0, 0};
        if (sc_read_file_to_buf(tok, &file_buf) == 0 && file_buf.data && file_buf.len > 0) {
            sc_grep_buffer(file_buf.data, file_buf.len, pat, icase, invert, out);
        }
        sc_buf_free(&file_buf);
    }
    if (!had_file && stdin_buf && stdin_len > 0) {
        sc_grep_buffer(stdin_buf, stdin_len, pat, icase, invert, out);
    }
    return 0;
}

static int sc_cmd_ls(char *args, struct sc_buf *out) {
    int show_all = 0;
    const char *dir = ".";
    if (args) {
        char *cur = args;
        char *tok;
        while ((tok = sc_next_token(&cur)) != NULL) {
            if (tok[0] == '-' && tok[1] != '\0') {
                for (const char *f = tok + 1; *f; ++f) {
                    if (*f == 'a') show_all = 1;
                }
                continue;
            }
            dir = tok;
            break;
        }
    }
    char mapped[SC_BUF_MAX];
    const char *target = rewrite_save_path((unsigned long)dir, mapped) ? mapped : dir;
    long fd = raw_svc(__NR_openat, AT_FDCWD, (long)target, O_RDONLY | O_DIRECTORY | O_CLOEXEC, 0, 0, 0);
    if (fd < 0) return 0;
    char dbuf[2048];
    for (;;) {
        long nread = raw_svc(__NR_getdents64, fd, (long)dbuf, (long)sizeof(dbuf), 0, 0, 0);
        if (nread <= 0) break;
        long pos = 0;
        while (pos < nread) {
            struct sc_linux_dirent64 *d = (struct sc_linux_dirent64 *)(dbuf + pos);
            if (d->d_reclen == 0) break;
            if (show_all || (strcmp(d->d_name, ".") != 0 && strcmp(d->d_name, "..") != 0)) {
                sc_buf_append_str(out, d->d_name);
                sc_buf_append(out, "\n", 1);
            }
            pos += d->d_reclen;
        }
    }
    (void)raw_svc(__NR_close, fd, 0, 0, 0, 0, 0);
    return 0;
}

static int sc_is_builtin(const char *name) {
    static const char *const kBuiltins[] = {
        "sh", "toybox", "echo", "true", "false", "pwd", "id", "uname", "cat", "grep", "ls",
    };
    if (!name) return 0;
    for (size_t i = 0; i < sizeof(kBuiltins) / sizeof(kBuiltins[0]); ++i) {
        if (strcmp(name, kBuiltins[i]) == 0) return 1;
    }
    return 0;
}

static int sc_run_stage(char *cmdline, const char *stdin_buf, size_t stdin_len, struct sc_buf *out) {
    sc_trim(cmdline);
    if (cmdline[0] == '\0') return 0;
    char *args = NULL;
    for (char *p = cmdline; *p; ++p) {
        if (*p == ' ' || *p == '\t') {
            *p = '\0';
            args = p + 1;
            sc_trim(args);
            break;
        }
    }
    const char *base = cmdline;
    for (const char *q = cmdline; *q; ++q) {
        if (*q == '/') base = q + 1;
    }
    if (strcmp(base, "echo") == 0) {
        if (args) sc_buf_append_str(out, sc_strip_outer_quotes(args));
        sc_buf_append(out, "\n", 1);
        return 0;
    }
    if (strcmp(base, "true") == 0) return 0;
    if (strcmp(base, "false") == 0) return 1;
    if (strcmp(base, "pwd") == 0) return sc_cmd_pwd(out);
    if (strcmp(base, "uname") == 0) return sc_cmd_uname(args, out);
    if (strcmp(base, "id") == 0) return sc_cmd_id(out);
    if (strcmp(base, "cat") == 0) return sc_cmd_cat(args, stdin_buf, stdin_len, out);
    if (strcmp(base, "grep") == 0) return sc_cmd_grep(args, stdin_buf, stdin_len, out);
    if (strcmp(base, "ls") == 0) return sc_cmd_ls(args, out);
    return -1;
}

static int sc_run_script(const char *script, struct sc_buf *total) {
    if (!script || !total) return -1;
    char copy[4096];
    if (strlcpy(copy, script, sizeof(copy)) >= sizeof(copy)) return -1;
    int last_rc = 0;
    char *stmt = copy;
    for (;;) {
        char *semi = sc_find_unquoted_sep(stmt, ';');
        if (semi) *semi = '\0';
        sc_trim(stmt);
        if (stmt[0] != '\0') {
            struct sc_buf cur = {0, 0, 0};
            char *seg = stmt;
            for (;;) {
                char *pipe_ch = sc_find_unquoted_sep(seg, '|');
                if (pipe_ch) *pipe_ch = '\0';
                struct sc_buf next = {0, 0, 0};
                int rc = sc_run_stage(seg, cur.data ? cur.data : "", cur.len, &next);
                sc_buf_free(&cur);
                if (rc < 0) {
                    sc_buf_free(&next);
                    return -1;
                }
                last_rc = rc;
                cur = next;
                if (!pipe_ch) break;
                seg = pipe_ch + 1;
            }
            if (cur.data && cur.len > 0) sc_buf_append(total, cur.data, cur.len);
            sc_buf_free(&cur);
        }
        if (!semi) break;
        stmt = semi + 1;
    }
    return last_rc;
}

static int sc_build_emu_cmd(const char *path, const char *const *argv, char *cmd, size_t cap) {
    const char *base = path;
    for (const char *q = path; *q; ++q) {
        if (*q == '/') base = q + 1;
    }
    int has_argv = valid_user_ptr((unsigned long)argv) && valid_user_ptr((unsigned long)argv[0]);
    if ((strcmp(base, "sh") == 0 || strcmp(base, "toybox") == 0) &&
        has_argv && valid_user_ptr((unsigned long)argv[1]) && strcmp(argv[1], "-c") == 0) {
        const char *script = (valid_user_ptr((unsigned long)argv[2]) && strcmp(argv[2], "--") == 0)
                                 ? (valid_user_ptr((unsigned long)argv[3]) ? argv[3] : NULL)
                                 : (valid_user_ptr((unsigned long)argv[2]) ? argv[2] : NULL);
        if (script) {
            snprintf(cmd, cap, "%s", script);
            return cmd[0] != '\0';
        }
        return 0;
    }
    if (!sc_is_builtin(base)) return 0;
    int pos = snprintf(cmd, cap, "%s", base);
    if (pos < 0) return 0;
    if (has_argv) {
        for (int i = 1; i < 64 && valid_user_ptr((unsigned long)argv[i]) && pos < (int)cap - 2; ++i) {
            int w = snprintf(cmd + pos, cap - (size_t)pos, " %s", argv[i]);
            if (w <= 0) break;
            if (pos + w >= (int)cap) {
                pos = (int)cap - 1;
                break;
            }
            pos += w;
        }
    }
    return 1;
}

SC_INTERNAL long handle_execve_trap(unsigned long raw_path, const char *const *argv,
                                    const char *const *envp) {
    if (!valid_user_ptr(raw_path)) return -EFAULT;
    const char *path = (const char *)raw_path;
    if (*path == '\0') return -ENOENT;
    if (strcmp(path, "/apex/com.android.runtime/bin/crash_dump64") == 0 ||
        strcmp(path, "/system/bin/crash_dump64") == 0) {
        return raw_svc(__NR_execve, (long)path, (long)argv, (long)envp, 0, 0, 0);
    }
    char mapped[SC_BUF_MAX];
    const char *exec_path = rewrite_save_path(raw_path, mapped) ? mapped : path;
    long acc = raw_svc(__NR_faccessat, AT_FDCWD, (long)exec_path, X_OK, 0, 0, 0);
    if (acc < 0) return acc;

    char cmd[4096];
    cmd[0] = '\0';
    if (sc_build_emu_cmd(path, argv, cmd, sizeof(cmd))) {
        struct sc_buf out = {0, 0, 0};
        int rc = sc_run_script(cmd, &out);
        if (rc >= 0) {
            if (out.data && out.len > 0) {
                for (size_t off = 0; off < out.len; ) {
                    long w = raw_svc(__NR_write, 1, (long)(out.data + off),
                                     (long)(out.len - off), 0, 0, 0);
                    if (w <= 0) break;
                    off += (size_t)w;
                }
            }
            sc_buf_free(&out);
            (void)raw_svc(__NR_exit_group, (long)rc, 0, 0, 0, 0, 0);
            return 0;
        }
        sc_buf_free(&out);
    }
    return -EACCES;
}
