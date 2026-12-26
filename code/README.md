# EC-I3588J 相机与独立云台控制

在 Windows 的 VS Code 中连接 `ec3588`，选择远程文件夹 `/home/firefly/LUSTER/Camera/code`，在远程终端运行以下命令。程序通过 eth1 访问 `192.168.1.168:80`，核对 MAC `bc:07:18:03:c2:f5`。当前主机已具备编译和运行所需组件。

## LUSTER凌云光上位机

在 EC-I3588J 的图形桌面终端或 VS Code 的 Remote SSH 终端执行以下命令。已经编译完成时，直接运行最后一行即可。

```bash
cd /home/firefly/LUSTER/Camera/code
make studio
./ipc_gui
```

- **显示位置** 默认使用当前图形会话。未设置 DISPLAY 和 WAYLAND_DISPLAY 时程序尝试使用主机的 X11 桌面 `:0`。若 SSH 启用了 X11 转发但希望在主机上显示，执行 `DISPLAY=:0 ./ipc_gui`。本地需有可用桌面和显示器。F11 切换全屏。
- **设备** 启动时检测 eth1 相机并列出 USB 串口。不会自动开启预览、控制镜头或打开云台串口。点击顶部刷新可重新检测。若相机未就绪，请先检查相机供电、接线和 eth1 的 IP，再用 `./ipc check` 核对。需要密码的接口沿用现有 CLI 凭据文件。新机器请先在终端执行 `./ipc passwd save`。
- **预览和录像** 预览使用辅码流。录像默认保存主码流，按需改为辅码流。时长填秒数，0 表示手动停止。预览中开始录像会先结束原预览进程，再以边录边看模式启动，过渡时可能短暂黑屏。收到首个有效关键帧后才显示红色 REC。停止录像后，如之前正在预览，会恢复单独预览。查看运行记录确认保存结果。关闭窗口会先确认并尝试收尾。
- **Windows 浏览器预览** 在开始预览或录像前勾选“同步网页预览”。在 VS Code 转发 8088 端口，并在 Windows 浏览器访问转发地址。网页只显示画面，不接受控制指令。若只在 HDMI 查看，取消该选项可省去 JPEG 编码。
- **拍照和文件** 录像期间也可以拍照。照片和录像保存在 `photos/`、`videos/`。点击顶部“影像库”，默认混排照片和录像，按时间从新到旧显示。使用程序默认文件名时按抓拍或录像开始时间排序，其他文件按修改时间。单击列表可直接查看 JPEG、PNG 或回放 H.264 / H.265 MKV 录像。照片支持滚轮缩放、拖动平移、双击切换原始大小和适应窗口。录像支持暂停、定位、重播。未完成的录像和临时片段不会列出。保存后可点刷新。
- **镜头控制** 按住拉远、拉近、聚焦 − 或聚焦 + 可持续调节。松开、切走窗口、按 Esc 或“停止镜头”会请求停止。极短点击可能在完成相机检查前结束，此时不会启动。主机若未保存凭据，先执行 `./ipc passwd save`。请确认相机网络稳定，若停止未确认，请立即检查设备，必要时执行 `./ipc ptz stop`。
- **自动聚焦** 默认为关闭。勾选后，首次预览、变焦结束、独立云台方向键或方向按钮松开，都会在画面稳定后自动检查中心。短时间连续移动只处理最后一次松开。移动中不反复搜焦。完成一轮后，中心区域构图明显改变会触发复核，不能保证跟随移动目标。手动调焦或按 Esc 后不会立刻自动改回，下次移动或重新勾选即可恢复。
- **点选和中心对焦** 选中自动聚焦后，在预览上点选目标边缘或文字。绿框为本轮选区，灰度小窗显示局部细节。点击“中心对焦”可随时单独发起一次测焦，无需勾选。操作镜头或云台可中断自动调节。按 Esc、点“停止镜头”、关闭自动聚焦、切换窗口或结束预览也会取消。
- **测量方法** 上位机优先从主码流硬解后的原始亮度平面取样，宽高均为原图的四分之一。使用多帧中位数、粗细步长和换向补偿。当前 1520×1520 码流经过实机调校，自动模式会在检测到充足细节时保持镜头位置。手动点选仍会主动搜索。静止目标更适合此方法。提示中的百分比表示本轮相对初始样本的清晰度分数变化，不是合焦概率。
- **对焦限制** 录像时或主码流初次取样失败时，改用高清抓拍测焦，速度会受取图延迟影响。取样不写入影像库。测量中断、低纹理或画面变化过大时会停止。相机未提供可用的绝对焦点位置，限时搜索不能保证回到峰值。提示到达边界或目标仍模糊时，可手动粗调后再点选。录像会记录实际镜头动作。命令行 `ptz autofocus` 仅调用厂商的辅助聚焦接口，独立于上述主机算法。
- **独立云台** 核对端口确实连接云台，设好间隔并点“连接”。串口打开只能证明主机可以使用适配器。方向按钮或键盘方向键按住移动，松开、切走窗口或按空格停止。编辑数值时方向键归输入框使用。Ctrl+C 在控制窗口中可断开云台串口。连接时同一端口不能再启动第二个运动任务。另一终端可执行 `./ipc gimbal stop --port /dev/ttyUSB0`，按实际端口替换。
- **设备设置** 可查询设备信息和时间、同步主机时间、调整拍照、编码、图像及高级图像参数。连续值用滑块或数字框调整，码率和关键帧间隔可通过输入大数扩展滑块范围。分辨率、视频编码、快门档位等使用下拉列表。自动模式下部分手动项不可用。调整仅暂存在当前页，切页前先应用，或用“撤销更改”恢复本页读取值。提交前弹窗复核，随后回读结果。预览或录像期间界面只允许查看设置。不要在其他终端并发写入设备设置。
- **使用帮助** 顶部“帮助”或 F1 打开操作指南。界面中可按主题查看拍照、录像、聚焦、回放、设备设置、云台操作和故障处理。
- **运行记录** 只保留当前进程最近的操作结果，未改系统日志。界面与命令行都可独立启动，没有新增常驻后台服务。

### 开发和硬件加速

界面使用 C++17、Qt 6 Widgets、CMake。每个命令由 QProcess 异步运行同目录的 `ipc`，无 shell 拼接。镜头和底座各有独立停止路径。镜头使用 `./ipc ptz hold 动作` 工作进程，Qt 按住期间每 85 毫秒通过管道续期，释放立即通知停止。管道关闭、信号中断或约 400 毫秒无心跳也会请求停止。网络不可用时仍可能无法及时停止。原先的命令行定时动作保持不变。云台使用持久管道，Qt 约每 60 毫秒发一次按键状态，串口端按设定的间隔发送动作。方向心跳空缺约 220 毫秒后尝试停止，需松开再按。掉电、拔线或强制杀死串口进程仍可能无法送出停止帧。

录像独立封装收到的压缩视频数据。预览对 H.264、H.265 优先使用板端 GStreamer 的 mppvideodec 与硬件图像转换，预览尺寸限制在 1280 × 800 以内，保持宽高比，不限制录像分辨率。Qt 通过当前用户私有的本机 socket 接收 BGRX 帧，慢速显示可以丢弃过期预览帧。硬件插件缺失、初始化失败或持续没有图像时会尝试切换 FFmpeg 软件解码。实际启用的解码器显示在预览画面左下。

本机单独运行原厂 GStreamer MPP 插件也出现过退出时的 mpp_frame_deinit 提示。模拟测试通过完整解码校验，但仍应实测相机流和长时间录像。需对比软件解码时，可用 `IPC_PREVIEW_SOFTWARE=1 ./ipc_gui` 或 `IPC_PREVIEW_SOFTWARE=1 ./ipc preview hdmi`。该变量只影响本次运行。

- `make` 只构建命令行。 `make studio` 同时构建界面和命令行。切换到纯软件构建时先执行 `make clean` 再执行 `make WITH_MPP=0 studio`，切回时同样先清理再重新构建。
- 本机已装 qt6-base-dev 和 cmake。GStreamer 开发包 libglib2.0-dev、libgstreamer1.0-dev 和 libgstreamer-plugins-base1.0-dev 已在工程 .deps/sysroot 下解包，未升级系统驱动。Makefile 也支持通过 pkg-config 找到系统开发包。
- 在 code 中依次运行 `make test`、`make test-video`、`make test-preview-hw`、`make test-ui-video`。最后一项包含 `make test-ui` 的离屏交互回归和通过界面启动的硬解录像回环。测试使用模拟数据和伪终端。视频测试会共用端口和视频任务锁，请不要并行运行或与实际录像同时执行。

### 公司静态 Logo 与恢复方法

GUI 内置未改字样的 `gui/assets/logo.png`。启动位图 `branding/luster.bmp` 保留原厂 500 × 501、24 位、自上而下的 BMP 封装，黑色底，完整字标等比缩放后居中。设备树引用的 `/boot/logo.bmp` 和 `/boot/logo_kernel.bmp` 已替换。原始副本在主机 `/boot/luster-original/`。未修改内核、设备树、启动参数、动画或桌面壁纸。

核对当前部署不需要写入。以下命令均在 code 中执行，两个 cmp 都没有输出且退出状态为 0 表示内容一致。

```bash
cmp branding/luster.bmp /boot/logo.bmp
cmp branding/luster.bmp /boot/logo_kernel.bmp
```

只有需要恢复原厂静态图时才执行 `bash branding/boot-logo.sh restore`。重新生成和部署公司位图分别使用 `bash branding/boot-logo.sh build` 和 `bash branding/boot-logo.sh install`。安装和恢复会使用 sudo 写启动分区，脚本仅适用于本机已核实的原始位图，自动检查备份，不自动重启。请先结束录像、退出应用，待正常重启后观察实际显示。重新刷写启动分区可能覆盖图片和备份，请另存备份。

## 快速入门

```bash
cd /home/firefly/LUSTER/Camera/code
make
./ipc --help
./ipc check
./ipc info
./ipc time
./ipc temp
./ipc photo
```

`check` 显示直连网口和本次开机以来的累计断链次数。`info` 查询设备名称、固件、网络、主码流和外设状态。`photo` 将原始 JPEG 保存至程序旁的 `photos/`，也可执行 `./ipc photo ./photos/test.jpg` 指定文件。程序检查 JPEG 首尾和完整解码结果，不重新压缩，不覆盖同名文件。

**实测链路曾反复断开。** 可以用另一个终端执行 `watch -n 2 ./ipc check`，用 Ctrl+C 退出。若计数持续增加，先检查网线、接口接触和相机供电，避免在不稳定时控制镜头或开始重要录像。可用 `journalctl -k -b | grep 'eth1: Link' | tail -20` 查看近期记录。软件无法补回断网期间未收到的帧。

## 录像和实时预览

| 需求 | 远程终端命令 |
| --- | --- |
| 只录 30 秒 | `./ipc record --seconds 30` |
| 录制 60 秒并在主机显示 | `./ipc record --seconds 60 --view hdmi` |
| 录像并在两端预览，直到主动停止 | `./ipc record --view both` |
| 指定文件名，浏览器预览 | `./ipc record --file ./videos/experiment.mkv --view web` |
| 改为录辅码流 | `./ipc record --stream sub --seconds 20` |
| 从同一主机另一个终端结束录像或预览 | `./ipc record stop` |
| 只预览 | `./ipc preview hdmi`、`./ipc preview web` 或 `./ipc preview both` |

录制在前台运行，原终端按 Ctrl+C 也可以停止。等待原终端提示文件已保存后再退出 SSH。一个 Linux 用户同一时间运行一个视频任务，边录边看要用同一条命令的 `--view`。录像期间仍可在第二个终端查询和拍照。请不要同时修改相机密码、系统时间或编码配置。

- 默认按 UTC 时间命名，保存在程序旁的 `videos/`。自定义文件名须以 `.mkv` 结尾，父目录须已存在。同名文件不覆盖。时长参数为 1～604800 整秒，省略时一直录到停止。文件由主机保存，不写相机存储卡。
- 录制使用 RTSP over TCP，默认直接封装主码流视频，不转码、不录音。程序跳过建连初期的缓存，等到新的关键帧时显示“开始录制”，按视频时间戳计时。建连和等关键帧也需要时间。中断时请检查终端提示，已收到数据的未完成文件保留为 `.mkv.part-XXXXXX`。遇到断流不会拿其他画面补帧。
- 预览在独立进程解码辅码流，HDMI 和浏览器共用解码结果。浏览器跟不上时允许跳过预览帧，主码流仍独立写盘。预览分辨率、取景比例及帧率可能与保存视频不同。实际流畅度受相机输出、网络和显示端影响。
- HDMI 使用主机本地桌面 `:0`。显示器需要接到 EC-I3588J 并进入图形桌面。关闭窗口或按 Esc 会关闭本地预览，已启动的录像继续。没有显示器时可选 `web`。
- Windows 预览需要转发端口。先运行带 `--view both` 或 `--view web` 的命令，在 VS Code 底部“端口”面板选择“转发端口”，填 `8088`。用浏览器打开显示的本地地址，一般为 `http://127.0.0.1:8088/`。若本地端口改为其他值，请使用实际地址。浏览器显示实时 MJPEG，录像结束后连接关闭，下次重新打开或刷新。
- 如果不用 VS Code 转发，在 Windows PowerShell 另开窗口执行 `ssh.exe -N -L 127.0.0.1:8088:127.0.0.1:8088 ec3588`，保持窗口运行。两种转发方式选一种。预览端口仅绑定主机回环地址，不要开放到局域网或公网。

## 设备时间、温度和密码

`./ipc time` 显示相机时间（统一换算为北京时间）、与主机相差的秒数和 NTP 状态。`./ipc temp` 读取设备返回的 temp，按摄氏度显示。厂商未注明传感器安装位置，不代表环境温度或场景温度。

下列操作会写设备，按需要单独执行。手动校时会切换相机到手动同步模式。程序用 UTC 时间戳传输，不会把主机的时区当成北京时间。先执行 `date -u` 确认主机时钟正确。

```bash
./ipc time sync --apply
./ipc time set '2026-12-24 14:00:00' --apply
```

第一条使用当前主机时间，第二条示例指定北京时间。两种方式选一种，成功后会自动回读。没有改时区和 NTP 服务器的命令。

- 当前凭据已保存。`./ipc passwd save` 只更新主机上保存的现有 Web 密码。换相机或从网页改密后，用这条命令重新输入。密码经过设备验证后才写入。
- `./ipc passwd change --apply` 会修改设备管理员密码。按提示输入两遍新密码，验证新密码后再同步本地文件。客户端允许 6～63 个非空格可见 ASCII 字符，还会检查 RTSP 编码后的长度。固件可能有更严格的规则。若改密响应丢失，先在 Web 端确认密码，再用 `passwd save`，不要连续重试改密。
- RTSP 认证需要原密码，因此主机将其明文保存在可执行程序旁的 `.ipc-secret`，权限 600，已被 Git 忽略。不要分享该文件或把密码放入命令行。命令行历史、运行参数和正常日志中不会打印凭据。厂家 HTTP 接口传输新密码时使用明文，抓拍接口实测不要求登录，建议只在可信直连网络使用。

## 相机参数

以下五条仅查询。先看当前值和可选尺寸，避免把主码流参数当成抓拍参数。

```bash
./ipc config photo
./ipc config main
./ipc config sub
./ipc config image
./ipc config advanced
```

| 目标 | 可设置参数 |
| --- | --- |
| photo  抓拍 | `size=宽x高`、`quality=0..5`，质量等级与网页滑条对应 |
| main / sub  主、辅码流 | `size`、`fps` 帧/秒、`bitrate` kbps、`gop` 关键帧间隔帧数、`rc` 0 可变 / 1 固定码率、`profile` 0 Baseline / 1 Main / 2 High、`codec` 1 H.264 / 3 MJPEG / 5 H.265 / 6 H.265+ |
| image  公共图像参数 | `contrast`、`sharpness`、`saturation`、`hue`、`gamma`、`brightness` 为 0～255，`ae` 和 `awb` 为 0 自动 / 1 手动。另有背光补偿 blc、曝光策略 ae_priority、快门 exposure / max_exposure、白平衡 awb_scene 和 red / green / blue、增益 gain、去雾 defog、防抖 stabilize 等。只接受设备实际返回的参数，本机未返回 brightness。 |
| advanced 高级图像 | wdr 宽动态、hlc 强光抑制、denoise2 和 denoise3 降噪、flicker 防闪烁、lowlight 低照增强、color 日夜色彩、mirror 镜像、flip 翻转、ldc 畸变校正及 ldc_ratio / ldc_x / ldc_y。具体选项及范围见 image_fields.h。 |

**下面命令是修改示例，执行会改变设备设置。** 部分设置可能造成相机重启或需要重启后生效。程序不主动重启，写入后会回读核对。画质参数可能同时影响拍照和视频。协议列出的编码类型不一定全部适用于当前设备。

```bash
./ipc config photo size=3000x3000 quality=3 --apply
./ipc config main fps=15 bitrate=6144 gop=50 --apply
./ipc config sub size=704x576 fps=25 --apply
./ipc config image contrast=128 sharpness=128 --apply
```

抓拍采用该固件网页使用的独立通道 255，质量对应 encode_profile。主、辅码流通道分别是 0、1。程序只接受设备 pixel_list 声明的尺寸，帧率只采用当前通道上报的 max_framerate 上限。上次主码流 3500×3500、辅码流 704×576 均上报 25 帧/秒。切换编码或分辨率后应先应用并重新读取。未返回可信上限时帧率只读。写入时保留必需的 encode_type 或 antiDIS，回读不一致会报错。

## 独立云台控制（USB 转 RS-485）

先区分两条独立的控制路径。

| 对象 | 命令 | 接口 |
| --- | --- | --- |
| 底座云台，改变整台相机朝向 | `./ipc gimbal` | USB 转 RS-485，直接发送二进制帧 |
| 相机模组，变焦和聚焦等 | `./ipc ptz` | eth1 上的 HTTP_CGI |

**独立云台不经过相机，不需要相机登录密码，拔掉相机网线也可单独使用。** 支持能自动切换收发方向的 USB 转 RS-485 适配器。按设备接线标识连接 RS-485 总线，并按厂家要求给云台供电。适配器的 USB 端插在 EC-I3588J 上。

### 查串口、预览和首次试机

在远程终端先执行以下命令。它们不会打开串口或驱动云台。

```bash
cd /home/firefly/LUSTER/Camera/code
./ipc gimbal list
./ipc gimbal --help
./ipc gimbal up --count 5 --interval 100 --dry-run
```

若没有设备，请在主机检查 USB 转 485 是否已插好，可用 `lsusb` 和 `ls -l /dev/serial/by-id/` 核对。列表只展示系统发现的串口，不能识别串口另一端是不是这台云台。只有一个 USB 串口时会自动选择，多于一个则要求指定 `--port`。支持 `/dev/ttyUSB数字`、`/dev/ttyACM数字` 或指向它们的稳定别名。

**以下命令会直接发送指令。** 确认云台可安全运动、线缆有余量后再执行。先用一帧核对方向，以下端口仅为例子，按上一步的实际结果替换。多台设备时，启动和停止请用同一个端口。

```bash
./ipc gimbal up --port /dev/ttyUSB0 --count 1 --interval 100
```

若只有这一个 USB 串口，可以在确认方向后按需选择下一条命令。每条独立执行。

| 需要的动作 | 命令 | 运动帧到停止帧的计划时长 |
| --- | --- | --- |
| 向上 | `./ipc gimbal up --count 5 --interval 100` | 500 毫秒 |
| 向下 | `./ipc gimbal down --count 5 --interval 100` | 500 毫秒 |
| 向左 | `./ipc gimbal left --count 10 --interval 80` | 800 毫秒 |
| 向右 | `./ipc gimbal right --count 10 --interval 80` | 800 毫秒 |
| 单独停止或提前结束正在运行的连发 | `./ipc gimbal stop` | 尽快发送一帧停止 |

**停止方法** 当前终端按 Ctrl+C，或者在同一用户的第二个远程终端执行 `cd /home/firefly/LUSTER/Camera/code` 后执行 `./ipc gimbal stop --port /dev/ttyUSB0`。这会通知正在连发的进程取消剩余帧并发送停止帧；空闲时会单独发送停止帧。`./ipc stop` 和 `./ipc ptz stop` 只针对相机模组。

### 用方向键控制独立云台

两种方式共用同一个串口，同一时间选一种。先在 EC-I3588J 的工程目录演练。加上 `--dry-run` 后不需要接适配器，屏幕会显示运动方向、帧数和停止帧，串口不会打开。

```bash
cd /home/firefly/LUSTER/Camera/code
./ipc gimbal keys --dry-run
```

| 使用的键盘 | 演练 | 实际控制 |
| --- | --- | --- |
| Windows 键盘，在 VS Code 的 Remote-SSH 集成终端运行 | `./ipc gimbal keys --dry-run` | `./ipc gimbal keys` |
| 直接接在 EC-I3588J 上的键盘，使用 HDMI 桌面 | `./ipc gimbal keys --local --dry-run` | `./ipc gimbal keys --local` |

- **按住 ↑ ↓ ← →** 向对应方向连发，默认每 50 毫秒发送一帧。换向时先发停止帧。松开当前方向键就发停止帧，无需等下一个间隔。空格只停止，Ctrl+C 停止并退出。测试时松开方向键应能看到 `stop`。
- **Windows 远程终端** 启动后请看提示。出现“终端已启用松键事件”说明终端确认支持按键释放。若提示 120 毫秒超时，程序只能根据方向键重复输入推断松开，按住初期也可能短暂停顿。可在 VS Code 设置中启用 `terminal.integrated.enableKittyKeyboardProtocol` 并新开远程终端重试。详见 [VS Code 终端更新](https://code.visualstudio.com/updates/v1_109#_new-vt-features) 和 [Kitty 按键事件](https://sw.kovidgoyal.net/kitty/keyboard-protocol/#report-event-types)。
- **主机本地键盘** 要求主机已登录图形桌面。可在主机终端或 SSH 中启动 `--local`。点击主机 HDMI 桌面上的 Gimbal 窗口，使它获得焦点。窗口仅接收自己的按键，切走或关闭时发停止帧。
- **串口与连发间隔** 例如 `./ipc gimbal keys --port /dev/ttyUSB0 --interval 80`。间隔可设 30～1000 毫秒，只改变发帧频率。键盘模式由按住时长决定帧数，不接受 `--count`。可在另一个终端执行 `./ipc gimbal stop` 结束控制，多串口时追加相同的 `--port`。
- **意外中断** 支持松键事件的终端在报告失焦时停止。等待首次按键重复期间会检查连接，约 450 毫秒无响应或 1.2 秒未开始重复会停止。连发开始后，约 450 毫秒未收到按键重复也会停止。此时请松开后再按。若关闭了系统按键自动重复，长按可能提前停止。网络、串口和机械响应会带来实际延迟。

### 定次连发时序和原始数据

- `--count` 为运动帧连发数，默认 1，不含末尾的停止帧。单独的 stop 无需指定次数。
- `--interval` 或 `--interval-ms` 为相邻帧目标起点间隔，默认 100 毫秒。9600 波特、8N1 每字节占 10 位，7 字节约需 7.29 毫秒。程序接受 30～1000 毫秒，单次连发的计划时长最多 60 秒。这是程序设定的限制。
- 第一个方向帧立即发出，最后一个方向帧后再等一个间隔发送停止。因此 5 × 100 毫秒对应 0、100、200、300、400 毫秒各一个运动帧，500 毫秒一个停止帧。Linux 调度、USB 缓冲和机械响应会带来误差。连发次数不能直接换算为角度，等时反向也不保证复位。
- 指令来自 `PZT相机/PZT相机/云台/上位机/指令.jpg`，固定地址 01、速度字节 0x20。使用 9600 波特、8 个数据位、无校验、1 个停止位，无流控。程序只设置主机端口的本次通信参数，结束时尝试恢复原串口参数。

| 动作 | 发送的 7 个字节（十六进制） |
| --- | --- |
| up | `FF 01 00 08 00 20 29` |
| down | `FF 01 00 10 00 20 31` |
| left | `FF 01 00 04 20 00 25` |
| right | `FF 01 00 02 20 00 23` |
| stop | `FF 01 00 00 00 00 01` |

同一串口的第二个运动请求会被拒绝。程序在正常结束、Ctrl+C、SSH 挂断或写入异常时会尝试停止。资料中未给出运动应答，串口写入成功只说明主机完成了发送。断电、拔线、USB 故障或强制杀死进程时不能保证停止，请目视确认并保留现场停机手段。

模拟测试位于 `../test_code/test_gimbal.py` 和 `../test_code/test_gimbal_keys.py`。测试版 ipc_test 只允许 Linux 伪终端，实机版 ipc 只允许 USB 串口。测试验证五组字节、串口 9600 8N1 设置及恢复、连发次数及计时、方向键按下和松开、超时、窗口失焦、第二终端停止、互斥、中断和拔线。尚未做实体云台运动验证。

## 相机模组的 PTZ 控制

`./ipc ptz --help` 只列用法。下列动作会向相机发送控制指令。请先确认机械安全与实际硬件，不要用网页和命令行同时控制。

| 命令格式 | 动作 |
| --- | --- |
| `./ipc ptz 动作 毫秒 [水平速度] [垂直速度]` | `up`、`down`、`left`、`right`、`up-left`、`up-right`、`down-left`、`down-right` |
| `./ipc ptz 动作 毫秒 [速度]` | 光学变倍 `zoom-in`、`zoom-out`，数字变倍 `digital-in`、`digital-out`，聚焦 `focus-in`、`focus-out`，光圈 `iris-open`、`iris-close` |
| `./ipc ptz 动作` | 停止 `stop`、辅助聚焦 `autofocus`、灯光 `light` |
| `./ipc ptz preset-set 1 --apply` | 保存当前位置到预置位 1，会覆盖该位置 |
| `./ipc ptz preset-go 1` | 调用预置位 1，编号范围 1～255 |
| `./ipc ptz reset --apply` | 重置位置，可能引起运动 |

例如 `./ipc ptz zoom-in 350` 拉近 350 毫秒，`./ipc ptz zoom-out 350` 拉远。兼容旧版 `./ipc zoom in 350`、`./ipc zoom out 350`、`./ipc stop`。时间范围 150～1000 毫秒，速度 1～100，默认 50。速度主要用于方向控制。时长不是绝对倍率，等时反向动作不能保证精确复位。

相机把镜头和球机动作统一纳入 setPtzControl。方向运动需要球机机构，数字变倍取决于固件。Web 说明把光圈、灯光和辅助聚焦标为暂无效果。设备应答成功不能证明机械执行成功。这些 ptz 指令只发往相机模组，底座请使用 gimbal。

**紧急停止** 使用 `./ipc ptz stop`。持续动作定时发 21 停止，启动不重发，回包丢失或 Ctrl+C 时仍尝试停止。断线时停止最多尝试 8 次。断网、主机掉电和强制杀死进程可能使停止命令无法送达，避免使用 kill -9。

## 源文件与测试

| 文件 | 内容 |
| --- | --- |
| main.c | CLI 分发、录像选项、RTSP 连接信息 |
| device.c、camera.c、camera.h | 目标设备、HTTP、JSON 校验和快照接口 |
| auth.c、settings.c | 登录、改密、时钟、温度、抓拍、编码与画质 |
| gimbal.c、gimbal.h | 独立底座云台的 USB 串口控制、帧间隔与停止处理 |
| gimbal_keys.c、gimbal_keys.h、gimbal_window.c | 终端按键事件、超时保护与主机 X11 控制窗口 |
| ptz.c、photo.c、video.c | PTZ 指令表、JPEG 保存、录像和双端预览 |
| gui/ | Qt 6 图形界面、设备设置、视频帧接收与资源 |
| mpp_preview.c、mpp_preview.h | GStreamer 硬件预览解码和输出帧校验 |
| branding/ | 开机位图生成、安装与恢复 |
| ../test_code | 模拟设备、回环视频、参数验证和实机只读查询脚本 |

在 code 中执行 `make test` 运行回环、伪终端和按键测试。主机没有图形桌面时自动跳过窗口用例。`make test-video` 独立测试 RTSP 凭据转义、模拟视频定时录像、浏览器预览、手动停止和完整解码。请不要和实际录像同时运行。两组测试不访问相机。`python3 ../test_code/read_caps.py` 则会对真实相机做只读查询。

项目使用 GCC、Make、libcurl、json-c、OpenSSL、libjpeg、FFmpeg 的 libavformat、libavcodec、libavutil、libswscale 和 X11。本机已经具备这些依赖。原有的部分开发头文件保存在 `.deps/sysroot/usr/include`，对应软件包在 `.deps/archives/`，编译会优先使用这些头文件。正常执行 make 即可，不需要 sudo。

本次实测样片位于 `videos/camera_dual_10s.mkv` 和 `videos/manual_stop.mkv`。前者为 H.264、3500 × 3500、150 个视频包、9.998 秒，后者通过另一进程停止，时长 4.199 秒。两者都已完整解码。另有改进前的缓存时间戳测试 `live_both_08s.mkv` 和一次中断留下的 `.part-*` 文件。实测时主机的两个 HDMI 接口均未检测到显示器，已验证 X11 窗口和预览 HTTP 接口。未在实机上写入设置或执行新增 PTZ 动作。

此前变焦实拍的 `photos/01_before.jpg`、`02_in.jpg`、`03_out.jpg` 仍在主机上。对比工具可在 test_code 中用 `g++ -std=c++17 -O2 compare_zoom.cpp -o compare_zoom $(pkg-config --cflags --libs opencv4)` 编译，用 `./compare_zoom ../code/photos/0*.jpg` 运行。

参考《IPC模组web端使用说明》第 3.1、7.2.7、8.3 节，《JSON对接文档-v118》PDF 第 31～36、58、76～83、133、224～228、236 页及本机固件抓拍页面。
