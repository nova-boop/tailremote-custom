# Linux 自启动与 XFCE 键盘说明

## 让 TailRemote 开机后自动启动

Linux 的 `tailremote up --autostart` 会保存当前 `up` 命令参数，并创建、启用和立即重启当前用户的 systemd 服务。配置文件默认位于：

```text
~/.config/tailremote/autostart.json
```

生成的用户服务名是 `tailremote-autostart.service`。首次配置时运行完整启动命令并追加 `--autostart`，例如：

```bash
tailremote up --direct --port 7444 --no-serve --token '替换为自己的令牌' \
  --udp-port-range 40000-40019 --webrtc-address 192.168.9.50 --autostart
```

成功后无需再手动执行 `systemctl --user restart`。检查运行状态和日志：

```bash
systemctl --user status tailremote-autostart.service
journalctl --user -u tailremote-autostart.service -n 50 --no-pager
```

### 服务器重启后不登录也启动

用户级 systemd 服务默认可能要等该用户登录才会启动。对无桌面登录的服务器，启用 linger：

```bash
sudo loginctl enable-linger "$USER"
loginctl show-user "$USER" -p Linger
```

输出 `Linger=yes` 后，systemd 会在开机时启动该用户的服务管理器，无需先登录。`--autostart` 不会自动启用 linger。

### X11 / XFCE 注意事项

linger 让用户级服务在登录前启动，但 XFCE X11 桌面通常要等图形会话启动后才有 `DISPLAY` 和 `XAUTHORITY`。若启动失败，可登录 XFCE 后查看日志并重启：

```bash
systemctl --user restart tailremote-autostart.service
journalctl --user -u tailremote-autostart.service -n 50 --no-pager
```

无图形会话的 Ubuntu Server 与 XFCE X11 是不同场景。linger 不会创建 X11 桌面；服务器需要使用受支持的 headless / 虚拟显示方案。

### 重启后没有用户登录

目前 Linux X11 主机需要用户图形会话运行后才能捕获桌面。若重启后没有用户登录，可为专用账号启用桌面自动登录，然后在该图形会话中使用 `tailremote up ... --autostart`。

## XFCE 下 Super、Alt 和方向键映射

X11 输入按当前 X 键位图解析方向键和修饰键。Super 会优先匹配 `Super_L` / `Super_R`，键位图没有这些符号时回退到 `Meta_L` / `Meta_R`。按键通过 XTest 注入，使 XFCE 窗口管理器能处理 Super 或 Alt 组合快捷键，例如工作区切换。

更新后如果某个组合仍不生效，先在 XFCE 主机本地查看 X11 实际报告的按键：

```bash
xev -event keyboard
```

在弹出的窗口中依次按 Super、Alt、方向键，确认每个按键都报告了 `KeyPress` 和对应 keysym。还需检查 XFCE「设置 → 窗口管理器 → 键盘」中的快捷键是否绑定到预期组合；窗口管理器会优先处理它自己的全局快捷键。

## 停止或取消自启动

立即停止服务但保留自启动配置：

```bash
systemctl --user stop tailremote-autostart.service
```

取消自启动：

```bash
systemctl --user disable --now tailremote-autostart.service
```

包安装时附带的服务可能名为 `tailremote-host.service`，它与 `tailremote up --autostart` 生成的 `tailremote-autostart.service` 是两个不同单元。用以下命令确认本机实际安装的单元：

```bash
systemctl --user list-unit-files | grep -i tailremote
```
