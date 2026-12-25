#!/usr/bin/env python3
"""Fullscreen display quality & solid-color test tool (GTK4 / Wayland).

Controls:
  - Tap screen (right/center) or Right / Space : Next pattern
  - Tap left 20% edge or Left / Backspace      : Previous pattern
  - Long-press (~0.8s) or Esc / Q              : Exit
  - Key H                                      : Toggle HUD hint
"""
import os

os.environ.setdefault("GSK_RENDERER", "cairo")

import gi
gi.require_version("Gtk", "4.0")
gi.require_version("Gdk", "4.0")
import cairo
from gi.repository import Gtk, Gdk, GLib

PATTERNS = [
    ("solid", "Red (#FF0000)", (1.0, 0.0, 0.0)),
    ("solid", "Green (#00FF00)", (0.0, 1.0, 0.0)),
    ("solid", "Blue (#0000FF)", (0.0, 0.0, 1.0)),
    ("solid", "White (#FFFFFF)", (1.0, 1.0, 1.0)),
    ("solid", "Black (#000000)", (0.0, 0.0, 0.0)),
    ("solid", "Gray 50% (#808080)", (0.5, 0.5, 0.5)),
    ("solid", "Gray 25% (#404040)", (0.25, 0.25, 0.25)),
    ("solid", "Gray 75% (#C0C0C0)", (0.75, 0.75, 0.75)),
    ("solid", "Yellow (#FFFF00)", (1.0, 1.0, 0.0)),
    ("solid", "Cyan (#00FFFF)", (0.0, 1.0, 1.0)),
    ("solid", "Magenta (#FF00FF)", (1.0, 0.0, 1.0)),
    ("gradients", "RGB + Gray Gradients (8-bit Banding)", None),
    ("bars", "Color Bars + 16-Step Grayscale", None),
    ("checker", "Checkerboard (Sharpness / Crosstalk)", None),
]


class ColorTestWindow(Gtk.ApplicationWindow):
    def __init__(self, app):
        super().__init__(application=app, title="7-inch Display Color Test")
        self.set_decorated(False)
        self.set_default_size(720, 1280)

        self.idx = 0
        self.show_hud = True
        self.hud_timer_id = 0

        self.area = Gtk.DrawingArea()
        self.area.set_hexpand(True)
        self.area.set_vexpand(True)
        self.area.set_draw_func(self.on_draw)

        # Tap: next / previous
        click = Gtk.GestureClick()
        click.set_button(0)
        click.connect("released", self.on_released)
        self.area.add_controller(click)

        # Long press (~0.8s): exit cleanly
        lp = Gtk.GestureLongPress()
        lp.set_delay_factor(1.5)
        lp.connect("pressed", self.on_long_press)
        self.area.add_controller(lp)

        key_ctrl = Gtk.EventControllerKey()
        key_ctrl.connect("key-pressed", self.on_key_pressed)
        self.add_controller(key_ctrl)

        self.set_child(self.area)
        self._flash_hud(2200)

    def _flash_hud(self, ms=1500):
        if self.hud_timer_id:
            GLib.source_remove(self.hud_timer_id)
            self.hud_timer_id = 0
        self.show_hud = True
        self.area.queue_draw()
        self.hud_timer_id = GLib.timeout_add(ms, self._hide_hud)

    def _hide_hud(self):
        self.hud_timer_id = 0
        self.show_hud = False
        self.area.queue_draw()
        return False

    def _step(self, delta):
        self.idx = (self.idx + delta) % len(PATTERNS)
        self._flash_hud(1500)

    def on_released(self, gesture, n_press, x, y):
        w = max(self.area.get_width(), 1)
        if x < w * 0.20:
            self._step(-1)
        else:
            self._step(1)

    def on_long_press(self, gesture, x, y):
        self.close()

    def on_key_pressed(self, ctrl, keyval, keycode, state):
        if keyval in (Gdk.KEY_Escape, Gdk.KEY_q, Gdk.KEY_Q):
            self.close()
            return True
        if keyval in (Gdk.KEY_Right, Gdk.KEY_Down, Gdk.KEY_space, Gdk.KEY_Return):
            self._step(1)
            return True
        if keyval in (Gdk.KEY_Left, Gdk.KEY_Up, Gdk.KEY_BackSpace):
            self._step(-1)
            return True
        if keyval in (Gdk.KEY_h, Gdk.KEY_H):
            if self.hud_timer_id:
                GLib.source_remove(self.hud_timer_id)
                self.hud_timer_id = 0
            self.show_hud = not self.show_hud
            self.area.queue_draw()
            return True
        return False

    def _draw_gradients(self, cr, w, h):
        strips = [
            (1.0, 0.0, 0.0),
            (0.0, 1.0, 0.0),
            (0.0, 0.0, 1.0),
            (1.0, 1.0, 1.0),
        ]
        sh = h / len(strips)
        for i, (r, g, b) in enumerate(strips):
            y0 = i * sh
            pat = cairo.LinearGradient(0, y0, w, y0)
            pat.add_color_stop_rgb(0.0, 0.0, 0.0, 0.0)
            pat.add_color_stop_rgb(1.0, r, g, b)
            cr.set_source(pat)
            cr.rectangle(0, y0, w, sh + 1)
            cr.fill()

    def _draw_bars(self, cr, w, h):
        # Top 65%: 8 standard color bars
        bars = [
            (1.0, 1.0, 1.0),
            (1.0, 1.0, 0.0),
            (0.0, 1.0, 1.0),
            (0.0, 1.0, 0.0),
            (1.0, 0.0, 1.0),
            (1.0, 0.0, 0.0),
            (0.0, 0.0, 1.0),
            (0.0, 0.0, 0.0),
        ]
        top_h = h * 0.65
        bw = w / len(bars)
        for i, (r, g, b) in enumerate(bars):
            cr.set_source_rgb(r, g, b)
            cr.rectangle(i * bw, 0, bw + 1, top_h + 1)
            cr.fill()

        # Bottom 35%: 16-step grayscale blocks (2 rows of 8)
        steps = 16
        cols = 8
        rows = 2
        gh = (h - top_h) / rows
        gw = w / cols
        for idx in range(steps):
            v = idx / (steps - 1)
            r = idx // cols
            c = idx % cols
            cr.set_source_rgb(v, v, v)
            cr.rectangle(c * gw, top_h + r * gh, gw + 1, gh + 1)
            cr.fill()

    def _draw_checker(self, cr, w, h):
        cell = 40
        cols = int(w // cell) + 2
        rows = int(h // cell) + 2
        for r in range(rows):
            for c in range(cols):
                v = 1.0 if (r + c) % 2 == 0 else 0.0
                cr.set_source_rgb(v, v, v)
                cr.rectangle(c * cell, r * cell, cell, cell)
                cr.fill()

    def on_draw(self, area, cr, w, h):
        kind, title, color = PATTERNS[self.idx]

        if kind == "solid":
            cr.set_source_rgb(*color)
            cr.rectangle(0, 0, w, h)
            cr.fill()
        elif kind == "gradients":
            self._draw_gradients(cr, w, h)
        elif kind == "bars":
            self._draw_bars(cr, w, h)
        elif kind == "checker":
            self._draw_checker(cr, w, h)

        if self.show_hud:
            pad = 24
            box_h = 56
            cr.set_source_rgba(0.0, 0.0, 0.0, 0.65)
            cr.rectangle(pad, 24, w - pad * 2, box_h)
            cr.fill()

            cr.set_source_rgb(1.0, 1.0, 1.0)
            cr.select_font_face("Sans", 0, 1)
            cr.set_font_size(15)
            cr.move_to(pad + 14, 48)
            cr.show_text(f"{self.idx + 1}/{len(PATTERNS)}  {title}")

            cr.set_font_size(12)
            cr.set_source_rgba(0.85, 0.90, 0.95, 0.9)
            cr.move_to(pad + 14, 68)
            cr.show_text("Tap: Next  |  Left edge: Prev  |  Long-press / Esc: Exit")


class ColorTestApp(Gtk.Application):
    def __init__(self):
        super().__init__(application_id="org.jd9365tx.ColorTest")

    def do_activate(self):
        win = ColorTestWindow(self)
        win.present()
        win.fullscreen()
        GLib.timeout_add(300, lambda: (win.fullscreen(), False)[1])


if __name__ == "__main__":
    app = ColorTestApp()
    app.run(None)
