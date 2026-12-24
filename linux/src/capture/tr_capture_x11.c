#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif
#include "capture/tr_capture_x11.h"

#include <X11/Xutil.h>
#include <X11/extensions/Xrandr.h>
#include <X11/extensions/Xfixes.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

static int64_t monotonic_us(void) {
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0) return 0;
    return (int64_t)ts.tv_sec * 1000000LL + ts.tv_nsec / 1000LL;
}

static const char *css_cursor_name(const char *name) {
    if (!name || !*name) return "default";
    if (strstr(name, "hand") || strstr(name, "pointer")) return "pointer";
    if (strstr(name, "xterm") || strstr(name, "ibeam")) return "text";
    if (strstr(name, "watch")) return "wait";
    if (strstr(name, "crosshair")) return "crosshair";
    if (strstr(name, "fleur") || strstr(name, "move")) return "move";
    if (strstr(name, "h_double_arrow") || strstr(name, "sb_h")) return "ew-resize";
    if (strstr(name, "v_double_arrow") || strstr(name, "sb_v")) return "ns-resize";
    if (strstr(name, "bottom_right_corner") || strstr(name, "lr_angle")) return "nwse-resize";
    if (strstr(name, "bottom_left_corner") || strstr(name, "ll_angle")) return "nesw-resize";
    if (strstr(name, "pirate") || strstr(name, "not-allowed")) return "not-allowed";
    if (strstr(name, "grab") && !strstr(name, "grabbing")) return "grab";
    if (strstr(name, "grabbing")) return "grabbing";
    return "default";
}

static bool parse_output_id(const char *id, RROutput *out) {
    if (!id || !*id || !out) return false;
    if (strncmp(id, "X11-", 4) != 0) return false;
    char *end = NULL;
    errno = 0;
    unsigned long v = strtoul(id + 4, &end, 10);
    if (errno || end == id + 4 || *end || v == 0 || v > UINT32_MAX) return false;
    *out = (RROutput)v;
    return true;
}

int tr_capture_x11_list_displays(tr_display_t *out, int max_out) {
    if (!out || max_out <= 0) return -1;
    Display *dpy = XOpenDisplay(NULL);
    if (!dpy) return -1;
    Window root = DefaultRootWindow(dpy);
    XRRScreenResources *res = XRRGetScreenResourcesCurrent(dpy, root);
    if (!res) {
        XCloseDisplay(dpy);
        return -1;
    }
    int count = 0;
    for (int i = 0; i < res->noutput && count < max_out; ++i) {
        XRROutputInfo *oi = XRRGetOutputInfo(dpy, res, res->outputs[i]);
        if (!oi) continue;
        if (oi->connection == RR_Connected && oi->crtc != None) {
            XRRCrtcInfo *ci = XRRGetCrtcInfo(dpy, res, oi->crtc);
            if (ci && ci->width && ci->height) {
                tr_display_t *dst = &out[count++];
                memset(dst, 0, sizeof(*dst));
                snprintf(dst->id, sizeof(dst->id), "X11-%lu", (unsigned long)res->outputs[i]);
                snprintf(dst->name, sizeof(dst->name), "%.*s", oi->nameLen, oi->name);
                dst->x = ci->x; dst->y = ci->y;
                dst->width = (int32_t)ci->width; dst->height = (int32_t)ci->height;
                dst->refresh_hz = 60; dst->scale = 1.0f;
                dst->primary = XRRGetOutputPrimary(dpy, root) == res->outputs[i];
                dst->headless = false;
            }
            if (ci) XRRFreeCrtcInfo(ci);
        }
        XRRFreeOutputInfo(oi);
    }
    XRRFreeScreenResources(res);
    XCloseDisplay(dpy);
    return count;
}

static void *capture_main(void *arg) {
    tr_capture_x11_t *cap = arg;
    XRRScreenResources *res = XRRGetScreenResourcesCurrent(cap->display, cap->root);
    RROutput wanted = 0;
    bool has_wanted = parse_output_id(cap->display_id, &wanted);
    int x = 0, y = 0;
    unsigned int width = (unsigned int)DisplayWidth(cap->display, DefaultScreen(cap->display));
    unsigned int height = (unsigned int)DisplayHeight(cap->display, DefaultScreen(cap->display));
    if (res) {
        RROutput primary = XRRGetOutputPrimary(cap->display, cap->root);
        for (int i = 0; i < res->noutput; ++i) {
            RROutput output = res->outputs[i];
            XRROutputInfo *oi = XRRGetOutputInfo(cap->display, res, output);
            if (!oi) continue;
            if (oi->connection == RR_Connected && oi->crtc != None &&
                ((!has_wanted && (output == primary || primary == None)) || output == wanted)) {
                XRRCrtcInfo *ci = XRRGetCrtcInfo(cap->display, res, oi->crtc);
                if (ci) { x = ci->x; y = ci->y; width = ci->width; height = ci->height; XRRFreeCrtcInfo(ci); }
                XRRFreeOutputInfo(oi);
                break;
            }
            XRRFreeOutputInfo(oi);
        }
        XRRFreeScreenResources(res);
    }
    if (!width || !height) return NULL;

    int fps = atomic_load(&cap->fps);
    int64_t next = monotonic_us();
    while (!atomic_load(&cap->stop)) {
        XImage *img = XGetImage(cap->display, cap->root, x, y, width, height, AllPlanes, ZPixmap);
        if (img) {
            tr_frame_t frame;
            memset(&frame, 0, sizeof(frame));
            frame.width = width; frame.height = height; frame.stride = (uint32_t)img->bytes_per_line;
            frame.drm_format = TR_DRM_FORMAT_XRGB8888;
            frame.dmabuf_fd = -1; frame.shm_data = (const uint8_t *)img->data;
            frame.shm_size = (size_t)img->bytes_per_line * height;
            frame.pts_us = monotonic_us();
            XFixesCursorImage *cursor = XFixesGetCursorImage(cap->display);
            if (cursor) {
                frame.cursor_shape = css_cursor_name(cursor->name);
                frame.cursor_argb = cursor->pixels;
                frame.cursor_width = cursor->width;
                frame.cursor_height = cursor->height;
                frame.cursor_hot_x = cursor->xhot;
                frame.cursor_hot_y = cursor->yhot;
                frame.cursor_serial = (uint32_t)cursor->cursor_serial;
            }
            cap->on_frame(&frame, cap->userdata);
            if (cursor) XFree(cursor);
            XDestroyImage(img);
        }
        fps = atomic_load(&cap->fps);
        if (fps < 1) fps = 1;
        next += 1000000LL / fps;
        int64_t remain = next - monotonic_us();
        if (remain < -1000000LL / fps) next = monotonic_us();
        else if (remain > 0) {
            struct timespec req = {.tv_sec = remain / 1000000LL,
                                   .tv_nsec = (remain % 1000000LL) * 1000LL};
            nanosleep(&req, NULL);
        }
    }
    return NULL;
}

int tr_capture_x11_init(tr_capture_x11_t *cap, const char *display_id,
                        int fps, tr_frame_cb on_frame, void *userdata) {
    if (!cap || !on_frame) return -1;
    memset(cap, 0, sizeof(*cap));
    cap->display = XOpenDisplay(NULL);
    if (!cap->display) return -1;
    cap->root = DefaultRootWindow(cap->display);
    if (display_id) snprintf(cap->display_id, sizeof(cap->display_id), "%s", display_id);
    atomic_init(&cap->stop, false); atomic_init(&cap->fps, fps > 0 ? fps : 60);
    cap->on_frame = on_frame; cap->userdata = userdata;
    return 0;
}

int tr_capture_x11_start(tr_capture_x11_t *cap) {
    if (!cap || !cap->display || pthread_create(&cap->thread, NULL, capture_main, cap) != 0) return -1;
    cap->started = true;
    return 0;
}

void tr_capture_x11_stop(tr_capture_x11_t *cap) {
    if (!cap || !cap->display || !cap->started) return;
    atomic_store(&cap->stop, true);
    pthread_join(cap->thread, NULL);
    cap->started = false;
}

void tr_capture_x11_destroy(tr_capture_x11_t *cap) {
    if (!cap) return;
    tr_capture_x11_stop(cap);
    if (cap->display) XCloseDisplay(cap->display);
    cap->display = NULL;
}
