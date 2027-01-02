# 基于 ESP32-S3 的智能键盘（附 Android 配置 App）

### 简介
ESP32 系列芯片是乐鑫科技（[Espressif Inc.](https://www.espressif.com)）生产的热门 IoT 芯片。这些芯片集成了 WiFi、蓝牙、USB、UART 等易用接口，非常适合用于制作键盘。本项目灵感来源于 [MK32](https://github.com/Galzai/MK32) 和 [qmk_firmware](https://github.com/qmk/qmk_firmware)，最初从 MK32 分支而来，后移植了 QMK 的 `tmk_core` 与 `quantum` 组件，并对许多部分进行了重写。

键盘采用 60 键设计，以 ESP32-S3 模块为核心，内置 LCD 屏幕、RGB LED，并配有 Android App，可动态配置键位映射和宏。

![img](https://paul356.github.io/images/keyboard_outlook.jpg)

欢迎提交合并请求。如有建议或功能需求，请开 Issue 反馈。

### 功能特性

#### 硬件
- 60 键布局，支持 3 层映射，覆盖全部 104 个标准按键；完整 NKRO 支持
- Kailh Box 轴体与 SDA 风格键帽
- LCD 屏幕，用于显示键盘状态及访问设置
- ESP32-S3 模块，支持 BLE、WiFi 与 USB 连接
- RGB LED 灯效；支持 3.7 V NTC 电池接口

#### 软件
- Android App，可按层查看并动态修改键位映射
- Android App 宏编辑器：支持定义最多 32 个宏，支持特殊按键转义语法
- BLE 多设备支持，可快速切换输入目标；包含面向 iOS/iPadOS 的 HOGP 单服务/加密 HID 兼容性修复（尚待真机验证，见下方）
- BLE 功耗策略：USB 供电时保持 BLE 启用；电池供电长空闲（30 秒）时即使存在活动连接也会反初始化 BLE 以省电（活动连接会按预期断开），活动/唤醒后重新初始化 BLE 并恢复可连接广播；非预期断开/认证失败通过有界指数退避的事件驱动广播状态机/序列器恢复（250 ms 起步、倍增至 30 s，达到重试上限后继续每 30 s 重试；重试与延迟动作使用独立定时器并采用单调令牌）；BLE 仅在启动时（从未初始化）或经状态确认的完整销毁后才允许浅睡；成功初始化/重新初始化后必须再次完整销毁，失败的初始化/销毁清理会保留重试状态并在清理完成前阻止浅睡
- 通过 WiFi 与 Web 界面进行 OTA 固件更新
- 内置 Web 服务器，用于键盘状态查看与键位管理
- 功能键：`info`、`intro`、`hotspot`、`toggle_nkro`、`clear_bonds`、`toggle_broadcast`、`input_password`
- USB 与 BLE 鼠标模拟：带加速的光标移动、左键/右键点击
- USB 复合 HID 增加第三个 FIDO/CTAPHID 接口（64 字节中断 IN/OUT 端点，支持 CTAPHID `INIT`/`PING`/`MSG`/`CBOR`/`CANCEL`/`ERROR`/`KEEPALIVE` 传输），提供**第一阶段 U2F/CTAP1**（OpenSSH `ecdsa-sk`）与**第二阶段最小 CTAP2**（`authenticatorGetInfo`/`authenticatorMakeCredential`/`authenticatorGetAssertion`/`authenticatorReset`、用于协议 v1 的最小 `authenticatorClientPIN` `getKeyAgreement`、非驻留 ES256 + EdDSA 凭据、`none` 证明格式、`hmac-secret` 扩展，支持 OpenSSH `ed25519-sk`/`ecdsa-sk`）；本机生成 U2F 证明证书、NVS 持久化、物理确认提示、Security Key 菜单重置/启用/禁用；**原型安全模型，见下文；无 PIN/UV 输入、PIN token、锁定状态、驻留密钥、凭据管理、生物识别、largeBlobs、config、selection 或 BLE FIDO**
- 安全的本机密码管理器：本地密码保护，密码加密存储于 NVS，名称作为明文元数据保存，并在认证后输入到当前活动的 USB/BLE 报告目标
- 开源固件，支持深度自定义

### LCD 界面

键盘右上角配有 LCD 屏幕，默认显示**输入信息界面**（按键次数、大写锁定、WiFi/BLE 状态、电量）。旋转旋钮可进入设置菜单：

```
├── 输入信息
│   ├── 输入信息界面（默认）
│   └── 重置按键计数器
├── 蓝牙设置
│   ├── 启用 / 禁用蓝牙
│   ├── 蓝牙配对界面
│   └── 切换输入目标
├── WiFi 设置
│   ├── 启用 / 禁用 WiFi
│   └── WiFi 配置
├── LED 设置
│   ├── 启用 / 禁用 LED
│   └── LED 模式选择
├── 密码管理
│   ├── 添加密码
│   ├── 输入密码
│   └── 删除密码
└── 安全密钥（Security Key）
    ├── 状态
    ├── 启用 / 禁用
    └── 重置凭据
```

**安全密钥（Security Key）** 菜单已接入 U2F/CTAP1 + 最小 CTAP2 服务：状态界面显示持久化的启用状态、存储状态、签名计数器与密钥模式（非驻留；CTAP2 开启），启用/禁用会持久化该策略，重置凭据只擦除 `fido` NVS 命名空间并重新生成主密钥与证明身份（旧 SSH 密钥/CTAP2 凭据随即失效）。后端或 NVS 不可用时，状态界面会显示 `State: Unsupported` / `Backend: Unavailable`，不会伪造成功结果。**PIN 设置（PIN Settings）** 仍隐藏，因为未实现 PIN/UV 输入、PIN token 与重试/锁定状态（CTAP2 仅为 `hmac-secret` 暴露无状态的 `getKeyAgreement` 子命令）。SSH Register/SSH Login 与 CTAP2 `Security Key`/`Reset Key?` 确认提示会显示操作名称、由 SHA-256(application) 前 8 字节生成的 `App` 前缀、Enter/Esc 操作提示以及 30 秒超时；主机 CANCEL/重置/挂起会关闭提示且不签名。重置凭据需要显式按 Enter 确认，并有 10 秒超时。确认提示结束后，结果提示横幅会被下一个非超时菜单事件关闭并消耗该事件（键盘模式下的正常输入不受影响）；超时事件仍会继续透传。

旋转旋钮（左/右）可在菜单项之间移动，按 **Enter** 确认选择，按 **Esc** 返回上级。菜单激活期间键盘会捕获所有按键输入；多次按 **Esc** 或等待 5 秒可返回输入信息界面。

### Android App

Android App 通过 BLE 连接键盘（启动 App 前，需在 Android 蓝牙设置中将键盘设为**已配对但未连接**状态）。

- **键位映射标签页** — 显示所有层。长按 **同步** 扫描键盘；短按 **同步** 拉取或推送键位映射。**+** 按钮用于保存/恢复键位映射快照。点击某个按键可打开键码编辑对话框。
- **宏标签页** — 定义最多 32 个宏。宏为纯文本，支持转义序列（详见下方 [键码类型 / MA](#键码类型)）。

### 键码类型

| 类型 | 说明 |
|------|------|
| **BS** | 基础键码 — 标准 104 键中的任意键码 |
| **MD** | 修饰键 + 基础键组合（如 Shift+A） |
| **LT** | 层触发：长按激活某层，短按发送基础键码 |
| **TO** | 永久激活某层 |
| **MO** | 按住时临时激活某层（Super/Fn 键的默认行为） |
| **DF** | 设置默认（始终激活的）层 |
| **TG** | 切换某层的开关状态 |
| **MT** | 修饰键触发：长按为修饰键（Ctrl/Shift/Alt/GUI），短按为基础键码 |
| **MA** | 宏键 — 触发 32 个用户自定义宏之一 |
| **FT** | 功能键 — 触发键盘内置功能 |

#### 宏转义语法

宏支持特殊字符输入，可通过转义语法在宏中插入 ALT、SHIFT、CTRL、ENTER、ESC 等特殊按键。

| 序列 | 含义 |
|------|------|
| `\d` | Delete 键 |
| `\b` | Backspace 键 |
| `\t` | Tab 键 |
| `\e` | Esc 键 |
| `\)` | 修饰符组内的字面 `)` |
| `\lshift(...)` | 按住左 Shift 并发送 `...` |
| `\rshift(...)` | 按住右 Shift 并发送 `...` |
| `\lctrl(...)` | 按住左 Ctrl 并发送 `...` |
| `\rctrl(...)` | 按住右 Ctrl 并发送 `...` |
| `\lalt(...)` | 按住左 Alt 并发送 `...` |
| `\ralt(...)` | 按住右 Alt 并发送 `...` |
| `\lgui(...)` | 按住左 GUI 并发送 `...` |
| `\rgui(...)` | 按住右 GUI 并发送 `...` |

序列可以嵌套，例如 `\lctrl(\lalt(\d))` 表示 Ctrl+Alt+Delete。

### 密码管理器

**密码（Passwords）** 菜单在键盘本机加密保存网站密码，并在本地认证通过后将其发送到当前主机。名称是明文非机密元数据（类似 `gopass list`），无需本地密码即可在列表中查看；密码保持加密且永不显示。只有在显式解锁并选择记录后才会向主机发送内容。记录仅按明文名称选择，不存在数字记录标识符。

#### 菜单流程
- **Add Password** — 所有密码界面沿用相同图形菜单风格，适配 284x76 窄条（紧凑 15 px 标题栏，右侧显示上下文状态/页码；内容行卡片与内嵌输入框；真实掩码输入框/复选框及紧凑 Generate/Manual 分段选择控件，带焦点高亮），不再是纯文本拼接。不再保留常驻底部提示行；错误/锁定/状态只在需要时显示。锁定生效期间标题栏只显示 `Locked Ns`（绝不与错误文本拼接）。所有单字段本地密码提示（Add/Delete 解锁及 Input/Picker 本地提示）都在字段下方用独立 14 px 内联行显示当前错误（不会在标题栏重复；无锁定时标题栏为空），因此锁定期间和解除后错误都保持可见；没有内联行的界面在锁定解除后于标题栏重新显示该错误。进入 Add Password 先显示紧凑表单（`Name`、Generate/Manual 分段选择、四个字符集复选框或掩码 `Password` 字段、`Length`），不会立刻提示本地密码。认证延迟到 Enter 提交：保险库未初始化时显示本地密码设置（`Local password` 与 `Confirm password` 两个掩码字段；Tab/Up/Down/Left/Right 切换字段，Enter 校验 8–64 个不含空格的可打印 ASCII 字符并内联显示 `Match`/`Mismatch`/`Passwords do not match`，匹配后创建保险库并立即完成待定的 Add）；已初始化但本次访问未解锁时显示掩码 `Local password` 字段。Enter 提交本地密码；按 Esc 取消认证会回到表单并保留非敏感选项，同时清除认证输入（Manual 字段保持掩码）。若本次 Password 菜单访问已解锁，Enter 直接写入不再提示。
  - 表单使用真实 `lv_textarea` 输入框、复选/未复选复选框控件和紧凑 Generate/Manual 分段选择控件；标签单元与内嵌输入框为两个独立区块，焦点显示在控件本身。Enter 提交整个表单，Escape 丢弃未保存编辑并返回 Passwords。
  - 名称规则：去除首尾空格后为 1–15 个可打印 ASCII 字节（允许内部空格）；`meta` 保留；唯一性按去空格后 ASCII 大小写不敏感比较。非法、保留或重复名称会内联显示 `Name 1-15 printable`、`Name meta is reserved`、`Name already exists`。在任意控件按 Enter 都会提交表单（依次校验名称、选项/密码，并按需解锁或进入初始化）。
  - Generate 模式显示四个复选框（`Upper`、`Lower`、`Digit`、`Symbol`），每次新建 Add Password 会话默认全部勾选。尝试取消最后一个已选字符集时会被拒绝并显示 `Keep at least one set`。在 `Length` 行按 Left/Right 在 8–64 间调整生成长度（默认 16）；在模式行按 Left/Right 切换 Generate/Manual，在复选框上按 Left/Right（或空格）切换勾选，按 Enter 提交表单。Up/Down（或旋转编码器，顺时针向下、逆时针向上）和 Tab 在当前可见控件间移动焦点。
  - Generate 使用 ESP32 CSPRNG（`esp_fill_random`）按所选长度和已勾选字符集生成密码，保证每个已勾选字符集至少出现一个字符，其余字符从并集中填充后再打乱。Manual 隐藏字符集/长度控件，在掩码字段中接受 8–64 个不含空格的可打印 ASCII 字符；切回 Generate 时保留之前设置。
  - 字符集/长度/模式选项只作用于当前新建的密码：不会写入 NVS，再次打开 Add Password 时恢复为全部勾选 / Generate / 长度 16，也没有单独的 Character Sets 设置菜单项。
  - 记录直接以去除首尾空格后的明文名称作为键保存（不分配数字标识符）；完成界面显示 `Saved: <name>` 且标题栏显示 `Saved`；按 Enter 打开新表单，按 Esc 返回 Passwords。NVS 存储容量耗尽时显示 `Vault storage full`。
- **Input Password** — 先在带高亮的三行卡片列表中选择已保存名称（Up/Down/Left/Right 或编码器移动高亮，Enter 确认）。空列表显示 `No saved passwords`（加载失败保留错误状态），不提示本地密码也不输出任何内容。若本次 Password 菜单访问尚未解锁，本地密码步骤在同一紧凑界面显示所选名称卡片和掩码 `Local password` 字段（Esc 或空 Backspace 取消并返回列表，不输出任何内容）；若本次访问已在前面的 Password 子菜单解锁，选择名称后直接解密并打字，不再提示。本地密码错误会内联显示错误并执行锁定策略，不输出任何内容。成功后按所选名称解密并校验密码；记录不存在显示 `Password not found`，保险库损坏或有歧义显示 `Vault data corrupt`；输入前还会检查当前 HID Report Target 是否就绪，未就绪显示 `Target not ready` 而非 “Typed”。打字在独立输出工作任务中执行，驱动循环继续处理 BLE/Broadcast 报告事件；屏幕显示 `Typing <name> to host...`，打字期间忽略菜单输入，完成后显示 `Typed <name> to host` 或 `Typing <name> failed`。Enter 打开新的选择列表，Esc 退出界面；明文缓冲在入队后、出错/锁定/取消时以及退出界面时清除，访问期间的解锁状态保留到离开 Password 菜单。
- **Delete Password** — 进入 Delete 先显示已保存名称列表，不提示密码。选择名称后在居中内嵌确认卡片（`Delete <name>?`）确认；Enter 确认删除，Escape 或 Backspace 取消确认；仅当本次 Password 菜单访问尚未解锁时才提示本地密码（`Local password`）。Enter 提交密码，Backspace 清空字段（空 Backspace 取消），认证提示中按 Esc 会返回确认界面并保留所选名称、不执行删除。只删除该去除首尾空格后的名称键对应的记录。删除成功后刷新选择列表、在本次访问期间保持解锁、安全重置选择并在标题栏状态显示 `Deleted <name>`（名称超过 7 个字符时显示前 7 个字符加 `..` 以适配紧凑标题栏），因此可连续删除多条记录而无需再次输入本地密码。删除最后一条记录时显示 `No saved passwords` 及删除状态。删除失败会内联显示。
- **Password 菜单访问会话** — 进入 Password 菜单（或直接选择器）时处于未解锁状态。浏览列表/表单、在当前 Password 子菜单间切换或返回 Passwords 子菜单都不会锁定或重复提示；第一个需要保险库密钥的操作完成解锁后，本次访问中的 Add/Delete/Input 都复用该解锁状态。离开 Password 菜单到 Main Menu 或键盘模式、5 秒无操作超时或显式锁定会结束本次访问、清除敏感数据并锁定保险库；再次进入后下一次需要密钥的操作会重新提示。
- **Esc** 丢弃未保存的 Add 表单编辑、取消删除确认，或在认证/设置提示中优先取消并返回表单/确认界面；否则向上导航（从子菜单返回 Passwords 子菜单会保留访问解锁状态）并清除敏感数据。正常的 5 秒菜单超时会返回输入信息界面、清除敏感数据并锁定保险库。菜单激活时，键盘输入由菜单消费，绝不转发给主机；密码与本地密码字段始终掩码显示，由 LVGL 密码模式将掩码占位字符渲染为 `LV_SYMBOL_BULLET` 圆点（字段缓冲上限为 28 个；焦点由控件边框/高亮表示，不追加被掩码的光标）。

#### 直接输入功能键（`FT input_password`）

内置 `input_password` 功能键可在正常打字状态下直接启动密码输出流程，无需打开菜单或使用旋转编码器。默认键位中，Layer 2 第 0 行第 0–2、4 列（即 `Esc`、`1`、`2`、`4` 键位，通过空格右侧的 **Fn(2)** = `MO(2)` 激活）分别为 `FT intro`、`FT info`、`FT hotspot` 和 `FT input_password`。其中 **Fn(2)+4** 触发 `input_password`。与其他功能键一样，`FT input_password` 是可重映射的普通键码，存在于布局 JSON 和键位编辑器中。修改默认映射只影响新建/默认布局：已保存到 NVS 的布局不会被覆盖，因此现有布局可重映射 `FT input_password` 或通过 **Restore** / `nvs_reset_layouts()` 恢复默认值。

- **触发：** 按下 `FT input_password` 会被固件消费，不向主机发送字符或 HID 报告；即使菜单未激活，也会在 LCD 上打开密码选择界面。
- **选择器：** 已保存记录按明文名称以规范升序显示（ASCII 大小写不敏感比较并保留原始大小写；284x76 面板可显示三张行卡片，超过时在标题栏显示紧凑页码/位置提示）。Up/Down/Left/Right（或编码器）循环移动高亮；Enter 选择高亮名称；Esc 取消并返回正常打字，同时清除敏感数据。选择器按键事件会刷新菜单不活动计时器，正常 5 秒不活动超时也会返回键盘模式并清除敏感数据。若没有已保存记录，屏幕显示明确的空状态；按 Esc 或超时退出，不提示本地密码，也不输出任何内容。
- **本地密码：** 确认名称后，若保险库未解锁，在同一紧凑界面显示所选名称卡片和掩码 `Local password` 字段；不需要再次输入名称。校验、错误提示、仅 RAM 的固定 60 秒锁定策略以及 `Locked Ns` 显示与菜单流程一致。解锁后本次选择器访问期间复用该会话解锁、不再重复提示；按 Esc 或超时退出并锁定。在本地密码提示按 Esc 取消并返回列表，同时清除敏感 RAM。
- **输出：** 校验成功后沿用现有 Report Target 就绪检查与异步输出工作任务：解密后的密码只发送到当前 Report Target（不会自动切换），屏幕显示 `Typing <name> to host...`，打字期间忽略菜单按键，完成后显示 `Typed <name> to host` 或 `Typing <name> failed`。明文缓冲在入队后、出错/锁定/取消时以及退出界面时清除。完成后按 Enter 打开新的选择器，按 Esc 返回正常打字。
- **无需编码器：** 整个选择流程只使用普通键盘导航键（`Up`/`Down`、`Enter`、`Esc` 以及本地密码字符键）即可完成；旋转编码器仍可用于兼容，但并非必需。
- **与菜单 `Input Password` 的关系：** 两个入口使用相同的明文名称列表和本地密码流程。`Passwords -> Input Password` 通过 LCD 菜单进入；`FT input_password` 从正常打字直接打开同一选择器。二者共享相同的校验、锁定与输出路径。

#### 加密与存储模型
- 活动保险库位于两个专用 NVS 命名空间之一：`pwvault`（槽位 A，默认/旧版槽位）或 `pwvault_b`（槽位 B，恢复后使用）。元数据保存在保留键 `meta` 下；**每条密码记录直接以去除首尾空格后的明文名称作为 NVS 键保存**（1–15 个可打印 ASCII 字节，保留大小写，内部空格有效，去除首尾空格）。不存在 `rNN` 记录键、旁路/索引键，也不在记录中保存数字标识符。名称唯一性按 ASCII 大小写不敏感比较；`meta` 为大小写不敏感保留名并被拒绝。明文密码和本地密码绝不写入 NVS；密码名称则有意作为明文元数据保存。非活动保险库命名空间仅用于恢复暂存，绝不由列表/读取/备份/管理路径暴露。
- **旧数据兼容与清理：** 旧的 `rNN` 键记录和旧 v2 数据块不会被普通活动保险库操作迁移、列出、备份、选择、解密、删除或计数。枚举从活动保险库命名空间解析数据块，跳过 `meta`，要求记录为结构有效的 v3 且存储的明文字节与 NVS 键完全一致，其余一律忽略。名称恰好形如 `r01` 的合法记录会以键 `r01` 保存 v3 数据块且存储名称为 `r01`，因此有效；若某个精确目标键上已存在旧 v2 数据块，它会被原样保留并阻止覆盖同名记录（`DUPLICATE_NAME`）。普通操作不会清理旧 `rNN` 记录；但成功恢复会退役并清除整个旧活动命名空间（包括其中的旧记录），出厂重置也会清除两个保险库命名空间及控制状态。
- **完整性：** 非保留键下存在结构有效的 v3 数据块但其存储名称与该键不同，或两个不同键的存储名称按大小写不敏感比较相等时，列出/计数/存在检查/读取/解密/删除/管理/添加/初始化以及备份路径都会失败关闭并返回 `CORRUPT`（管理突变在任何写入/擦除前返回 `INTERNAL`，SETUP 在写入元数据前失败）。任何命令都不会从该状态修复、覆盖或擦除记录或元数据。v2/旧记录及结构无效/截断的数据块会被忽略，不视为损坏。
- **保险库修订号与原子提交状态：** NVS 命名空间 `pwctl` 的键 `state` 中保存 16 字节控制数据块：`{'P','C',version=1,active_slot,4 个保留零字节,vault_revision u64 LE}`。控制数据块缺失时，已有/旧版已初始化保险库映射到活动槽位 A 且修订号为 0。此类旧版保险库的 `vault_revision` 从 0 开始；初始化后为 1；每次成功的保险库突变（本机或 BLE 管理的初始化/创建、添加、更新重命名/替换、删除）恰好加 1；失败/校验/认证/未找到/无操作、读取、列表、解锁/锁定、备份/导出以及被拒绝的恢复都不会增加修订号。修订号绝不回绕：`UINT64_MAX` 时的突变会失败且不产生更改（管理/恢复返回 `INTERNAL`），`UINT64_MAX` 的恢复请求同样返回 `INTERNAL` 且不产生更改。下一次修订号在保险库突变前持久化，普通突变失败时回滚；修订号预留与突变之间掉电可能留下单调递增的间隙，但绝不重用或降低修订号。重命名/删除/写入失败只有在确认先前保险库状态完好（新键已擦除或旧键仍存在）时才回滚预留修订号；若清理失败，或旧键已消失/状态未知而保留已验证的新副本，即使命令返回 `STORAGE` 也会保留已递增的修订号，因此 `vault_revision` 绝不会低于已生效的保险库状态。16 字节控制负载可放入单个 32 字节 NVS 变长数据块及其 blob 索引项，通过一次 `nvs_set_blob`/`nvs_commit` 替换；NVS 仅在新数据块写入并通过 CRC 校验后才使新 blob 索引可见，因此掉电只会留下完整的旧数据块或完整的新数据块。控制数据块独立于 84 字节 `meta` 数据块，记录/元数据格式不变。
- **元数据** 包含随机 16 字节 salt、PBKDF2 迭代次数（默认 20,000）以及用 AES-256-GCM 封装的随机 32 字节保险库密钥。密钥加密密钥由本地密码经 PBKDF2-HMAC-SHA256 派生；本地密码错误时封装密钥的 GCM 认证失败。
- **记录（格式 v3）** 布局为 `[魔数 'P' 'R'][版本=3][name_len][名称字节][12 字节 nonce][密文][16 字节 tag]`。`name_len` 为 1–15；固定头部为 4 字节，名称从偏移 4 开始，合法数据块长度为 41–111 字节（密码 8–64 字节）。AAD 恰为头部加名称字节，偏移范围 `[0 .. 4 + name_len - 1]`（4–19 字节）。存储名称是明文元数据，仅密码字节被加密；使用保险库密钥和每次保存全新的随机 12 字节 nonce 进行 AES-256-GCM。重命名/替换会使用新 nonce 和绑定新名称的 AAD 重新加密。存储数据块只包含头部、名称、nonce、密文和 tag；绝不向配套 App 返回已有明文密码；旧的 v2 版本字节会被拒绝。
- 所有随机字节（salt、保险库密钥、记录 nonce 和生成密码）来自 `esp_fill_random`；不使用 ECB、静态 IV 或明文回退。加密使用 ESP-IDF 的 mbedTLS（PBKDF2-HMAC-SHA256 与 AES-256-GCM）。
- **锁定（v1）** — 连续 5 次本地密码失败后，本地密码输入被锁定 60 秒。锁定到期后的每次进一步失败同样锁定 60 秒（固定 60 秒上限，锁定时长不随失败次数增长）。成功解锁会重置失败计数与锁定。锁定期间的尝试不会运行 PBKDF2/解密。锁定状态与失败计数仅保存在 RAM，重启会清除锁定；未实现持久化（NVS/RTC），如需持久化需另行决策。BLE 保险库管理与本机菜单共享同一套 PBKDF2/锁定状态；畸形管理帧和保留名称不会调用 PBKDF2 也不会增加失败计数。
- 记录与元数据跨重启保存在 NVS。列表与备份读取在锁定时即可暴露明文名称；密码解密和删除需要解锁保险库。密码解密以完整头部和名称作为 GCM AAD 认证，名称/头部篡改会失败关闭。元数据初始化、记录添加和记录重命名/替换（`pm_vault_setup`、`pm_vault_add`、`pm_vault_manage_update`）把 NVS `ESP_ERR_NVS_NOT_ENOUGH_SPACE` 映射为 `FULL`；其他 NVS 写入失败仍为 `STORAGE`/`INTERNAL`。`FULL` 表示存储容量耗尽，而不是记录数量上限（存储空间允许时可超过 99 条记录）。

#### BLE 加密保险库只读备份（GATT 0xE101–0xE102）

现有布局服务 UUID `0x181C` 通过绑定且加密的 BLE 链路提供只读加密备份接口。这些特征仅使用加密链路权限（`ESP_GATT_PERM_READ_ENCRYPTED` / `ESP_GATT_PERM_WRITE_ENCRYPTED`），不支持未加密/无绑定访问。接口只暴露原始 NVS 密文数据块、虚拟名称列表和虚拟 8 字节修订号；绝不暴露明文密码、本地密码、派生 KEK 或解封装的保险库密钥，绝不解密，绝不改变解锁/锁定状态，也不执行任何 NVS 写入。恢复是下方 `0xE104`/`0xE105` 操作码 5..9 的独立协议；下列两个备份特征仅用于导出。

- `0xE102` **备份选择**（只写）：选择该连接通过 `0xE101` 读取的数据块。帧长度为 4–19 字节：`[kind, offset_lo, offset_hi, name_len, 名称字节...]`。`kind` 为 `0`=原始元数据块、`1`=虚拟名称列表、`2`=单条原始记录块、`3`=虚拟 8 字节小端 `vault_revision` 数据块。`offset` 为所选数据块内的绝对小端 16 位字节偏移。`kind` 0、1、3 要求恰好 4 字节且 `name_len = 0`。`kind` 2 要求 `name_len` 为 1–15、长度恰好为 `4 + name_len`、名称为去除首尾空格的可打印 ASCII 且不是保留名 `meta`；无效/不完整名称均无效。选择前校验完整帧；解析后的记录在 SELECT 中校验并快照，偏移超出所选数据块长度时失败关闭。畸形长度/kind/名称、元数据/记录缺失或损坏、键/名称绑定错误或规范名称重复的损坏，以及越界偏移都会清除之前的选择。选择状态按 BLE 连接缓存，在断开连接及服务初始化时清除；写入始终有响应，选择失败后下一次数据读取为空。
- `0xE101` **备份数据**（只读）：在所选偏移返回至多一个 ATT 安全分块：`min(剩余, 512, MTU - 1)` 字节（默认 MTU 23 → 22 字节）。读取不会自动前进或改变选择；客户端在每次 DATA 读取前用下一个绝对偏移重新写入 SELECT。偏移等于或超过数据块末尾返回空响应，偏移绝不越过数据块读取。ATT 读偏移非零的读请求返回空响应（手动选择+分块协议）。没有有效选择时读取为空。
- Kind 0 返回原始 NVS 元数据块（`PM_META_BLOB_LEN`，84 字节）。Kind 1 返回虚拟且永不持久化的名称列表：所有合法记录的 `[name_len][名称字节]` 项按规范 ASCII 大小写不敏感顺序拼接（保留原始大小写）；无记录时为空。一次 kind-1 SELECT 只校验一次元数据，并通过一次 NVS 枚举/排序构建该快照（工作量受保险库已存记录容量约束）；按连接的会话持有快照，因此后续 E101 分块读取不会重新扫描 NVS，而每次重新 SELECT 按协议重建快照。Kind 2 返回原始 NVS 记录数据块（格式 v3，最大 `PM_RECORD_BLOB_MAX`，15 字节名称时为 111 字节），与存储内容逐字节一致，保留头部/明文名称/nonce/密文/tag，不解密、不重新加密、不省略字段。Kind 3 返回虚拟的 8 字节小端 `vault_revision`，绝不作为独立数据块持久化；没有已存控制状态的旧版保险库读作 0，备份/导出绝不增加修订号。所有 kind 都要求元数据已初始化且有效（否则 `NOT_INITIALIZED`/`CORRUPT`）；旧/v2 或畸形记录不进入名称列表且无法被选择；kind 2 名称按规范名称在合法名称键记录中解析（不存在返回 `NOT_FOUND`，键/名称不匹配或规范名称重复返回 `CORRUPT`）。Kind 3 使用与 kind 0 相同的偏移/分块/失败关闭语义（偏移 0..8 有效，偏移 > 8 无效），且 kind 0/1/2 输出与之前固件逐字节一致。

客户端流程：写入 `0xE102`（kind 0/1/2/3，偏移 0），读取 `0xE101` 分块，再以新的绝对偏移重复 SELECT，直到空读取表示结束。元数据用 kind 0，排序名称列表用 kind 1，单条原始记录用 kind 2 加目标名称，用于同步/恢复比较的 8 字节小端 `vault_revision` 用 kind 3。链路必须首先完成绑定和加密。本接口不增加本地密码提示，也不改变保险库解锁状态和修订号。

#### BLE 保险库管理（需认证 GATT 0xE104/0xE105）

服务 `0x181C` 上另有两个仅加密特征，让配套 App 按**明文名称**管理保险库：首次初始化、添加、编辑（重命名和/或替换密码）与删除。它们绝不暴露已有明文密码，绝不向主机打字，也没有输入/打字操作码；绝不改变 Report Target。本机 Input Password 和 LCD 菜单同样按名称操作。

- `0xE104` **管理命令**（只写，`ESP_GATT_PERM_WRITE_ENCRYPTED`，WRITE 属性）：每次写入一个完整二进制帧，最大 168 字节。操作码 1..4 使用下方 10 字节管理头部；操作码 5..9 使用保险库恢复章节定义的恢复帧。拒绝预写和读取；命令同步执行，最终 8 字节结果在写响应前保存（无需轮询/刷新结果）。
- `0xE105` **管理结果**（只读，`ESP_GATT_PERM_READ_ENCRYPTED`，READ 属性）：最近一次来自管理命令（操作码 1..4）或恢复命令（操作码 5..9）的 8 字节结果；初始全零；ATT 读偏移非零返回空；拒绝写入和预写。

操作码 1..4 的命令帧：`[version=1, opcode, flags, mode, charset_mask, gen_len, local_len, target_name_len, new_name_len, secret_len]`，后接 `local`、`target_name`、`new_name`、`secret`（顺序固定，长度必须恰好为 `10 + 各长度之和`）。
- 操作码：`1=SETUP`、`2=ADD`、`3=UPDATE`、`4=DELETE`；`5..9` 是在相同特征上的加密保险库恢复协议（`5=RESTORE_BEGIN`、`6=RESTORE_META`、`7=RESTORE_RECORD`、`8=RESTORE_COMMIT`、`9=RESTORE_ABORT`，详见下文）。其他值返回 `INVALID_ARG`。
- `flags`（仅 UPDATE）：bit0=修改名称，bit1=替换密码；至少置一个位；其他操作码必须为 0。
- `mode`（ADD，或替换密码的 UPDATE）：0=生成（默认长度 16；App 提供 `gen_len` 8–64 和非零 `charset_mask`，bit 0..3 分别为大写/小写/数字/符号，同 #49；每个启用类至少出现一次），1=手动（`secret_len` 8–64，不带空格的可打印 ASCII；`gen_len`/`charset_mask` 必须为 0）；其他情况为 0。
- `local`：SETUP 为新本地密码；其他操作码为用于认证的现有本地密码。8–64 个不带空格的可打印 ASCII 字节。
- 名称：`target_name` 仅用于 UPDATE/DELETE；`new_name` 仅用于 ADD 或 UPDATE bit0。帧内原始名称去首尾 ASCII 空格后必须为 1–15 个可打印 ASCII 字节，且不得为 `meta`（大小写不敏感，`RESERVED_NAME`）。规范唯一性按 ASCII 大小写不敏感比较；允许更新记录自身规范名（包括仅改变大小写的键移动和同名重写）。
- SETUP 只对未初始化保险库生效，以与本机初始化相同的语义创建元数据/密钥，完成后保持锁定。SETUP 与已认证的 ADD/UPDATE/DELETE 在突变前校验规范名称/键绑定完整性：有效 v3 数据块存储名称与键不同，或两个键存储名称按大小写不敏感冲突时，SETUP 在写入元数据前以 `INTERNAL` 失败，ADD/UPDATE/DELETE 在目标查找、重复检查、解密/加密或写入前以 `INTERNAL` 失败，因此损坏状态绝不会被管理命令修复、覆盖或擦除。ADD 先认证，然后以新 nonce/AAD 直接把加密记录保存到去空格名称键下；不返回标识符。UPDATE 先认证，要求目标解析为恰好一条合法名称键记录，在任何写入前校验重复，并保留未修改字段；重命名先写入并校验新键再擦除旧键（失败会回滚新键并保留旧记录；擦除旧键失败时，仅当 `kv_exists(old)` 确定为存在 `> 0` 才回滚新键；若报告不存在 `0` 或探测错误 `< 0`，则保留已验证的新副本以免数据丢失，命令返回 `INTERNAL`）；仅重命名更新会在内部解密旧密码，仅用于按新 AAD 重新加密。DELETE 先认证，然后擦除去空格名称键。绝不返回或记录已有明文密码。所有管理操作保持 LCD 保险库锁定状态：锁定的保持锁定；已解锁的 LCD 会话不会被破坏。

管理操作码 1..4 的结果帧（8 字节，保持不变）：`[version=1, opcode echo, status, 0, lockout_remaining_s_lo, lockout_remaining_s_hi, 0, 0]`。状态值：`0=OK`、`1=INVALID_ARG`、`2=BAD_AUTH`、`3=LOCKED`、`4=NOT_FOUND`、`5=FULL（保险库存储容量已满）`、`6=NOT_INITIALIZED`、`7=ALREADY_INITIALIZED`、`8=BUSY`、`9=INTERNAL`、`10=DUPLICATE_NAME`、`11=RESERVED_NAME`。`lockout_remaining_s` 为当前共享锁定剩余秒数（uint16 LE，最多 60）。恢复操作码 5..9 使用恢复章节定义的另一种 8 字节结果编码（用 `value` 取代锁定剩余字段）。

校验/状态优先级：畸形帧/长度/字段/本地密码/名称格式（`INVALID_ARG`）→ 保留规范名（`RESERVED_NAME`）→ 保险库状态（`ALREADY_INITIALIZED` / `NOT_INITIALIZED`）→ 并发管理命令（`BUSY`）→ 当前共享锁定（`LOCKED`，不运行 PBKDF2）→ 共享 PBKDF2 认证/锁定（`BAD_AUTH` 并报告剩余秒数，包括第 5 次跨阈值失败；后续命令返回 `LOCKED`）→ 保险库完整性检查（合法记录中键/名称绑定错误或规范名称重复 → `INTERNAL`，SETUP 在写入元数据前被拒绝，已认证 ADD/UPDATE/DELETE 在目标查找、语义重复检查或任何突变前被拒绝）→ 语义检查（目标解析、名称重复、存储 `FULL`）→ 原子执行。畸形帧和保留名称不会调用 PBKDF2，也不会增加失败计数。存储/加密/损坏失败映射为 `INTERNAL`；缓冲/帧/名称/密码格式失败映射为 `INVALID_ARG`。

安全/并发边界：管理路径使用与本机解锁/初始化相同的 PBKDF2 和仅 RAM 锁定状态，持有与 LCD 操作共享的门面互斥锁，并以 `BUSY` 拒绝第二个并发管理命令；恢复帧共享同一管理忙标志、保险库/LCD 互斥锁和最近结果槽位。两条路径均不绕过锁定、不返回已保存明文密码、不解密/打印机密、不写入 `rNN` 键、不记录帧或密钥。`password_manager_admin_*` 保存最近 8 字节结果并清除临时缓冲。键/名称绑定错误或规范名称重复的损坏状态对管理突变失败关闭：任何管理命令都不会从该状态修复、覆盖或擦除记录或元数据。配套 App 只能在自身输入/生成流程中设置新密码并取得生成的密码；固件绝不经 BLE 发送已有明文密码。

#### BLE 加密保险库恢复（GATT 0xE104/0xE105 操作码 5–9）

恢复复用现有仅加密 GATT 特征 `0xE104`（写命令，每次完整帧最大 168 字节）与 `0xE105`（8 字节结果）；不新增 GATT 特征、句柄或服务变更，现有备份 kind 0/1/2 与管理操作码 1..4 的布局保持逐字节一致。恢复帧只携带原始加密元数据/记录数据块和修订号；固件绝不解密、派生密钥、解锁、打印或记录数据块、名称或密码（日志仅限操作码/状态/暂存计数与类别级错误）。所有多字节字段为小端；每帧以 `version=1` 开头且必须作为一次完整写入到达。任何 BLE 断开或服务/初始化重置都会清除活动暂存与非活动/暂存命名空间。启动/初始化时会清理非活动命名空间中不完整的暂存数据，不触碰活动保险库。

恢复结果帧（8 字节）：`[version=1, opcode_echo, status, 0, value_lo, value_hi, 0, 0]`。状态值：`0=OK`、`1=INVALID_ARG`、`5=FULL`、`8=BUSY`、`9=INTERNAL`、`12=REVISION_STALE`、`13=REVISION_REQUIRED`、`14=RESTORE_NOT_ACTIVE`、`15=RESTORE_SEQUENCE`、`16=RESTORE_INCOMPLETE`。`value` 在 BEGIN 为 0，在 META/RECORD 后为下一个期望记录索引，在成功 COMMIT 时为期望/恢复的记录数，所有错误时为 0。恢复帧与管理命令共享管理忙标志和最近结果槽位（`0xE105`）；并发命令返回 `BUSY`，但 `ABORT` 仍会清除暂存并返回 `OK`。

- `5 RESTORE_BEGIN` — 12 字节帧：`[1,5,record_count_lo,record_count_hi,revision 8 字节 LE]`。`record_count` 为 0..255（`PM_RESTORE_MAX_RECORDS=255`）；大于 255 返回 `INVALID_ARG`。精确的 4 字节帧 `[1,5,count_lo,count_hi]` 表示缺少数字修订号，返回 `REVISION_REQUIRED`（13）；其他任何长度、错误版本或无效计数返回 `INVALID_ARG` 并失败关闭清除暂存。有效帧会清除之前的暂存/会话和非活动命名空间，读取当前修订号，并拒绝 `requested <= current`（返回 `REVISION_STALE` 12 且不保留暂存）；`requested == UINT64_MAX` 返回 `INTERNAL` 且不暂存。否则以期望计数和请求修订号开始暂存并返回 `OK`（`value=0`）。
- `6 RESTORE_META` — 86 字节帧：`[1,6,84 字节元数据块]`。要求活动暂存且尚未收到 meta（否则 `RESTORE_NOT_ACTIVE` 14 或 `RESTORE_SEQUENCE` 15；重复 META 不会破坏暂存）。使用现有元数据结构校验（`PM` 魔数、版本 1、保留字节 0、迭代次数 1000..1000000）。元数据无效、长度/版本错误或存储失败会中止并清除暂存；有效数据块原样保存到非活动命名空间的 `meta` 下并返回 `OK`，`value` 为下一个期望记录索引（0）。
- `7 RESTORE_RECORD` — 帧长 `5 + blob_len` 字节，最大 116：`[1,7,slot_lo,slot_hi,blob_len,数据块字节...]`。要求活动暂存且已收到 meta（不活动返回 `RESTORE_NOT_ACTIVE` 14；META 之前返回 `RESTORE_SEQUENCE` 15）。`slot` 为从 0 开始的记录索引，必须等于下一个期望索引且 `< record_count`；乱序/槽位不匹配返回 `RESTORE_SEQUENCE`（15）且不破坏暂存。`blob_len` 必须为 41..111 且等于帧剩余长度。数据块使用现有 v3 解析器进行结构校验（`PR` 魔数、版本 3、`name_len` 1..15、去首尾空格的可打印名称字节、名称不为 `meta`、nonce/tag/密文对应 8..64 字节密码），并拒绝与已暂存记录重复的规范名称（ASCII 大小写不敏感）。畸形/超长/重复帧返回 `INVALID_ARG` 并中止/清除暂存。有效原始数据块按去空格名称键逐字节保存到非活动命名空间（不解密/不重新加密），`OK` 的 `value` 为新的下一个期望索引。
- `8 RESTORE_COMMIT` — 10 字节帧：`[1,8,revision 8 字节 LE]`。精确的 2 字节帧 `[1,8]` 表示缺少修订号，返回 `REVISION_REQUIRED`（13）；其他任何长度/错误版本返回 `INVALID_ARG`。要求活动暂存（否则 `RESTORE_NOT_ACTIVE` 14）、已收到 meta 且 `next == count`（否则 `RESTORE_INCOMPLETE` 16），且帧内修订号必须等于暂存请求修订号（否则 `INVALID_ARG`）。它会重新读取控制状态并拒绝 `requested <= current`（`REVISION_STALE` 12），对非活动命名空间做完整扫描以重新校验全部暂存元数据/记录（结构、计数、规范唯一性、键/名称绑定、meta 有效性），并拒绝 `UINT64_MAX`（`INTERNAL`）。任何提交失败都会保持旧保险库字节和旧修订号不变并清除暂存。成功时通过一次 NVS blob 写入原子写入控制数据块 `{active = 非活动槽位, revision = requested}`，切换活动槽位，锁定保险库，重置共享锁定状态，清理旧活动命名空间（现为非活动）与暂存，并返回 `OK` 且 `value = count`。若旧命名空间清理失败，新活动保险库仍为准，失败按类别记录错误，并在启动/初始化、下一次恢复 BEGIN/重置或出厂重置时重试；旧非活动数据绝不由任何列表/读取/备份/管理/恢复路径暴露。控制写入前掉电保持旧活动保险库与修订号不变；控制写入后掉电则新活动保险库与请求修订号生效；至多一个提交获胜。
- `9 RESTORE_ABORT` — 2 字节帧：`[1,9]`。始终清除活动暂存与非活动/过期暂存数据并返回 `OK`（`value=0`），即使当前没有活动暂存；长度/版本错误会清除暂存并返回 `INVALID_ARG`。

存储与原子性：暂存仅使用非活动保险库命名空间（`pwvault` 活动时用 `pwvault_b`，`pwvault_b` 活动时用 `pwvault`），并按最终布局写入（`meta` 键存元数据，去空格名称键存原始 v3 数据块）。暂存期间绝不修改活动保险库。暂存容量必须能在 NVS 中同时容纳活动保险库与暂存数据；空间不足时 META/RECORD/COMMIT 返回 `FULL`，旧保险库与修订号保持不变。控制切换后对退役命名空间的清理为尽力而为：若清理失败，旧加密数据只可能留在非活动命名空间（绝不由任何读取/列表/备份/管理/恢复路径暴露），并在启动/初始化、重置/BEGIN 或出厂重置时重试。控制写入前掉电保持旧保险库与修订号活动；控制写入后掉电使新保险库与请求修订号活动。`出厂重置/清除`（`password_manager_factory_reset()` 或擦除整个 NVS 分区）会擦除两个保险库命名空间（`pwvault`、`pwvault_b`）和控制数据块，使新旧加密数据块/名称全部消失。门面在破坏性操作前锁定保险库、重置共享锁定状态并清除恢复会话；部分失败时会重新读取持久化控制状态（缺失或损坏时故障关闭到槽位 A/修订号 0 并保持保险库锁定）且返回 `STORAGE`，并在尝试后调用 BLE 服务注册的重置钩子使按连接的备份快照失效。

App 恢复流程与备份 JSON schema v3：保留现有 v2 JSON 字段，并增加 `"version": 3` 和数字字段 `"vault_revision": <u64>`（schema 版本、`exported_at` 与 `vault_revision` 是独立字段；修订号为无符号 64 位整数，不是字符串）。导出/读取绝不增加修订号。v2 JSON 没有修订号，不能直接推送：App 必须先导入本地同步缓存并分配本地修订号；只能推送该缓存。恢复请求必须包含数字修订号，否则设备以 `REVISION_REQUIRED` 拒绝；设备只接受严格大于当前设备修订号的请求修订号，并以 `REVISION_STALE` 拒绝过期/相等修订号；成功提交保存备份的修订号。备份只包含加密元数据/记录（以及 schema/修订号元数据）——绝不包含明文密码或本地密码。App 在恢复前必须显示明确的警告/确认（替换设备保险库；下次解锁使用备份的本地密码；显示设备当前修订号与备份修订号），且只能通过已绑定/加密的 BLE 链路操作。固件强制执行显式的 `BEGIN -> META -> RECORD(s) -> COMMIT` 顺序、修订号匹配和严格大于当前修订号检查；本卡不包含物理 LCD 提示（由 App 端显式确认加协议的两阶段暂存/提交保护实现；未来可选的设备提示不在范围内）。恢复的数据是备份中的原始加密元数据/记录，因此下次解锁使用备份原来的本地密码，记录用该备份保险库密钥解密。

使用已知加密备份进行设备手动验证（硬件/App 恢复卡仍待完成；本次变更没有可用的物理设备或 App）：
1. 创建或获取已知加密备份（本地密码及一条或多条已知明文记录）并记录其修订号。
2. 绑定/加密 BLE，通过 `0xE101` 读取 `0xE102` kind 3，确认设备当前修订号；读取 kind 0/1/2 并确认修订号不变。
3. 以 `backup_revision > current` 执行 `RESTORE_BEGIN(count, backup_revision)`，再执行 `RESTORE_META`、槽位 0..count-1 的 `RESTORE_RECORD` 和 `RESTORE_COMMIT(backup_revision)`；期望 `OK` 且 `value=count`。
4. 重新读取 kind 0/1/2/3：meta/名称列表/记录必须与备份逐字节一致，kind 3 必须等于 `backup_revision`；重启确认持久化。
5. 使用备份原来的本地密码解锁并解密/键入一条已知记录；确认旧本地密码失败且旧名称已被移除。
6. 发送过期/相等恢复（`REVISION_STALE`）、缺少修订号恢复（`REVISION_REQUIRED`）、错误顺序（`RESTORE_SEQUENCE`）并在暂存中断开连接；确认旧保险库与修订号保持不变且暂存已清除。
7. 执行出厂重置/清除并确认两个保险库命名空间和控制数据块均已消失（NVS 中没有新旧保险库元数据、名称或数据块）。

#### 限制与前提说明
- 本功能**不**启用 flash 加密、NVS 加密或 eFuse 安全配置。名称是明文元数据，会从 NVS 转储中泄露站点/凭据标签；只有密码密文受保险库加密保护。拥有物理访问权限的攻击者可以复制 NVS 内容并对本地密码发起离线猜测（PBKDF2 20,000 次并非硬件绑定）。
- 锁定计数/时间仅存于 RAM，因为设备没有可靠的掉电保持时钟；重启会清除锁定。未实现持久化（NVS/RTC），如需持久化需另行设计决策。
- 遗忘本地密码无法恢复：封装保险库密钥被有意设计为不可恢复。v1 没有重置 UI；保险库出厂重置/清除必须擦除两个保险库命名空间（`pwvault`、`pwvault_b`）和控制数据块（`pwctl` 键 `state`），使新旧加密数据块/名称全部消失，擦除整个 NVS 分区也会清除它们。恢复本身绝不泄露或找回遗忘的本地密码。
- 本机菜单只提供 Add、Input 和 Delete（Add 支持选择 8–64 的生成长度，默认 16）；BLE 管理增加首次初始化、添加、编辑（重命名/替换密码）和按名称删除；BLE 恢复协议只在显式修订号检查和确认流程后整体替换保险库。修改本地密码、查看已有明文密码、App 触发打字/Input Password、自动切换 Report Target、物理 LCD 恢复确认提示（未来可选项）以及选择性迁移/清理旧 `rNN`/v2 记录仍不在范围内；普通活动保险库操作（读取、管理、备份）会忽略并原样保留旧记录，但成功恢复会擦除退役的旧活动命名空间，出厂重置/清除会擦除两个保险库命名空间及控制状态（如上文所述）。
- 限制：名称在去首尾空格后为 1–15 个可打印 ASCII 字节（允许内部空格，`meta` 保留）；密码和本地密码为 8–64 个不带空格的可打印 ASCII 字符（0x21–0x7E）。手动输入可键入键盘菜单美式键位可达到的可打印 ASCII 字符。本机与 BLE 管理生成均接受 8–64 长度（默认 16）及 #49 字符集掩码，始终保证每个启用集合至少出现一个字符；每次请求的字符集/长度不作为全局设置持久化。记录数量只受 NVS 容量限制（没有固定条数上限；恢复暂存由于协议限制最多 0..255 条记录）；NVS `ESP_ERR_NVS_NOT_ENOUGH_SPACE` 在元数据初始化、记录添加/更新以及恢复 META/RECORD/COMMIT 时表现为 `FULL`（其他 NVS 写入失败仍为 `STORAGE`/`INTERNAL`）。恢复暂存必须与活动保险库同时容纳于 NVS，因此有效容量相当于两个保险库。
- BLE 管理/恢复安全模型：加密链路权限保护传输，本地密码认证使用现有 PBKDF2/共享锁定，仅暴露原始元数据/记录、排序名称列表、8 字节修订号或 8 字节状态/值。名称仍为明文元数据；配套 App 可以重命名/删除/修改密码，或在显式修订号检查和确认流程后整体替换保险库，但不能读回已有存储密码或触发打字。恢复不需要本地密码或派生密钥，也绝不记录帧、数据块或名称。旧 `rNN`/v2 记录会被普通活动保险库操作（读取、管理、备份）忽略并保持原样，不会进行选择性迁移；但成功恢复清除退役的旧活动命名空间、以及出厂重置/清除擦除两个保险库命名空间及控制状态时，它们会随之被一并擦除。
- 打字沿用现有 HID 报告路径和当前选择的 Report Target；主机键盘布局必须与输入的字符匹配。只有本地密码认证和记录解密成功后才输出。就绪判断与实际路由一致：USB 目标或 Broadcast 需要 `tud_ready()`（BLE 禁用时保留旧 USB 回退）；BLE 目标需要 BLE 已启用、`is_ble_ready()` 且存在活动连接的 HID 主机（`ble_hid_host_connected()`，基于 `esp_hidd_dev_connected()`）。BLE 启用但目标未连接时即使 USB 就绪也不就绪。异步输出工作任务中，USB 端点等待/重试每次报告最多 100ms，并在 USB 丢失/超时时中止；普通键盘报告等待保持不变。打字中断开由有界中止或事后检查捕获；没有逐报告确认，已经接受的报告不会撤回。

### 鼠标模拟

固件保留默认的 3 个图层（**Layer 0**、**Layer 1**、**Layer 2**），不使用额外的鼠标专用层或鼠标模式，也不映射默认鼠标键位。鼠标模拟通过普通可重映射的 `KC_MS_*` 键码提供，可在布局 JSON 或键位编辑器中分配到第 0–2 层的任意位置。

- **光标移动：** `KC_MS_UP`、`KC_MS_DOWN`、`KC_MS_LEFT`、`KC_MS_RIGHT` 发送相对鼠标移动。同时按相邻方向可斜向移动。按住方向键时初始约 1 像素/报告，大约 0.5 秒内（约 10 ms 间隔重复 50 次，受约 5 ms 主循环粒度影响而有近似误差）加速到 20 像素/报告；松开立即停止并发送零移动报告。
- **按键与滚轮：** `KC_MS_BTN1`–`KC_MS_BTN5` 按下和抬起鼠标按键。按住可保持按下（拖拽），松开发送抬起报告。`KC_MS_WH_UP`/`KC_MS_WH_DOWN`/`KC_MS_WH_LEFT`/`KC_MS_WH_RIGHT` 发送滚轮和水平平移报告，`KC_MS_ACCEL0`–`KC_MS_ACCEL2` 在按住期间选择加速档位。
- **传输方式：** 鼠标报告在 USB 复合 HID 描述符与 BLE HID 报告映射中均使用 HID Report ID 2，并沿用现有报告目标路由（USB、BLE 或广播）。切换报告目标、BLE 活动连接或 BLE 广播模式时，会先在原路由上释放按住的鼠标状态再切换；切换图层会清除按住的鼠标状态并发送零报告；BLE 反初始化时同步清除本地鼠标状态，不会向正在销毁的协议栈投递事件。原有 Boot 键盘、6KRO 与 NKRO 报告及接口保持不变。
- **可配置性：** 鼠标键均为普通可重映射键码（`KC_MS_UP`、`KC_MS_DOWN`、`KC_MS_LEFT`、`KC_MS_RIGHT`、`KC_MS_BTN1`、`KC_MS_BTN2`、`KC_MS_BTN3`–`KC_MS_BTN5`、`KC_MS_WH_*`、`KC_MS_ACCEL0`–`KC_MS_ACCEL2`），在布局 JSON 和键位编辑器中显示为 `BS MS_UP`、`BS MS_BTN1` 等。默认不映射任何鼠标键；可按需分配到第 0–2 层的任意位置。

### USB 复合 HID 与 FIDO CTAPHID 传输

USB 设备通过一个配置描述符暴露三个 HID 接口（总长 91 字节，`bNumInterfaces=3`，保留远程唤醒与 500 mA 配置；`CONFIG_TINYUSB_HID_COUNT=3`）。

| 接口 | 功能 | 类 / 子类 / 协议 | 端点 | 报告描述符 |
|---|---|---|---|---|
| 0 | Boot 键盘 | HID (3) / Boot (1) / Keyboard (1) | `0x83` IN，16 B，间隔 10 | `desc_boot_report`，65 B |
| 1 | 复合键盘/NKRO/鼠标 | HID (3) / None (0) / None (0) | `0x84` IN，16 B，间隔 10 | `desc_hid_report`，189 B（报告 ID 1、5、2） |
| 2 | FIDO/CTAPHID | HID (3) / None (0) / None (0) | `0x01` OUT、`0x81` IN，各 64 B，间隔 1 | `desc_fido_report`，34 B（Usage Page `0xF1D0`，Usage `0x01`，无报告 ID） |

接口 0/1 及其端点、报告描述符、Boot 协议处理与键盘/NKRO/鼠标报告路径保持逐字节不变。FIDO OUT 报告只送入 CTAPHID 传输层，绝不会被当作键盘 LED 数据处理；接口 2 上的 HID SET_PROTOCOL 不会改变键盘 Boot/报告模式。接口 2 使用低编号的 `0x01`/`0x81` 端点对及其独立的 64 字节报告描述符。

#### CTAPHID 传输（线协议与限制）

传输引擎是纯 C 协议模块（`components/fido/fido_ctaphid.c`），外加一层薄 TinyUSB 粘合层（`components/fido/fido_usb.c`）。每个 HID 报告固定为 64 字节且无报告 ID 前缀：

- **初始包：** 字节 0–3 为 `CID`（4 字节通道 ID，网络/大端序，字节原样复制），字节 4 为 `CMD`（最高位为 1），字节 5–6 为 `BCNT`（16 位大端，最大 **7609**），字节 7–63 为负载（最多 57 字节）。短消息以 0 填充；超过 `BCNT` 的填充被忽略。
- **续包：** 字节 0–3 为 `CID`，字节 4 为 `SEQ`（`0x00..0x7F`，最高位保留/拒绝），字节 5–63 为负载（最多 59 字节）。最大消息长度 `57 + 128 * 59 = 7609` 字节；`SEQ` 从 `0x00` 开始。
- **命令：** `INIT` `0x86`、`PING` `0x81`、`MSG` `0x83`、`CBOR` `0x90`、`CANCEL` `0x91`、设备到主机 `KEEPALIVE` `0xBB`、`ERROR` `0xBF`。`WINK` `0x88` 及未知命令返回 `ERROR INVALID_COMMAND`（`0x01`）。
- **错误码：** `INVALID_COMMAND` `0x01`、`INVALID_PARAMETER` `0x02`、`INVALID_LENGTH` `0x03`、`INVALID_SEQ` `0x04`、`MSG_TIMEOUT` `0x05`、`CHANNEL_BUSY` `0x06`、`INVALID_CHANNEL` `0x0B`、`OTHER` `0x7F`。`ERROR` 响应是在请求 `CID` 上发送的 64 字节初始包：`CMD=0xBF`、`BCNT=1`、1 字节错误码，其余 0 填充。

行为说明：

- **INIT：** 广播 `CID=0xFFFFFFFF` 要求 `BCNT=8`（8 字节 nonce）。17 字节响应回显 nonce，返回大端序新分配的 `CID`、协议版本 `2`、设备主版本 `1`、次版本 `0`、构建号 `0`、能力 `0x00`（不支持 WINK）。设备维护 **4** 个通道的有界表（非 0、非广播、唯一）；表满时返回 `CHANNEL_BUSY` 且不驱逐已有通道。对已分配 `CID` 的 INIT 是重同步：`BCNT=8` 时取消该 `CID` 上在途/待处理的请求，清零其重组/待处理缓冲，清除该 `CID` 已排队的 TX 帧（无法撤回已进入 USB 在途的包），不分配新通道也不影响其他通道，并在同一 `CID` 上返回 17 字节响应，其中分配的 `CID` 等于请求 `CID`。未分配的非广播 `CID` 返回 `INVALID_CHANNEL`，长度错误返回 `INVALID_LENGTH`。4 通道不驱逐的限制意味着若四个通道都被遗弃，仍需 USB 复位才能回收。
- **PING：** 仅限已分配 `CID`；接受 0–7609 字节并原样回显负载，`BCNT` 与初始/续包分片完全匹配。`BCNT > 7609` 返回 `INVALID_LENGTH`。
- **MSG / CBOR：** 仅限已分配 `CID`；完整重组后的消息进入延迟处理队列。粘合层在主循环 tick 的任务上下文（所有临界区之外）调用处理器；处理器获得请求字节和 7609 字节响应缓冲，指针仅在调用期间有效，可调用 KEEPALIVE API 而不会死锁；处理器不得保留这些缓冲，也不得递归调用传输层 init/reset。存在待处理/处理中的请求时，新请求返回 `CHANNEL_BUSY`。**已注册 U2F/CTAP1 + 最小 CTAP2 处理器**（`components/fido_service`）：完整的 `MSG`（U2F APDU）与 `CBOR`（CTAP2，<7609 字节）返回 `FIDO_CTAPHID_HANDLER_DEFER` 并由工作任务异步完成；其他/超长消息返回 `ERROR INVALID_COMMAND`/`INVALID_LENGTH` 且不调用处理器。存在待处理/已认领的延迟请求时，新请求返回 `CHANNEL_BUSY`。
- **CANCEL：** 按 CTAP 2.x §11.2.9.1.5，设备对 CANCEL 永不发送响应。若 `CID` 已分配、`BCNT=0` 且该 `CID` 存在活动重组或待处理的延迟分发，则中止请求并清零缓冲；**不会**清除已完成的排队 TX 帧，也不影响其他通道。空闲、其他通道、未分配/广播或非零长度的 CANCEL 一律静默忽略，不改变状态。对已分配 `CID` 上延迟中的 U2F 或 CTAP2 请求发送 CANCEL 会将处理器事务标记为已取消、释放传输层分发、清零缓冲并抑制延迟响应；工作任务观察到取消后关闭提示且绝不签名。只有主机未在传输层取消时才会收到 CTAP2 状态响应：UI Esc/拒绝返回 `OPERATION_DENIED`（`0x27`），提示超时返回 `USER_ACTION_TIMEOUT`（`0x2F`）。
- **KEEPALIVE：** 仅设备到主机 API，1 字节状态 `1`（处理中）或状态 `2`（需要用户确认；status `1` / status `2`），`BCNT=1`，零填充。有界队列最多允许 6 个 KEEPALIVE，同时为最长响应保留 129 个槽位；其他状态/参数被拒绝且不会破坏状态。主机发送的 `KEEPALIVE` 在合法 `CID` 上返回 `INVALID_COMMAND`。
- **续包：** 无活动重组时的续包视为伪续包并静默忽略（无错误、无状态变化）。存在活动重组时，发往另一已分配 `CID` 的续包在该 `CID` 上返回 `CHANNEL_BUSY` 且不中止活动事务；未分配/广播 `CID` 被忽略；同一 `CID` 上错误/重复/乱序 `SEQ` 中止并清零活动请求，返回 `ERROR INVALID_SEQ`。重组长度必须等于 `BCNT`；尾部填充忽略。最高位为 1 的包是初始命令，必须先校验 `CID`：合法已分配 `CID` 上的 `WINK`、主机 `KEEPALIVE`、主机 `ERROR` 与未知命令返回 `INVALID_COMMAND` 且不中止待处理事务；未分配/广播 `CID` 返回 `INVALID_CHANNEL`。
- **并发/超时：** 全设备同时只存在一个重组、待分发或已认领处理器事务。存在活动/待处理事务时，另一个合法 `PING`/`MSG`/`CBOR` 请求在请求方 `CID` 上返回 `CHANNEL_BUSY`，不影响当前事务；非法 `CID` 仍返回 `INVALID_CHANNEL`。未完成重组 500 ms 超时（`uint32_t` 回绕安全 tick），清零部分缓冲并在队列有空间时于该 `CID` 入队 `ERROR MSG_TIMEOUT`；已完成待分发/处理中的请求不超时。TX 队列满时超时错误安全丢弃而不覆盖已排队帧；若响应放不下且至少有一个空槽，则改为入队 `CHANNEL_BUSY`。
- **OUT 报告队列与延迟：** TinyUSB 接收回调只校验 64 字节报告，并在短临界区内复制到有界 **32 报告** OUT 环形队列；回调绝不调用引擎、RNG 或 TinyUSB API。主循环 tick 在所有临界区之外排空队列，以开中断状态完成包处理、RNG、重组、响应构造、清零、超时与处理器分发。因此一条报告最多等待一个 5 ms 主循环 tick（加上整批处理时间）；续包突发按顺序排空。环形队列满时丢弃最新报告（不覆盖旧报告；主机因缺失分片观察到超时或无效序号错误）。
- **复位/挂起/恢复/卸载：** USB mount/umount/suspend/resume 回调只设置复位标志；在等待复位/复位期间，新 OUT 报告与 TX 泵送均被丢弃。主循环 tick 在一个 5 ms tick 内、临界区之外清空 OUT 环形队列、KEEPALIVE 请求队列、TX 事件以及引擎状态（通道、重组、待分发、TX 队列与静态缓冲），之后必须重新 `INIT`。处理器运行期间收到复位时，其响应被抑制，返回后缓冲被清零。
- **发送队列与回调：** 有界 **135** 包 FIFO：**129** 个槽位预留给一个最长响应（`1` 个初始包 + `128` 个续包 = 129 帧），另有 **6** 个 KEEPALIVE/控制槽位。IN 传输在途期间队列头保持不动。接口 2 的 `tud_hid_report_complete_cb` 与 `tud_hid_report_failed_cb`（仅 `HID_REPORT_TYPE_INPUT`）只设置短临界区保护的 TX 事件标志；主循环 tick 在临界区之外消费事件，完成且队列头 token 匹配时只弹出一帧，INPUT 失败则保留同一队列头供重试（不会出现续包空洞）。`tud_hid_n_report` 失败/端点为未就绪时同样保留队列头。泵送只在主循环任务上下文、所有临界区之外调用 `tud_ready`/`tud_mounted`/`tud_hid_n_ready(2)`/`tud_hid_n_report(2, 0, packet, 64)`。从主任务或延迟处理器调用 `fido_usb_send_keepalive` 会直接入队并立即泵送；其他任务调用则进入 8 项请求队列，由下一次 tick 排空。`tud_hid_report_complete_cb` 绝不在 TinyUSB 互斥锁下递归泵送。内存均为静态分配（两个 7609 字节引擎缓冲、约 8.6 KB TX FIFO、2 KB OUT 环形队列与小请求队列；合计约 26 KB BSS；TinyUSB 任务中不做堆分配）。

**实现范围：** 本仓库已在可主机测试的纯 C 组件（`components/fido_u2f`、`components/fido_ctap2`）及固件粘合层（`components/fido_service`）中实现第一阶段 USB HID U2F/CTAP1（OpenSSH `ecdsa-sk`）与第二阶段最小 CTAP2（OpenSSH `ed25519-sk`/`ecdsa-sk`），同时保持 CTAPHID 传输与 USB 描述符不变。已实现 `authenticatorGetInfo`、`authenticatorMakeCredential`、`authenticatorGetAssertion`、`authenticatorReset`、最小 `authenticatorClientPIN` `getKeyAgreement`（协议 v1）、非驻留 ES256/EdDSA 凭据、`none` 证明与 `hmac-secret`；**不实现** PIN 输入/UV、PIN token、重试/锁定状态、驻留密钥、凭据管理、生物识别、largeBlobs、config、selection、BLE FIDO、厂商证明/PKI 或安全元件；详见下文专节。

**真机验证限制：** 准备此改动的环境中**未进行**真机、Linux/Windows/macOS 逐系统 USB 枚举/绑定以及 OpenSSH `ecdsa-sk`/`ed25519-sk` 端到端验证。主机单元测试和 ESP-IDF 构建只验证描述符字节、线协议分片、密码学测试向量、存储/计数器逻辑和静态不变量。请在真机上按以下清单验证后再视为枚举或 SSH 可用：

- **构建与主机检查（在仓库根目录）：**
  ```sh
  make -C tests clean test
  python3 tests/check_static.py .
  get_idf   # 或 source <esp-idf>/export.sh
  idf.py set-target esp32s3
  idf.py build
  ```
- **Linux：** 运行 `lsusb -v` 与 `lsusb -t`，确认只有一个配置且 `bNumInterfaces 3`、`wTotalLength 91`；查看各 `/sys/class/hidraw/hidraw*/device/report_descriptor`（FIDO 报告描述符应以 `06 d0 f1 09 01 a1 01` 开头）与 `/sys/class/hidraw/hidraw*/device/uevent`；用 udev 规则给桌面用户授权（例如匹配设备 `idVendor`/`idProduct` 并添加 `TAG+="uaccess"`）。可用 libfido2 的 `fido2-token -L` 探测 CTAPHID；第一阶段 U2F/CTAP1 服务运行后，可按下方手动端到端步骤验证 `ssh-keygen -t ecdsa-sk`。
- **macOS：** 运行 `system_profiler SPUSBDataType` 与 `ioreg -p IOUSB -l -w0`；确认三个 HID 接口已由 IOHID 绑定且 FIDO 接口可见。`fido2-token -L` 可用于描述符/CTAPHID 探测；第一阶段 U2F/CTAP1 服务运行后可按下方 OpenSSH 手动端到端步骤验证 `ssh-keygen -t ecdsa-sk`。
- **Windows：** 在设备管理器 → 人体学输入设备中确认键盘、复合与 FIDO HID 设备均已枚举（PowerShell 的 `Get-PnpDevice -Class HIDClass` 也可列出）。Windows 使用系统 HID 类驱动，无需 WinUSB/libusb；`libfido2` 工具使用 Windows HIDAPI 后端。USB HID U2F/CTAP1 已实现；请在真机上按下方 OpenSSH 手动步骤验证。
- **回归清单：** BIOS/UEFI 下的 Boot 键盘、6KRO/NKRO、鼠标报告 ID 2、键盘 Caps Lock LED 处理、USB 挂起/恢复（FIDO 通道被清除并需重新 `INIT`），以及 CTAPHID 通信期间键盘输入不中断。

#### U2F/CTAP1 认证器与 OpenSSH ecdsa-sk（第一阶段）

第一阶段认证器是非驻留 USB HID U2F/CTAP1 实现，足以支持 OpenSSH `ecdsa-sk`（P-256 ECDSA），代码分为可主机测试的纯 C 引擎（`components/fido_u2f/`）和固件粘合层（`components/fido_service/`）。

**线协议行为与状态字**

- **传输：** CTAPHID `MSG` 携带原始 U2F APDU，支持短格式与扩展格式。`VERSION`（`INS 0x03`、`P1=P2=0`、无数据）返回 `"U2F_V2"` + SW `0x9000`，**即使设备已禁用或存储失败**（能力探测；不提示、不计数、不涉及密钥）。`REGISTER`（`INS 0x01`）要求 64 字节 `challenge || application`；`AUTHENTICATE`（`INS 0x02`）要求 129 字节 `challenge || application || 0x40 || keyHandle(64)`。
- **状态字：** 成功 `0x9000`；禁用或确认失败/取消/超时 `0x6985`；APDU 数据/参数非法或密钥句柄被篡改/应用不匹配 `0x6A80`；`P1/P2` 错误 `0x6B00`；未知 `INS` `0x6D00`；非零 `CLA` `0x6E00`；长度截断/多余/超长 `0x6700`；存储/身份/计数器/内部错误 `0x6F00`。输入超过 1024 字节时直接返回 `0x6700` 而不解析。先做 APDU 结构校验，再校验身份/存储，最后判断禁用/确认策略（因此禁用时存储失败仍返回 `0x6F00`）。UI 状态屏在工作任务初始化/重置存储期间显示 `Initializing...`，fail-closed 时显示 `Storage error`。
- **仅检查与物理确认：** `AUTHENTICATE` `P1=0x07`（check-only）校验句柄但不提示、不签名、不推进计数器：启用时有效句柄返回 `0x6985`，无效/篡改/应用错误句柄返回 `0x6A80`，存储失败返回 `0x6F00`；禁用时在结构与存储校验通过后，无论句柄有效或无效都统一返回 `0x6985`，且不会解封密钥句柄。`P1=0x08`（不强制用户确认）被拒绝并返回 `0x6B00`：必须始终物理确认。`P1=0x03` 且句柄有效时返回 `FIDO_CTAPHID_HANDLER_DEFER` 并等待物理 Security Key 提示；确认后签名，Esc/取消/超时/拒绝/提示错误仅返回 SW `0x6985`，不产生签名且不推进计数器。
- **REGISTER 响应：** `0x05 || 公钥(65, 未压缩) || 0x40 || keyHandle(64) || 证明证书(DER, <=640 B) || DER ECDSA 签名` + SW `0x9000`；证明签名覆盖 `SHA-256(0x00 || appIdHash || challenge || keyHandle || 公钥)`。每设备证明密钥/证书在首次初始化时生成并保存在 NVS，重复 REGISTER 返回同一证书，直到重置凭据。
- **AUTHENTICATE 响应：** `0x01 || counter(4, 大端) || DER ECDSA 签名` + SW `0x9000`；签名覆盖 `SHA-256(appIdHash || 0x01 || counter || challenge)`。`appIdHash` 为 32 字节 U2F 应用参数（OpenSSH 使用 `SHA-256("ssh:")` = `e30610e8a162115960fe1ec223e6529c9f4b6e80200dcb5e5c321c8af1e2b1bf`）；确认提示只显示 `App ` 加其前 8 字节。
- **凭据密钥句柄：** 64 字节 = 魔数 `"FK"`、版本 `1`、标志 `0x01`（要求用户确认）、12 字节 nonce、P-256 标量的 32 字节 AES-256-GCM 密文、16 字节 GCM tag；AAD 绑定魔数/版本/标志和 `appIdHash`；封装密钥 = `HMAC-SHA256(master_key, "fido-kh-v1" || nonce)`。任何篡改、错误 appId 或错误主密钥都会认证失败并清零输出；标量校验拒绝 0、>= 群阶和非法值。
- **证明密钥与证书：** 封装的证明密钥（`"FA"`、版本 `1`、标志 `0x01`、nonce、密文/tag；密钥 = `HMAC-SHA256(master_key, "fido-att-v1" || nonce)`）；自签名 X.509 v3 证书（实测 410 字节，硬上限 640）主题/颁发者 `O=ESP32 Keyboard, CN=ESP32-S3 FIDO U2F Attestation`，有效期 `20260101000000`–`20460101000000`，随机 8 字节序列号（非零、最高位清零），BasicConstraints CA=false，KeyUsage digitalSignature，ECDSA-with-SHA256。生成后以及每次启动都会校验证书（解析、字段、关联封装密钥、自签名）；缺失/损坏时 fail-closed，不会静默重新生成。
- **NVS 布局（`fido` 命名空间）：** `meta`（44 B：`"FIDM"`、版本、初始化/启用标志、句柄/证明版本、32 字节主密钥、CRC32），`ctr`（12 B：`"FCTR"`、版本、保留、小端排他上界），`att_key`（64 B），`att_cert`（DER <=640 B）。首次初始化依次写入并提交 `att_key`、`att_cert`、`ctr`，最后写 `meta`；中断的首次初始化不会留下已初始化 `meta`，下次启动干净覆盖孤儿数据块。`meta` 已初始化后，任何同伴数据块缺失/损坏或 `meta` 损坏都会 fail-closed（不重新生成），直到重置凭据。4 个条目的数据负载约 530 字节，另加 NVS 头/对齐开销；写入时请预留至少一个空闲 4 KiB NVS 页。
- **签名计数器策略：** 持久化排他上界 `P` 初始为 256（首次启动发出 0..255，不再额外提交）；当前窗口用尽时，先写入并提交 `P += 256`，**然后**才返回新窗口第一个计数器值，确保掉电不会重新发出低于持久化上界的值。上界必须按 256 对齐且 <= `0xFFFFFF00`；最后窗口 `[0xFFFFFE00, 0xFFFFFF00)` 发出到 `0xFFFFFEFF` 后 fail-closed（`0x6F00`/`EXHAUSTED`），绝不回绕。计数器持久化失败时不产生签名、持久化上界不变，并令存储在重置/重新初始化前 fail-closed。重置凭据会以新主密钥/证书把计数器重置为 0（旧句柄 AEAD 失败）；恢复旧 NVS/flash 快照仍可能造成计数器回退（无硬件单调计数器）。
- **启用/禁用与重置：** 默认启用并持久化于 `meta`；对结构合法且存储正常的请求，禁用时 REGISTER 与 AUTHENTICATE（含 check-only）返回 `0x6985`，且不解封密钥句柄、不提示、不签名、不推进计数器；`VERSION` 仍返回 `U2F_V2`（APDU 结构错误与 `0x6F00` 存储错误优先）。重置凭据只擦除 `fido` 命名空间（`nvs_erase_all` + commit）并重新生成身份；其他 NVS 命名空间（`pwvault*`、键位、BLE、WiFi）不受影响；`nvs_flash_erase` 会擦除全部数据。
- **异步提示/工作任务、取消、栈归属与边界：** 专用 FreeRTOS 工作任务（12 KiB 栈、优先级 5）独占存储并执行全部重工作（存储初始化/校验、首次初始化 X.509/P-256 生成、重置/重建、启用策略持久化、计数器提交和签名操作）；主任务只创建原语/工作任务、在有限超时内通过二值信号量等待工作任务初始化完成并注册 UI 后端；GUI/drv_loop 任务绝不执行 NVS/加密/X.509 工作（重置凭据向工作任务投递重置作业并等待完成信号量，界面在此期间显示 `Resetting...`；启用/禁用同理）。存储/证书堆临时缓冲会清零并释放，工作任务/会话/请求/响应缓冲使用后清零；绝不记录密钥材料、密钥句柄或明文。工作任务发送现有模态提示，等待期间立即并每 100 ms 发送 CTAPHID KEEPALIVE `UP_NEEDED`（status 2，即使保活队列满也按节奏限流），仅在单次终态提示回调后提交响应。确认后的完成路径对已确认提示调用一次 `fido_ui_prompt_report_outcome()`：仅当最终 `0x9000` 响应被传输层接受时报告成功，内部/计数器/存储/通道失败报告失败；取消/超时提示绝不报告结果。CTAPHID `CANCEL`、`INIT` 重同步与 USB 复位/挂起会设置传输层 deferred-cancelled 标志并取消提示（对 UI 回调做有限等待），但不改变凭据 epoch；重置凭据额外递增凭据 generation/epoch、取消提示并投递工作任务重置/重建作业（不等待旧提示回调）。两种情况下迟到响应都会被拒绝，取消后绝不产生签名。传输层拥有 1024 字节延迟响应缓冲并通过握手复制。延迟请求受 `FIDO_U2F_MAX_APDU`/`FIDO_U2F_MAX_RESPONSE` = 1024 字节限制；超过 1024 字节的 CTAPHID `MSG` 直接返回短 `0x6700` 响应，不唤醒工作任务。编译期 `-Wframe-larger-than=2048` 约束每个 U2F/服务函数的栈帧（Xtensa 实测最大为 `fido_attest_validate` 的 720 B，相关 mbedTLS 最大约 400 B），在 12 KiB 工作任务栈中留有充足余量。

**原型安全警告（不可视为生产可用）：**

- 本次改动**不启用** Secure Boot、Flash Encryption、NVS encryption、eFuse 保护、JTAG/USB-JTAG 下载锁定或安全元件。32 字节主密钥以明文保存在 NVS `fido/meta`（封装证明密钥/证书在 `fido/*`），能读取 NVS 分区的人即可提取主密钥、解封/封装凭据句柄并冒充认证器。证明身份是本机自签名的原型身份，并非厂商预置；重置会更换它。
- 加固发布清单：启用带签名应用的 Secure Boot v2、release 模式 Flash Encryption、使用 HMAC/eFuse 保护密钥的 NVS encryption（或把主密钥放入外部安全元件）、关闭 UART/USB-JTAG 下载与 JTAG、锁定调试日志，并针对物理/故障注入攻击做验证。在此之前只用于非关键凭据的实验。
- **限制：** 实现第一阶段 U2F/CTAP1 与最小非驻留 CTAP2（`authenticatorGetInfo`/`authenticatorMakeCredential`/`authenticatorGetAssertion`/`authenticatorReset`、最小 `authenticatorClientPIN` `getKeyAgreement`、ES256 与 EdDSA、`none` 证明、`hmac-secret`）；不支持 PIN 输入/UV、PIN token、重试/锁定状态、驻留密钥、凭据管理/生物识别/largeBlobs/config/selection、BLE FIDO、厂商证明 PKI、安全元件、硬件单调计数器。**准备环境中未进行任何真机或操作系统端到端验证**；主机测试、静态检查和 ESP-IDF 构建不能替代真机/系统验证。

#### 最小 CTAP2 认证器、hmac-secret 与 OpenSSH ed25519-sk（第二阶段）

第二阶段通过现有 CTAPHID `CBOR`（`0x90`）命令加入最小 CTAP2，核心为可主机测试的纯 C 组件（`components/fido_ctap2/`），并复用同一工作任务/UI/传输粘合层。仅支持非驻留（non-resident）凭据与 `none` 证明；仅实现 `hmac-secret` 所需的最小 `authenticatorClientPIN`（`0x06`）`getKeyAgreement`（`0x02`）子命令（协议 v1）；**不实现** PIN/UV 输入、PIN token、重试/锁定状态、驻留密钥（`rk`）、凭据管理、生物识别、largeBlobs、config、selection、BLE FIDO、证明链/自证明或完整 WebAuthn。

**支持的命令与 getInfo 契约**

- `authenticatorGetInfo`（`0x04`）：`versions: ["FIDO_2_0"]`、`extensions: ["hmac-secret"]`、固定 16 字节 AAGUID `ESP32S3-FIDO2001`、`options: {plat:false, rk:false, up:true, uv:false}`、`maxMsgSize: 7609`、`pinUvAuthProtocols: [1]`、`maxCredentialCountInList: 8`、`maxCredentialIdLength: 161`、`transports: ["usb"]`、`algorithms: [{alg:-7,type:"public-key"},{alg:-8,type:"public-key"}]`；省略 `credMgmt` 和 `clientPin` 选项，`rk`/`uv`/`plat` 为 false。`pinUvAuthProtocols: [1]` 仅公布 PIN/UV 认证协议 v1（不支持协议 2），使 stock libfido2/OpenSSH 能在 `getKeyAgreement` 前选择密钥协商协议。由于本认证器不能设置/修改/校验 PIN 也不能签发 PIN token，省略 `clientPin` 选项；且因无 PIN 能力或 PIN 状态，不广播任何 PIN 元数据（key 13）。由于仅支持 `none`，不返回 attestation formats。GetInfo 在禁用或存储失败时仍可用，且不需要物理确认。
- `authenticatorMakeCredential`（`0x01`）：要求 `clientDataHash(32)`、`rp.id`（SHA-256 哈希）、`user.id`（1..64 字节）以及包含 ES256（`-7`）或 EdDSA（`-8`）的 `pubKeyCredParams`；`excludeList` 中的句柄按本 RP 解密匹配，匹配的 exclude 项仍会先运行物理确认提示（隐私行为），然后无论 UP 是确认、拒绝/取消还是超时都返回 `CREDENTIAL_EXCLUDED`（`0x19`）。`options.rk:true` 返回 `UNSUPPORTED_OPTION`（`0x2B`）；由于无内置 UV 且出现 `up` 时必须为 true，`options.uv:true` 与 `options.up:false` 返回 `INVALID_OPTION`（`0x2C`）；`rk:false`/`uv:false`/`up:true` 会被接受，未知选项键按缺省忽略（跳过其值）。任何 `pinUvAuthParam`/`pinUvAuthProtocol` 返回 `PIN_REQUIRED`（`0x36`）。每个新凭据即使未请求 hmac-secret 也会生成独立的 32 字节 `CredRandomWithUV` 与 `CredRandomWithoutUV`（规范 SHOULD）；flags bit1 记录其存在。确认后 authData = `rpIdHash(32) || flags(UP|AT，仅在请求 hmac-secret 时加 ED) || signCount(4)=0 || AAGUID(16) || credIdLen(2)=161 || credId || COSE 公钥 || 可选 {"hmac-secret":true}`；响应 = `{fmt:"none", attStmt:{}, authData}`。不创建驻留密钥或新 NVS 记录。
- `authenticatorGetAssertion`（`0x02`）：要求 `rpId`、`clientDataHash(32)` 与非空 `allowList`（句柄须匹配本 RP），否则在提示前返回 `NO_CREDENTIALS`（`0x2E`）。确认后 authData = `rpIdHash(32) || flags(UP|ED) || signCount(4，来自共享计数器) || 可选 hmac-secret 扩展`；签名覆盖 `authData || clientDataHash`（EdDSA 为原始 64 字节；ES256 为 DER，使用 SHA-256）；响应 = `{authData, signature, credential:{id, type:"public-key"}}`。`up:false` 返回 `UNSUPPORTED_OPTION`（`0x2B`，因为无 UP/预检断言有意不支持），`uv:true` 返回 `INVALID_OPTION`（`0x2C`），任何 `rk` 选项键（无论 true 还是 false）返回 `UNSUPPORTED_OPTION`（`0x2B`），未知选项键按缺省忽略，PIN 参数 `PIN_REQUIRED`（`0x36`）；禁用/存储失败返回 `OPERATION_DENIED`（`0x27`）/`OTHER`（`0x7F`），计数器提交失败返回 `OTHER`（`0x7F`）且不产生签名。没有 `getNextAssertion` 状态机：`0x08`/`0x03` 返回 `NOT_ALLOWED`（`0x30`）。hmac-secret 输入在提示前校验：`keyAgreement`（kty/alg/crv/x/y）畸形、点不在曲线上或 ECDH 失败返回 `INVALID_PARAMETER`（`0x02`）；缺少必需扩展字段返回 `MISSING_PARAMETER`（`0x14`）；`pinUvAuthProtocol` 出现且不为 1、`saltAuth` 长度不为 16 或认证标签不匹配返回 `PIN_AUTH_INVALID`（`0x33`）；先校验认证，再要求 `saltEnc` 解密为 32 或 64 字节（长度错误或解密失败返回 `INVALID_PARAMETER`）。凭据 flags 缺少 CredRandom 位时忽略该扩展（无输出、无 ED 标志、断言成功）。
- `authenticatorReset`（`0x07`）：参数必须为空 `{}`；需要物理确认；只擦除 `fido` NVS 命名空间（`nvs_erase_all` + commit）并重新初始化全新身份（新主密钥/证明身份，计数器从 0 开始），使 CTAP1 `FK` 与 CTAP2 `F2` 旧句柄全部失效。Reset 还会清零每次启动的密钥协商密钥对；下次 `getKeyAgreement` 会惰性生成新密钥。成功响应为状态字节 `0x00` 加 CBOR 空 map `0xA0`。
- `authenticatorClientPIN`（`0x06`）：仅支持协议 1 的 `getKeyAgreement`（`0x02`）子命令（键 1 `pinUvAuthProtocol` 缺省为 1；其他协议返回 `INVALID_PARAMETER` `0x02`）。无需物理确认、PIN 状态或存储，返回 `{1: COSE_Key}`（P-256 公钥：`kty 2`、`alg -25`、`crv 1`、32 字节 `x`/`y`）。私钥由工作任务惰性生成到工作任务自有内存，在同次启动内保持不变（重复调用稳定），从不写入 NVS 或日志。其他所有 clientPIN 子命令（`setPIN`、`changePIN`、`getPINToken`、`getPinRetries` 等）返回 `INVALID_SUBCOMMAND`（`0x3E`）；协议不为 1 时返回 `INVALID_PARAMETER`；缺少子命令返回 `MISSING_PARAMETER`（`0x14`）；非 map/错误类型/畸形 CBOR 返回 `CBOR_UNEXPECTED_TYPE`/`INVALID_CBOR`。不存在 PIN 重试计数、PIN token、UV 状态或锁定状态。
- 其他/不支持命令：凭据管理（`0x0A`）、生物识别注册（`0x09`）、largeBlobs（`0x0C`）、config（`0x0D`）、selection（`0x0B`）及未知命令返回 `INVALID_COMMAND`（`0x01`）。畸形/非规范 CBOR 返回 `INVALID_CBOR`（`0x12`），错误 CBOR 类型 `CBOR_UNEXPECTED_TYPE`（`0x11`），缺少必需参数 `MISSING_PARAMETER`（`0x14`），不支持算法 `UNSUPPORTED_ALGORITHM`（`0x26`）。CTAPHID 会先以 `INVALID_LENGTH`（`0x03`）拒绝 `BCNT > 7609`；服务层 `REQUEST_TOO_LARGE`（`0x39`）路径仅由直接传入超过 7609 字节请求数组的单元测试覆盖。UI Esc/拒绝映射为 `OPERATION_DENIED`（`0x27`），提示超时映射为 `USER_ACTION_TIMEOUT`（`0x2F`），主机传输层 CANCEL 则抑制 CTAP2 响应。
- **CBOR 编解码器：** 仅支持严格定长子集（无符号/负整数、带 UTF-8 校验的字节/文本串、数组、map、false/true/null），整数/长度必须最短编码，拒绝标签/浮点/不定长项（验证、reader peek/read 与 skip 路径都拒绝 major type 6），深度 <= 4、条目 <= 256、消息 <= 7609 字节，拒绝重复键并按 CTAP2 规范顺序排序 map 键（仅标量键、最多 64 个编码字节，按规范编码键字节逐字节字典序排序，即这些标量键的 major-type/length/lexical 顺序）；总请求上限 7609 字节，响应上限 2048 字节。
- **证明与 AAGUID：** 格式 `"none"` 且 `attStmt` 为空（CTAP2 不生成证明证书或证明链；第一阶段 U2F 证书/代码不变）。AAGUID 为固定公开常量 `45 53 50 33 32 53 33 2d 46 49 44 4f 32 30 30 31`（`ESP32S3-FIDO2001`），不是秘密，也不代表经过认证的 FIDO 元数据 AAGUID。
- **凭据句柄（161 字节，非驻留 non-resident）：** 魔数 `"F2"`（`0x46 0x32`）、版本 `1`、标志（bit0 EdDSA/ES256，bit1 CredRandom 对存在）、12 字节随机 nonce、AES-256-GCM 密文（129 字节）与 16 字节 tag。明文 = `algByte(1) || rpIdHash(32) || key(32；P-256 标量或 Ed25519 种子) || CredRandomWithUV(32) || CredRandomWithoutUV(32)`；封装密钥 = `HMAC-SHA256(master_key, "fido-c2-v1" || nonce)`；AAD = `"F2" || version || flags || rpIdHash || algByte`。新凭据总是保存两个 CredRandom 并设置 bit1；解包时若 bit1 为 0 则不暴露 CredRandom（用于测试忽略扩展）。任何篡改、错误 RP、错误主密钥、保留标志位或 ES256 标量校验失败都会 fail-closed（`FIDO_ERR_CORRUPT`）并清零输出。句柄格式与 CTAP1 `"FK"`（64 字节）不同，不会混淆。**不新增 NVS 记录**：`meta`、`ctr`、`att_key`、`att_cert` 与 `fido` 命名空间保持不变；CTAP2 复用同一主密钥与全局 `ctr` 计数器窗口。
- **EdDSA 实现：** ESP-IDF 分支的 mbedTLS 3.6.5 不支持 Ed25519 密钥生成/签名，因此 `components/fido_ctap2/fido_ed25519.c` 为自包含纯 C RFC 8032 实现（16 位 limb 的 TweetNaCl 风格域运算、SHA-512、基于 SHA-512 的标量约减、清零）。验证使用严格规范点解码（拒绝 y >= p、x=0 且 sign bit 置位）并拒绝小阶 A 与 R（`[8]P == identity`）。标量约减循环使用数据相关条件减法，**不是常量时间**。这是**原型软件实现**，未针对物理/故障/编译器侧信道加固；RFC 8032 向量 1–3、严格负向向量与独立 Python 生成的边界向量已在主机通过。ES256 沿用现有 mbedTLS P-256/ECDSA 路径。
- **hmac-secret 扩展（第二阶段，CTAP 2.0/2.1/2.3 协议 v1）：** MakeCredential 为每个凭据生成两个 32 字节 `CredRandomWithUV` 与 `CredRandomWithoutUV`（flags bit1）；请求 `extensions.hmac-secret:true` 时 MakeCredential 响应 authData 设置 ED 并包含 `{"hmac-secret":true}`。GetAssertion 接受扩展输入 map `{1: keyAgreement COSE_Key, 2: saltEnc, 3: saltAuth, 可选 4: pinUvAuthProtocol}`：`pinUvAuthProtocol` 缺省或为 1 均可，其他值返回 `PIN_AUTH_INVALID`（`0x33`）；`keyAgreement` 必须为 P-256 ECDH COSE 公钥（kty 2、alg -25、crv 1、32 字节在曲线上的 x/y），字段/kty/alg/crv/x/y 长度错误、点不在曲线上或 ECDH 失败返回 `INVALID_PARAMETER`（`0x02`）；缺少扩展字段返回 `MISSING_PARAMETER`（`0x14`）。`saltAuth` 必须为 16 字节且等于 `HMAC-SHA256(sharedSecret, saltEnc)[:16]`（常量时间比较；认证先于解密和 saltEnc 长度检查，因此坏 saltAuth 配任意 saltEnc 长度返回 `PIN_AUTH_INVALID`）；认证成功后，`saltEnc` 必须用 AES-256-CBC（zero IV、无填充）解密为 32 或 64 字节，否则 `INVALID_PARAMETER`（`0x02`）。`sharedSecret = SHA-256(ECDH P-256 x 坐标)`（32 字节），直接作为 AES-256-CBC 密钥与 HMAC-SHA-256 密钥。每个输出为 `HMAC-SHA256(CredRandomWithoutUV, salt_i)`（32 字节）并用 AES-256-CBC（zero IV）加密，原始密文字节串直接作为 authData 扩展值 `{"hmac-secret": bstr}` 写入（没有嵌套 `outputs`/`keyAgreement` map），同时设置 ED。凭据 flags 缺少 CredRandom 位时忽略该扩展（无输出、无 ED、断言成功）。与真实主机 stock libfido2/OpenSSH `ed25519-sk` 的 hmac-secret 互操作性**尚未验证**；主机测试使用独立 Python cryptography（P-256 ECDH、SHA-256、HMAC-SHA-256、AES-256-CBC）向量。
- **工作任务/UI/集成：** CTAPHID `CBOR` 请求进入同一主任务复制邮箱（7609 字节请求/2048 字节响应缓冲归工作任务所有，释放前清零）；TinyUSB 回调、临界区、主循环或 GUI 任务都不执行 CBOR 解析/密码运算。工作任务栈保持 12288 字节并启用 `-Wframe-larger-than=2048`；CTAP2 复用现有提示/KEEPALIVE/取消/epoch 机制（`FIDO_SERVICE_ACTION_CTAP2_REGISTER/LOGIN/RESET` 映射为 UI 动作 `Security Key`/`SSH Login`/`Reset Key?`）。UI 状态报告 `ctap2_supported=true`、`ctap2_enabled=enabled`、`pin_supported=false`，仅非驻留。U2F/CTAP1 路径、USB 键盘/NKRO/鼠标、BLE、NVS 布局与主密钥兼容性保持不变；Reset 后 CTAP2 句柄失效且共享计数器重启。
- **构建与内存说明：** ESP-IDF 5.4.3 构建使用由 ESP-IDF 5.4.4 生成的已提交 `sdkconfig`；构建期间非安全选项可能重新生成，安全选项保持关闭。IRAM 使用 16,383 / 16,384 字节（**仅剩 1 字节**），这是后续改动的残余风险：变更必须保持在 16,384 字节 IRAM 上限内，或将代码移至 flash。
- **诚实限制：** 仅存在最小无状态 `authenticatorClientPIN` `getKeyAgreement` 子命令；没有 PIN/UV 输入、PIN token、重试计数或锁定状态，也无驻留密钥（`rk` 保持 false）、凭据管理、生物识别、largeBlobs/config/selection、getNextAssertion/凭据枚举、证明链/PKI、BLE FIDO、完整 WebAuthn、硬件单调计数器，也未做生产级安全加固。`pinUvAuthProtocols: [1]` 仅公布协议 1（协议 2 不支持），且因不能设置或校验 PIN，不广播任何 PIN 元数据（key 13）。请勿宣称完整 FIDO2/WebAuthn 合规或 FIDO 认证。

**OpenSSH ed25519-sk / hmac-secret 手动端到端（未执行；无真机）：**

准备环境观测到的 `ssh -V` 输出：`OpenSSH_9.2p1 Debian-2+deb12u10, OpenSSL 3.0.22 25 Aug 2026`。没有连接 FIDO 真机，因此以下 ed25519-sk/CTAP2 项目均为 **Not run（无真机）**。有真机后请使用一次性密钥与测试账号：

1. 执行 `ssh-keygen -t ed25519-sk -f /tmp/id_ed25519_sk_test -C "esp32-ctap2-test"`：预期出现键盘 `Security Key` 提示；按物理 Enter 确认，检查公钥（`sk-ssh-ed25519@openssh.com ...`），并用 `ssh -vvv` 确认 CTAP2 `authenticatorMakeCredential`/`getInfo` 交互且日志无秘密材料。按 Esc 取消及超时必须不生成密钥文件。
2. 执行 `ssh-add /tmp/id_ed25519_sk_test`（设置 `SSH_AUTH_SOCK`）：签名时应出现 `SSH Login` 提示；按 Enter 确认并确认密钥已加载；Esc/超时必须失败且不产生签名。
3. 安装公钥后执行 `ssh -i /tmp/id_ed25519_sk_test -o IdentitiesOnly=yes user@test-host`：按物理 Enter 后应成功认证；测试默认非驻留（non-resident）行为、取消、超时以及 `ssh -vvv`（日志无秘密材料）。
4. 若主机协商 `hmac-secret`，验证独立的 proposal/response map（hmac-secret 输入 map 与原始密文 bstr 输出），并记录 stock libfido2 是否能与上述协议 v1 `sharedSecret = SHA-256(ECDH x)` 推导互通；若失败，请抓取 `ssh -vvv`，在宣称 hmac-secret 互操作前完成核对。
5. 回归：重复 `ssh-keygen -t ecdsa-sk -f /tmp/id_ecdsa_sk_test -C "esp32-u2f-test"`、`ssh-add` 与 `ssh -i /tmp/id_ecdsa_sk_test -o IdentitiesOnly=yes user@test-host`；确认第一阶段 U2F 仍正常且 authenticatorReset 会使旧密钥失效。完成真机测试前所有硬件项目均为 **Not run（无真机）**。

**测试与构建检查（在仓库根目录执行）：**

```sh
make -C tests clean test
python3 tests/check_static.py .
source <esp-idf>/export.sh   # ESP-IDF 5.4.x
idf.py set-target esp32s3
idf.py build
```

主机测试覆盖密钥句柄与证明固定向量/篡改、存储首次初始化顺序/掉电/故障注入/损坏/合法未初始化 meta/计数器/重启/耗尽/重置与命名空间隔离、U2F APDU/命令/状态字/确认结果/签名校验/计数器集成/畸形与模糊测试（最大 7609 字节）、延迟传输完成/取消/复位/INIT 重同步/KEEPALIVE、纯服务核心编排（存储初始化/重置/启用作业、提示结果/重复/过期回调、KEEPALIVE 节奏与有界取消、提示期间重置顺序、确认后成功/失败结果报告、禁用/存储策略、状态快照），以及 UI 提示取消/预留竞态/代际过期取消/事件投递失败路径；mbedTLS 主机源文件取自 ESP-IDF，不可用时测试会显式失败。

**OpenSSH 手动端到端步骤（尚未执行；请在结果报告中记录精确版本）：**

需记录：键盘固件提交/构建、主机系统（`uname -a`、`lsb_release -a` 或 macOS/Windows 版本）、OpenSSH（`ssh -V`）、`libfido2`/`fido2-token --version`（如使用）以及 USB 拓扑（`lsusb -v`/`lsusb -t`）。只使用测试主机/账号和一次性密钥。

1. 烧录固件，确认三个 HID 接口和 Linux udev `uaccess` 权限；可选执行 `fido2-token -L` 探测并记录输出。
2. 执行 `ssh-keygen -t ecdsa-sk -f /tmp/id_ecdsa_sk_test -C "esp32-u2f-test"`。预期键盘弹出 "SSH Register"（`App e30610e8a1621159`），按物理 Enter 确认。检查公钥（`sk-ecdsa-sha2-nistp256@openssh.com ...`）；再生成第二把密钥并确认不同。另测一次按 Esc 取消并确认未生成公钥；测试 30 秒超时。
3. 将公钥加入测试 SSH 服务器的 `~/.ssh/authorized_keys`。执行 `ssh -i /tmp/id_ecdsa_sk_test -o IdentitiesOnly=yes user@test-host`；预期出现 "SSH Login"，仅在物理 Enter 后成功，Esc/超时失败；`ssh -vvv` 应显示 `sk-ecdsa-sha2-nistp256@openssh.com` 协商与认证（确认日志无秘密材料）。
4. 重复认证并确认状态界面签名计数器递增；重启键盘后确认同一密钥仍可认证且计数器从持久化窗口继续（除非重置，否则不会回到 0）。可选使用 `ssh-add`/agent 流程验证提示。
5. 运行 Security Key → 重置凭据（Enter 确认）；确认旧 SSH 密钥被拒绝、状态计数器重新开始、新的 `ssh-keygen -t ecdsa-sk` 提示可用。测试禁用：REGISTER/AUTHENTICATE 无提示直接失败（`0x6985`），VERSION 仍可用；重新启用后验证恢复成功。测试提示期间 CTAPHID `CANCEL`、USB 挂起/恢复或拔插：提示关闭，主机收到失败且没有签名。
6. 恢复默认状态（重新启用、重置测试凭据）并记录所有结果；目前所有真机端到端项目均为 **Not run（无真机）**。

### BLE / iOS HID 兼容性

Issue #55 报告 iOS/iPadOS 通过 BLE 可配对/绑定键盘，但按键报告未送达。BLE HID 传输存在两个可能导致该行为的 HOGP 兼容性缺口：

- 此前会发布三个独立的 BLE 报告映射/HID 服务（键盘、NKRO、鼠标），而不是发布与 USB 复合接口一致的单复合 HID 服务/报告映射（键盘 Report ID 1、NKRO ID 5、鼠标 ID 2）。
- 在 ESP-IDF 分支的 `ble_hidd.c` 中，HID 服务声明已使用 `READ_ENCRYPTED` 注册，输入 Report CCC 写入已使用 `WRITE_ENCRYPTED` 注册，但其余 HID 特征值（例如 Report Map、Report、HID Information、Protocol Mode 和 Boot 报告）、Boot CCC 以及报告引用/描述符属性仍使用明文权限。

本修复发布单一复合 BLE 报告映射，将所有 BLE 输入报告通过该单一报告映射索引路由，并使用链接器包装（`ble_hid_security.c`）在服务注册前把剩余的 HID 特征值、Boot CCC 和报告引用/描述符权限升级为加密读写。它不修改 ESP-IDF 或 USB 描述符。这些 HOGP 缺口是否就是 Issue #55 的根因仍属待验证假设，需要在 iOS/iPadOS 真机上确认；Issue 中已报告配对/绑定本身可以成功。

主机回归测试覆盖单报告映射、BLE 报告路由、加密 HID 属性权限和链接器包装接线。**准备此修复的环境中尚未进行 iPhone/iPad 真机验证。** 在确认 iOS/iPadOS 支持可用前，请先完成以下手动验证矩阵：

| 项目 | 手动步骤 | 预期结果 | 结果 |
|------|----------|----------|------|
| 配对 / 绑定 | 在 iPhone/iPad 蓝牙设置全新配对并完成绑定 | 设备绑定并显示为已连接 | Not run（无 iOS 真机） |
| 基本按键 | 在备忘录或文本框中输入字母 | 每个按键按顺序出现一次 | Not run（无 iOS 真机） |
| 修饰键 | 输入 Shift+字母；切换 Caps Lock；使用 iOS 支持的 Ctrl/Alt/GUI 组合键 | 修饰键状态与物理按键一致并能正常释放 | Not run（无 iOS 真机） |
| 编辑键 | 按 Enter、Space、Backspace、Tab | 触发对应的编辑操作 | Not run（无 iOS 真机） |
| 释放 / 无卡键 | 按住再释放多个按键；在未按住按键时断开连接 | 释放后没有重复或卡住的按键 | Not run（无 iOS 真机） |
| 鼠标 | 绑定鼠标移动/按键键码，移动光标、点击并滚动 | 指针移动、按键点击、滚轮/水平滚动正常 | Not run（无 iOS 真机） |
| NKRO | 切换 NKRO 并按多键组合 | 组合中的所有按键均被识别 | Not run（无 iOS 真机） |
| 重连 | 重启键盘，再从 iOS 蓝牙设置重连 | 已绑定键盘免重新配对即可重连并输入 | Not run（无 iOS 真机） |
| 主机回归 | 在 Android/桌面系统上重复 BLE 基本输入；通过 USB Boot 与复合接口输入 | 原有 Android/桌面 BLE 与 USB 行为保持不变 | Not run（无硬件） |

### 构建流程
固件基于 esp-idf 5.4 构建。为支持多设备同时连接，本项目对 esp-idf 进行了修改，相关 PR 已提交但尚未合并。修改后的 esp-idf 可从此 [分支](https://github.com/paul356/esp-idf/tree/hid-multiple-conn-support) 下载。若已配置好 esp-idf 环境，请执行以下命令构建固件（注：`get_idf` 为进入 esp-idf 环境的 bash 别名）。

```
git clone https://github.com/paul356/esp32_keyboard.git
get_idf
idf.py set-target esp32s3
idf.py build
idf.py flash # 请按住 BOOT 键使 ESP32S3 进入下载模式
```

在 `build` 目录下可找到固件文件 `esp32_keyboard.bin`，将其烧录到 ESP32S3 开发板即可。注意：本项目复用了 ESP32S3 的 TX0/RX0 引脚，默认情况下 UART0 不会输出调试日志。

**Flash 布局迁移：** 固件现已面向 8 MB flash，提供两个 0x3f0000 的 OTA 应用分区（`ota_0` 位于 `0x10000`，`ota_1` 位于 `0x400000`）。此前使用旧 4 MB 布局（`ota_1` 位于 `0x200000`）烧录的键盘，必须通过 USB 完整重新烧录新的分区表和固件（按住 BOOT 键执行 `idf.py flash`）；仅从旧布局进行 OTA 更新不够。`nvs`、`otadata` 与 `phy_init` 的偏移保持不变，因此现有 NVS 数据仍位于原地址。完整重刷后，双 OTA 更新将在 8 MB 布局上正常工作。

### 许可证
tmk_core 和 quantum 采用 GPL-2.0 或更高版本授权。新增代码采用 GPL-3.0 或更高版本授权。具体许可证信息请参阅各文件。
