# 正点原子 I.MX6ULL Mini（OpenWrt 25.12）外设驱动适配与实战项目总结

> **文档说明**：本文档基于已完成 NAND 独立启动的 **ALIENTEK i.MX6ULL Mini + OpenWrt 25.12（Linux 6.12.120）** 基础系统（详见 [imx6ull_porting.md](./imx6ull_porting.md)），完整记录 **MPU6050 六轴传感器**、**1.54 寸 240×240 ST7789V SPI 彩屏**、**RTL8152B USB 网卡（WAN + LAN 双网口路由）**、**SoC 动态调频（792 MHz CPUFreq）与真实片内 CPU 温度（`imx_thermal`）** 以及 **裸跑 `mihomo` + `procd` + `nftables` TProxy + 离线 `metacubexd` 透明代理** 的驱动/软件包适配、编译升级与实机验证过程，以及基于外设与板载 `KEY0` 构建的 **电子水平仪（`spirit-level`）**、**博朗风格桌面信息监控屏（`desk-monitor`）**、**复古荧光绿 3D 姿态立方体（`cube3d`）** 和 **星露谷物语风格 3D 恐龙跑酷游戏（`dino3d`）** 四个标准 OpenWrt 软件包的实现与编译验收全过程。

---

## 零、系统架构与硬件接线总览

### 1. 软硬件整体架构

```mermaid
flowchart LR
    MPU["MPU6050 6-Axis IMU<br/>(I2C1 @ 0x68)"] -->|I2C1 100kHz| K_IIO["Linux 6.12 IIO 驱动<br/>inv-mpu6050-i2c.ko"]
    K_IIO -->|"/sys/bus/iio/devices/iio:device0/"| APPS["OpenWrt 用户态应用<br/>1. spirit_level<br/>2. desk_monitor<br/>3. cube3d<br/>4. dino3d"]
    KEY0["板载 KEY0 / 蜂鸣器<br/>GPIO1_IO18 / GPIO5_IO01"] -->|"GPIO v2 cdev (/dev/gpiochip0)<br/>+ /sys/class/leds/alientek:beep"| APPS
    USBNET["RTL8152B USB 网卡<br/>(USB_HOST / usbotg2)"] -->|"r8152.ko -> eth1 (WAN)<br/>ENET2 -> eth0 (LAN)"| PROC
    PROC["Linux 网络路由与系统遥测<br/>firewall4 NAT / dnsmasq / /proc/*"] --> APPS
    APPS -->|"双缓冲整帧 pwrite()<br/>240x240 RGB565 (/dev/fb0)"| K_FB["Linux 6.12 FBTFT 驱动<br/>fb_st7789v.ko"]
    K_FB -->|"ECSPI3 24MHz (SPI Mode 0)"| TFT["1.54 寸 240x240 TFT<br/>ST7789V (8 针带 CS)"]
```

### 2. 底板 `P4`（24×2 排针）零冲突接线总表

MPU6050 挂接在 `I2C1`（`i2c-0`），ST7789V 挂接在 `ECSPI3`（`spi2.0`）及 3 根空闲 `GPIO1` 引脚，与板载网口（`ENET2`）、调试串口（`UART1`）、TF 卡（`USDHC1`）、NAND（`GPMI`）完全无引脚冲突：

| 外设模块 | 模块引脚 | 正点原子 Mini V1.7 底板排针 | 对应 i.MX6ULL SoC 功能 | 备注 |
| :--- | :--- | :--- | :--- | :--- |
| **MPU6050** | `VCC` | `P4-48`（`DCDC_3V3`） | 3.3V | 电源 |
| **MPU6050** | `GND` | `P4-47`（`GND`） | GND | 共地 |
| **MPU6050** | `SCL` | `P4-43`（`UART4_TXD`） | `I2C1_SCL` | 100 kHz（板载已带 4.7kΩ 上拉） |
| **MPU6050** | `SDA` | `P4-42`（`UART4_RXD`） | `I2C1_SDA` | 100 kHz（板载已带 4.7kΩ 上拉） |
| **MPU6050** | `AD0` | 悬空或接 `GND` | — | I2C 从机地址 **`0x68`** |
| **ST7789V** | `VCC` | `P4-48`（`DCDC_3V3`） | 3.3V | 电源 |
| **ST7789V** | `GND` | `P4-47`（`GND`） | GND | 共地 |
| **ST7789V** | `SCL` | `P4-18`（`UART2_RXD`） | `ECSPI3_SCLK` | 24 MHz SPI Mode 0 |
| **ST7789V** | `SDA` | `P4-20`（`UART2_CTS`） | `ECSPI3_MOSI` | SPI 数据输出 |
| **ST7789V** | `CS` | `P4-17`（`UART2_TXD`） | `GPIO1_IO20` | GPIO 软件片选（低有效） |
| **ST7789V** | `DC` | `P4-7`（`GPIO_1`） | `GPIO1_IO01` | 数据/命令切换 |
| **ST7789V** | `RES` | `P4-9`（`GPIO_2`） | `GPIO1_IO02` | 硬件复位（低有效） |
| **ST7789V** | `BLK` | `P4-10`（`GPIO_4`） | `GPIO1_IO04` | 背光控制（高电平亮，亦可直连 3.3V） |
| **板载按键** | `KEY0` | 底板板载按键 | `GPIO1_IO18`（`UART1_CTS_B`） | 低电平有效，`dino3d` 运行期安全接管 |
| **板载蜂鸣器** | `BEEP` | 底板有源蜂鸣器 | `GPIO5_IO01`（`SNVS_TAMPER1`） | `/sys/class/leds/alientek:beep`（可选音效） |
| **RTL8152B** | USB Type-A | 底板 `USB_HOST` | `usbotg2`（EHCI Host） | `r8152.ko` -> `eth1`（WAN，DHCP/PPPoE） |
| **板载网口** | RJ45 | 底板 `ENET2` | `fec2` + `LAN8720A` | `eth0`（`br-lan`，LAN `192.168.1.1/24`） |

---

## 一、MPU6050 六轴传感器适配与验证

> 对应 Git Commit：`f9bfa4d84c` — `imx: add MPU6050 IIO I2C kmod and DTS node for ALIENTEK i.MX6ULL Mini`

### 1. 驱动选型分析
Linux 6.12 主线内核已原生提供完善的 InvenSense IIO 驱动 `drivers/iio/imu/inv_mpu6050/`（`CONFIG_INV_MPU6050_I2C`）：
- 支持通过 `/sys/bus/iio/devices/iio:device0/` 标准 sysfs 接口直接读取三轴加速度、三轴角速度及片内温度；
- 经核查 `inv_mpu_core.c`（`if (irq > 0)` 分支），**`INT` 中断引脚为可选项**，不接中断线即可正常探测并提供轮询读取，仅需 4 根杜邦线即可工作；
- OpenWrt 默认的 `package/kernel/linux/modules/iio.mk` 未包含该模块包，需要手动新增 `KernelPackage/iio-inv-mpu6050-i2c` 并在设备树中添加节点。

### 2. 代码改动明细

#### (1) 新增内核模块包：`package/kernel/linux/modules/iio.mk`
打包 `inv_sensors_timestamp.ko`、`inv-mpu6050.ko` 与 `inv-mpu6050-i2c.ko` 三个核心模块，并声明 `kmod-i2c-mux`、`kmod-regmap-i2c`、`kmod-industrialio-triggered-buffer` 等依赖：

```makefile
define KernelPackage/iio-inv-mpu6050-i2c
  TITLE:=InvenSense MPU6050 6-axis IMU driver (I2C)
  DEPENDS:=+kmod-i2c-core +kmod-i2c-mux +kmod-regmap-i2c +kmod-industrialio-triggered-buffer
  KCONFIG:= \
	CONFIG_IIO_INV_SENSORS_TIMESTAMP \
	CONFIG_INV_MPU6050_IIO \
	CONFIG_INV_MPU6050_I2C
  FILES:= \
	$(LINUX_DIR)/drivers/iio/common/inv_sensors/inv_sensors_timestamp.ko \
	$(LINUX_DIR)/drivers/iio/imu/inv_mpu6050/inv-mpu6050.ko \
	$(LINUX_DIR)/drivers/iio/imu/inv_mpu6050/inv-mpu6050-i2c.ko
  AUTOLOAD:=$(call AutoProbe,inv_sensors_timestamp inv-mpu6050 inv-mpu6050-i2c)
  $(call AddDepends/iio)
endef

define KernelPackage/iio-inv-mpu6050-i2c/description
 Support for InvenSense MPU6050/6500/9150/9250 6-axis IMU
 connected via I2C.
endef

$(eval $(call KernelPackage,iio-inv-mpu6050-i2c))
```

#### (2) 设备树挂载：`target/linux/imx/files/arch/arm/boot/dts/nxp/imx/imx6ull-alientek-mini.dts`
在 `&i2c1` 下挂载 `mpu6050@68` 节点：

```dts
&i2c1 {
	clock-frequency = <100000>;
	pinctrl-names = "default";
	pinctrl-0 = <&pinctrl_i2c1>;
	status = "okay";

	mpu6050@68 {
		compatible = "invensense,mpu6050";
		reg = <0x68>;
		vdd-supply = <&reg_vcc_3v3>;
		vddio-supply = <&reg_vcc_3v3>;
	};
};
```

### 3. 编译与在线升级过程

```bash
cd /home/lixiang/imx6ull/openwrt
rm -rf tmp
echo "CONFIG_PACKAGE_kmod-iio-inv-mpu6050-i2c=y" >> .config
make defconfig
make target/linux/compile package/kernel/linux/compile -j8 V=s
make package/install target/install -j8
```

编译产出：
- 内核模块包：`bin/targets/imx/cortexa7/packages/kmod-iio-inv-mpu6050-i2c-6.12.120-r1.apk`（17 KB）
- 在线升级镜像：`bin/targets/imx/cortexa7/openwrt-imx-cortexa7-alientek_imx6ull-mini-squashfs-sysupgrade.bin`（7.5 MB）

通过 `scp -O` 传至开发板 `/tmp/` 并执行 `sysupgrade` 在线升级 NAND 分区（实测自动调用 `nand_do_upgrade`，完整重写 `kernel` / `rootfs` / `rootfs_data` 卷并保留 `/etc` 配置，硬件看门狗自动重启）。

### 4. 实机验证结果与排坑记录

接好 MPU6050 重新上电后，内核日志确认成功探测：
```text
[   15.641491] inv-mpu6050-i2c 0-0068: mounting matrix not found: using identity...
[   16.253902] i2c i2c-0: Added multiplexed i2c bus 4
```

运行零依赖 IIO 读取脚本 `/home/lixiang/imx6ull/mpu6050_read.sh` 实测输出：
```text
Found mpu6050 at /sys/bus/iio/devices/iio:device0
Accel(m/s2): X=   8.66 Y=  -5.31 Z=  -0.58 | Gyro(rad/s): X=  1.662 Y= -1.770 Z=  1.745 | Temp= 21.9C | Roll= -96.2 Pitch= -58.3
Accel(m/s2): X=   8.65 Y=  -5.28 Z=  -0.58 | Gyro(rad/s): X=  0.039 Y= -0.001 Z= -0.016 | Temp= 20.0C | Roll= -96.3 Pitch= -58.5
Accel(m/s2): X=   8.64 Y=  -5.29 Z=  -0.58 | Gyro(rad/s): X=  0.038 Y= -0.001 Z= -0.016 | Temp= 20.0C | Roll= -96.3 Pitch= -58.4
```

> **实测经验记录**：
> 1. **未接硬件时静默退出**：若 I2C 总线上无应答，`inv_check_and_setup_chip()` 返回 `-ENXIO`，内核仅打印 `mounting matrix not found` 后不生成 `iio:device0`，不会阻塞开机；
> 2. **首帧陀螺仪唤醒毛刺**：驱动启用了 `pm_runtime` 自动休眠，第 1 次读取刚好唤醒 MEMS 陀螺仪（约需 30~50ms 起振稳定），故第 1 帧出现 `1.66 rad/s` 瞬态尖峰，第 2 帧起稳定在 `0.038 rad/s`（约 `2.2°/s`），因此所有上层应用启动时均主动丢弃前 3 帧后再做静态零偏校准。

---

## 二、1.54 寸 240×240 ST7789V SPI 彩屏适配与验证

> 对应 Git Commit：`087d964855` — `imx: add ST7789V 240x240 SPI TFT kmod and ECSPI3 DTS node`

### 1. 驱动与硬件特性分析
- `target/linux/imx` 内核默认已内置 `CONFIG_SPI_IMX=y`、`CONFIG_FB=y`、`CONFIG_FB_DEFERRED_IO=y`、`CONFIG_STAGING=y`；
- Linux 6.12 `drivers/staging/fbtft/fb_st7789v.c` 原生内置 `HSD20_IPS = 1`（自动发送 `0x21` IPS 反色指令），且支持通过设备树 `width = <240>; height = <240>;` 覆盖默认 `240×320` 分辨率，并提供标准 `/dev/fb0`（RGB565）；
- 核对 `fbtft-core.c` 中的 `fbtft_reset()` 逻辑：驱动先输出逻辑 `1` 持续 20~40µs 再输出 `0` 延时 120ms，因此低电平有效复位引脚必须配置 `GPIO_ACTIVE_LOW`；
- **7 针 vs 8 针关键差异**：实测模块为 **8 针带 `CS` 脚**，使用标准 **SPI Mode 0**（无需添加 `spi-cpol; spi-cpha;`；若是 7 针无 CS 模块则必须配 SPI Mode 3）；
- i.MX6ULL 的 `spi-imx` 控制器强烈推荐使用 **GPIO 软件片选（`cs-gpios = <&gpio1 20 GPIO_ACTIVE_LOW>`）**，避免硬件 SS 在长 burst 传输中自动拉高导致花屏。

### 2. 代码改动明细

#### (1) 新增内核模块包：`package/kernel/linux/modules/video.mk`
```makefile
define KernelPackage/fb-tft-st7789v
  SUBMENU:=$(VIDEO_MENU)
  TITLE:=FB driver for the ST7789V LCD Controller
  DEPENDS:=+kmod-fb-tft
  KCONFIG:=CONFIG_FB_TFT_ST7789V
  FILES:=$(LINUX_DIR)/drivers/staging/fbtft/fb_st7789v.ko
  AUTOLOAD:=$(call AutoLoad,09,fb_st7789v)
endef

define KernelPackage/fb-tft-st7789v/description
  FB driver for the Sitronix ST7789V SPI TFT LCD Controller
endef

$(eval $(call KernelPackage,fb-tft-st7789v))
```

#### (2) 设备树启用 `ecspi3` 与 `st7789v@0`：`imx6ull-alientek-mini.dts`
```dts
&ecspi3 {
	fsl,spi-num-chipselects = <1>;
	cs-gpios = <&gpio1 20 GPIO_ACTIVE_LOW>;
	pinctrl-names = "default";
	pinctrl-0 = <&pinctrl_ecspi3>;
	status = "okay";

	st7789v@0 {
		compatible = "sitronix,st7789v";
		reg = <0>;
		pinctrl-names = "default";
		pinctrl-0 = <&pinctrl_st7789v>;
		spi-max-frequency = <24000000>;
		width = <240>;
		height = <240>;
		buswidth = <8>;
		fps = <30>;
		rotate = <0>;
		dc-gpios = <&gpio1 1 GPIO_ACTIVE_HIGH>;
		reset-gpios = <&gpio1 2 GPIO_ACTIVE_LOW>;
		led-gpios = <&gpio1 4 GPIO_ACTIVE_HIGH>;
		status = "okay";
	};
};
```

对应 `&iomuxc` 引脚复用（经 `imx6ul-pinfunc.h` 逐项核验）：
```dts
	pinctrl_ecspi3: ecspi3grp {
		fsl,pins = <
			MX6UL_PAD_UART2_RX_DATA__ECSPI3_SCLK	0x10b1
			MX6UL_PAD_UART2_CTS_B__ECSPI3_MOSI	0x10b1
			MX6UL_PAD_UART2_RTS_B__ECSPI3_MISO	0x10b1
			MX6UL_PAD_UART2_TX_DATA__GPIO1_IO20	0x10b0
		>;
	};

	pinctrl_st7789v: st7789vgrp {
		fsl,pins = <
			MX6UL_PAD_GPIO1_IO01__GPIO1_IO01	0x10b0
			MX6UL_PAD_GPIO1_IO02__GPIO1_IO02	0x10b0
			MX6UL_PAD_GPIO1_IO04__GPIO1_IO04	0x10b0
		>;
	};
```

### 3. 编译打包与实机验证

```bash
cd /home/lixiang/imx6ull/openwrt
rm -rf tmp
echo "CONFIG_PACKAGE_kmod-fb-tft-st7789v=y" >> .config
make defconfig
make target/linux/compile package/kernel/linux/compile -j8 V=s
make package/install target/install -j8
```

编译产出：
- `kmod-fb-tft-6.12.120-r1.apk`（16 KB）
- `kmod-fb-tft-st7789v-6.12.120-r1.apk`（3.7 KB）
- 更新后的 `openwrt-imx-cortexa7-alientek_imx6ull-mini-squashfs-sysupgrade.bin`（7.5 MB）

在线升级重启后，`dmesg | grep -i -E "st7789|fbtft|spi|fb0"` 实机日志：
```text
[   15.432714] fb_st7789v spi2.0: fbtft_property_value: width = 240
[   15.438892] fb_st7789v spi2.0: fbtft_property_value: height = 240
[   15.445036] fb_st7789v spi2.0: fbtft_property_value: buswidth = 8
[   15.451222] fb_st7789v spi2.0: fbtft_property_value: rotate = 0
[   15.457190] fb_st7789v spi2.0: fbtft_property_value: fps = 30
[   16.018315] graphics fb0: fb_st7789v frame buffer, 240x240, 112 KiB video memory, 4 KiB buffer memory, fps=33, spi2.0 at 24 MHz
```

运行 `/home/lixiang/imx6ull/st7789_test.sh` 依次刷红/绿/蓝/白满屏及四色彩条，**一次点亮，色彩、方向、分辨率完全正常，无偏移无花屏**。

> **测试脚本排坑记录**：POSIX shell 命令替换 `$(printf '\x00\xf8')` 会自动吞掉 `0x00`（NUL）字节导致 RGB565 像素错位。在 `st7789_test.sh` 中改用 `awk 'BEGIN { for (i=0; i<n; i++) printf "%c%c", b1, b2 }'` 直接输出原始二进制字节，确保精确输出 `240×240×2 = 115200` 字节。

---

## 三、实战项目 1：实时电子水平仪（`spirit-level`）

> 对应 Git Commit：`921f59504d` — `package/utils: add spirit-level digital spirit level app (MPU6050 + ST7789V)`

### 1. 设计与技术实现
- **软件包位置**：`package/utils/spirit-level/`（`Makefile` + `src/spirit_level.c`，安装路径 `/usr/bin/spirit_level`）
- **低延迟 IIO 采样**：打开 IIO sysfs 属性文件后常驻文件描述符，每帧通过 `pread(fd, ..., 0)` 直接重读（单次 6 轴采样 `<0.5 ms`），避免频繁 `open/close` 开销；
- **互补滤波 + 跨 ±180° 防跳变**：
  - 启动先丢弃 3 帧唤醒帧，再采集 16 帧求陀螺仪静态零偏；
  - 实时融合加速度计倾角与陀螺仪角速度积分，对 Roll 角采用最短圆弧差 `wrap_deg()` 防止 ±180° 处突变，并叠加 0.35 阻尼平滑模拟真实液体气泡；
- **零闪烁双缓冲绘图**：在 RAM 中维护 `uint16_t fb_buf[240 * 240]`（115.2 KB），整帧绘制完成后通过单次 `pwrite(fbfd, fb_buf, FB_SIZE, 0)` 原子写入 `/dev/fb0` 触发 `fbtft` 刷新（~25~30 FPS）；
- **暗色精密仪器 UI**：
  - 顶部状态栏（标题/归零标志 + MPU6050 实时温度）；
  - 中央 2D 圆形靶心水平泡（立体高光气泡 + 同心圆刻度 + 水平绿/近水平琥珀黄/大倾角珊瑚红三态变色）；
  - 右侧垂直 Y 轴管状水平仪 + 下方水平 X 轴管状水平仪 + `LEVEL` 状态徽章；
  - 底部 2× 缩放自研 5×7 点阵大号数字读数（`X` / `Y` 角度）。

### 2. 编译打包与运行验证

```bash
cd /home/lixiang/imx6ull/openwrt
make package/utils/spirit-level/compile CONFIG_PACKAGE_spirit-level=m V=s
```

编译产出：
- OpenWrt 软件包：`bin/packages/arm_cortex-a7_neon-vfpv4/base/spirit-level-1.0-r1.apk`（**6.9 KB**）
- 交叉编译二进制：`/home/lixiang/imx6ull/spirit_level/spirit_level`（**14 KB**，零警告、零第三方依赖，仅链接 `libc` + `libm`）

> **交叉编译 ABI 避坑记录**：OpenWrt 工具链目录为 `toolchain-arm_cortex-a7+neon-vfpv4_gcc-14.3.0_musl_eabi`，编译时直接使用 OpenWrt 提供的 `$(TARGET_CC) $(TARGET_CFLAGS)`（不要手工强行覆写 `-mfloat-abi`），避免与系统 `ld-musl-armhf.so.1` ABI 不一致。

上传运行与快捷键（**实机验收完美运行**）：
```sh
/root/spirit_level        # 或启动即归零：/root/spirit_level -z
# 快捷键：[z] 当前面归零 | [r] 恢复绝对重力基准 | [q]/Ctrl+C 退出
```

---

## 四、实战项目 2：博朗（Braun）风格桌面信息监控屏（`desk-monitor`）

> 对应 Git Commit：`343cfce966` — `package/utils: add desk-monitor Braun-style system monitor (ST7789V + MPU6050)`

### 1. 设计与技术实现
- **软件包位置**：`package/utils/desk-monitor/`（`Makefile` + `src/desk_monitor.c`，安装路径 `/usr/bin/desk_monitor`）
- **Dieter Rams / Braun 工业美学**：
  - 严格瑞士网格排版、1px 细分隔线、10 段式博朗矩形刻度条、标志性 **博朗信号橙（`#E85002` / `#FF5A00`）** 强调色；
  - 内置双经典主题并支持运行时按 `t` 实时切换：**Braun Light**（暖白米灰 `#F0EEE6`，致敬 ET66 / AB1）与 **Braun Dark**（深炭黑 `#141517`，致敬 Atelier / DN40）；
- **4 页完整系统监控**：
  1. **`OVERVIEW`（总览仪）**：大号 IP 地址（`getifaddrs()` 优先识别 `br-lan`/`eth0`）+ 物理链路 `UP/DN` 徽章、温度 + 10 段条、内存占用 + 10 段条、实时下载（绿）/ 上传（橙）网速；
  2. **`NETWORK`（网络频谱仪）**：56 秒实时 RX/TX 柱状波形图（基于 `/proc/net/dev` 仅统计物理网卡避免 `br-lan` 双重计数，自动量程缩放）+ 实时速率与累计总流量；
  3. **`SYSTEM`（系统仪表盘）**：经典博朗 270° 指针模拟温度表盘 + `/proc/stat` CPU 使用率、`/proc/loadavg` 负载、`/proc/uptime` 运行时间 + `USED / CACHE / FREE` 三段堆叠内存条；
  4. **`CLOCK`（经典座钟）**：致敬 Braun AB1 的 60 刻度模拟时钟（配标志性橙色扫秒针）+ 右侧时间/日期/温度/资源概览；
- **MPU6050 倾斜切页状态机（带回滞防抖）**：
  - 启动自动采集当前静止倾角作为基准；
  - 左右倾斜超过 **±28°** 并持续 `≥140ms` 触发翻页（同时底部状态栏闪烁 `NEXT >>` / `<< PREV` 提示与实时倾角指示条）；
  - 翻页后进入锁定态，必须回正到 **±12° 以内** 才解除锁定，彻底杜绝单次倾斜连翻多页。

> **关于 CPU 温度探测的架构处理**：早期内核因默认未开启 `CONFIG_ARM_IMX6Q_CPUFREQ` 导致 `imx_thermal` 延迟探测失败（`failed to register cpufreq cooling device`）。`desk_monitor.c` 设计为**优先自动扫描 `/sys/class/thermal/thermal_zone*/temp` 与 `/sys/class/hwmon/`**，缺失时自动回退读取 MPU6050 温度并标注 `ENV TEMP`。随着第八章在 `config-default` 中启用 `CONFIG_ARM_IMX6Q_CPUFREQ=y` 与 `CONFIG_THERMAL_HWMON=y`，`desk_monitor` 无需重新编译即可自动显示真实 SoC CPU 温度。

### 2. 编译打包与运行验证

```bash
cd /home/lixiang/imx6ull/openwrt
make package/utils/desk-monitor/compile CONFIG_PACKAGE_desk-monitor=m V=s
```

编译产出：
- OpenWrt 软件包：`bin/packages/arm_cortex-a7_neon-vfpv4/base/desk-monitor-1.0-r1.apk`（**13 KB**）
- 可执行文件：`/home/lixiang/imx6ull/desk_monitor`（**21 KB**，零警告编译通过）

上传运行与交互（**实机验收成功运行**）：
```sh
/root/desk_monitor        # 默认博朗暖白主题；加 -d 启动即进深炭黑主题
# 控制：左右倾斜 MPU6050(>28°) 切页 | [a/d/空格] 手动切页 | [t] 切换明暗主题 | [z] 倾斜归零 | [q] 退出
```

---

## 五、实战项目 3：复古荧光绿 CRT 3D 姿态立方体（`cube3d`）

> 对应 Git Commit：`2ddc37970b` — `package/utils: add cube3d retro phosphor-green CRT 3D attitude cube`

### 1. 设计与技术实现
- **软件包位置**：`package/utils/cube3d/`（`Makefile` + `src/cube3d.c`，安装路径 `/usr/bin/cube3d`）
- **复古 P31 磷光绿 CRT 示波器风格**：
  - 深黑绿底色（`#020B05`）+ 隔行 CRT 扫描线纹理 + 暗绿点阵示波器十字刻度与雷达圆环 + 四角 L 型视口框；
  - 顶部 HUD 显示 `[VEC 30]` / `[SOL 30]` 渲染模式与实时帧率，底部实时输出 `R` / `P` / `Y` 三轴角度；
- **完整 3D 图形管线（纯 C 软光栅，~30 FPS）**：
  - **三轴姿态解算**：Roll/Pitch 互补滤波抗抖，Yaw 采用 Z 轴陀螺仪积分并设置 `|gz| < 0.8°/s` 静止死区抑制零漂；
  - **3D 旋转与透视投影**：对 8 个顶点、6 个面及 3 根 `X/Y/Z` 空间坐标轴执行 $R_z(\text{Yaw}) \cdot R_y(\text{Pitch}) \cdot R_x(\text{Roll})$ 变换并做透视投影；
  - **背面剔除与画家算法**：计算每个面法向量与视向量点积区分正/背面，并按深度从远到近排序；
  - **双渲染模式（按 `m` 实时切换）**：
    - **矢量线框模式（`VEC`）**：背面棱边用暗绿虚线透视绘制，正面棱边用 3px 暗绿辉光外晕 + 1px 高亮磷光绿核心绘制，正面顶点叠加白绿辉光圆点；
    - **荧光实体模式（`SOL`）**：自研扫描线三角形光栅化器 + 兰伯特方向光着色 + 叠加发光棱边与 CRT 扫描线衰减。

### 2. 编译打包与运行验证

```bash
cd /home/lixiang/imx6ull/openwrt
rm -f tmp/.packagedeps
make package/utils/cube3d/compile CONFIG_PACKAGE_cube3d=m V=s
```

> **OpenWrt 新建软件包编译提示**：在 `package/` 下新创建目录后，若直接执行 `make package/utils/<pkg>/compile` 报 `No rule to make target`，先删除缓存索引 `rm -f tmp/.packagedeps` 即可让构建系统在数秒内重新扫描并识别新包。

编译产出：
- OpenWrt 软件包：`bin/packages/arm_cortex-a7_neon-vfpv4/base/cube3d-1.0-r1.apk`（**8.3 KB**）
- 可执行文件：`/home/lixiang/imx6ull/cube3d`（**17 KB**，零警告编译通过）

上传运行与快捷键（**实机验收流畅运行**）：
```sh
/root/cube3d
# 快捷键：[m] 切换 VEC 线框 / SOL 实体 | [s] 开关 CRT 扫描线 | [z] 三轴归零 | [r] 重置归零 | [q] 退出
```

---

## 六、实战项目 4：星露谷物语风格 3D 恐龙跑酷游戏（`dino3d`）

> 对应 Git Commit：`4a2800b816` — `package/utils: add dino3d Stardew-style 3D dinosaur runner (ST7789V + KEY0)`

### 1. 设计与技术实现
- **软件包位置**：`package/utils/dino3d/`（`Makefile` + `src/dino3d.c`，安装路径 `/usr/bin/dino3d`）
- **星露谷物语（Stardew Valley）3D 田园画面管线（~30~33 FPS）**：
  - **四段式昼夜光影平滑插值**：清晨蓝天 → 午后暖阳 → 鹈鹕镇橘金日落 → 星空萤火虫夜晚（每约 220 分平滑流转，也可按 `t` 手动切换；日落/夜晚时路边农舍窗户自动点亮暖黄灯光，草地飘起发光萤火虫，天空出现闪烁星点与金色弯月）；
  - **预计算 3D 透视地面扫描线**：启动时预计算 `g_row_z[y]` 与道路半宽 `g_row_road_hw[y]` 查找表，每帧快速渲染双层视差远山、飘动像素云、暖赭色农场土路与车辙、野花草地及远景大气雾化；
  - **画家算法深度排序（Back-to-Front）**：将两侧 3D 木栅栏（立柱+透视横杆）、星露谷风松树/橡树/金秋枫树/樱花树/红顶谷仓、各类 3D 障碍物与主角恐龙统一按 Z 深度从远到近排序光栅化；
  - **3D 像素风恐龙（Pepper Rex 配色）与丰富障碍物**：
    - 主角采用 3/4 过肩视角体素拼接（翠绿体色 + 奶油腹色 + 橙色背棘 + 三节摆尾 + 交替奔跑双腿 + 眨眼动画 + 落地压缩/起跳拉伸 + 扬尘粒子 + 撞击晕眩 `X_X` 眼与旋转金星）；
    - 随分数梯度解锁 **金黄草垛**、**红蘑菇苔藓树桩**、**粉花 3D 仙人掌**、**木箱大南瓜** 与 **高低空振翅乌鸦**，每个障碍均投射地面阴影便于 3D 测距；
  - **木框羊皮纸 HUD 与高分持久化**：顶部显示历史最高分（自动持久化至 `/etc/dino3d.hi`）、当前分、昼夜图标、`KEY0` 实时按下指示灯以及每 100 分金色烟花祝贺。
- **板载 `KEY0`（`GPIO1_IO18`）安全接管机制（核心避坑）**：
  - **风险背景**：设备树 `imx6ull-alientek-mini.dts` 中 `KEY0` 默认挂接在 `gpio-keys`（`KEY_RESTART`），由 `kmod-gpio-button-hotplug` 驱动并触发 OpenWrt 的 `/etc/rc.button/reset`——直接按下 `KEY0` 短按会**重启系统**，长按 ≥5 秒会**恢复出厂设置**，同时内核会独占该 GPIO 引脚导致用户态无法申请。
  - **运行时无痛接管方案**：
    1. 启动时自动扫描 `/sys/bus/platform/drivers/gpio-keys/` 并向 `unbind` 写入设备名（`gpio-keys`），立刻停止复位热插拔事件并释放 `GPIO1_IO18`；
    2. 通过 Linux 6.12 原生 **GPIO v2 字符设备接口**（`/dev/gpiochip0` line 18，`GPIO_V2_GET_LINE_IOCTL`，配置 `GPIO_V2_LINE_FLAG_INPUT | GPIO_V2_LINE_FLAG_ACTIVE_LOW`，并内置 `/sys/class/gpio/gpio18` 兜底与 15ms 软件消抖）轮询按键电平与边沿；
    3. 按 `q` 或收到 `SIGINT`/`SIGTERM`/`SIGHUP` 退出时，关闭 GPIO 句柄并自动写回 `/sys/bus/platform/drivers/gpio-keys/bind`，无缝恢复原硬件复位键功能。
  - **单键手感优化**：针对单按钮 `KEY0` 实现**可变跳高**（轻点低跳、按住 ≤180ms 持续加速高跳）、**120ms 落地预输入缓冲**、**60ms 土狼时间**以及可选板载蜂鸣器 SFX（`/sys/class/leds/alientek:beep/brightness`，默认静音，`-b` 或运行中按 `b` 开关）。

### 2. 编译打包与运行验证

```bash
cd /home/lixiang/imx6ull/openwrt
rm -f tmp/.packagedeps
make package/utils/dino3d/compile CONFIG_PACKAGE_dino3d=m V=s
```

编译产出（`-O2 -Wall -Wextra` **零警告编译通过**）：
- OpenWrt 软件包：`bin/packages/arm_cortex-a7_neon-vfpv4/base/dino3d-1.0-r1.apk`（**31 KB**）
- 独立可执行文件：`/home/lixiang/imx6ull/dino3d`（**49 KB**，ARM hard-float musl ELF）

上传运行与控制说明（**实机验收通过**）：
```sh
# 拷贝至开发板
scp -O /home/lixiang/imx6ull/dino3d root@192.168.3.67:/usr/bin/dino3d

# 在开发板运行（加 -b 开启蜂鸣器音效）
chmod +x /usr/bin/dino3d
dino3d
# 控制：KEY0 开始/跳跃（轻按低跳、长按高跳）/重开
# 串口辅助键：[Space/w] 跳跃 | [s] 速降/下蹲 | [t] 切换昼夜时段 | [b] 开关蜂鸣器 | [q]/Ctrl+C 安全退出并恢复 gpio-keys
```

---

## 七、RTL8152B USB 网卡适配与 WAN + LAN 双网口路由

> 对应 Git Commit：`aa5262b8ca` — `imx: enable RTL8152 USB Ethernet and WAN+LAN dual-port config for ALIENTEK i.MX6ULL Mini`

### 1. 架构与口序设计
正点原子 i.MX6ULL Mini 仅自带 1 个百兆网口（`ENET2` / `LAN8720A`）。通过底板 `USB_HOST`（`usbotg2`，EHCI 2.0 Host）接入 **Realtek RTL8152B** USB 转百兆网口网卡，即可构建完整的双网口 OpenWrt 路由器：

| 逻辑接口 | 网卡名 | 硬件端口 | 默认配置 |
| :--- | :--- | :--- | :--- |
| **LAN** | `eth0`（`br-lan`） | 板载网口（`fec2` / `LAN8720A`） | 静态 IP **`192.168.1.1/24`**，开启 `dnsmasq` DHCP 服务与 LuCI 后台 |
| **WAN** | `eth1` | **RTL8152B**（插 `USB_HOST` Type-A 口） | DHCP 客户端（支持在 LuCI 切为 PPPoE 拨号），`firewall4` 自动启用 `lan → wan` NAT 转发 |

> **口序稳定性说明**：板载 `fec2` 为内核内置驱动（启动约 1.8s 完成探测），`r8152.ko` 为可加载内核模块（启动约 15s 由 `kmodloader` 加载），因此无论上电前还是运行后热插拔 USB 网卡，板载网口始终固定为 `eth0`，RTL8152B 始终固定为 `eth1`，永不漂移。

### 2. 代码改动明细

#### (1) 默认预装 RTL8152 驱动：`target/linux/imx/image/cortexa7.mk`
在 `Device/alientek_imx6ull-mini` 的 `DEVICE_PACKAGES` 中加入 `kmod-usb-net-rtl8152`（自动拉入 `r8152-firmware`、`kmod-mii`、`kmod-libphy`、`kmod-crypto-sha256`）：

```makefile
  DEVICE_PACKAGES := kmod-can kmod-can-flexcan kmod-can-raw kmod-leds-gpio \
	kmod-gpio-button-hotplug kmod-usb-chipidea2 kmod-usb-storage \
	kmod-usb-net-rtl8152 kobs-ng
```

#### (2) 板级默认双网口映射：`target/linux/imx/cortexa7/base-files/etc/board.d/02_network`
```sh
case "$board" in
alientek,imx6ull-mini)
	ucidef_set_interfaces_lan_wan "eth0" "eth1"
	;;
technexion,imx7d-pico-pi)
	ucidef_set_interface_lan "eth0"
	;;
*)
	ucidef_set_interfaces_lan_wan "eth0" "eth1"
	;;
esac
```

### 3. 编译打包与实机验证

```bash
cd /home/lixiang/imx6ull/openwrt
rm -rf tmp
echo "CONFIG_PACKAGE_kmod-usb-net-rtl8152=y" >> .config
make defconfig
make package/firmware/linux-firmware/compile target/linux/compile package/kernel/linux/compile package/base-files/compile -j8 V=s
make package/install target/install -j8
```

编译产出：
- 内核模块包：`bin/targets/imx/cortexa7/packages/kmod-usb-net-rtl8152-6.12.120-r1.apk`（45 KB，内含 101 KB `r8152.ko`）
- 固件包：`bin/packages/arm_cortex-a7_neon-vfpv4/base/r8152-firmware-20261019-r3.apk`（11 KB，兼顾 RTL8153/RTL8156 升级扩展）
- 在线升级镜像：`bin/targets/imx/cortexa7/openwrt-imx-cortexa7-alientek_imx6ull-mini-squashfs-sysupgrade.bin`（7.5 MB）

使用 `sysupgrade -n`（全新套用双网口默认配置）升级后实机验证：
- **内核驱动探测日志**（RTL8152B 芯片无需外部 `.fw` 固件，驱动自动跳过固件加载并上线）：
  ```text
  [   16.212090] usbcore: registered new device driver r8152-cfgselector
  [   16.398571] r8152-cfgselector 1-1: reset high-speed USB device number 2 using ci_hdrc
  [   16.731525] r8152 1-1:1.0: skip request firmware
  [   16.772317] r8152 1-1:1.0 eth1: v1.12.13
  [   16.776686] usbcore: registered new interface driver r8152
  [   38.217170] r8152 1-1:1.0 eth1: carrier on
  ```
- **WAN 口状态与外网连通性**：`ubus call network.interface.wan status` 显示 `eth1` `up: true`，成功通过 DHCP 获取上级路由分配地址 `192.168.3.7/24`、默认网关与 DNS `192.168.3.1`；`ping -c 3 223.5.5.5` 延迟 **14.99 ms、0% 丢包**。
- **LAN 口与 LuCI 验证**：下游终端接板载 `eth0` 后正常获取 `192.168.1.x` 地址并访问 `http://192.168.1.1` LuCI 管理页，系统内存占用仅 **38.43 MiB / 240.45 MiB (15%)**，NAND `/overlay` 剩余 **435.22 MiB**。

---

## 八、SoC 动态调频（CPUFreq 792 MHz）与真实 CPU 温度（`imx_thermal`）

> 对应 Git Commit：`40c30e046f` — `imx: enable i.MX6UL/ULL CPUFreq and thermal hwmon in cortexa7 kernel config`

### 1. 根因分析
- OpenWrt 的 `target/linux/imx/config-6.12` 已内置 `CONFIG_CPU_FREQ=y`、6 种调频策略（`performance` / `schedutil` / `ondemand` / `powersave` / `conservative` / `userspace`）、`CONFIG_IMX_THERMAL=y`、`CONFIG_NVMEM_IMX_OCOTP=y` 与 `CONFIG_REGULATOR_ANATOP=y`；
- 但 `target/linux/imx/cortexa7/config-default` 仅启用了 i.MX7D 使用的 `CONFIG_ARM_IMX_CPUFREQ_DT=y`，未启用 i.MX6UL/i.MX6ULL 专用的 `CONFIG_ARM_IMX6Q_CPUFREQ=y`，导致：
  1. CPU 停留在 U-Boot 启动时的 `396 MHz`，未释放 `MCIMX6Y2CVM08AB` 的 `792 MHz` 额定主频；
  2. `imx_thermal` 因找不到 cpufreq cooling device 一直处于 `deferred probe`，`/sys/class/thermal/thermal_zone0` 无法注册。
- 经核查 `imx6ull.dtsi` 与 `imx6ul.dtsi`，`&cpu0` 已内置 `198 / 396 / 528 / 792 / 900 MHz` OPP 表（由 `ocotp` 的 `cpu_speed_grade` 熔丝自动裁剪至芯片标称的 `792 MHz`），且由芯片内部 ANATOP LDO（`reg_arm` / `reg_soc`）独立稳压，无需外部 PMIC。

### 2. 代码改动：`target/linux/imx/cortexa7/config-default`

```kconfig
CONFIG_ARM_IMX6Q_CPUFREQ=y
CONFIG_THERMAL_HWMON=y
```
- `CONFIG_ARM_IMX6Q_CPUFREQ=y`：同时触发 `arch/arm/mach-imx/mach-imx6ul.c` 注册 `imx6q-cpufreq` 平台设备与编译 `drivers/cpufreq/imx6q-cpufreq.c`，解锁 `198 / 396 / 528 / 792 MHz` 四档调频并激活 `imx_thermal`；
- `CONFIG_THERMAL_HWMON=y`：同步将 `thermal_zone0` 暴露为 `/sys/class/hwmon/hwmon0/temp1_input`，便于 `desk_monitor` 及 LuCI 监控插件读取。

### 3. 编译升级与验证命令

```bash
cd /home/lixiang/imx6ull/openwrt
make target/linux/compile package/kernel/linux/compile -j8 V=s
make package/install target/install -j8
```

> 因修改了内核配置会导致 `vermagic` 变化，必须同步执行 `package/kernel/linux/compile` 与 `package/install target/install` 重新生成完整 `sysupgrade.bin` 并刷入，保证所有 `.ko` 模块版本一致。

保留现有双网口配置在线升级：
```sh
sysupgrade /tmp/openwrt-imx-cortexa7-alientek_imx6ull-mini-squashfs-sysupgrade.bin
```

重启后验证调频与真实芯片温度：
```sh
cat /sys/devices/system/cpu/cpufreq/policy0/scaling_available_frequencies
cat /sys/devices/system/cpu/cpufreq/policy0/scaling_cur_freq
cat /sys/devices/system/cpu/cpufreq/policy0/scaling_governor
cat /sys/class/thermal/thermal_zone0/type
cat /sys/class/thermal/thermal_zone0/temp
cat /sys/class/hwmon/hwmon0/temp1_input

# 可选：切换为按负载动态调频（默认 performance = 792 MHz）
echo schedutil > /sys/devices/system/cpu/cpufreq/policy0/scaling_governor
```

---

## 九、裸跑 `mihomo` + `procd` + `nftables` TProxy + 离线 `metacubexd` 透明代理

> 对应 Git Commit：`4ef8bebc2d` — `package/network/services: add mihomo core with nftables TProxy and metacubexd UI`

### 1. 硬件约束与方案选型

针对正点原子 i.MX6ULL Mini（单核 Cortex-A7 792 MHz NEON/VFPv4、`256 MiB` DDR3L 内存、`512 MiB` SLC NAND、`435 MiB` 可用 `/overlay`、OpenWrt 25.12 `fw4/nftables` + `apk`）选择最轻量的原生透明代理方案：

- **内核选型**：官方预编译 **`mihomo v1.19.36` (`linux-armv7`)** 静态 Go 可执行文件，原生运行于 ARMv7 硬浮点，不经过 UPX 加壳（利用 SquashFS 按需分页 `mmap`，避免常驻解压吃光 256 MiB RAM）；
- **前端面板**：内置离线 **`metacubexd v1.281.1`** 到 `/etc/mihomo/ui`，局域网直连 `http://192.168.1.1:9090/ui` 管理节点与日志，无需依赖外网 CDN 或重型 LuCI 插件；
- **依赖精简**：仅依赖 `+ca-bundle +kmod-nft-tproxy +kmod-nft-socket +kmod-inet-diag +ip-tiny +curl`，用 `ip-tiny` 替代 `ip-full` 以保留完整 `ip rule` / `ip route` 策略路由能力的同时剔除目标固件中冗余的 `libbpf` / `elfutils` / `bzip2`；
- **低内存与防断网保护**：
  - `procd` 启动环境注入 `GOMEMLIMIT=110MiB` 与 `GOGC=50`，并将 `find-process-mode: off`、`geodata-mode: false`、`tcp-concurrent: false`、`ipv6: false` 作为默认调优项；
  - 启动前自动执行 `mihomo -t` 校验配置，校验失败时自动撤销 TProxy 与恢复 `dnsmasq`，杜绝错误配置导致整网失联。

### 2. 软件包结构：`package/network/services/mihomo/`

```text
package/network/services/mihomo/
├── Makefile                    # 打包官方 mihomo-linux-armv7 + metacubexd，禁用 GNU strip，声明 conffiles
└── files/
    ├── mihomo.config           # /etc/config/mihomo (UCI 配置：开关、端口、mark、GOMEMLIMIT、block_quic 等)
    ├── mihomo.init             # /etc/init.d/mihomo (procd 守护、配置预检、S99 开机自启)
    ├── mihomo-tproxy.sh        # /usr/libexec/mihomo-tproxy.sh (独立 table inet mihomo + 策略路由 + dnsmasq 联动)
    ├── mihomo-ctl              # /usr/bin/mihomo-ctl (status / set-sub / update-sub / test / logs / start|stop|restart)
    └── config.yaml             # /etc/mihomo/config.yaml (低内存 TProxy + Fake-IP + DIRECT 兜底模板)
```

### 3. `nftables` TProxy 与 DNS 流量链路设计

- **独立表隔离**：全部规则置于独立的 `table inet mihomo`，与 OpenWrt `fw4` 的 `table inet fw4` 互不干扰，防火墙重载不会冲掉代理规则；
- **防回环机制**：`mihomo` 配置 `routing-mark: 255`（`0xff`），`prerouting` 与 `output` 链均在最前放行 `meta mark 255`；
- **策略路由**：
  ```sh
  ip rule add fwmark 1 lookup 100 pref 100
  ip route add local 0.0.0.0/0 dev lo table 100
  ```
- **核心链职责**：
  1. `chain dstnat`（`priority dstnat`）：劫持 LAN 客户端发往外部（非路由器本机）的 TCP/UDP 53 端口 DNS 请求并重定向至 `mihomo` DNS（`:1053`）；
  2. `chain prerouting`（`priority mangle`）：
     - 放行 `meta mark 255`；
     - 已建立的 TCP 透明代理连接通过 `socket transparent 1` 直接打标 `0x1` 送往本地透明 socket；
     - 来自 `lo` 且标记 `0x1` 的路由器本机回环流量直接 `tproxy ip to :7894`；
     - 放行非 LAN 接口、非 TCP/UDP、目的为路由器本机/广播/组播、端口 53（交给 `dstnat`）及 `@reserved_ip` 私有网段（**不含 `198.18.0.0/15` Fake-IP**）；
     - 其余发往公网及 Fake-IP 的流量全部 `tproxy ip to :7894 meta mark set 1 accept`；
  3. `chain output`（`priority mangle`，`proxy_router=1` 时启用）：放行 `meta mark 255`、DHCP `67/68` 与本地/保留网段，对其余出站 TCP/UDP 打标 `0x1` 经 `table 100` 重路由至 `lo` 进入 `prerouting` TProxy；
- **DNS 联动**：启动时自动将 `dhcp.@dnsmasq[0]` 切换为 `noresolv=1`、`cachesize=0`、`server=127.0.0.1#1053`（保留 `.lan` 本地域名解析），服务停止时自动从 `/var/run/mihomo_dnsmasq.bak` 还原原始 `dnsmasq` 配置。

### 4. 编译、升级与实机验证

#### (1) 编译打包
```bash
cd /home/lixiang/imx6ull/openwrt
rm -f tmp/.packagedeps tmp/.packageinfo
echo 'CONFIG_PACKAGE_mihomo=y' >> .config
make defconfig
make download -j4
make target/linux/compile package/compile -j8
make package/install target/install -j4
```
生成完整升级固件 `bin/targets/imx/cortexa7/openwrt-imx-cortexa7-alientek_imx6ull-mini-squashfs-sysupgrade.bin`（约 `27 MB`）及独立包 `bin/packages/arm_cortex-a7_neon-vfpv4/base/mihomo-1.19.36-r1.apk`（约 `25 MB`）。

#### (2) 上板在线升级
```bash
# 在 WSL 终端上传固件
scp -O /home/lixiang/imx6ull/openwrt/bin/targets/imx/cortexa7/openwrt-imx-cortexa7-alientek_imx6ull-mini-squashfs-sysupgrade.bin root@192.168.1.1:/tmp/
```
```sh
# 在开发板串口/SSH 执行在线升级
sysupgrade /tmp/openwrt-imx-cortexa7-alientek_imx6ull-mini-squashfs-sysupgrade.bin
```

#### (3) 实机验收输出
开机自启后运行 `mihomo-ctl status` 实测全部通过：
```text
=== Process & Memory ===
PID: 3607
Name:   mihomo
VmSize:   631592 kB
VmRSS:     56612 kB
Threads:        8

=== Listening Ports ===
tcp  :::7890 / :::7894 / :::1053 / :::9090  LISTEN  3607/mihomo
udp  :::7890 / :::7894 / :::1053                    3607/mihomo

=== Policy Routing ===
100:    from all fwmark 0x1 lookup 100
local default dev lo scope host

=== nftables (table inet mihomo) ===
table inet mihomo { set reserved_ip ... chain dstnat ... chain prerouting ... chain output ... }

=== Web UI ===
metacubexd: http://192.168.1.1:9090/ui
```

#### (4) 日常运维与调优常用命令
```sh
# 1) 一键导入订阅（自动生成低内存 proxy-providers 配置并校验后重启）
mihomo-ctl set-sub "你的订阅链接"

# 2) 查看运行状态 / 校验配置 / 查看日志
mihomo-ctl status
mihomo-ctl test
mihomo-ctl logs

# 3) 可选：屏蔽 QUIC (UDP 443) 迫使浏览器回退 TCP，显著降低单核 CPU 占用
uci set mihomo.config.block_quic='1' && uci commit mihomo && mihomo-ctl restart

# 4) 停用透明代理并自动恢复原网络/DNS
mihomo-ctl stop
```

---

## 十、Git 提交记录索引与一键复现指南

### 1. 本阶段 Git 提交总览（分支 `alientek-imx6ull-mini`）

| Commit | 类型 | 改动文件 | 说明 |
| :--- | :--- | :--- | :--- |
| `f9bfa4d84c` | 内核/DTS | `package/kernel/linux/modules/iio.mk`<br/>`target/linux/imx/files/.../imx6ull-alientek-mini.dts` | 新增 `kmod-iio-inv-mpu6050-i2c` 与 `&i2c1` `mpu6050@68` 节点 |
| `087d964855` | 内核/DTS | `package/kernel/linux/modules/video.mk`<br/>`target/linux/imx/files/.../imx6ull-alientek-mini.dts` | 新增 `kmod-fb-tft-st7789v` 与 `&ecspi3` `st7789v@0` 节点 |
| `921f59504d` | 应用包 | `package/utils/spirit-level/Makefile`<br/>`package/utils/spirit-level/src/spirit_level.c` | 240×240 实时电子水平仪 |
| `343cfce966` | 应用包 | `package/utils/desk-monitor/Makefile`<br/>`package/utils/desk-monitor/src/desk_monitor.c` | 博朗风格 4 页桌面监控屏（倾斜切页） |
| `2ddc37970b` | 应用包 | `package/utils/cube3d/Makefile`<br/>`package/utils/cube3d/src/cube3d.c` | 复古荧光绿 CRT 3D 姿态立方体 |
| `4a2800b816` | 应用包 | `package/utils/dino3d/Makefile`<br/>`package/utils/dino3d/src/dino3d.c` | 星露谷物语风格 3D 恐龙跑酷游戏（ST7789V + KEY0） |
| `aa5262b8ca` | 网络/镜像 | `target/linux/imx/image/cortexa7.mk`<br/>`target/linux/imx/cortexa7/base-files/etc/board.d/02_network` | 默认内置 `kmod-usb-net-rtl8152` 并启用 `eth0=LAN / eth1=WAN` 双网口 |
| `40c30e046f` | 内核配置 | `target/linux/imx/cortexa7/config-default` | 开启 `CONFIG_ARM_IMX6Q_CPUFREQ`（792 MHz 调频）与 `CONFIG_THERMAL_HWMON`（真 CPU 温度） |
| `4ef8bebc2d` | 代理服务 | `package/network/services/mihomo/*` | 集成 `mihomo v1.19.36` + 离线 `metacubexd` + `procd` 低内存守护 + `nftables` TProxy 透明代理 |

### 2. 一键将全部驱动、应用与透明代理编入固件

若需在新固件中一次性预装全部驱动（含 RTL8152B 双网口默认配置）、四个演示程序以及 `mihomo` 透明代理（无需单独 `scp`）：

```bash
cd /home/lixiang/imx6ull/openwrt
rm -rf tmp
cat >> .config << 'EOF'
CONFIG_PACKAGE_kmod-usb-net-rtl8152=y
CONFIG_PACKAGE_kmod-iio-inv-mpu6050-i2c=y
CONFIG_PACKAGE_kmod-fb-tft-st7789v=y
CONFIG_PACKAGE_spirit-level=y
CONFIG_PACKAGE_desk-monitor=y
CONFIG_PACKAGE_cube3d=y
CONFIG_PACKAGE_dino3d=y
CONFIG_PACKAGE_mihomo=y
EOF
make defconfig
make -j8
```

刷写或 `sysupgrade` 升级后，系统即自带 `/usr/bin/spirit_level`、`/usr/bin/desk_monitor`、`/usr/bin/cube3d`、`/usr/bin/dino3d` 与开机自启的 `mihomo` + `metacubexd` 透明代理服务。
