# XAtom Super Mini

本板型适配无屏的 ESP32-S3 Super Mini 单键样机。使用 4 MB Flash、2 MB 四线 PSRAM、USB Serial/JTAG 和 2.4 GHz Wi-Fi。固件使用小智的音频前端、唤醒和自动对话流程。

本板型默认使用 `http://xrobo-k8.qiniu.io/xiaozhi/ota/` 获取设备激活信息和对话服务地址。该地址使用明文 HTTP，请在可信网络中使用。若在配网页的高级设置中保存过其他有效的 OTA 地址，固件会优先使用已保存的地址。

## 通用外设协议第二阶段

本版接入只读发现，保留唤醒、对话、音频、顶盖按键和配网。旧的 XTank 点动、停车、诊断工具及局域网诊断服务已退出运行路径。旧串口与点动源码仅在 `scripts/tests/fixtures/xatom-legacy/` 用于历史回归。

板型构建取得 cJSON 依赖后，在小智仓库根目录运行离线测试，确认各组都执行。跨仓库测试由 XTank 的 `firmware/chassis-controller/tests/run-peripheral.sh` 驱动。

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

XTank 联调只配合 `make nfc-readonly` 构建，物理断开电机动力。先分别复核两端，再接车顶。可问「接的是什么设备」「可以读哪些数据」「左右履带目标是多少」「底盘停稳了吗」。对照网页和传感器记录核实回答，未得到有效反馈时不得用目标为零代替停稳。不要将语音停车当成紧急制动。
