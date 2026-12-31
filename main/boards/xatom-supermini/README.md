# XAtom Super Mini

本板型适配无屏的 ESP32-S3 Super Mini 单键样机。使用 4 MB Flash、2 MB 四线 PSRAM、USB Serial/JTAG 和 2.4 GHz Wi-Fi。固件使用小智的音频前端、唤醒和自动对话流程。

本板型默认使用 `http://xrobo-k8.qiniu.io/xiaozhi/ota/` 获取设备激活信息和对话服务地址。该地址使用明文 HTTP，请在可信网络中使用。若在配网页的高级设置中保存过其他有效的 OTA 地址，固件会优先使用已保存的地址。

## 通用外设协议第二阶段

本版接入只读发现，保留唤醒、对话、音频、顶盖按键和配网。旧的 xtank 点动、停车、诊断工具及局域网诊断服务已退出运行路径。旧串口与点动源码仅在 `scripts/tests/fixtures/xatom-legacy/` 用于历史回归。

板型构建取得 cJSON 依赖后，在小智仓库根目录运行离线测试，确认各组都执行。跨仓库测试由 xtank 的 `firmware/chassis-controller/tests/run-peripheral.sh` 驱动。

```sh
python3 -B -m unittest -v scripts.tests.test_peripheral_discovery scripts.tests.test_xatom_status
```

## 接线

| ESP32-S3 | 连接 |
| --- | --- |
| GPIO5 | INMP441 SCK 与 MAX98357A BCLK |
| GPIO6 | INMP441 WS 与 MAX98357A LRC |
| GPIO2 | INMP441 SD，L/R 接地选择左声道 |
| GPIO4 | MAX98357A DIN |
| GPIO7 | 顶盖按钮，另一端接 GND |
| GPIO0 | 板载 BOOT 按钮 |

麦克风和功放共用时钟，使用 `NoAudioCodecDuplex`，输入输出均为 16 kHz。没有显示屏、外接功放使能脚或音量键。

## 构建

在小智仓库根目录运行。使用乐鑫开发框架（ESP-IDF）release/v6.1。

```sh
. "$HOME/esp/esp-idf-6.1/export.sh"
python scripts/build.py xatom-supermini --name xatom-supermini --language zh-CN --wake-word nihaoxiaozhi
```

官方 4 MB 分区只有一个 factory 应用区和一个 assets 资源区。更新前先保留恢复版本，核对引导程序、分区和资源是否匹配。首次安装需要配套资源，跨版本不得假设旧唤醒词资源可用。

## 配网和使用

首次开机后用手机连接 `Xiaozhi-XXXX`，后缀取自设备热点的 MAC。密码是 `88888888`，请在可信环境下配网。手机若提示没有互联网，保持连接，打开 [http://192.168.4.1/](http://192.168.4.1/)，选择 2.4 GHz Wi-Fi 并保存。默认网关已配置，无需在高级设置中更改。配网组件 4.0 默认创建开放热点，本板型在启动热点前为它设置 WPA2 密码，连接路由器使用的凭据仍由手机填写。

联网就绪后说「你好小智」，听到提示音后提问，停顿等待回答。无需按住按钮。联网后短按顶盖或 BOOT 可手动切换对话状态，长按顶盖可重新进入配网。上电时松开 BOOT。

配网模式下，短按顶盖或 BOOT 可启动官方录音回放自检，再按一次结束录音。此时唤醒词关闭，连网完成进入待机后自动开启。

## 接入和只读查询

开机最初约 1.2 秒检查电脑调试连接，识别成功则保留调试模式。换接外设需重新上电。主机按通信设备类的抽象控制模型（CDC ACM）选择单一串口，兼容 `1A86:55D3` 桥的接口 0。多串口无法确定用途时不打开。串口为 115200 波特、8 位数据、无校验、1 位停止位，两根复位和下载控制线均不主动置位。枚举、双向协商和状态新鲜度分开检查。

对话服务通过模型上下文协议（MCP）发现以下固定工具。外设查询读取本地快照，不等待串口。断开、重启、能力变化或接收队列满时，旧连接的读数不可继续使用。没有外设也应能唤醒并正常对话。

| 工具前缀 `self.peripheral.` | 本阶段行为 |
|---|---|
| `get_info` | 当前设备、启动编号、能力版本和主机运行指标 |
| `get_capabilities` | 分页展示读数、单位和说明，可执行方法为空。换连接后旧游标无效 |
| `get_status` | 仅返回声明的读数、有效性、故障和本地任务状态。无效、过期或不可用时应答未知 |
| `invoke`、`execute_sequence` | 拒绝写入和动作，不入队、不发帧 |
| `stop` | 本版没有运动任务或停车权限，返回未发送和停稳未知 |

xtank 联调只配合 `make nfc-readonly` 构建，物理断开电机动力。先分别复核两端，再接车顶。可问「接的是什么设备」「可以读哪些数据」「左右履带目标是多少」「底盘停稳了吗」。对照网页和传感器记录核实回答，未得到有效反馈时不得用目标为零代替停稳。不要将语音停车当成紧急制动。

## 临时只读采集版

仅在可信的测试网络使用。正常构建不定义 `XATOM_BENCH_IPV4`。为避免复用测试编译参数，诊断镜像单独构建，不能用于发布。先按上文构建普通版，保留其应用文件并核对配置，再在小智仓库根目录运行下列命令。把示例地址替换成接收电脑当前的局域网地址。

```sh
mkdir -p build/roof-bench
cp sdkconfig build/roof-bench/sdkconfig
XATOM_BENCH_IPV4=192.0.2.10 idf.py -B build/roof-bench \
  -DBOARD_NAME=xatom-supermini -DSDKCONFIG="$PWD/build/roof-bench/sdkconfig" \
  -DSDKCONFIG_DEFAULTS='sdkconfig.defaults;build/xiaozhi-build.sdkconfig.defaults' reconfigure build
```

普通版和测试版都先读取完整状态。若本次协商返回 `readingsV1:true`，后续只读刷新使用单帧 `device.getReadings`，否则沿用 `device.getStatus`。xatom 依据外设的快照时间和样本年龄还原采样时间，传输和等待不会延长有效期。写串口期间工具可读取上一次仍有效的快照。简化读数不提供控制许可，也不增加语音工具。

该版在每次启动后的前 30 分钟内，向指定电脑的用户数据报协议（UDP）端口 38742 单向发送只读诊断，未加密。电脑地址改变后应重新配置。没有接收指令的网络接口。仅配合已知测试外设使用，数据包括外设公开信息、能力、读数、启动编号、对话状态和主机统计，排除设备标识字段、分页游标、口令、语音和对话文本。测试结束后可接电脑恢复已核对的普通应用。

- `sample` 约每 130 毫秒读取一次现有快照，交替抽查信息、能力和状态。没有额外串口查询。
- `tool` 来自三个只读工具的实际回调，结果进入有限队列，由独立任务发送。对话状态在发送时采样。序号缺口、任务排队和网络延迟会影响观测，不能用来推算物理断线时刻或证明扬声器播报内容。
- `maxRefreshMs` 统计两次刷新就绪之间的最长间隔，包括周期性校时和故障查询。`maxTxMs` 仅统计主机写入耗时。

在 xtank 仓库运行 `firmware/chassis-controller/tests/roof_readonly.py`。接收程序只读底盘网页，不申请控制权，使用方法见 xtank 的车顶直连实测记录。
