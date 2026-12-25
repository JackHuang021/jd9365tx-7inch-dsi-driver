#!/usr/bin/env python3
"""Fullscreen 10-point multi-touch & grid coverage tester (GTK4 / Wayland + evdev)."""
import fcntl
import glob
import math
import os
import struct

os.environ.setdefault("GSK_RENDERER", "cairo")

import gi
gi.require_version("Gtk", "4.0")
gi.require_version("Gdk", "4.0")
from gi.repository import Gtk, Gdk, GLib

CELL_PX = 40

# Linux input_event (64-bit: llHHi = 24 bytes)
EVENT_FMT = "llHHi"
EVENT_SIZE = struct.calcsize(EVENT_FMT)
EV_SYN = 0x00
EV_ABS = 0x03
SYN_REPORT = 0x00
ABS_MT_SLOT = 0x2F
ABS_MT_POSITION_X = 0x35
ABS_MT_POSITION_Y = 0x36
ABS_MT_TRACKING_ID = 0x39

COLORS = [
    (0.15, 0.90, 1.00),  # cyan
    (1.00, 0.85, 0.15),  # yellow
    (1.00, 0.30, 0.85),  # magenta
    (1.00, 0.50, 0.15),  # orange
    (0.40, 1.00, 0.35),  # lime
    (0.65, 0.50, 1.00),  # violet
    (1.00, 0.35, 0.35),  # red
    (0.25, 1.00, 0.75),  # mint
    (1.00, 0.70, 0.80),  # pink
    (0.60, 0.85, 1.00),  # sky
]


def find_touch_evdev():
    """Find jadard-touchscreen (or first multitouch evdev) and its ABS ranges."""
    EVIOCGNAME = 0x80FF4506
    EVIOCGABS = lambda axis: 0x80184540 + axis
    candidates = []
    for path in sorted(glob.glob("/dev/input/event*")):
        try:
            fd = os.open(path, os.O_RDONLY | os.O_NONBLOCK)
        except OSError:
            continue
        try:
            name = fcntl.ioctl(fd, EVIOCGNAME, bytes(256)).split(b"\x00", 1)[0].decode(errors="replace")
            buf_x = fcntl.ioctl(fd, EVIOCGABS(ABS_MT_POSITION_X), bytes(24))
            buf_y = fcntl.ioctl(fd, EVIOCGABS(ABS_MT_POSITION_Y), bytes(24))
            _, min_x, max_x, *_ = struct.unpack("6i", buf_x)
            _, min_y, max_y, *_ = struct.unpack("6i", buf_y)
            if max_x > min_x and max_y > min_y:
                prio = 0 if "jadard" in name.lower() else 1
                candidates.append((prio, path, name, min_x, max_x, min_y, max_y))
        except OSError:
            pass
        finally:
            os.close(fd)
    if not candidates:
        return None
    candidates.sort(key=lambda item: item[0])
    _, path, name, min_x, max_x, min_y, max_y = candidates[0]
    return (path, name, min_x, max_x, min_y, max_y)


class TouchTestWindow(Gtk.ApplicationWindow):
    def __init__(self, app):
        super().__init__(application=app, title="7-inch Multi-Touch Test")
        self.set_decorated(False)
        self.set_default_size(720, 1280)

        self.grid_cols = 12
        self.grid_rows = 20
        self.cells = [[False] * self.grid_cols for _ in range(self.grid_rows)]
        self.active = {}      # key -> (x, y, color_idx, trail_list)
        self.trails = []      # list of (color_idx, [(x, y), ...])
        self.next_color = 0

        self.min_x = None
        self.max_x = None
        self.min_y = None
        self.max_y = None
        self.last_xy = None
        self.max_fingers = 0
        self.event_count = 0

        self.area = Gtk.DrawingArea()
        self.area.set_hexpand(True)
        self.area.set_vexpand(True)
        self.area.set_draw_func(self.on_draw)

        # Mouse fallback (or single-touch fallback when evdev is unavailable)
        drag = Gtk.GestureDrag()
        drag.set_button(0)
        drag.connect("drag-begin", self.on_drag_begin)
        drag.connect("drag-update", self.on_drag_update)
        drag.connect("drag-end", self.on_drag_end)
        self.area.add_controller(drag)
        self.drag_start = (0.0, 0.0)

        key_ctrl = Gtk.EventControllerKey()
        key_ctrl.connect("key-pressed", self.on_key_pressed)
        self.add_controller(key_ctrl)

        self.set_child(self.area)

        self.btn_clear = (120, 108, 110, 44)
        self.btn_exit = (250, 108, 110, 44)

        # Direct evdev 10-point multi-touch reader (mapped to actual GTK logical w x h)
        self.evdev_fd = None
        self.evdev_info = None
        self.evdev_slot = 0
        self.evdev_slots = {}
        self._init_evdev()
        self.connect("close-request", self._on_close)

    def _init_evdev(self):
        info = find_touch_evdev()
        if not info:
            return
        try:
            self.evdev_fd = os.open(info[0], os.O_RDONLY | os.O_NONBLOCK)
            self.evdev_info = info
            GLib.io_add_watch(self.evdev_fd, GLib.IO_IN, self._on_evdev_readable)
        except OSError:
            self.evdev_fd = None

    def _on_close(self, *_):
        if self.evdev_fd is not None:
            try:
                os.close(self.evdev_fd)
            except OSError:
                pass
            self.evdev_fd = None
        return False

    def _sync_layout(self, w, h):
        cols = max(int(round(w / CELL_PX)), 4)
        rows = max(int(round(h / CELL_PX)), 4)
        if cols != self.grid_cols or rows != self.grid_rows:
            self.grid_cols = cols
            self.grid_rows = rows
            self.cells = [[False] * cols for _ in range(rows)]
        bw = min(120, max(90, int(w * 0.22)))
        bh = 44
        gap = 20
        cx = w / 2.0
        self.btn_clear = (int(cx - bw - gap / 2), 108, bw, bh)
        self.btn_exit = (int(cx + gap / 2), 108, bw, bh)

    def _in_rect(self, x, y, r):
        rx, ry, rw, rh = r
        return rx <= x <= rx + rw and ry <= y <= ry + rh

    def _clear(self):
        self.cells = [[False] * self.grid_cols for _ in range(self.grid_rows)]
        self.trails.clear()
        self.active.clear()
        self.min_x = self.max_x = self.min_y = self.max_y = None
        self.last_xy = None
        self.max_fingers = 0
        self.event_count = 0
        self.area.queue_draw()

    def _record_point(self, key, x, y, is_begin, raw_xy=None):
        w = max(self.area.get_width(), 1)
        h = max(self.area.get_height(), 1)
        self._sync_layout(w, h)

        rx, ry = raw_xy if raw_xy is not None else (int(round(x)), int(round(y)))
        self.last_xy = (rx, ry)
        self.event_count += 1

        self.min_x = rx if self.min_x is None else min(self.min_x, rx)
        self.max_x = rx if self.max_x is None else max(self.max_x, rx)
        self.min_y = ry if self.min_y is None else min(self.min_y, ry)
        self.max_y = ry if self.max_y is None else max(self.max_y, ry)

        col = min(max(int(x * self.grid_cols / w), 0), self.grid_cols - 1)
        row = min(max(int(y * self.grid_rows / h), 0), self.grid_rows - 1)
        self.cells[row][col] = True

        if is_begin or key not in self.active:
            cidx = self.next_color % len(COLORS)
            self.next_color += 1
            trail = [(x, y)]
            self.trails.append((cidx, trail))
            if len(self.trails) > 400:
                self.trails.pop(0)
            self.active[key] = (x, y, cidx, trail)
        else:
            _, _, cidx, trail = self.active[key]
            if not trail or math.hypot(x - trail[-1][0], y - trail[-1][1]) >= 1.5:
                trail.append((x, y))
            self.active[key] = (x, y, cidx, trail)

        if len(self.active) > self.max_fingers:
            self.max_fingers = len(self.active)

    def _end_point(self, key):
        if key in self.active:
            del self.active[key]

    def _on_evdev_readable(self, fd, condition):
        if self.evdev_fd is None:
            return False
        _, _, min_x, max_x, min_y, max_y = self.evdev_info
        # Use actual GTK logical widget size (automatically matches GNOME DPI scaling)
        w = max(self.area.get_width(), 1)
        h = max(self.area.get_height(), 1)
        span_x = max(max_x - min_x, 1)
        span_y = max(max_y - min_y, 1)
        need_draw = False

        while True:
            try:
                data = os.read(fd, EVENT_SIZE * 64)
            except BlockingIOError:
                break
            except OSError:
                return False
            if not data:
                break
            for off in range(0, len(data) - (len(data) % EVENT_SIZE), EVENT_SIZE):
                _, _, etype, code, value = struct.unpack_from(EVENT_FMT, data, off)
                if etype == EV_ABS:
                    if code == ABS_MT_SLOT:
                        self.evdev_slot = value
                    else:
                        st = self.evdev_slots.setdefault(
                            self.evdev_slot, {"id": -1, "x": 0, "y": 0, "new": False, "dirty": False}
                        )
                        if code == ABS_MT_TRACKING_ID:
                            if value >= 0:
                                st["id"] = value
                                st["new"] = True
                                st["dirty"] = True
                            else:
                                st["id"] = -1
                                st["dirty"] = True
                        elif code == ABS_MT_POSITION_X:
                            st["x"] = value
                            st["dirty"] = True
                        elif code == ABS_MT_POSITION_Y:
                            st["y"] = value
                            st["dirty"] = True
                elif etype == EV_SYN and code == SYN_REPORT:
                    for slot, st in list(self.evdev_slots.items()):
                        if not st["dirty"]:
                            continue
                        st["dirty"] = False
                        key = ("mt", slot)
                        if st["id"] < 0:
                            self._end_point(key)
                            need_draw = True
                        else:
                            sx = (st["x"] - min_x) * (w - 1) / span_x
                            sy = (st["y"] - min_y) * (h - 1) / span_y
                            is_new = st["new"]
                            st["new"] = False
                            if is_new:
                                if self._in_rect(sx, sy, self.btn_clear):
                                    self._clear()
                                    return True
                                if self._in_rect(sx, sy, self.btn_exit):
                                    self.close()
                                    return False
                            self._record_point(key, sx, sy, is_new, raw_xy=(st["x"], st["y"]))
                            need_draw = True

        if need_draw:
            self.area.queue_draw()
        return True

    def on_drag_begin(self, gesture, x, y):
        if self.evdev_fd is not None and gesture.get_current_sequence() is not None:
            return
        self.drag_start = (x, y)
        if self._in_rect(x, y, self.btn_clear):
            self._clear()
            return
        if self._in_rect(x, y, self.btn_exit):
            self.close()
            return
        self._record_point(("mouse", 0), x, y, True)
        self.area.queue_draw()

    def on_drag_update(self, gesture, dx, dy):
        if self.evdev_fd is not None and gesture.get_current_sequence() is not None:
            return
        x = self.drag_start[0] + dx
        y = self.drag_start[1] + dy
        self._record_point(("mouse", 0), x, y, False)
        self.area.queue_draw()

    def on_drag_end(self, gesture, dx, dy):
        if self.evdev_fd is not None and gesture.get_current_sequence() is not None:
            return
        self._end_point(("mouse", 0))
        self.area.queue_draw()

    def on_key_pressed(self, ctrl, keyval, keycode, state):
        if keyval in (Gdk.KEY_Escape, Gdk.KEY_q, Gdk.KEY_Q):
            self.close()
            return True
        if keyval in (Gdk.KEY_c, Gdk.KEY_C, Gdk.KEY_space):
            self._clear()
            return True
        return False

    def on_draw(self, area, cr, w, h):
        self._sync_layout(w, h)

        # Background
        cr.set_source_rgb(0.08, 0.09, 0.11)
        cr.rectangle(0, 0, w, h)
        cr.fill()

        cw = w / self.grid_cols
        ch = h / self.grid_rows

        # Covered cells
        covered = 0
        for r in range(self.grid_rows):
            for c in range(self.grid_cols):
                if self.cells[r][c]:
                    covered += 1
                    cr.set_source_rgba(0.18, 0.78, 0.38, 0.38)
                    cr.rectangle(c * cw + 1, r * ch + 1, cw - 2, ch - 2)
                    cr.fill()

        # Grid lines
        cr.set_source_rgba(1, 1, 1, 0.14)
        cr.set_line_width(1.0)
        for c in range(self.grid_cols + 1):
            x = c * cw
            cr.move_to(x, 0)
            cr.line_to(x, h)
        for r in range(self.grid_rows + 1):
            y = r * ch
            cr.move_to(0, y)
            cr.line_to(w, y)
        cr.stroke()

        # Edge highlight frame
        cr.set_source_rgba(0.4, 0.7, 1.0, 0.5)
        cr.set_line_width(2.0)
        cr.rectangle(1, 1, w - 2, h - 2)
        cr.stroke()

        # Trails
        cr.set_line_width(3.0)
        cr.set_line_cap(1)
        cr.set_line_join(1)
        for cidx, pts in self.trails:
            if len(pts) < 2:
                continue
            r, g, b = COLORS[cidx]
            cr.set_source_rgba(r, g, b, 0.9)
            cr.move_to(pts[0][0], pts[0][1])
            for px, py in pts[1:]:
                cr.line_to(px, py)
            cr.stroke()

        # Active fingers crosshairs & circles
        for key, (x, y, cidx, _) in self.active.items():
            r, g, b = COLORS[cidx]
            cr.set_source_rgba(r, g, b, 0.5)
            cr.set_line_width(1.0)
            cr.move_to(0, y)
            cr.line_to(w, y)
            cr.move_to(x, 0)
            cr.line_to(x, h)
            cr.stroke()

            cr.set_source_rgba(r, g, b, 1.0)
            cr.set_line_width(2.5)
            cr.arc(x, y, 22, 0, 2 * math.pi)
            cr.stroke()

            label = f"S{key[1]}" if key[0] == "mt" else "M"
            cr.set_font_size(14)
            cr.move_to(min(x + 26, w - 40), max(y - 8, 20))
            cr.show_text(label)

        # HUD panel
        pad = 24
        cr.set_source_rgba(0.0, 0.0, 0.0, 0.70)
        cr.rectangle(pad, 24, w - pad * 2, 74)
        cr.fill()

        cr.set_source_rgb(1, 1, 1)
        cr.select_font_face("Sans", 0, 1)
        cr.set_font_size(14)
        total = self.grid_cols * self.grid_rows
        pct = int(round(covered * 100 / total))
        xy_str = f"({self.last_xy[0]}, {self.last_xy[1]})" if self.last_xy else "(-, -)"
        cr.move_to(pad + 12, 46)
        cr.show_text(f"Raw:{xy_str}  Fingers:{len(self.active)} (max {self.max_fingers})  Grid:{pct}%")

        rng_x = f"{self.min_x}..{self.max_x}" if self.min_x is not None else "-"
        rng_y = f"{self.min_y}..{self.max_y}" if self.min_y is not None else "-"
        cr.set_font_size(13)
        cr.move_to(pad + 12, 68)
        cr.show_text(f"Win:{w}x{h}  X:[{rng_x}]  Y:[{rng_y}]  Ev:{self.event_count}")

        cr.set_font_size(11)
        cr.set_source_rgba(0.8, 0.85, 0.9, 0.85)
        cr.move_to(pad + 12, 88)
        src_str = f"10-pt Multi-Touch ({self.evdev_info[0]})" if self.evdev_info else "Single-Touch (GTK)"
        cr.show_text(f"{src_str}  |  Esc/Q: Exit, C/Space: Clear")

        # Buttons: CLEAR / EXIT
        for rect, label, col in (
            (self.btn_clear, "CLEAR", (0.20, 0.45, 0.75)),
            (self.btn_exit, "EXIT", (0.75, 0.25, 0.25)),
        ):
            rx, ry, rw, rh = rect
            cr.set_source_rgba(col[0], col[1], col[2], 0.88)
            cr.rectangle(rx, ry, rw, rh)
            cr.fill()
            cr.set_source_rgb(1, 1, 1)
            cr.set_font_size(15)
            ext = cr.text_extents(label)
            cr.move_to(rx + (rw - ext.width) / 2, ry + (rh + ext.height) / 2)
            cr.show_text(label)


class TouchTestApp(Gtk.Application):
    def __init__(self):
        super().__init__(application_id="org.jd9365tx.TouchTest")

    def do_activate(self):
        win = TouchTestWindow(self)
        win.present()
        win.fullscreen()
        GLib.timeout_add(300, lambda: (win.fullscreen(), False)[1])


if __name__ == "__main__":
    app = TouchTestApp()
    app.run(None)
