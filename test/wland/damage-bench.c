// SPDX-License-Identifier: GPL-2.0-or-later
// Copyright (C) 2026 mizchi
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <sys/mman.h>
#include <unistd.h>
#include <wayland-client.h>
#include "xdg-shell-client.h"

enum { WIDTH = 696, HEIGHT = 468, SIZE = WIDTH * HEIGHT * 4 };
static struct wl_compositor *compositor;
static struct wl_shm *shm;
static struct xdg_wm_base *wm;
static struct wl_surface *surface;
static struct wl_buffer *buffer;
static uint32_t *pixels;
static unsigned frame;
/* Reuse the same buffer only after release, and pace commits with frame callbacks. */
static int count, configured, available = 1, ready = 1;

static void draw(void);

static void released(void *data, struct wl_buffer *object)
{
	available = 1;
	draw();
}
static const struct wl_buffer_listener buffer_events = { released };

static void frame_done(void *data, struct wl_callback *callback, uint32_t time)
{
	wl_callback_destroy(callback);
	ready = 1;
	draw();
}
static const struct wl_callback_listener frame_events = { frame_done };

static void rect(int x, int y, int w, int h, uint32_t color)
{
	for (int row = y; row < y + h; row++)
		for (int col = x; col < x + w; col++)
			pixels[row * WIDTH + col] = color;
	wl_surface_damage_buffer(surface, x, y, w, h);
}

static void draw(void)
{
	if (!configured || !available || !ready)
		return;
	available = ready = 0;
	wl_surface_attach(surface, buffer, 0, 0);
	uint32_t color = (frame & 1) ? 0xff9c7038 : 0xff3c7098;
	if (!frame) {
		rect(0, 0, WIDTH, HEIGHT, 0xff282828);
	} else if (count == 1) {
		rect(0, 0, 256, 256, color);
	} else if (count == 16) {
		for (int i = 0; i < 16; i++)
			rect(0, i * 24, 256, 16, color);
	} else {
		for (int i = 0; i < 64; i++)
			rect(i % 8 * 40, i / 8 * 40, 32, 32, color);
	}
	frame++;
	wl_callback_add_listener(wl_surface_frame(surface), &frame_events, NULL);
	wl_surface_commit(surface);
}

static void configure(void *data, struct xdg_surface *xdg, uint32_t serial)
{
	xdg_surface_ack_configure(xdg, serial);
	configured = 1;
	draw();
}
static const struct xdg_surface_listener surface_events = { configure };

static void ping(void *data, struct xdg_wm_base *base, uint32_t serial)
{
	xdg_wm_base_pong(base, serial);
}
static const struct xdg_wm_base_listener wm_events = { ping };

static void global(void *data, struct wl_registry *registry, uint32_t id,
		   const char *interface, uint32_t version)
{
	if (!strcmp(interface, wl_compositor_interface.name) && version >= 4)
		compositor = wl_registry_bind(registry, id, &wl_compositor_interface, 4);
	else if (!strcmp(interface, wl_shm_interface.name))
		shm = wl_registry_bind(registry, id, &wl_shm_interface, 1);
	else if (!strcmp(interface, xdg_wm_base_interface.name)) {
		wm = wl_registry_bind(registry, id, &xdg_wm_base_interface, 1);
		xdg_wm_base_add_listener(wm, &wm_events, NULL);
	}
}

static void removed(void *data, struct wl_registry *registry, uint32_t id) {}
static const struct wl_registry_listener registry_events = { global, removed };

int main(int argc, char **argv)
{
	if (argc != 2 || (strcmp(argv[1], "1") && strcmp(argv[1], "16") && strcmp(argv[1], "64"))) {
		fprintf(stderr, "usage: kw-damage-bench 1|16|64\n");
		return 2;
	}
	count = !strcmp(argv[1], "1") ? 1 : !strcmp(argv[1], "16") ? 16 : 64;
	struct wl_display *display = wl_display_connect(NULL);
	if (!display) {
		perror("wl_display_connect");
		return 1;
	}
	wl_registry_add_listener(wl_display_get_registry(display), &registry_events, NULL);
	if (wl_display_roundtrip(display) < 0 || !compositor || !shm || !wm) {
		fprintf(stderr, "need wl_compositor v4, wl_shm and xdg_wm_base\n");
		return 1;
	}

	int fd = memfd_create("kw-damage-bench", MFD_CLOEXEC);
	if (fd < 0 || ftruncate(fd, SIZE) < 0 ||
	    (pixels = mmap(NULL, SIZE, PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0)) == MAP_FAILED) {
		perror("damage buffer");
		return 1;
	}
	struct wl_shm_pool *pool = wl_shm_create_pool(shm, fd, SIZE);
	close(fd);
	buffer = wl_shm_pool_create_buffer(pool, 0, WIDTH, HEIGHT, WIDTH * 4, WL_SHM_FORMAT_XRGB8888);
	wl_shm_pool_destroy(pool);
	wl_buffer_add_listener(buffer, &buffer_events, NULL);
	surface = wl_compositor_create_surface(compositor);
	struct xdg_surface *xdg = xdg_wm_base_get_xdg_surface(wm, surface);
	xdg_surface_add_listener(xdg, &surface_events, NULL);
	struct xdg_toplevel *window = xdg_surface_get_toplevel(xdg);
	xdg_toplevel_set_title(window, "kw-damage-bench");
	wl_surface_commit(surface);
	while (wl_display_dispatch(display) >= 0) {}
	return 1;
}
