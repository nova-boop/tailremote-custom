#include "tr_capture.h"
#include "tr_encoder.h"
#include "host/tr_host.h"
#include "tr_json.h"
#include "tr_omarchy.h"
#include "panel/tr_panel.h"
#include "tr_settings.h"
#include "tr_tailscale.h"
#include "util/tr_diag.h"
#include "util/tr_hypr.h"

#include <arpa/inet.h>
#include <dlfcn.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <signal.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/time.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#ifndef TAILREMOTE_VERSION
#define TAILREMOTE_VERSION "2.0.0"
#endif

static volatile sig_atomic_t g_stop = 0;

static void on_signal(int sig) {
    (void)sig;
    g_stop = 1;
}

static bool dir_has_index(const char *dir) {
    if (!dir || !dir[0]) return false;
    char p[PATH_MAX];
    int n = snprintf(p, sizeof(p), "%s/index.html", dir);
    if (n <= 0 || (size_t)n >= sizeof(p)) return false;
    struct stat st;
    return stat(p, &st) == 0 && S_ISREG(st.st_mode);
}

static void resolve_default_web_dir(char *out, size_t cap) {
    const char *candidates[] = {
        "web",
        "../web",
        "/usr/share/tailremote/web",
        "/usr/local/share/tailremote/web",
    };
    for (size_t i = 0; i < sizeof(candidates) / sizeof(candidates[0]); ++i) {
        if (dir_has_index(candidates[i])) {
            snprintf(out, cap, "%s", candidates[i]);
            return;
        }
    }
    snprintf(out, cap, "web");
}

static void print_help(void) {
    printf(
        "TailRemote %s (Linux / Omarchy native host)\n\n"
        "Usage:\n"
        "  tailremote                  Open the native Wayland Hub UI (or 'up' when headless)\n"
        "  tailremote panel [options]  Open the native Wayland / Omarchy Hub UI\n"
        "  tailremote up [options]     Start the TailRemote host server\n"
        "  tailremote status           Show Tailscale, display, encoder, and Omarchy status\n"
        "  tailremote --version, -v    Print version\n"
        "  tailremote --help, -h       Show this help\n\n"
        "Options for 'panel':\n"
        "  --port <N>                  Local host HTTP port to query (default: 7442)\n"
        "  --theme <colors.toml>       Override Omarchy theme palette file\n"
        "  --render-preview <out.png>  Render headless 2x HiDPI PNG screenshot and exit\n"
        "  --scale <1..4>              Scale factor for --render-preview (default: 2)\n\n"
        "Options for 'up':\n"
        "  --port <N>                  Local HTTP listen port (default: 7442)\n"
        "  --https-port <N>            Tailscale Serve HTTPS port (default: 7443)\n"
        "  --udp-port-range <MIN-MAX>  WebRTC media UDP range (default: 20000-20100)\n"
        "  --webrtc-address <IP>       IP advertised to viewers in WebRTC ICE candidates\n"
        "  --web-dir <DIR>             Path to web/ static assets\n"
        "  --headless                  Create a virtual display on supported compositor/portal sessions\n"
        "  --direct                    Direct Network mode (0.0.0.0 + session token auth)\n"
        "  --token <TOKEN>             Custom token for --direct mode\n"
        "  --autostart                 Save these 'up' arguments and enable user service at login\n"
        "  --config                    Load saved 'up' arguments from the autostart config\n"
        "                              Config: $XDG_CONFIG_HOME/tailremote/autostart.json\n"
        "                                      (default: ~/.config/tailremote/autostart.json)\n"
        "  --no-serve                  Do not run 'tailscale serve --bg'\n"
        "  --allow-local               Allow WebRTC offers from 127.0.0.1 (testing)\n",
        TAILREMOTE_VERSION);
}

typedef enum {
    STATUS_Q_OK = 0,
    STATUS_Q_NOT_RUNNING = 1,
    STATUS_Q_TIMEOUT = 2,
    STATUS_Q_BAD_RESPONSE = 3,
} status_query_err_t;

static tr_jv_t *query_local_status(uint16_t port, status_query_err_t *err_out) {
    if (err_out) *err_out = STATUS_Q_BAD_RESPONSE;
    int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return NULL;

    struct timeval tv_conn = { .tv_sec = 0, .tv_usec = 500000 };
    struct timeval tv_recv = { .tv_sec = 3, .tv_usec = 0 };
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv_conn, sizeof(tv_conn));
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &tv_recv, sizeof(tv_recv));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);

    if (connect(fd, (struct sockaddr *)&addr, sizeof(addr)) != 0) {
        int e = errno;
        close(fd);
        if (err_out) {
            *err_out = (e == ECONNREFUSED || e == ENOENT) ? STATUS_Q_NOT_RUNNING : STATUS_Q_TIMEOUT;
        }
        return NULL;
    }

    char local_key[TR_LOCAL_KEY_HEX_LEN + 1] = {0};
    bool has_key = tr_settings_read_local_key(local_key, sizeof(local_key));
    char req[256];
    int rlen = 0;
    if (has_key) {
        rlen = snprintf(req, sizeof(req),
                        "GET /api/status HTTP/1.0\r\nHost: 127.0.0.1:%u\r\n"
                        "%s: %s\r\nConnection: close\r\n\r\n",
                        (unsigned)port, TR_LOCAL_KEY_HEADER, local_key);
    } else {
        rlen = snprintf(req, sizeof(req),
                        "GET /api/status HTTP/1.0\r\nHost: 127.0.0.1:%u\r\nConnection: close\r\n\r\n",
                        (unsigned)port);
    }
    if (rlen <= 0 || (size_t)rlen >= sizeof(req) || send(fd, req, (size_t)rlen, 0) != rlen) {
        int e = errno;
        close(fd);
        if (err_out) {
            *err_out = (e == EAGAIN || e == EWOULDBLOCK || e == ETIMEDOUT) ? STATUS_Q_TIMEOUT : STATUS_Q_BAD_RESPONSE;
        }
        return NULL;
    }

    const size_t cap = 65536;
    char *buf = (char *)malloc(cap);
    if (!buf) {
        close(fd);
        return NULL;
    }

    size_t total = 0;
    bool timed_out = false;
    while (total + 1 < cap) {
        ssize_t n = recv(fd, buf + total, cap - 1 - total, 0);
        if (n < 0) {
            if (errno == EAGAIN || errno == EWOULDBLOCK || errno == ETIMEDOUT) timed_out = true;
            break;
        }
        if (n == 0) break;
        total += (size_t)n;
    }
    close(fd);
    buf[total] = '\0';

    if (timed_out) {
        free(buf);
        if (err_out) *err_out = STATUS_Q_TIMEOUT;
        return NULL;
    }

    if (strncmp(buf, "HTTP/1.", 7) != 0) {
        free(buf);
        return NULL;
    }
    const char *sp = strchr(buf, ' ');
    if (!sp || atoi(sp + 1) != 200) {
        free(buf);
        return NULL;
    }

    const char *body = strstr(buf, "\r\n\r\n");
    if (!body) {
        free(buf);
        return NULL;
    }
    body += 4;

    tr_jv_t *root = tr_json_parse(body, strlen(body));
    free(buf);
    if (root && tr_jv_is_obj(root)) {
        if (err_out) *err_out = STATUS_Q_OK;
        return root;
    }
    tr_json_free(root);
    return NULL;
}

static bool has_executable_in_path(const char *name) {
    const char *path = getenv("PATH");
    if (!path || !path[0]) return false;
    const char *p = path;
    while (*p) {
        const char *colon = strchr(p, ':');
        size_t dir_len = colon ? (size_t)(colon - p) : strlen(p);
        if (dir_len > 0 && dir_len + 1 + strlen(name) + 1 < PATH_MAX) {
            char full[PATH_MAX];
            memcpy(full, p, dir_len);
            full[dir_len] = '/';
            strcpy(full + dir_len + 1, name);
            if (access(full, X_OK) == 0) return true;
        }
        if (!colon) break;
        p = colon + 1;
    }
    return false;
}

static const char *probe_pipewire_state(void) {
#ifndef TAILREMOTE_HAS_PIPEWIRE
    return "disabled";
#else
    const char *remote = getenv("PIPEWIRE_REMOTE");
    if (!remote || !remote[0]) remote = "pipewire-0";
    const char *dirs[2] = { getenv("PIPEWIRE_RUNTIME_DIR"), getenv("XDG_RUNTIME_DIR") };
    for (int i = 0; i < 2; ++i) {
        if (!dirs[i] || !dirs[i][0]) continue;
        char sock[PATH_MAX];
        int n = snprintf(sock, sizeof(sock), "%s/%s", dirs[i], remote);
        if (n > 0 && (size_t)n < sizeof(sock) && access(sock, F_OK) == 0) {
            return "ok";
        }
    }
    return "no-socket";
#endif
}

static bool probe_gbm_available(void) {
    bool has_rw_node = false;
    for (int idx = 128; idx <= 135; ++idx) {
        char dev[32];
        snprintf(dev, sizeof(dev), "/dev/dri/renderD%d", idx);
        if (access(dev, R_OK | W_OK) == 0) {
            has_rw_node = true;
            break;
        }
    }
    if (!has_rw_node) return false;
    void *gbm = dlopen("libgbm.so.1", RTLD_LAZY | RTLD_LOCAL);
    if (!gbm) return false;
    dlclose(gbm);
    return true;
}

static void print_local_diagnostics(void) {
    char sys_line[256];
    tr_diag_format_system_line(sys_line, sizeof(sys_line));
    printf("System:     %s\n", sys_line);

    const char *sess_type = getenv("XDG_SESSION_TYPE");
    const char *desktop = getenv("XDG_CURRENT_DESKTOP");
    const char *wl_dpy = getenv("WAYLAND_DISPLAY");
    const char *hypr_sig = getenv("HYPRLAND_INSTANCE_SIGNATURE");
    printf("Env:        %s/%s, WAYLAND_DISPLAY=%s, hyprland=%s\n",
           (sess_type && sess_type[0]) ? sess_type : "unset",
           (desktop && desktop[0]) ? desktop : "unset",
           (wl_dpy && wl_dpy[0]) ? wl_dpy : "unset",
           (hypr_sig && hypr_sig[0]) ? "yes" : "no");

    char render_nodes[192];
    tr_diag_format_render_nodes(render_nodes, sizeof(render_nodes));

    tr_encoder_probe_t enc;
    tr_encoder_probe(&enc);
    const char *codecs = "none";
    if (enc.hevc && enc.h264) codecs = "H265,H264";
    else if (enc.hevc) codecs = "H265";
    else if (enc.h264) codecs = "H264";

    const char *gbm_state = probe_gbm_available() ? "yes" : "no";
    if (enc.vendor[0]) {
        printf("GPU/Enc:    %s, encoder=%s (%s), codecs=%s, gbm=%s\n",
               render_nodes, enc.backend, enc.vendor, codecs, gbm_state);
    } else {
        printf("GPU/Enc:    %s, encoder=%s, codecs=%s, gbm=%s\n",
               render_nodes, enc.backend, codecs, gbm_state);
    }

    const char *pw_state = probe_pipewire_state();
    bool has_clip = (getenv("DISPLAY") && *getenv("DISPLAY") &&
                     (!getenv("WAYLAND_DISPLAY") || !*getenv("WAYLAND_DISPLAY")))
                        ? has_executable_in_path("xclip")
                        : (has_executable_in_path("wl-copy") && has_executable_in_path("wl-paste"));
    const char *portal_state = tr_diag_probe_portal();
    printf("Subsystems: pipewire=%s, portal=%s, clipboard=%s\n",
           pw_state, portal_state, has_clip ? "ok" : "missing");
    printf("Logs:       journalctl --user -u tailremote-host.service -n 50 --no-pager\n");
}

static void append_meta(char *buf, size_t cap, size_t *len, const char *part) {
    if (!part || !part[0] || *len + 1 >= cap) return;
    int n = snprintf(buf + *len, cap - *len, "%s%s", *len > 0 ? ", " : "", part);
    if (n > 0) {
        size_t added = (size_t)n;
        *len = (*len + added < cap) ? (*len + added) : (cap - 1);
    }
}

static const char *detect_platform_tag(const tr_jv_t *status_root) {
    if (status_root != NULL) {
        if (tr_jv_is_obj(tr_jv_get(status_root, "omarchy"))) {
            return "linux/omarchy";
        }
    } else {
        tr_omarchy_theme_t omarchy;
        if (tr_omarchy_read_theme(&omarchy) && omarchy.detected) {
            return "linux/omarchy";
        }
    }
    if (tr_hypr_detect()) {
        return "linux/hyprland";
    }
    return "linux/wayland";
}

static int cmd_status(int argc, char **argv) {
    uint16_t port = 7442;
    for (int i = 0; i < argc; ++i) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            int v = atoi(argv[++i]);
            if (v > 0 && v <= 65535) port = (uint16_t)v;
        }
    }

    status_query_err_t qerr = STATUS_Q_OK;
    tr_jv_t *root = query_local_status(port, &qerr);

    printf("TailRemote %s (%s)\n", TAILREMOTE_VERSION, detect_platform_tag(root));

    if (!root) {
        if (qerr == STATUS_Q_NOT_RUNNING) {
            printf("Status:     Not running (start with: systemctl --user start tailremote-host.service)\n");
        } else if (qerr == STATUS_Q_TIMEOUT) {
            printf("Status:     Unresponsive (timed out querying 127.0.0.1:%u/api/status)\n", (unsigned)port);
        } else {
            printf("Status:     Error (invalid response from 127.0.0.1:%u/api/status)\n", (unsigned)port);
        }
        print_local_diagnostics();
        return 1;
    }

    printf("Status:     Running\n");

    const char *url = tr_jv_str(tr_jv_get(root, "url"), "");
    printf("URL:        %s\n", url[0] ? url : "(unavailable)");

    const tr_jv_t *direct = tr_jv_get(root, "direct");
    bool direct_enabled = tr_jv_bool(tr_jv_get(direct, "enabled"), false);
    int64_t direct_port = tr_jv_i64(tr_jv_get(direct, "port"), 7444);
    if (direct_enabled) {
        printf("Direct:     enabled (port %lld)\n", (long long)direct_port);
    } else {
        printf("Direct:     disabled\n");
    }

    const tr_jv_t *displays = tr_jv_get(root, "displays");
    size_t disp_count = tr_jv_is_arr(displays) ? tr_jv_len(displays) : 0;
    if (disp_count > 0) {
        printf("Displays:   %zu\n", disp_count);
        for (size_t i = 0; i < disp_count; ++i) {
            const tr_jv_t *d = tr_jv_at(displays, i);
            const char *name = tr_jv_str(tr_jv_get(d, "name"), "");
            if (!name[0]) name = tr_jv_str(tr_jv_get(d, "id"), "Display");
            int64_t w = tr_jv_i64(tr_jv_get(d, "width"), 0);
            int64_t h = tr_jv_i64(tr_jv_get(d, "height"), 0);
            int64_t pw = tr_jv_i64(tr_jv_get(d, "pixelWidth"), 0);
            int64_t ph = tr_jv_i64(tr_jv_get(d, "pixelHeight"), 0);
            int64_t hz = tr_jv_i64(tr_jv_get(d, "refreshRate"), 0);

            char meta[256];
            meta[0] = '\0';
            size_t mlen = 0;
            char tmp[64];
            if (w > 0 && h > 0) {
                snprintf(tmp, sizeof(tmp), "%lldx%lld", (long long)w, (long long)h);
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (pw > 0 && ph > 0 && (pw != w || ph != h)) {
                snprintf(tmp, sizeof(tmp), "%lldx%lld px", (long long)pw, (long long)ph);
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (hz > 0) {
                snprintf(tmp, sizeof(tmp), "%lldHz", (long long)hz);
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (tr_jv_bool(tr_jv_get(d, "primary"), false)) append_meta(meta, sizeof(meta), &mlen, "primary");
            if (tr_jv_bool(tr_jv_get(d, "isVirtual"), false)) append_meta(meta, sizeof(meta), &mlen, "virtual");
            if (mlen > 0) {
                printf("  - %s (%s)\n", name, meta);
            } else {
                printf("  - %s\n", name);
            }
        }
    } else {
        printf("Displays:   none\n");
    }

    const tr_jv_t *sessions = tr_jv_get(root, "sessions");
    size_t sess_count = tr_jv_is_arr(sessions) ? tr_jv_len(sessions) : 0;
    int64_t conns = tr_jv_i64(tr_jv_get(root, "connections"), 0);
    bool any_relayed = false;
    char relay_regions[128];
    relay_regions[0] = '\0';
    size_t rlen = 0;

    if (sess_count > 0) {
        printf("Sessions:\n");
        for (size_t i = 0; i < sess_count; ++i) {
            const tr_jv_t *s = tr_jv_at(sessions, i);
            int64_t w = tr_jv_i64(tr_jv_get(s, "width"), 0);
            int64_t h = tr_jv_i64(tr_jv_get(s, "height"), 0);
            int64_t fps = tr_jv_i64(tr_jv_get(s, "fps"), 0);
            const char *enc = tr_jv_str(tr_jv_get(s, "encoder"), "");
            const char *cap = tr_jv_str(tr_jv_get(s, "capture"), "");
            const char *npath = tr_jv_str(tr_jv_get(s, "networkPath"), "");
            bool is_direct = tr_jv_bool(tr_jv_get(s, "direct"), false);
            const char *cstate = tr_jv_str(tr_jv_get(s, "connectionState"), "");
            const char *istate = tr_jv_str(tr_jv_get(s, "iceState"), "");
            const tr_jv_t *frames_v = tr_jv_get(s, "framesEncoded");

            if (strncmp(npath, "relay:", 6) == 0) {
                any_relayed = true;
                const char *reg = npath + 6;
                if (reg[0] && !strstr(relay_regions, reg)) {
                    append_meta(relay_regions, sizeof(relay_regions), &rlen, reg);
                }
            }

            char meta[384];
            meta[0] = '\0';
            size_t mlen = 0;
            char tmp[64];
            if (w > 0 && h > 0) {
                snprintf(tmp, sizeof(tmp), "%lldx%lld", (long long)w, (long long)h);
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (fps > 0) {
                snprintf(tmp, sizeof(tmp), "%lldfps", (long long)fps);
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (enc[0]) append_meta(meta, sizeof(meta), &mlen, enc);
            if (cap[0]) append_meta(meta, sizeof(meta), &mlen, cap);
            if (npath[0]) append_meta(meta, sizeof(meta), &mlen, npath);
            else if (is_direct) append_meta(meta, sizeof(meta), &mlen, "direct");
            if (cstate[0]) append_meta(meta, sizeof(meta), &mlen, cstate);
            if (istate[0] && strcmp(istate, "connected") != 0) {
                snprintf(tmp, sizeof(tmp), "ice=%s", istate);
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (tr_jv_is_num(frames_v)) {
                snprintf(tmp, sizeof(tmp), "frames=%lld", (long long)tr_jv_i64(frames_v, 0));
                append_meta(meta, sizeof(meta), &mlen, tmp);
            }
            if (mlen > 0) {
                printf("  - %s\n", meta);
            } else {
                const char *sid = tr_jv_str(tr_jv_get(s, "id"), "active");
                printf("  - %s\n", sid[0] ? sid : "active");
            }
        }
    } else if (conns > 0) {
        printf("Sessions:   %lld\n", (long long)conns);
    } else {
        printf("Sessions:   none\n");
    }

    const char *last_err = tr_jv_str(tr_jv_get(root, "lastSessionError"), "");
    if (last_err[0]) {
        printf("LastError:  %s\n", last_err);
    }
    const char *net_err = tr_jv_str(tr_jv_get(root, "networkError"), "");
    if (net_err[0]) {
        printf("NetworkError: %s\n", net_err);
    }

    print_local_diagnostics();

    if (any_relayed) {
        printf("\nHints:\n");
        if (relay_regions[0]) {
            printf("  - Active session is relayed via DERP (%s). Run `tailscale netcheck` and check proxy bypass (Tailscale app, 100.64.0.0/10, fd7a:115c:a1e0::/48), IPv6, or router UPnP/NAT-PMP.\n",
                   relay_regions);
        } else {
            printf("  - Active session is relayed via DERP. Run `tailscale netcheck` and check proxy bypass (Tailscale app, 100.64.0.0/10, fd7a:115c:a1e0::/48), IPv6, or router UPnP/NAT-PMP.\n");
        }
    }

    tr_json_free(root);
    return 0;
}

static bool autostart_paths(char *config_path, size_t config_cap,
                            char *unit_path, size_t unit_cap,
                            char *config_dir, size_t dir_cap) {
    const char *xdg = getenv("XDG_CONFIG_HOME");
    const char *home = getenv("HOME");
    char base[PATH_MAX];
    if (xdg && xdg[0]) {
        if (snprintf(base, sizeof(base), "%s", xdg) >= (int)sizeof(base)) return false;
    } else {
        if (!home || !home[0] || snprintf(base, sizeof(base), "%s/.config", home) >= (int)sizeof(base)) return false;
    }
    if (snprintf(config_dir, dir_cap, "%s/tailremote", base) >= (int)dir_cap) return false;
    if (mkdir(base, 0700) != 0 && errno != EEXIST) return false;
    if (mkdir(config_dir, 0700) != 0 && errno != EEXIST) return false;
    if (snprintf(config_path, config_cap, "%s/autostart.json", config_dir) >= (int)config_cap) return false;
    if (!home || !home[0]) return false;
    char systemd_dir[PATH_MAX];
    if (snprintf(systemd_dir, sizeof(systemd_dir), "%s/.config/systemd", home) >= (int)sizeof(systemd_dir)) return false;
    if (mkdir(systemd_dir, 0700) != 0 && errno != EEXIST) return false;
    if (snprintf(systemd_dir, sizeof(systemd_dir), "%s/.config/systemd/user", home) >= (int)sizeof(systemd_dir)) return false;
    if (mkdir(systemd_dir, 0700) != 0 && errno != EEXIST) return false;
    return snprintf(unit_path, unit_cap, "%s/tailremote-autostart.service", systemd_dir) < (int)unit_cap;
}

static bool write_atomic_private(const char *path, const char *data, size_t len) {
    char tmp[PATH_MAX];
    if (snprintf(tmp, sizeof(tmp), "%s.tmp.%ld", path, (long)getpid()) >= (int)sizeof(tmp)) return false;
    int fd = open(tmp, O_WRONLY | O_CREAT | O_EXCL | O_CLOEXEC, 0600);
    if (fd < 0) return false;
    size_t off = 0;
    while (off < len) {
        ssize_t n = write(fd, data + off, len - off);
        if (n < 0 && errno == EINTR) continue;
        if (n <= 0) { close(fd); unlink(tmp); return false; }
        off += (size_t)n;
    }
    bool ok = fsync(fd) == 0;
    if (close(fd) != 0) ok = false;
    if (ok && rename(tmp, path) != 0) ok = false;
    if (!ok) unlink(tmp);
    return ok;
}

static int run_user_systemctl(const char *action, const char *unit) {
    pid_t pid = fork();
    if (pid < 0) return -1;
    if (pid == 0) {
        if (unit) execlp("systemctl", "systemctl", "--user", action, unit, (char *)NULL);
        else execlp("systemctl", "systemctl", "--user", action, (char *)NULL);
        _exit(127);
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0) {
        if (errno != EINTR) return -1;
    }
    return WIFEXITED(status) && WEXITSTATUS(status) == 0 ? 0 : -1;
}

static bool systemd_quote(char *out, size_t cap, size_t *used, const char *value) {
    if (*used + 2 >= cap) return false;
    out[(*used)++] = '"';
    for (const unsigned char *p = (const unsigned char *)value; *p; ++p) {
        const char *escaped = NULL;
        if (*p == '\\') escaped = "\\\\";
        else if (*p == '"') escaped = "\\\"";
        else if (*p == '%') escaped = "%%";
        if (escaped) {
            size_t n = strlen(escaped);
            if (*used + n + 2 >= cap) return false;
            memcpy(out + *used, escaped, n);
            *used += n;
        } else {
            if (*used + 2 >= cap) return false;
            out[(*used)++] = (char)*p;
        }
    }
    out[(*used)++] = '"';
    out[*used] = '\0';
    return true;
}

static bool save_autostart_config(int argc, char **argv, const char *config_path) {
    tr_jb_t jb;
    tr_jb_init(&jb, 512);
    tr_jb_obj_begin(&jb);
    tr_jb_kv_arr_begin(&jb, "args");
    for (int i = 0; i < argc; ++i) {
        if (strcmp(argv[i], "--autostart") == 0 || strcmp(argv[i], "--config") == 0) continue;
        tr_jb_str(&jb, argv[i]);
    }
    tr_jb_arr_end(&jb);
    tr_jb_obj_end(&jb);
    size_t len = 0;
    char *json = tr_jb_take(&jb, &len);
    bool ok = json && write_atomic_private(config_path, json, len);
    free(json);
    return ok;
}

static int enable_up_autostart(int argc, char **argv) {
    char config_path[PATH_MAX], unit_path[PATH_MAX], config_dir[PATH_MAX];
    if (!autostart_paths(config_path, sizeof(config_path), unit_path, sizeof(unit_path),
                         config_dir, sizeof(config_dir))) {
        fprintf(stderr, "Could not resolve TailRemote autostart config path\n");
        return 1;
    }
    if (!save_autostart_config(argc, argv, config_path)) {
        fprintf(stderr, "Could not save TailRemote autostart config: %s\n", config_path);
        return 1;
    }
    char executable[PATH_MAX];
    ssize_t exe_len = readlink("/proc/self/exe", executable, sizeof(executable) - 1);
    if (exe_len <= 0 || (size_t)exe_len >= sizeof(executable)) {
        fprintf(stderr, "Could not resolve the TailRemote executable path\n");
        return 1;
    }
    executable[exe_len] = '\0';
    char unit[PATH_MAX * 2 + 512];
    size_t used = 0;
    const char *prefix = "[Unit]\nDescription=TailRemote Host (saved command line)\nAfter=default.target\n\n[Service]\nType=simple\nExecStart=";
    size_t prefix_len = strlen(prefix);
    memcpy(unit, prefix, prefix_len);
    used = prefix_len;
    if (!systemd_quote(unit, sizeof(unit), &used, executable)) {
        fprintf(stderr, "TailRemote executable path is too long for the user service\n");
        return 1;
    }
    const char *suffix = " up --config\nRestart=on-failure\nRestartSec=3\nTimeoutStopSec=5\n\n[Install]\nWantedBy=default.target\n";
    size_t suffix_len = strlen(suffix);
    if (used + suffix_len >= sizeof(unit)) return 1;
    memcpy(unit + used, suffix, suffix_len + 1);
    used += suffix_len;
    if (!write_atomic_private(unit_path, unit, used)) {
        fprintf(stderr, "Could not write TailRemote user service: %s\n", unit_path);
        return 1;
    }
    if (run_user_systemctl("daemon-reload", NULL) != 0 ||
        run_user_systemctl("enable", "tailremote-autostart.service") != 0 ||
        run_user_systemctl("restart", "tailremote-autostart.service") != 0) {
        fprintf(stderr, "Saved autostart config, but could not enable/start the systemd user service.\n");
        fprintf(stderr, "Config: %s\n", config_path);
        return 1;
    }
    printf("TailRemote autostart enabled. Saved command options: %s\n", config_path);
    return 0;
}

static bool load_autostart_args(char ***args_out, int *count_out) {
    *args_out = NULL;
    *count_out = 0;
    char config_path[PATH_MAX], unit_path[PATH_MAX], config_dir[PATH_MAX];
    if (!autostart_paths(config_path, sizeof(config_path), unit_path, sizeof(unit_path),
                         config_dir, sizeof(config_dir))) return false;
    FILE *fp = fopen(config_path, "rb");
    if (!fp) return false;
    char *buf = (char *)malloc(65536);
    if (!buf) { fclose(fp); return false; }
    size_t len = fread(buf, 1, 65535, fp);
    bool read_ok = !ferror(fp) && feof(fp);
    fclose(fp);
    if (!read_ok) { free(buf); return false; }
    buf[len] = '\0';
    tr_jv_t *doc = tr_json_parse(buf, len);
    free(buf);
    const tr_jv_t *arr = tr_jv_get(doc, "args");
    size_t count = tr_jv_len(arr);
    if (!doc || !tr_jv_is_arr(arr) || count > 128) { tr_json_free(doc); return false; }
    char **args = (char **)calloc(count ? count : 1, sizeof(*args));
    if (!args) { tr_json_free(doc); return false; }
    for (size_t i = 0; i < count; ++i) {
        const tr_jv_t *item = tr_jv_at(arr, i);
        const char *value = tr_jv_str(item, NULL);
        if (!value) {
            for (size_t j = 0; j < i; ++j) free(args[j]);
            free(args);
            tr_json_free(doc);
            return false;
        }
        args[i] = strdup(value);
        if (!args[i]) {
            for (size_t j = 0; j < i; ++j) free(args[j]);
            free(args);
            tr_json_free(doc);
            return false;
        }
    }
    tr_json_free(doc);
    *args_out = args;
    *count_out = (int)count;
    return true;
}

static int cmd_up(int argc, char **argv) {
    bool enable_autostart = false;
    bool use_config = false;
    for (int i = 0; i < argc; ++i) {
        if (strcmp(argv[i], "--autostart") == 0) enable_autostart = true;
        else if (strcmp(argv[i], "--config") == 0) use_config = true;
    }
    if (enable_autostart) {
        int rc = enable_up_autostart(argc, argv);
        if (rc != 0) return rc;
        return 0;
    }
    if (use_config) {
        char **saved = NULL;
        int saved_count = 0;
        if (!load_autostart_args(&saved, &saved_count)) {
            fprintf(stderr, "Could not load TailRemote autostart config. Check 'tailremote --help' for its location.\n");
            return 1;
        }
        int extra_count = 0;
        for (int i = 0; i < argc; ++i) if (strcmp(argv[i], "--config") != 0) extra_count++;
        char **merged = (char **)calloc((size_t)(saved_count + extra_count + 1), sizeof(*merged));
        if (!merged) {
            for (int i = 0; i < saved_count; ++i) free(saved[i]);
            free(saved);
            return 1;
        }
        int merged_count = 0;
        for (int i = 0; i < saved_count; ++i) merged[merged_count++] = saved[i];
        for (int i = 0; i < argc; ++i) if (strcmp(argv[i], "--config") != 0) merged[merged_count++] = argv[i];
        int rc = cmd_up(merged_count, merged);
        for (int i = 0; i < saved_count; ++i) free(saved[i]);
        free(saved);
        free(merged);
        return rc;
    }
    tr_host_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.port = 7442;
    cfg.https_port = TR_TS_DEFAULT_HTTPS_PORT;
    cfg.udp_port_min = 20000u;
    cfg.udp_port_max = 20100u;

    char default_web[PATH_MAX];
    resolve_default_web_dir(default_web, sizeof(default_web));
    cfg.web_dir = default_web;

    for (int i = 0; i < argc; ++i) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            int p = atoi(argv[++i]);
            if (p <= 0 || p > 65535) {
                fprintf(stderr, "Invalid --port value\n");
                return 1;
            }
            cfg.port = (uint16_t)p;
        } else if (strcmp(argv[i], "--https-port") == 0 && i + 1 < argc) {
            int p = atoi(argv[++i]);
            if (p <= 0 || p > 65535) {
                fprintf(stderr, "Invalid --https-port value\n");
                return 1;
            }
            cfg.https_port = (uint16_t)p;
        } else if (strcmp(argv[i], "--udp-port-range") == 0 && i + 1 < argc) {
            const char *range = argv[++i];
            char *end = NULL;
            if (*range < '0' || *range > '9') {
                fprintf(stderr, "Invalid --udp-port-range value (expected MIN-MAX)\n");
                return 1;
            }
            long first = strtol(range, &end, 10);
            if (end == range || *end != '-' || first > 65535 || first < 0) {
                fprintf(stderr, "Invalid --udp-port-range value (expected MIN-MAX)\n");
                return 1;
            }
            const char *second_text = end + 1;
            if (*second_text < '0' || *second_text > '9') {
                fprintf(stderr, "Invalid --udp-port-range value (expected MIN-MAX)\n");
                return 1;
            }
            long last = strtol(second_text, &end, 10);
            if (end == second_text || *end != '\0' || first < 1024 || last < first || last > 65535 || last < 0) {
                fprintf(stderr, "Invalid --udp-port-range value (expected 1024-65535, MIN <= MAX)\n");
                return 1;
            }
            cfg.udp_port_min = (uint16_t)first;
            cfg.udp_port_max = (uint16_t)last;
        } else if (strcmp(argv[i], "--webrtc-address") == 0 && i + 1 < argc) {
            const char *addr = argv[++i];
            struct in_addr addr4;
            struct in6_addr addr6;
            if (inet_pton(AF_INET, addr, &addr4) != 1 && inet_pton(AF_INET6, addr, &addr6) != 1) {
                fprintf(stderr, "Invalid --webrtc-address value (expected IPv4 or IPv6 address)\n");
                return 1;
            }
            cfg.webrtc_address = addr;
        } else if (strcmp(argv[i], "--web-dir") == 0 && i + 1 < argc) {
            cfg.web_dir = argv[++i];
        } else if (strcmp(argv[i], "--headless") == 0) {
            cfg.headless = true;
        } else if (strcmp(argv[i], "--direct") == 0) {
            cfg.direct_mode = true;
        } else if (strcmp(argv[i], "--token") == 0 && i + 1 < argc) {
            cfg.direct_token = argv[++i];
        } else if (strcmp(argv[i], "--no-serve") == 0) {
            cfg.no_serve = true;
        } else if (strcmp(argv[i], "--allow-local") == 0) {
            cfg.allow_local_offer = true;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_help();
            return 0;
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        }
    }

    signal(SIGPIPE, SIG_IGN);
    struct sigaction sa;
    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = on_signal;
    sigaction(SIGINT, &sa, NULL);
    sigaction(SIGTERM, &sa, NULL);

    tr_host_t *host = tr_host_create(&cfg);
    if (!host) {
        fprintf(stderr, "Failed to initialize TailRemote host\n");
        return 1;
    }
    if (tr_host_start(host) != 0) {
        fprintf(stderr, "Failed to start TailRemote host (HTTP or display setup) on port %u\n", (unsigned)cfg.port);
        tr_host_destroy(host);
        return 1;
    }

    printf("TailRemote %s running\n", TAILREMOTE_VERSION);
    printf("  Local HTTP: http://%s:%u\n",
           cfg.direct_mode ? "0.0.0.0" : "127.0.0.1",
           (unsigned)tr_host_http_port(host));
    printf("  Viewer URL: %s\n", tr_host_url(host));
    printf("  WebRTC UDP: %u-%u\n", (unsigned)cfg.udp_port_min, (unsigned)cfg.udp_port_max);
    if (cfg.webrtc_address) printf("  WebRTC address: %s\n", cfg.webrtc_address);
    if (cfg.direct_mode) {
        printf("  Auth Token: %s\n", tr_host_direct_token(host));
    }
    printf("Press Ctrl+C to stop.\n");
    fflush(stdout);

    struct timespec ts = { .tv_sec = 0, .tv_nsec = 200000000L };
    while (!g_stop) {
        nanosleep(&ts, NULL);
    }

    printf("\nShutting down TailRemote...\n");
    tr_host_destroy(host);
    return 0;
}

static int cmd_panel(int argc, char **argv) {
    tr_panel_config_t cfg;
    memset(&cfg, 0, sizeof(cfg));
    cfg.host_port = 7442;
    cfg.preview_scale = 2;

    for (int i = 0; i < argc; ++i) {
        if (strcmp(argv[i], "--port") == 0 && i + 1 < argc) {
            int p = atoi(argv[++i]);
            if (p <= 0 || p > 65535) {
                fprintf(stderr, "Invalid --port value\n");
                return 1;
            }
            cfg.host_port = (uint16_t)p;
        } else if (strcmp(argv[i], "--theme") == 0 && i + 1 < argc) {
            cfg.theme_path = argv[++i];
        } else if (strcmp(argv[i], "--render-preview") == 0 && i + 1 < argc) {
            cfg.render_preview_path = argv[++i];
        } else if (strcmp(argv[i], "--preview-update-sheet") == 0) {
            cfg.preview_update_sheet = true;
        } else if (strcmp(argv[i], "--scale") == 0 && i + 1 < argc) {
            int s = atoi(argv[++i]);
            if (s < 1 || s > 4) {
                fprintf(stderr, "Invalid --scale value (expected 1..4)\n");
                return 1;
            }
            cfg.preview_scale = s;
        } else if (strcmp(argv[i], "--fuzz-seed") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Invalid --fuzz-seed value\n");
                return 1;
            }
            const char *s = argv[++i];
            char *end = NULL;
            errno = 0;
            unsigned long long v = strtoull(s, &end, 0);
            if (s[0] < '0' || s[0] > '9' || errno != 0 || !end || *end != '\0') {
                fprintf(stderr, "Invalid --fuzz-seed value\n");
                return 1;
            }
            cfg.fuzz_seed = (uint64_t)v;
        } else if (strcmp(argv[i], "--fuzz-steps") == 0) {
            if (i + 1 >= argc) {
                fprintf(stderr, "Invalid --fuzz-steps value\n");
                return 1;
            }
            const char *s = argv[++i];
            char *end = NULL;
            errno = 0;
            long long v = strtoll(s, &end, 10);
            if (s[0] < '0' || s[0] > '9' || errno != 0 || !end || *end != '\0' || v < 1 || v > INT_MAX) {
                fprintf(stderr, "Invalid --fuzz-steps value\n");
                return 1;
            }
            cfg.fuzz_steps = (int)v;
        } else if (strcmp(argv[i], "--help") == 0 || strcmp(argv[i], "-h") == 0) {
            print_help();
            return 0;
        } else {
            fprintf(stderr, "Unknown option: %s\n", argv[i]);
            return 1;
        }
    }

    if (cfg.render_preview_path && cfg.render_preview_path[0]) {
        return tr_panel_render_preview(&cfg);
    }
    return tr_panel_run(&cfg);
}

int main(int argc, char **argv) {
    if (argc < 2) {
        const char *wl = getenv("WAYLAND_DISPLAY");
        if (wl && wl[0] != '\0') {
            return cmd_panel(0, NULL);
        }
        return cmd_up(0, NULL);
    }
    if (strcmp(argv[1], "--version") == 0 || strcmp(argv[1], "-v") == 0) {
        printf("tailremote %s (%s)\n", TAILREMOTE_VERSION, detect_platform_tag(NULL));
        return 0;
    }
    if (strcmp(argv[1], "--help") == 0 || strcmp(argv[1], "-h") == 0) {
        print_help();
        return 0;
    }
    if (strcmp(argv[1], "status") == 0) {
        return cmd_status(argc - 2, argv + 2);
    }
    if (strcmp(argv[1], "panel") == 0) {
        return cmd_panel(argc - 2, argv + 2);
    }
    if (strcmp(argv[1], "--render-preview") == 0) {
        return cmd_panel(argc - 1, argv + 1);
    }
    if (strcmp(argv[1], "up") == 0) {
        return cmd_up(argc - 2, argv + 2);
    }
    fprintf(stderr, "Unknown command: %s\n\n", argv[1]);
    print_help();
    return 1;
}
