# STM32 六路电控迷你挖掘机

控制工程基础课程设计。我们参考了 [eyhxh 的 3D 打印迷你挖掘机](https://github.com/eyhxh/3Dprint-mini-RC-excavator) 的机械打印部分，自行设计接线，用 STM32F103C8T6 和三块双路驱动板控制六台 N20 电机。电脑上的网页遥控台通过 USB 转串口发送指令，支持手动控制和预设动作。

[![挖掘机整机实拍，点击打开运行视频](docs/photos/machine.jpg)](docs/demo.mp4)

**[观看运行视频](docs/demo.mp4)**（约 23 秒，720p，保留原声） · [装配与调试笔记](docs/build.md)

前半段可以看到铲斗张开、小臂回收，约 15 秒后可以对照履带观察上车回转。本段为桌面空载演示。

## 复现资料

- [物料清单](docs/BOM-USB-TTL.xlsx) 按采购单位统计。紧固件按包或盒购入，实际装配用量另计。主控板和 HW-597 USB 转 TTL 模块尚未计价。
- [打印模型](mechanical/STL) 包含 27 个 STL 文件。本机履带每侧 37 节，左右共 74 节，装配图见[原项目说明](https://github.com/eyhxh/3Dprint-mini-RC-excavator#readme)。
- [接线表 PDF](docs/wiring.pdf) 列出电机输出、控制输入、供电、串口和下载接口。[CubeMX 引脚截图](docs/pinout.png) 可用于核对芯片引脚。
- [固件](firmware) 包含 CubeMX 配置、Keil 工程和所需驱动。[网页遥控台](digger-control) 在本机运行。

## 六路电机如何对应

每个通道使用两路 PWM。下表的引脚顺序对应 A 通道的 AI1、AI2 或 B 通道的 BI1、BI2。

| 驱动板 | A 通道 | B 通道 | 定时器 |
| --- | --- | --- | --- |
| 1 | 左履带 PA0、PA1 | 右履带 PA2、PA3 | TIM2 |
| 2 | 上车回转 PA6、PA7 | 大臂 PB0、PB1 | TIM3 |
| 3 | 小臂 PB6、PB7 | 铲斗 PB8、PB9 | TIM4 |

## 电源与接线图

两张图按实物丝印绘制，尺寸不按比例。相同标签表示电气连接，例如 J1 的 P1 接 1 号板 VM，J2 的 N1 接同一块板的 GND。图中孔号仅用于查线。

![电池、两级 XL4005 和两只五孔 WAGO 的分线方式](docs/power.png)

2S 电池经第一级 XL4005 降至约 6 V。正、负极各用一只五孔 WAGO 221-415，分别向三块驱动板和第二级 XL4005 分线。每只端子内部五孔互通，严禁把正负极接在同一只端子上。

**先测量，再接主控。** 第二级输出调至 3.3 V，核对极性并断电后，将 OUT+ 接主控右端四针的 3V3，OUT− 接同一接口的 GND。USB 口朝左时，图中按常见 Blue Pill 自上而下标为 GND、SWCLK、SWDIO、3V3，请以实板背面丝印为准。三块驱动板的 N1、N2、N3 各接对应板右下角 GND。三块驱动板的 STBY 并联接主控 3.3 V。

下载时使用同一组右端四针。图示 ST-LINK V2 的 2、4、6 脚分别接 SWCLK、SWDIO、GND。仅在断开其他供电并确认 8 脚为 3.3 V 输出时才接粉线。不同下载器请按自身标识核对。

![STM32、六路电机、USB 转 TTL 与 ST-Link 接线](docs/control.png)

[放大查看供电图 SVG](docs/power.svg) · [放大查看控制图 SVG](docs/control.svg)

## 启动和联调

1. 用 Keil µVision 打开 [digger_test.uvprojx](firmware/MDK-ARM/digger_test.uvprojx)。原工程配置为 ARM Compiler 5.06 update 7、Keil.STM32F1xx_DFP 2.4.1，CubeMX 固件包为 STM32Cube F1 1.8.7。编译后通过 SWD 下载。重新生成工程前请备份自定义代码。
2. 按接线表核对串口。USART1 使用 PA9、PA10，串口参数为 115200、8N1、无流控。HW-597 已列入 BOM。TXD 接 PA10，RXD 接 PA9，GND 接主控下排右侧的 G（5V 和 3.3 之间）。ST-Link 作为下载工具单列在图中，未计价。
3. 在仓库根目录运行 `python digger-control/launch.py`，或在已安装 Python 3 的 Windows 上双击 [启动遥控台.cmd](digger-control/启动遥控台.cmd)。用支持 Web Serial 的 Chrome 或 Edge 打开本地页面，连接对应串口。
4. 首次联调先断开电机电源，验证串口收发。上电时固件发送 `READY`。手动按住动作键运行，松开停止。逐路核对方向、行程与停止响应后再尝试预设动作。

## 网页遥控台

连接串口后，用摇杆控制履带，用动作按钮控制回转和机械臂。按住按钮运行，松开停止。首次使用建议先逐个测试手动动作，再运行自动作业。

> 界面截图和各控件的操作说明将在这里补充。

## 串口协议

每行一条命令，回车或换行结束。运动命令按左履带、右履带、上车回转、大臂、小臂、铲斗的顺序写入六个整数，范围为 -100 到 100。每条命令会覆盖全部六路目标值。

```text
M 0 0 0 0 0 0
STOP
```

以上两条均可让六路停机。持续动作时遥控台定期重发命令，固件超过 300 ms 未收到有效运动命令会停机。非零指令从约 60% 占空比起步，数值 25 对应 70% 占空比，实际转速随负载变化。

## 来源与许可

机械打印文件来自 [eyhxh/3Dprint-mini-RC-excavator](https://github.com/eyhxh/3Dprint-mini-RC-excavator)，保留[上游 MIT 许可](mechanical/LICENSE)。本项目没有采用上游遥控器和接收板方案。STM32 HAL、CMSIS 与生成代码的许可见各自目录和文件头。团队自编部分的许可尚未确定。

