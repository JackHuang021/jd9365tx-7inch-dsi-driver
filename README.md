# 7.0 寸 720×1280 2-Lane MIPI DSI 屏驱动（Orange Pi Zero 3W）

适用于 **Orange Pi Zero 3W（Allwinner A733 / `sun60iw2`）** 的 7.0 寸 `720×1280` 2-lane MIPI DSI 显示与 10 点电容触摸驱动，支持息屏触摸唤醒。

## 目录结构

| 文件 / 目录 | 说明 |
| --- | --- |
| `dsi-7inch-720x1280-overlay.dts` | Orange Pi Zero 3W 设备树 overlay（DSI1 2-lane、背光、720×1280 时序、触摸节点） |
| `jadard_touch/` | 适配 Linux 6.6 的 I2C 触摸驱动源码（支持 10 点触控与息屏触摸唤醒） |
| `Makefile` | 外部内核模块编译脚本（生成 `jadard_touch.ko`） |
| `install.sh` | 一键编译、安装、卸载脚本 |
| `tools/touch_test.py` | GTK4 / Wayland 10 点触控与画线轨迹测试工具 |
| `tools/color_test.py` | GTK4 / Wayland 全屏纯色 / 渐变 / 彩条 / 棋盘格显示测试工具 |

## 硬件引脚（Orange Pi Zero 3W）

| 功能 | 接口 / 引脚 |
| --- | --- |
| MIPI DSI | `DSI1`（2 lanes: `D0±`, `D1±`, `CLK±`） |
| 面板电源使能 | `PJ22` |
| LCD 复位 | `PJ23`（`LCM_RST`） |
| 背光 PWM | `PWM1_7`（`PJ25`） |
| 触摸 I2C | `TWI12`（`PK24` / `PK25`，7-bit 地址 `0x68`） |
| 触摸复位 | `PK22`（`TP_RST`） |
| 触摸中断 | `PK23`（`TP_INT`，下降沿触发） |

> 屏幕控制与触摸信号电平均为 **1.8V**，接屏前请确认供电与电平匹配。

## 安装与卸载

在板子上执行：

```bash
chmod +x install.sh
sudo ./install.sh
sudo reboot
```

卸载：

```bash
sudo ./install.sh --uninstall
sudo reboot
```

## 基本验证

```bash
# 1. 确认 DSI 显示与分辨率
cat /sys/class/drm/card0-DSI-1/status
cat /sys/class/drm/card0-DSI-1/modes

# 2. 确认触摸输入设备
cat /proc/bus/input/devices | grep -A4 jadard
```

## 测试工具

在板子桌面（GNOME Wayland）下运行：

```bash
# 10 点触控与轨迹测试
WAYLAND_DISPLAY=wayland-0 XDG_RUNTIME_DIR=/run/user/$(id -u) python3 tools/touch_test.py

# 全屏显示测试（点击右侧/中间切换下一项，点击左侧边缘切换上一项，长按或 Esc/Q 退出）
WAYLAND_DISPLAY=wayland-0 XDG_RUNTIME_DIR=/run/user/$(id -u) python3 tools/color_test.py
```

## 规格与功能说明

- **显示接口与分辨率**：`720×1280 @ 60 Hz`，2-lane MIPI DSI（RGB888 Burst Video）。
- **多点触控**：I2C 接口（7-bit 地址 `0x68`），支持 10 点触控（Linux MT Protocol B）。
- **息屏触摸唤醒**：默认开启；息屏后触摸屏幕可通过 `jadard-wakeup`（`KEY_WAKEUP`）唤醒显示。如需关闭或调整，可通过内核模块参数控制：

| 参数 | 默认值 | 说明 |
| --- | --- | --- |
| `gesture_wakeup` | `Y` | 息屏触摸唤醒总开关（`/sys/module/jadard_touch/parameters/gesture_wakeup`） |
