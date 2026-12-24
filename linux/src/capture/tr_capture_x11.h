#pragma once

#include "tr_capture.h"

#include <X11/Xlib.h>
#include <pthread.h>
#include <stdatomic.h>

typedef struct tr_capture_x11 {
    Display *display;
    Window root;
    pthread_t thread;
    atomic_bool stop;
    atomic_int fps;
    tr_frame_cb on_frame;
    void *userdata;
    char display_id[64];
    bool started;
} tr_capture_x11_t;

int tr_capture_x11_init(tr_capture_x11_t *cap, const char *display_id,
                        int fps, tr_frame_cb on_frame, void *userdata);
int tr_capture_x11_start(tr_capture_x11_t *cap);
void tr_capture_x11_stop(tr_capture_x11_t *cap);
void tr_capture_x11_destroy(tr_capture_x11_t *cap);
int tr_capture_x11_list_displays(tr_display_t *out, int max_out);
