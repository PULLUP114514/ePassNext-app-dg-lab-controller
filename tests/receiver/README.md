# 郊狼 V3 协议接收机

本工程在 ESP32-S3 上模拟 [V3 主机](../../protocol-doc/dglab-bluetooth-protocol/coyote/v3/README_CN.md) 的蓝牙控制服务。只记录帧和反馈模拟强度，不驱动电极、PWM、DAC 或其他执行器。测试时关闭附近的真实主机，按串口报告的蓝牙 MAC 确认目标。模拟机和真机的广播名称相同。

## 构建和运行

在本目录用 ESP-IDF 6.1 构建。建议优先使用纯 RAM 镜像，复位后本次加载失效，不写 Flash。

```sh
source ~/.zshrc
goidf
out=/tmp/dglab-s3-build/pure
idf.py -B "$out" -D SDKCONFIG="$out/sdkconfig" -D IDF_TARGET=esp32s3 \
  -D 'SDKCONFIG_DEFAULTS=sdkconfig.defaults;sdkconfig.ram' build
```

核实目标芯片、物理端口和独占状态，手动进入下载模式。将 `PORT` 设为该板的串口路径，再执行以下命令。不要通过 RTS 或 DTR 控制启动或复位。

```sh
python -m esptool --chip esp32s3 -p "$PORT" -b 115200 --before no-reset \
  --after no-reset --no-stub load-ram "$out/dglab_receiver.bin"
```

加载结束后直接运行。用不触发复位的串口终端查看 UART0，参数为 115200、8N1、无流控。发送 `?` 查看蓝牙 MAC。若需要常驻镜像，使用独立的构建目录，去掉 `SDKCONFIG_DEFAULTS` 覆盖。

```sh
out=/tmp/dglab-s3-build
idf.py -B "$out" -D SDKCONFIG="$out/sdkconfig" -D IDF_TARGET=esp32s3 build
cat "$out/flash_args"
```

常驻版针对 DIO、40 MHz、2 MiB 及以上 Flash。写入会替换引导程序、分区表和应用，仅在获准使用的测试板上按该目录的 `flash_args` 操作。不要将纯 RAM 镜像写入 Flash。固件不初始化或清空 NVS，不保存配对和射频校准数据。

## 可观察的行为

- 广播完整名称 `47L121000` 和服务 `180C`。特性 `150A` 接受写请求和写命令，`150B` 支持订阅通知。仅支持一个连接，不配对，不模拟电量服务或滚轮。
- 订阅后模拟 V3 首包，发送 `53 00` 和本机蓝牙地址的低四字节。连接初始的强度和软上限均为零。每次连接要重新写入 7 字节 BF，两通道各自限幅，越界的限值沿用原值。平衡参数仅供串口核对。BF 无 B1 回应。
- 每条 20 字节 B0 记录十六进制数据、接收时间 `t_us`、距上一条 B0 的间隔 `dt_us`、序列号、实际模拟强度和两路波形有效性。第一条的间隔为零。序列号非零且已订阅时，无论强度是否变化都发送同序列号的 B1，便于测试显式归零。序列号为零时不发通知。
- 断开连接后清零，清除丢包设置，恢复广播。模拟机与真实设备的断电保存行为不同。

| UART0 输入 | 效果 |
| --- | --- |
| `?` | 查本机地址、连接、订阅、强度和上限 |
| `d` | 丢弃下一条 B1，5 秒没有命中则自动失效 |
| `D` | 丢弃 5 秒内全部 B1 |
| `r` | 提前取消丢包 |
| `x` | 断开当前连接 |

故障命令只在连接期间有效，输入单个字符即可。丢包仅影响 B1 通知，B0 仍会更新模拟值。串口出现 `TX B1` 和 `rc=0` 表示本机协议栈已接受通知，仍需在控制端核对实际接收结果。

## 主机测试

以下命令直接测试固件使用的解析函数，覆盖帧长、指令类型、限幅、相对增减、绝对设置、序列号和波形范围。蓝牙、UART 和断线恢复需要在 S3 上另测。

```sh
cc -std=c11 -Wall -Wextra -Werror -pedantic -fsanitize=address,undefined \
  main/protocol.c test_protocol.c -o /tmp/dglab-test-receiver
/tmp/dglab-test-receiver
```
