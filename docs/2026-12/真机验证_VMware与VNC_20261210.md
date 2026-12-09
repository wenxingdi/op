# 真机验证：VMware 绑定 / VNC 绑定 / 地址发现 / 免字库找字（2026-12-10）

> 目的：第七十二批的 8 组新能力此前只在自建 RFB 服务端、本机桌面与单元测试上验证；
> 本轮在一台**真实 VMware 客户机（内部开 VNC 服务）**上做端到端复核，顺便暴露并修掉了
> 两处只有真机才会犯的缺陷。
> 环境：Windows 10 1909 宿主，VMware Workstation 客户机 `WIN10LTSB`（1366x768），
> VNC 监听 `127.0.0.1:5900`。

## 1. 环境实测值

| 项 | 值 |
|---|---|
| 客户机 VM 名 / vmx | `WIN10LTSB` / `D:\VmSystem\WIN10LTSB\WIN10LTSB.vmx` |
| `vmware-vmx.exe` pid | 21816 |
| VNC 端点 | `127.0.0.1:5900`（端口表枚举得到） |
| VMUIFrame 窗口 | hwnd **23204488**，915x626，标题 `WIN10LTSB - VMware Workstation`，**归属 `vmware.exe` pid 29864** |

## 2. 真机暴露并已修复的两个缺陷

### 2.1 EnumVm 的 hwnd 永远是 0（pid 配对在真机上必然失败）

原实现把 VMUIFrame 按 pid 与 `vmware-vmx.exe` 配对。真机上 **VMUIFrame 属于 `vmware.exe`**，
客户机画面属于 `vmware-vmx.exe`，两个 pid 天然不同 → `hwnd` 字段恒为 0。而下游
`bind_window(hwnd,"vmware",...)` 恰恰要 hwnd，等于 VMware 绑定拿不到官方给的入口。

修复（`libop/net/VncAddr.cpp`）：

1. 主配对规则改为**标题配对**：窗口标题形如 `<VM 名> - VMware Workstation`，取最后一个
   `" - "` 之前的部分与 VM 名比对（`rfind`，兼容 VM 名自身含 `" - "`）。
2. 标题配不上时**兜底**：若本机只开着一个 VMUIFrame，直接采用（多开时不猜）。
3. 规则抽成纯函数 `op::net::VmFrameTitleToName()`，加单元测试
   `VncAddrTest.FrameTitleToNameStripsWorkstationSuffix`（4 断言，含名字自带 `" - "` 的用例）。

修复后真机输出：

```json
[{"hwnd":23204488,"pid":21816,"name":"WIN10LTSB",
  "vncAddr":"127.0.0.1:5900","captureName":"WIN10LTSB","vmId":0}]
```

`hwnd` 与 `vncAddr` 从空值变成真值。

### 2.2 只写了 `RemoteDisplay.vnc.enabled=TRUE` 时找不到端口

原实现只在 `.vmx` 里显式出现 `RemoteDisplay.vnc.port` 时返回地址；VMware 的默认端口是 5900，
配了 `enabled=TRUE` 却没写端口时，旧代码返回空串。已改为回落到默认 **5900**。

## 3. 端到端实测（脚本见 `workbench/` 临时记录，截图见 `workbench/tmp/`）

| 能力 | 结果 |
|---|---|
| VNC 绑定 | `bind_window(0,"vnc://127.0.0.1:5900","vnc","vnc",0)` → **True**，绑定 76ms |
| VNC 抓图 | `capture(0,0,1366,768)` 371ms → `workbench/tmp/vnc_bind.bmp` |
| VMware 绑定 | `bind_window(23204488,"vmware","vmware","vmware",0)` → **True**，client 1368x902 |
| VMware 抓图 | 41ms → `vmware_real_shot.bmp` |
| 两条通道互证 | 同区像素 **0.00% 差异**（分辨率 1366x768，即客户机真实桌面） |
| 静态稳定性 | VNC 静置两帧 0.00% |
| 键盘注入 | `Win+R` → 运行对话框弹出，像素差 **9.78%** |
| 鼠标注入 | 点击任务栏开始按钮 → 开始菜单展开，像素差 **20.9%**（`ESC` 后回落到 3.32%） |
| 免字库找字 | 客户机记事本输入 `OPTest123`，`find_str_with_font(...,"Consolas",12/14/16/18/20,...)` 全部命中（x≈781, y≈147） |
| 区域取色 | `get_ave_rgb` / `get_ave_hsv` / `get_cursor_spot` 正常返回 |
| 地址发现 | `vnc_find_addr` 命中 `127.0.0.1:5900`（端口表 + .vmx 配置两条路都验证过） |

## 4. 环境限制（诚实记录，非代码问题）

- **dx 通道在本机不可用**：`bind_window(0,"dx","dx","dx",0)` 抛 `OpBindWindow failed`
  （安全软件按映像路径拦截，与既有环境结论一致）。因此 `SetFakeActive`（假激活只在 dx 注入下
  有意义）与 `dx.inject=winhook` **本轮无法真机验证**，仍以仿真/单元测试结论为准。
- `EnumVmNeverFailsAndReportsJson` 会 SKIP：新编译的未签名 `op_test.exe` 在 DSH 沙箱里读不到
  `vmware-vmx.exe`（沙箱按进程过滤），而 Python（官方签名解释器）能读到——同一份代码两种结果，
  属测试载体环境项。

## 5. 回归与产物

- 全量回归（TEMP 指到 `workbench/tmp`）：见 `docs/CHANGELOG.md` 第七十二批记录。
- 构建 `op_x64` / `op_c_api_x64` / `op_test` 三目标 `exit 0`；改完 DLL 已用
  `D:\AutoPro\OPTool\sync_op_dll.py` 同步 `bin/x64/` 与 `bindings/python/op/bin/x64/`
  （Python 绑定只认后者，漏同步会表现为"修复没生效"）。
