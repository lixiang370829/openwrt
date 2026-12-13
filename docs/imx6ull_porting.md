# 正点原子 I.MX6ULL Mini（NAND 版）OpenWrt 25.12 移植记录

> **文档说明**：本文档记录基于官方最新稳定分支 **OpenWrt 25.12**（Linux 6.12.120 + U-Boot 2022.01）向正点原子 **I.MX6ULL Mini（底板 V1.7 + NAND 核心板 V1.4）** 移植的全过程操作步骤、关键硬件避坑点以及全部新增/修改代码。

---

## 一、硬件平台与原理图分析结论

依据 `/home/lixiang/imx6ull/pdf/` 下的两份原理图：
- 核心板：`IMX6ULL_CORE_V1.4(核心板原理图).pdf`
- 底板：`IMX6ULL_MINI_V1.7(Mini底板原理图).pdf`

### 1. 核心板与底板关键硬件参数

| 模块 | 硬件规格 | 引脚 / 地址 / 移植要点 |
| :--- | :--- | :--- |
| **SoC** | `MCIMX6Y2CVM05AB` / `MCIMX6Y2CVM08AB` | ARM Cortex-A7（528MHz / 792MHz），24MHz 主晶振 + 32.768kHz RTC |
| **DDR3L** | `NT5CC128M16JR-EK`（**256MB**，16-bit） | 128M×16（**14 行地址 / 10 列地址 / 8 Banks**），必须区别于官方 EVK 的 512MB（15 行） |
| **板载存储** | Micron SLC Raw NAND（`MT29F2G08ABAEAWP` 256MB 或 `MT29F4G08ABADAWP` 512MB） | GPMI 8-bit 接口，Page=2KB / OOB=64B / Block=128KB，与 `USDHC2` 引脚复用 |
| **以太网（重点）** | **单网口 `ENET2` + `LAN8720A`**（无 `ENET1` PHY） | PHY 地址 **`0x1`**；MDIO=`GPIO1_IO06`，MDC=`GPIO1_IO07`；复位脚 **`SNVS_TAMPER8` (`GPIO5_IO08`)**（低有效，位于 `iomuxc_snvs`）；50MHz RMII 时钟由 SoC `ENET2_TX_CLK` 输出 |
| **MicroSD / SDIO WiFi** | `TF_CARD1` 与 `P2`（SDIO WiFi）**共用 `USDHC1`** | `USDHC1_CD_B`=`GPIO1_IO19`；TF 卡与 SDIO WiFi 互斥，使用 SDIO WiFi 须从 NAND 启动 |
| **调试串口** | `UART1` → `SGM3157` → `CH340C` (`USB_TTL`) | 控制台 `ttymxc0,115200` |
| **USB** | `USB_OTG1`（Micro-USB，`ID`=`GPIO1_IO00`）+ `USB_OTG2`（Type-A Host） | OTG1 用于 `uuu` 刷机/OTG；OTG2 为专用 Host 口 |
| **电源与看门狗** | 分立 `MP2144` DCDC（无 PF3000 PMIC，无 74LV595） | `LCD_RESET(E9)` 经 0Ω 接 `nWDOG`，复用为 `WDOG1_WDOG_ANY` 实现硬件复位 |
| **板载外设** | `LED0`、`KEY0`、`BEEP`、`CAN1`、`RS485`、`I2C1/2` | `LED0`=`GPIO1_IO03`(低有效)；`KEY0`=`GPIO1_IO18`(低有效)；`BEEP`=`GPIO5_IO01`(低有效，位于 `iomuxc_snvs`)；`CAN1`=`TJA1050`(`UART3_CTS/RTS`)；`RS485`=`SP3485` 硬件自动流控(`UART3_TX/RX`)；`I2C1`=`UART4`；`I2C2`=`UART5` |

### 2. 启动拨码开关（`BOOT_CFG1`）配置

| 启动方式 | D1 | D2 | D3 | D4 | D5 | D6 | D7 | D8 | 说明 |
| :--- | :-: | :-: | :-: | :-: | :-: | :-: | :-: | :-: | :--- |
| **USB 烧录 (Serial Downloader)** | OFF | ON | OFF | OFF | OFF | OFF | OFF | OFF | 配合 `uuu` 刷机/救砖 |
| **MicroSD (TF 卡)** | ON | OFF | OFF | OFF | OFF | OFF | ON | OFF | **Phase A 调试启动** |
| **NAND** | ON | OFF | OFF | OFF | ON | OFF | ON | OFF | **Phase B 固化启动** |

### 3. 相比官方 `imx6ull-14x14-evk` 的 4 个关键避坑点

1. **256MB DDR3L DCD 参数**：官方 EVK 为 512MB（`MMDC_MDCTL = 0x84180000`，`MDASP = 0x4F`），本板 256MB 须改为 `MMDC_MDCTL = 0x83180000`（14 行地址）、`MDASP = 0x47`，DTS `memory` 节点为 `0x10000000`（256MB）。
2. **LAN8720A 替代 KSZ8081**：
   - U-Boot `mx6ullevk.c` 中默认有一行写死给 KSZ8081 的寄存器操作 `phy_write(phydev, MDIO_DEVAD_NONE, 0x1f, 0x8190);`，必须用 `#ifdef CONFIG_PHY_MICREL_KSZ8XXX` 隔离，否则会干扰 LAN8720A。
   - U-Boot 开启 `CONFIG_PHY_SMSC=y`，Linux 6.12 开启 `CONFIG_SMSC_PHY=y`。
3. **`iomuxc_snvs` 引脚归属**：在 i.MX6ULL 上，`SNVS_TAMPER0..9`（如 `GPIO5_IO08` 网口复位、`GPIO5_IO01` 蜂鸣器）属于 **`&iomuxc_snvs`** 控制器，必须使用双 L 宏 `MX6ULL_PAD_SNVS_TAMPER8__GPIO5_IO08`，不能错用 `MX6UL_PAD_*` 放到 `&iomuxc` 中。
4. **单镜像 U-Boot 打包**：OpenWrt 原有 `imx-sdcard-raw-uboot` 面向 SPL + `u-boot-dtb.img`（i.MX7D），而 i.MX6ULL 输出单个 `u-boot-dtb.imx`，需在 `cortexa7.mk` 中新增 `imx-sdcard-imx-uboot` 直接写入 1KB 偏移处（`seek=1`）。

---

## 二、宿主机环境准备与源码拉取

### 1. 宿主机环境核验
- **系统**：Ubuntu 24.04.5 LTS (Noble)
- **资源**：12 核 CPU，7.7 GiB RAM + 2.0 GiB Swap，`/home/lixiang/imx6ull` 可用磁盘空间 928 GiB
- **补充安装缺失依赖**：
  ```bash
  sudo apt update && sudo apt install -y swig device-tree-compiler u-boot-tools xsltproc libelf-dev python3-dev
  ```

### 2. 拉取 OpenWrt 25.12 官方源码与 Feeds

```bash
cd /home/lixiang/imx6ull
git clone --branch openwrt-25.12 --single-branch https://github.com/openwrt/openwrt.git /home/lixiang/imx6ull/openwrt
cd /home/lixiang/imx6ull/openwrt
# 基线提交：0b9f10475c (base-files: sysupgrade: keep changed apk conffiles with -o)

./scripts/feeds update -a
./scripts/feeds install -a
```

---

## 三、Phase A（TF 卡最小系统）改动文件总览

本次移植共**修改 5 个文件**、**新增 4 个文件**（均位于 `/home/lixiang/imx6ull/openwrt/` 下）：

| 类型 | 文件路径 | 作用 |
| :---: | :--- | :--- |
| **新增** | `package/boot/uboot-imx/patches/0002-arm-imx6ull-add-alientek-imx6ull-mini-support.patch` | U-Boot 2022.01 适配补丁（256MB DCD、LAN8720A、Mini DTS、defconfig） |
| **修改** | `package/boot/uboot-imx/Makefile` | 注册 `U-Boot/mx6ull_alientek_mini` 构建目标 |
| **新增** | `target/linux/imx/files/arch/arm/boot/dts/nxp/imx/imx6ull-alientek-mini.dts` | Linux 6.12 完整板级设备树（含 256MB DDR、ENET2、TF、GPMI NAND 分区、外设） |
| **新增** | `target/linux/imx/patches-6.12/320-ARM-dts-imx6ull-add-alientek-mini-board.patch` | 将 `imx6ull-alientek-mini.dtb` 加入内核编译列表 |
| **修改** | `target/linux/imx/cortexa7/config-default` | 开启 `CONFIG_SMSC_PHY=y` 支持 LAN8720A |
| **新增** | `target/linux/imx/image/bootscript-alientek_imx6ull-mini` | U-Boot 启动脚本（从 TF 卡分区 1 加载 `uImage` 和 `.dtb`） |
| **修改** | `target/linux/imx/image/cortexa7.mk` | 新增 `imx-sdcard-imx-uboot` 打包宏及 `alientek_imx6ull-mini` 设备 Profile |
| **修改** | `target/linux/imx/cortexa7/base-files/etc/board.d/02_network` | 配置单网口 `eth0` 默认映射为 `lan` |
| **修改** | `target/linux/imx/cortexa7/base-files/lib/upgrade/platform.sh` | 接入 `imx_sdcard_*` 实现 TF 卡 `sysupgrade` 升级 |
| **新增** | `package/utils/f2fs-tools/patches/010-fix-musl-lseek64.patch` | 修复 `f2fs-tools 1.16.0` 在 musl 1.2.5 + GCC 14 下 `lseek64` 宏冲突 |

---

## 四、全部新增与修改代码明细

### 1. U-Boot 2022.01 适配

#### (1) 修改 `package/boot/uboot-imx/Makefile`

```diff
--- a/package/boot/uboot-imx/Makefile
+++ b/package/boot/uboot-imx/Makefile
@@ -36,6 +36,14 @@ define U-Boot/mx6cuboxi
   BUILD_DEVICES:=solidrun_cubox-i
 endef
 
+define U-Boot/mx6ull_alientek_mini
+  NAME:=ALIENTEK i.MX6ULL Mini
+  UBOOT_IMAGE:=u-boot-dtb.imx
+  UBOOT_MAKE_FLAGS+=u-boot-dtb.imx
+  BUILD_SUBTARGET:=cortexa7
+  BUILD_DEVICES:=alientek_imx6ull-mini
+endef
+
 define U-Boot/pico-pi-imx7d
   NAME:=TechNexion PICO-PI-IMX7D
   UBOOT_IMAGE:=SPL u-boot-dtb.img
@@ -53,6 +61,7 @@ endef
 UBOOT_TARGETS := \
 	apalis_imx6 \
 	mx6cuboxi \
+	mx6ull_alientek_mini \
 	pico-pi-imx7d \
 	wandboard
```

#### (2) 新增 `package/boot/uboot-imx/patches/0002-arm-imx6ull-add-alientek-imx6ull-mini-support.patch`

> 关键设计说明：
> - 新增 `board/freescale/mx6ullevk/imximage-256m.cfg`，将 `0x021B0040`（`MDASP`）改为 `0x00000047`、`0x021B0000`（`MDCTL`）改为 `0x83180000`；
> - 隔离 `mx6ullevk.c` 中 KSZ8081 专用的 `0x1f` 寄存器写入；
> - 新增 `configs/mx6ull_alientek_mini_defconfig`，默认开启 `CONFIG_PHY_SMSC`、`CONFIG_CMD_NANDBCB`、`CONFIG_MTD_RAW_NAND`、`CONFIG_NAND_MXS_DT`、`CONFIG_CMD_UBI`、`CONFIG_CMD_PART`，并使用通用 `load mmc 0:1 ${loadaddr} /boot.scr` 兼容 ext4/FAT 引导分区；
> - 新增 `arch/arm/dts/imx6ull-alientek-mini.dts` 与 `imx6ull-alientek-mini-u-boot.dtsi`。

```diff
From: OpenWrt Porting <dev@openwrt.org>
Subject: [PATCH] arm: imx6ull: add ALIENTEK i.MX6ULL Mini (NAND/256MB) support

Add board configuration, 256MB DDR3L DCD (NT5CC128M16JR-EK), and device tree
for the ALIENTEK i.MX6ULL Mini carrier board with the NAND core board
(256MB DDR3L, Micron SLC GPMI NAND, ENET2 + LAN8720A PHY at addr 0x1 with
GPIO5_IO08 hardware reset, USDHC1 MicroSD).

Signed-off-by: OpenWrt Porting <dev@openwrt.org>
---
 arch/arm/dts/Makefile                         |   1 +
 arch/arm/dts/imx6ull-alientek-mini-u-boot.dtsi|  22 ++++
 arch/arm/dts/imx6ull-alientek-mini.dts        | 155 ++++++++++++++++++++++++++
 board/freescale/mx6ullevk/imximage-256m.cfg   | 115 +++++++++++++++++++
 board/freescale/mx6ullevk/mx6ullevk.c         |   2 +
 configs/mx6ull_alientek_mini_defconfig        |  66 +++++++++++
 6 files changed, 361 insertions(+)

--- a/arch/arm/dts/Makefile
+++ b/arch/arm/dts/Makefile
@@ -838,6 +838,7 @@ dtb-$(CONFIG_MX6UL) += \
 
 dtb-$(CONFIG_MX6ULL) += \
 	imx6ull-14x14-evk.dtb \
+	imx6ull-alientek-mini.dtb \
 	imx6ull-colibri.dtb \
 	imx6ull-colibri-emmc.dtb \
 	imx6ull-myir-mys-6ulx-eval.dtb \
--- /dev/null
+++ b/arch/arm/dts/imx6ull-alientek-mini-u-boot.dtsi
@@ -0,0 +1,22 @@
+// SPDX-License-Identifier: GPL-2.0+
+
+&{/aliases} {
+	u-boot,dm-pre-reloc;
+};
+
+&{/soc} {
+	u-boot,dm-pre-reloc;
+};
+
+&aips2 {
+	u-boot,dm-pre-reloc;
+};
+
+&iomuxc {
+	u-boot,dm-pre-reloc;
+};
+
+&iomuxc_snvs {
+	u-boot,dm-pre-reloc;
+};
+
--- /dev/null
+++ b/arch/arm/dts/imx6ull-alientek-mini.dts
@@ -0,0 +1,155 @@
+// SPDX-License-Identifier: (GPL-2.0 OR MIT)
+/*
+ * ALIENTEK i.MX6ULL Mini (V1.7 carrier + V1.4 NAND core board, 256MB DDR3L)
+ */
+
+/dts-v1/;
+
+#include "imx6ull.dtsi"
+
+/ {
+	model = "ALIENTEK i.MX6ULL Mini Board";
+	compatible = "alientek,imx6ull-mini", "fsl,imx6ull";
+
+	aliases {
+		ethernet0 = &fec2;
+		mmc0 = &usdhc1;
+	};
+
+	chosen {
+		stdout-path = &uart1;
+	};
+
+	memory@80000000 {
+		device_type = "memory";
+		reg = <0x80000000 0x10000000>;
+	};
+
+	reg_vcc_3v3: regulator-vcc-3v3 {
+		compatible = "regulator-fixed";
+		regulator-name = "DCDC_3V3";
+		regulator-min-microvolt = <3300000>;
+		regulator-max-microvolt = <3300000>;
+		regulator-always-on;
+	};
+};
+
+&clks {
+	assigned-clocks = <&clks IMX6UL_CLK_PLL3_PFD2>;
+	assigned-clock-rates = <320000000>;
+};
+
+&uart1 {
+	pinctrl-names = "default";
+	pinctrl-0 = <&pinctrl_uart1>;
+	status = "okay";
+};
+
+&fec2 {
+	pinctrl-names = "default";
+	pinctrl-0 = <&pinctrl_enet2 &pinctrl_enet2_reset>;
+	phy-mode = "rmii";
+	phy-handle = <&ethphy1>;
+	phy-reset-gpios = <&gpio5 8 GPIO_ACTIVE_LOW>;
+	phy-reset-duration = <20>;
+	phy-reset-post-delay = <20>;
+	status = "okay";
+
+	mdio {
+		#address-cells = <1>;
+		#size-cells = <0>;
+
+		ethphy1: ethernet-phy@1 {
+			compatible = "ethernet-phy-ieee802.3-c22";
+			reg = <1>;
+			clocks = <&clks IMX6UL_CLK_ENET2_REF>;
+			clock-names = "rmii-ref";
+		};
+	};
+};
+
+&usdhc1 {
+	pinctrl-names = "default";
+	pinctrl-0 = <&pinctrl_usdhc1>;
+	cd-gpios = <&gpio1 19 GPIO_ACTIVE_LOW>;
+	vmmc-supply = <&reg_vcc_3v3>;
+	no-1-8-v;
+	keep-power-in-suspend;
+	status = "okay";
+};
+
+&gpmi {
+	pinctrl-names = "default";
+	pinctrl-0 = <&pinctrl_gpmi_nand>;
+	fsl,use-minimum-ecc;
+	nand-on-flash-bbt;
+	status = "okay";
+};
+
+&wdog1 {
+	pinctrl-names = "default";
+	pinctrl-0 = <&pinctrl_wdog>;
+	fsl,ext-reset-output;
+	status = "okay";
+};
+
+&iomuxc {
+	pinctrl_uart1: uart1grp {
+		fsl,pins = <
+			MX6UL_PAD_UART1_TX_DATA__UART1_DCE_TX	0x1b0b1
+			MX6UL_PAD_UART1_RX_DATA__UART1_DCE_RX	0x1b0b1
+		>;
+	};
+
+	pinctrl_enet2: enet2grp {
+		fsl,pins = <
+			MX6UL_PAD_GPIO1_IO07__ENET2_MDC		0x1b0b0
+			MX6UL_PAD_GPIO1_IO06__ENET2_MDIO	0x1b0b0
+			MX6UL_PAD_ENET2_RX_EN__ENET2_RX_EN	0x1b0b0
+			MX6UL_PAD_ENET2_RX_ER__ENET2_RX_ER	0x1b0b0
+			MX6UL_PAD_ENET2_RX_DATA0__ENET2_RDATA00	0x1b0b0
+			MX6UL_PAD_ENET2_RX_DATA1__ENET2_RDATA01	0x1b0b0
+			MX6UL_PAD_ENET2_TX_EN__ENET2_TX_EN	0x1b0b0
+			MX6UL_PAD_ENET2_TX_DATA0__ENET2_TDATA00	0x1b0b0
+			MX6UL_PAD_ENET2_TX_DATA1__ENET2_TDATA01	0x1b0b0
+			MX6UL_PAD_ENET2_TX_CLK__ENET2_REF_CLK2	0x4001b031
+		>;
+	};
+
+	pinctrl_usdhc1: usdhc1grp {
+		fsl,pins = <
+			MX6UL_PAD_SD1_CMD__USDHC1_CMD		0x17059
+			MX6UL_PAD_SD1_CLK__USDHC1_CLK		0x10059
+			MX6UL_PAD_SD1_DATA0__USDHC1_DATA0	0x17059
+			MX6UL_PAD_SD1_DATA1__USDHC1_DATA1	0x17059
+			MX6UL_PAD_SD1_DATA2__USDHC1_DATA2	0x17059
+			MX6UL_PAD_SD1_DATA3__USDHC1_DATA3	0x17059
+			MX6UL_PAD_UART1_RTS_B__GPIO1_IO19	0x17059
+		>;
+	};
+
+	pinctrl_gpmi_nand: gpminandgrp {
+		fsl,pins = <
+			MX6UL_PAD_NAND_DATA00__RAWNAND_DATA00	0x100a9
+			MX6UL_PAD_NAND_DATA01__RAWNAND_DATA01	0x100a9
+			MX6UL_PAD_NAND_DATA02__RAWNAND_DATA02	0x100a9
+			MX6UL_PAD_NAND_DATA03__RAWNAND_DATA03	0x100a9
+			MX6UL_PAD_NAND_DATA04__RAWNAND_DATA04	0x100a9
+			MX6UL_PAD_NAND_DATA05__RAWNAND_DATA05	0x100a9
+			MX6UL_PAD_NAND_DATA06__RAWNAND_DATA06	0x100a9
+			MX6UL_PAD_NAND_DATA07__RAWNAND_DATA07	0x100a9
+			MX6UL_PAD_NAND_CLE__RAWNAND_CLE		0x100a9
+			MX6UL_PAD_NAND_ALE__RAWNAND_ALE		0x100a9
+			MX6UL_PAD_NAND_RE_B__RAWNAND_RE_B	0x100a9
+			MX6UL_PAD_NAND_WE_B__RAWNAND_WE_B	0x100a9
+			MX6UL_PAD_NAND_CE0_B__RAWNAND_CE0_B	0x100a9
+			MX6UL_PAD_NAND_READY_B__RAWNAND_READY_B	0x100a9
+			MX6UL_PAD_NAND_WP_B__RAWNAND_WP_B	0x100a9
+		>;
+	};
+
+	pinctrl_wdog: wdoggrp {
+		fsl,pins = <
+			MX6UL_PAD_LCD_RESET__WDOG1_WDOG_ANY	0x30b0
+		>;
+	};
+};
+
+&iomuxc_snvs {
+	pinctrl_enet2_reset: enet2resetgrp {
+		fsl,pins = <
+			MX6ULL_PAD_SNVS_TAMPER8__GPIO5_IO08	0x10b0
+		>;
+	};
+};
--- /dev/null
+++ b/board/freescale/mx6ullevk/imximage-256m.cfg
@@ -0,0 +1,115 @@
+/* SPDX-License-Identifier: GPL-2.0+ */
+/*
+ * 256MB DDR3L (NT5CC128M16JR-EK, 128Mx16, 14 row / 10 col / 8 banks)
+ * DCD configuration for ALIENTEK i.MX6ULL NAND core board.
+ */
+
+#define __ASSEMBLY__
+#include <config.h>
+
+IMAGE_VERSION 2
+
+#ifdef CONFIG_QSPI_BOOT
+BOOT_FROM	qspi
+#elif defined(CONFIG_NOR_BOOT)
+BOOT_FROM	nor
+#else
+BOOT_FROM	sd
+#endif
+
+#ifdef CONFIG_USE_IMXIMG_PLUGIN
+PLUGIN	board/freescale/mx6ullevk/plugin.bin 0x00907000
+#else
+
+#ifdef CONFIG_IMX_HAB
+CSF CONFIG_CSF_SIZE
+#endif
+
+/* Enable all clocks */
+DATA 4 0x020c4068 0xffffffff
+DATA 4 0x020c406c 0xffffffff
+DATA 4 0x020c4070 0xffffffff
+DATA 4 0x020c4074 0xffffffff
+DATA 4 0x020c4078 0xffffffff
+DATA 4 0x020c407c 0xffffffff
+DATA 4 0x020c4080 0xffffffff
+
+DATA 4 0x020E04B4 0x000C0000
+DATA 4 0x020E04AC 0x00000000
+DATA 4 0x020E027C 0x00000030
+DATA 4 0x020E0250 0x00000030
+DATA 4 0x020E024C 0x00000030
+DATA 4 0x020E0490 0x00000030
+DATA 4 0x020E0288 0x000C0030
+DATA 4 0x020E0270 0x00000000
+DATA 4 0x020E0260 0x00000030
+DATA 4 0x020E0264 0x00000030
+DATA 4 0x020E04A0 0x00000030
+DATA 4 0x020E0494 0x00020000
+DATA 4 0x020E0280 0x00000030
+DATA 4 0x020E0284 0x00000030
+DATA 4 0x020E04B0 0x00020000
+DATA 4 0x020E0498 0x00000030
+DATA 4 0x020E04A4 0x00000030
+DATA 4 0x020E0244 0x00000030
+DATA 4 0x020E0248 0x00000030
+DATA 4 0x021B001C 0x00008000
+DATA 4 0x021B0800 0xA1390003
+DATA 4 0x021B080C 0x00000004
+DATA 4 0x021B083C 0x41640158
+DATA 4 0x021B0848 0x40403237
+DATA 4 0x021B0850 0x40403C33
+DATA 4 0x021B081C 0x33333333
+DATA 4 0x021B0820 0x33333333
+DATA 4 0x021B082C 0xf3333333
+DATA 4 0x021B0830 0xf3333333
+DATA 4 0x021B08C0 0x00944009
+DATA 4 0x021B08b8 0x00000800
+DATA 4 0x021B0004 0x0002002D
+DATA 4 0x021B0008 0x1B333030
+DATA 4 0x021B000C 0x676B52F3
+DATA 4 0x021B0010 0xB66D0B63
+DATA 4 0x021B0014 0x01FF00DB
+DATA 4 0x021B0018 0x00201740
+DATA 4 0x021B001C 0x00008000
+DATA 4 0x021B002C 0x000026D2
+DATA 4 0x021B0030 0x006B1023
+DATA 4 0x021B0040 0x00000047
+DATA 4 0x021B0000 0x83180000
+DATA 4 0x021B0890 0x00400000
+DATA 4 0x021B001C 0x02008032
+DATA 4 0x021B001C 0x00008033
+DATA 4 0x021B001C 0x00048031
+DATA 4 0x021B001C 0x15208030
+DATA 4 0x021B001C 0x04008040
+DATA 4 0x021B0020 0x00000800
+DATA 4 0x021B0818 0x00000227
+DATA 4 0x021B0004 0x0002552D
+DATA 4 0x021B0404 0x00011006
+DATA 4 0x021B001C 0x00000000
+
+#endif
--- a/arch/arm/include/asm/arch-mx6/crm_regs.h
+++ b/arch/arm/include/asm/arch-mx6/crm_regs.h
@@ -431,15 +431,15 @@ struct mxc_ccm_reg {
 #define MXC_CCM_CS2CDR_ENFC_CLK_SEL_DQ(v)		(((v) & 0x3) << 16)
 
 #define MXC_CCM_CS2CDR_ENFC_CLK_SEL_MASK		\
-	((is_mx6dqp() || is_cpu_type(MXC_CPU_MX6UL)) ?	\
+	((is_mx6dqp() || is_cpu_type(MXC_CPU_MX6UL) || is_mx6ull()) ?	\
 	 MXC_CCM_CS2CDR_ENFC_CLK_SEL_MASK_DQP :		\
 	 MXC_CCM_CS2CDR_ENFC_CLK_SEL_MASK_DQ)
 #define MXC_CCM_CS2CDR_ENFC_CLK_SEL_OFFSET		\
-	((is_mx6dqp() || is_cpu_type(MXC_CPU_MX6UL)) ?	\
+	((is_mx6dqp() || is_cpu_type(MXC_CPU_MX6UL) || is_mx6ull()) ?	\
 	 MXC_CCM_CS2CDR_ENFC_CLK_SEL_OFFSET_DQP :	\
 	 MXC_CCM_CS2CDR_ENFC_CLK_SEL_OFFSET_DQ)
 #define MXC_CCM_CS2CDR_ENFC_CLK_SEL(v)			\
-	((is_mx6dqp() || is_cpu_type(MXC_CPU_MX6UL)) ?	\
+	((is_mx6dqp() || is_cpu_type(MXC_CPU_MX6UL) || is_mx6ull()) ?	\
 	 MXC_CCM_CS2CDR_ENFC_CLK_SEL_DQP(v) :		\
 	 MXC_CCM_CS2CDR_ENFC_CLK_SEL_DQ(v))
 
--- a/board/freescale/mx6ullevk/mx6ullevk.c
+++ b/board/freescale/mx6ullevk/mx6ullevk.c
@@ -95,18 +95,35 @@ static int setup_fec(int fec_id)
 
 int board_phy_config(struct phy_device *phydev)
 {
+#ifdef CONFIG_PHY_MICREL_KSZ8XXX
 	phy_write(phydev, MDIO_DEVAD_NONE, 0x1f, 0x8190);
+#endif
 
 	if (phydev->drv->config)
 		phydev->drv->config(phydev);
 
 	return 0;
 }
 #endif
 
+#ifdef CONFIG_NAND_MXS
+static void setup_gpmi_nand(void)
+{
+	struct mxc_ccm_reg *mxc_ccm = (struct mxc_ccm_reg *)CCM_BASE_ADDR;
+
+	setbits_le32(&mxc_ccm->CCGR0, MXC_CCM_CCGR0_APBHDMA_MASK);
+	setup_gpmi_io_clk((MXC_CCM_CS2CDR_ENFC_CLK_PODF(0) |
+			   MXC_CCM_CS2CDR_ENFC_CLK_PRED(3) |
+			   MXC_CCM_CS2CDR_ENFC_CLK_SEL(3)));
+}
+#endif
+
 int board_init(void)
 {
 	/* Address of boot parameters */
 	gd->bd->bi_boot_params = PHYS_SDRAM + 0x100;
 
 #ifdef	CONFIG_FEC_MXC
 	setup_fec(CONFIG_FEC_ENET_DEV);
 #endif
+#ifdef	CONFIG_NAND_MXS
+	setup_gpmi_nand();
+#endif
 
 	return 0;
 }
--- a/include/configs/mx6ullevk.h
+++ b/include/configs/mx6ullevk.h
@@ -105,6 +105,7 @@
 			"bootz; " \
 		"fi;\0" \
 
+#ifndef CONFIG_BOOTCOMMAND
 #define CONFIG_BOOTCOMMAND \
 	   "run findfdt;" \
 	   "mmc dev ${mmcdev};" \
@@ -118,6 +119,7 @@
 			   "fi; " \
 		   "fi; " \
 	   "else run netboot; fi"
+#endif
 
 /* Miscellaneous configurable options */
 
@@ -149,4 +151,10 @@
 #endif
 #endif
 
+#ifdef CONFIG_MTD_RAW_NAND
+#define CONFIG_SYS_MAX_NAND_DEVICE	1
+#define CONFIG_SYS_NAND_BASE		0x40000000
+#define CONFIG_SYS_NAND_5_ADDR_CYCLE
+#endif
+
 #endif
--- /dev/null
+++ b/configs/mx6ull_alientek_mini_defconfig
@@ -0,0 +1,66 @@
+CONFIG_ARM=y
+CONFIG_ARCH_MX6=y
+CONFIG_SYS_TEXT_BASE=0x87800000
+CONFIG_SYS_MALLOC_LEN=0x1000000
+CONFIG_NR_DRAM_BANKS=1
+CONFIG_SYS_MEMTEST_START=0x80000000
+CONFIG_SYS_MEMTEST_END=0x88000000
+CONFIG_ENV_SIZE=0x2000
+CONFIG_ENV_OFFSET=0xC0000
+CONFIG_MX6ULL=y
+CONFIG_TARGET_MX6ULL_14X14_EVK=y
+CONFIG_IMX_CONFIG="board/freescale/mx6ullevk/imximage-256m.cfg"
+CONFIG_DM_GPIO=y
+CONFIG_DEFAULT_DEVICE_TREE="imx6ull-alientek-mini"
+CONFIG_SUPPORT_RAW_INITRD=y
+CONFIG_BOARD_EARLY_INIT_F=y
+CONFIG_HUSH_PARSER=y
+CONFIG_USE_BOOTCOMMAND=y
+CONFIG_BOOTCOMMAND="mmc dev 0; if mmc rescan; then if load mmc 0:1 ${loadaddr} /boot.scr; then source ${loadaddr}; fi; fi"
+CONFIG_CMD_BOOTZ=y
+CONFIG_CMD_MEMTEST=y
+CONFIG_CMD_GPIO=y
+CONFIG_CMD_I2C=y
+CONFIG_CMD_MMC=y
+CONFIG_CMD_PART=y
+CONFIG_CMD_NAND=y
+CONFIG_CMD_NAND_TRIMFFS=y
+CONFIG_CMD_NANDBCB=y
+CONFIG_CMD_UBI=y
+CONFIG_CMD_DHCP=y
+CONFIG_CMD_PING=y
+CONFIG_CMD_CACHE=y
+CONFIG_CMD_EXT2=y
+CONFIG_CMD_EXT4=y
+CONFIG_CMD_EXT4_WRITE=y
+CONFIG_CMD_FAT=y
+CONFIG_CMD_FS_GENERIC=y
+CONFIG_OF_CONTROL=y
+CONFIG_ENV_OVERWRITE=y
+CONFIG_ENV_IS_IN_MMC=y
+CONFIG_SYS_RELOC_GD_ENV_ADDR=y
+CONFIG_SYS_MMC_ENV_DEV=0
+CONFIG_ENV_VARS_UBOOT_RUNTIME_CONFIG=y
+CONFIG_BOUNCE_BUFFER=y
+CONFIG_DM_I2C=y
+CONFIG_SYS_I2C_MXC=y
+CONFIG_FSL_USDHC=y
+CONFIG_MTD=y
+CONFIG_MTD_RAW_NAND=y
+CONFIG_NAND_MXS=y
+CONFIG_NAND_MXS_DT=y
+CONFIG_SYS_NAND_ONFI_DETECTION=y
+CONFIG_SYS_NAND_USE_FLASH_BBT=y
+CONFIG_PHYLIB=y
+CONFIG_PHY_SMSC=y
+CONFIG_DM_ETH=y
+CONFIG_DM_ETH_PHY=y
+CONFIG_FEC_MXC=y
+CONFIG_MII=y
+CONFIG_PINCTRL=y
+CONFIG_PINCTRL_IMX6=y
+CONFIG_DM_REGULATOR=y
+CONFIG_DM_REGULATOR_FIXED=y
+CONFIG_DM_REGULATOR_GPIO=y
+CONFIG_MXC_UART=y
+CONFIG_IMX_THERMAL=y
```

---

### 2. Linux 6.12 内核与设备树适配

#### (1) 新增 `target/linux/imx/files/arch/arm/boot/dts/nxp/imx/imx6ull-alientek-mini.dts`

```dts
// SPDX-License-Identifier: (GPL-2.0 OR MIT)
/*
 * Device Tree for ALIENTEK i.MX6ULL Mini (V1.7 carrier + V1.4 NAND core board)
 * - SoC: MCIMX6Y2CVM05AB / MCIMX6Y2CVM08AB (i.MX6ULL)
 * - RAM: 256MB DDR3L (NT5CC128M16JR-EK)
 * - Storage: 256MB/512MB Micron SLC GPMI NAND (MT29F2G08 / MT29F4G08)
 * - Ethernet: ENET2 only, LAN8720A RMII PHY at addr 0x1, reset on GPIO5_IO08
 * - MicroSD: USDHC1 (shared with P2 SDIO WiFi header)
 */

/dts-v1/;

#include <dt-bindings/input/input.h>
#include "imx6ull.dtsi"

/ {
	model = "ALIENTEK i.MX6ULL Mini Board";
	compatible = "alientek,imx6ull-mini", "fsl,imx6ull";

	aliases {
		ethernet0 = &fec2;
		mmc0 = &usdhc1;
		led-boot = &led_sys;
		led-failsafe = &led_sys;
		led-running = &led_sys;
		led-upgrade = &led_sys;
	};

	chosen {
		stdout-path = &uart1;
	};

	memory@80000000 {
		device_type = "memory";
		reg = <0x80000000 0x10000000>;
	};

	reg_vcc_3v3: regulator-vcc-3v3 {
		compatible = "regulator-fixed";
		regulator-name = "DCDC_3V3";
		regulator-min-microvolt = <3300000>;
		regulator-max-microvolt = <3300000>;
		regulator-always-on;
	};

	reg_vcc_5v: regulator-vcc-5v {
		compatible = "regulator-fixed";
		regulator-name = "DCDC_5V";
		regulator-min-microvolt = <5000000>;
		regulator-max-microvolt = <5000000>;
		regulator-always-on;
	};

	leds {
		compatible = "gpio-leds";
		pinctrl-names = "default";
		pinctrl-0 = <&pinctrl_leds &pinctrl_beep>;

		led_sys: led-0 {
			label = "red:status";
			gpios = <&gpio1 3 GPIO_ACTIVE_LOW>;
			default-state = "on";
		};

		beep {
			label = "alientek:beep";
			gpios = <&gpio5 1 GPIO_ACTIVE_LOW>;
			default-state = "off";
		};
	};

	gpio-keys {
		compatible = "gpio-keys";
		pinctrl-names = "default";
		pinctrl-0 = <&pinctrl_keys>;

		key-reset {
			label = "reset";
			linux,code = <KEY_RESTART>;
			gpios = <&gpio1 18 GPIO_ACTIVE_LOW>;
			debounce-interval = <20>;
		};
	};
};

&clks {
	assigned-clocks = <&clks IMX6UL_CLK_PLL3_PFD2>;
	assigned-clock-rates = <320000000>;
};

&uart1 {
	pinctrl-names = "default";
	pinctrl-0 = <&pinctrl_uart1>;
	status = "okay";
};

&uart3 {
	pinctrl-names = "default";
	pinctrl-0 = <&pinctrl_uart3>;
	status = "okay";
};

&can1 {
	pinctrl-names = "default";
	pinctrl-0 = <&pinctrl_flexcan1>;
	xceiver-supply = <&reg_vcc_5v>;
	status = "okay";
};

&i2c1 {
	clock-frequency = <100000>;
	pinctrl-names = "default";
	pinctrl-0 = <&pinctrl_i2c1>;
	status = "okay";
};

&i2c2 {
	clock-frequency = <100000>;
	pinctrl-names = "default";
	pinctrl-0 = <&pinctrl_i2c2>;
	status = "okay";
};

&fec2 {
	pinctrl-names = "default";
	pinctrl-0 = <&pinctrl_enet2 &pinctrl_enet2_reset>;
	phy-mode = "rmii";
	phy-handle = <&ethphy1>;
	phy-supply = <&reg_vcc_3v3>;
	status = "okay";

	mdio {
		#address-cells = <1>;
		#size-cells = <0>;

		ethphy1: ethernet-phy@1 {
			compatible = "ethernet-phy-ieee802.3-c22";
			reg = <1>;
			reset-gpios = <&gpio5 8 GPIO_ACTIVE_LOW>;
			reset-assert-us = <20000>;
			reset-deassert-us = <20000>;
			smsc,disable-energy-detect;
			clocks = <&clks IMX6UL_CLK_ENET2_REF>;
			clock-names = "rmii-ref";
		};
	};
};

&usdhc1 {
	pinctrl-names = "default";
	pinctrl-0 = <&pinctrl_usdhc1>;
	cd-gpios = <&gpio1 19 GPIO_ACTIVE_LOW>;
	vmmc-supply = <&reg_vcc_3v3>;
	no-1-8-v;
	keep-power-in-suspend;
	wakeup-source;
	status = "okay";
};

&gpmi {
	pinctrl-names = "default";
	pinctrl-0 = <&pinctrl_gpmi_nand>;
	fsl,use-minimum-ecc;
	nand-on-flash-bbt;
	status = "okay";

	partitions {
		compatible = "fixed-partitions";
		#address-cells = <1>;
		#size-cells = <1>;

		partition@0 {
			label = "bootloader";
			reg = <0x00000000 0x00400000>;
		};

		partition@400000 {
			label = "u-boot-env";
			reg = <0x00400000 0x00100000>;
		};

		partition@500000 {
			label = "ubi";
			reg = <0x00500000 0x00000000>;
		};
	};
};

&usbotg1 {
	dr_mode = "otg";
	pinctrl-names = "default";
	pinctrl-0 = <&pinctrl_usb_otg1>;
	disable-over-current;
	status = "okay";
};

&usbotg2 {
	dr_mode = "host";
	vbus-supply = <&reg_vcc_5v>;
	disable-over-current;
	status = "okay";
};

&usbphy1 {
	fsl,tx-d-cal = <106>;
};

&usbphy2 {
	fsl,tx-d-cal = <106>;
};

&snvs_poweroff {
	status = "okay";
};

&snvs_pwrkey {
	status = "okay";
};

&wdog1 {
	pinctrl-names = "default";
	pinctrl-0 = <&pinctrl_wdog>;
	fsl,ext-reset-output;
	status = "okay";
};

&iomuxc {
	pinctrl_uart1: uart1grp {
		fsl,pins = <
			MX6UL_PAD_UART1_TX_DATA__UART1_DCE_TX	0x1b0b1
			MX6UL_PAD_UART1_RX_DATA__UART1_DCE_RX	0x1b0b1
		>;
	};

	pinctrl_uart3: uart3grp {
		fsl,pins = <
			MX6UL_PAD_UART3_TX_DATA__UART3_DCE_TX	0x1b0b1
			MX6UL_PAD_UART3_RX_DATA__UART3_DCE_RX	0x1b0b1
		>;
	};

	pinctrl_flexcan1: flexcan1grp {
		fsl,pins = <
			MX6UL_PAD_UART3_RTS_B__FLEXCAN1_RX	0x1b020
			MX6UL_PAD_UART3_CTS_B__FLEXCAN1_TX	0x1b020
		>;
	};

	pinctrl_i2c1: i2c1grp {
		fsl,pins = <
			MX6UL_PAD_UART4_TX_DATA__I2C1_SCL	0x4001b8b0
			MX6UL_PAD_UART4_RX_DATA__I2C1_SDA	0x4001b8b0
		>;
	};

	pinctrl_i2c2: i2c2grp {
		fsl,pins = <
			MX6UL_PAD_UART5_TX_DATA__I2C2_SCL	0x4001b8b0
			MX6UL_PAD_UART5_RX_DATA__I2C2_SDA	0x4001b8b0
		>;
	};

	pinctrl_enet2: enet2grp {
		fsl,pins = <
			MX6UL_PAD_GPIO1_IO07__ENET2_MDC		0x1b0b0
			MX6UL_PAD_GPIO1_IO06__ENET2_MDIO	0x1b0b0
			MX6UL_PAD_ENET2_RX_EN__ENET2_RX_EN	0x1b0b0
			MX6UL_PAD_ENET2_RX_ER__ENET2_RX_ER	0x1b0b0
			MX6UL_PAD_ENET2_RX_DATA0__ENET2_RDATA00	0x1b0b0
			MX6UL_PAD_ENET2_RX_DATA1__ENET2_RDATA01	0x1b0b0
			MX6UL_PAD_ENET2_TX_EN__ENET2_TX_EN	0x1b0b0
			MX6UL_PAD_ENET2_TX_DATA0__ENET2_TDATA00	0x1b0b0
			MX6UL_PAD_ENET2_TX_DATA1__ENET2_TDATA01	0x1b0b0
			MX6UL_PAD_ENET2_TX_CLK__ENET2_REF_CLK2	0x4001b031
		>;
	};

	pinctrl_usdhc1: usdhc1grp {
		fsl,pins = <
			MX6UL_PAD_SD1_CMD__USDHC1_CMD		0x17059
			MX6UL_PAD_SD1_CLK__USDHC1_CLK		0x10059
			MX6UL_PAD_SD1_DATA0__USDHC1_DATA0	0x17059
			MX6UL_PAD_SD1_DATA1__USDHC1_DATA1	0x17059
			MX6UL_PAD_SD1_DATA2__USDHC1_DATA2	0x17059
			MX6UL_PAD_SD1_DATA3__USDHC1_DATA3	0x17059
			MX6UL_PAD_UART1_RTS_B__GPIO1_IO19	0x17059
		>;
	};

	pinctrl_gpmi_nand: gpminandgrp {
		fsl,pins = <
			MX6UL_PAD_NAND_DATA00__RAWNAND_DATA00	0x100a9
			MX6UL_PAD_NAND_DATA01__RAWNAND_DATA01	0x100a9
			MX6UL_PAD_NAND_DATA02__RAWNAND_DATA02	0x100a9
			MX6UL_PAD_NAND_DATA03__RAWNAND_DATA03	0x100a9
			MX6UL_PAD_NAND_DATA04__RAWNAND_DATA04	0x100a9
			MX6UL_PAD_NAND_DATA05__RAWNAND_DATA05	0x100a9
			MX6UL_PAD_NAND_DATA06__RAWNAND_DATA06	0x100a9
			MX6UL_PAD_NAND_DATA07__RAWNAND_DATA07	0x100a9
			MX6UL_PAD_NAND_CLE__RAWNAND_CLE		0x100a9
			MX6UL_PAD_NAND_ALE__RAWNAND_ALE		0x100a9
			MX6UL_PAD_NAND_RE_B__RAWNAND_RE_B	0x100a9
			MX6UL_PAD_NAND_WE_B__RAWNAND_WE_B	0x100a9
			MX6UL_PAD_NAND_CE0_B__RAWNAND_CE0_B	0x100a9
			MX6UL_PAD_NAND_READY_B__RAWNAND_READY_B	0x100a9
			MX6UL_PAD_NAND_WP_B__RAWNAND_WP_B	0x100a9
		>;
	};

	pinctrl_usb_otg1: usbotg1grp {
		fsl,pins = <
			MX6UL_PAD_GPIO1_IO00__ANATOP_OTG1_ID	0x17059
		>;
	};

	pinctrl_leds: ledsgrp {
		fsl,pins = <
			MX6UL_PAD_GPIO1_IO03__GPIO1_IO03	0x10b0
		>;
	};

	pinctrl_keys: keysgrp {
		fsl,pins = <
			MX6UL_PAD_UART1_CTS_B__GPIO1_IO18	0x1b0b0
		>;
	};

	pinctrl_wdog: wdoggrp {
		fsl,pins = <
			MX6UL_PAD_LCD_RESET__WDOG1_WDOG_ANY	0x30b0
		>;
	};
};

&iomuxc_snvs {
	pinctrl_enet2_reset: enet2resetgrp {
		fsl,pins = <
			MX6ULL_PAD_SNVS_TAMPER8__GPIO5_IO08	0x10b0
		>;
	};

	pinctrl_beep: beepgrp {
		fsl,pins = <
			MX6ULL_PAD_SNVS_TAMPER1__GPIO5_IO01	0x10b0
		>;
	};
};
```

#### (2) 新增 `target/linux/imx/patches-6.12/320-ARM-dts-imx6ull-add-alientek-mini-board.patch`

```diff
From: OpenWrt Porting <dev@openwrt.org>
Subject: [PATCH] ARM: dts: imx6ull: add ALIENTEK i.MX6ULL Mini dtb to Makefile

Signed-off-by: OpenWrt Porting <dev@openwrt.org>
---
--- a/arch/arm/boot/dts/nxp/imx/Makefile
+++ b/arch/arm/boot/dts/nxp/imx/Makefile
@@ -326,6 +326,7 @@ dtb-$(CONFIG_SOC_IMX6UL) += \
 	imx6ul-tx6ul-0011.dtb \
 	imx6ul-tx6ul-mainboard.dtb \
 	imx6ull-14x14-evk.dtb \
+	imx6ull-alientek-mini.dtb \
 	imx6ull-colibri-aster.dtb \
 	imx6ull-colibri-emmc-aster.dtb \
 	imx6ull-colibri-emmc-eval-v3.dtb \
```

#### (3) 修改 `target/linux/imx/cortexa7/config-default`

```diff
--- a/target/linux/imx/cortexa7/config-default
+++ b/target/linux/imx/cortexa7/config-default
@@ -76,6 +76,7 @@ CONFIG_PINCTRL_IMX7D=y
 CONFIG_PM_GENERIC_DOMAINS=y
 CONFIG_PM_GENERIC_DOMAINS_OF=y
 CONFIG_RESET_IMX7=y
+CONFIG_SMSC_PHY=y
 CONFIG_SOC_IMX6=y
 CONFIG_SOC_IMX6UL=y
 CONFIG_SOC_IMX7D=y
```

---

### 3. OpenWrt 镜像打包与板级脚本适配

#### (1) 新增 `target/linux/imx/image/bootscript-alientek_imx6ull-mini`

```sh
echo "ALIENTEK i.MX6ULL Mini OpenWrt boot script"

setenv console "console=ttymxc0,115200"
setenv fdt_name imx6ull-alientek-mini.dtb
setenv mmcdev 0
setenv mmcrootpart 2
setenv loadaddr 0x80800000
setenv fdt_addr 0x83000000

mmc dev ${mmcdev}
part uuid mmc ${mmcdev}:${mmcrootpart} uuid
setenv bootargs "${console} root=PARTUUID=${uuid} rw rootwait"

load mmc ${mmcdev}:1 ${loadaddr} /uImage
load mmc ${mmcdev}:1 ${fdt_addr} /${fdt_name}
bootm ${loadaddr} - ${fdt_addr}
```

#### (2) 修改 `target/linux/imx/image/cortexa7.mk`

```diff
--- a/target/linux/imx/image/cortexa7.mk
+++ b/target/linux/imx/image/cortexa7.mk
@@ -2,6 +2,15 @@ DEVICE_VARS += UBOOT
 
 include common.mk
 
+define Build/imx-sdcard-imx-uboot
+	$(Build/imx-combined-image-prepare)
+
+	$(Build/imx-combined-image)
+	dd if=$(STAGING_DIR_IMAGE)/$(UBOOT)-u-boot-dtb.imx of=$@ bs=1024 seek=1 conv=notrunc
+
+	$(Build/imx-combined-image-clean)
+endef
+
 define Device/Default
   PROFILES := Default
   FILESYSTEMS := squashfs ext4
@@ -14,6 +23,20 @@ define Device/Default
   IMAGES :=
 endef
 
+define Device/alientek_imx6ull-mini
+  DEVICE_VENDOR := ALIENTEK
+  DEVICE_MODEL := i.MX6ULL Mini
+  UBOOT := mx6ull_alientek_mini
+  DEVICE_DTS := imx6ull-alientek-mini
+  DEVICE_PACKAGES := kmod-can kmod-can-flexcan kmod-can-raw kmod-leds-gpio \
+	kmod-gpio-button-hotplug kmod-usb-chipidea2 kmod-usb-storage kobs-ng
+  FILESYSTEMS := squashfs
+  IMAGES := combined.bin sysupgrade.bin
+  IMAGE/combined.bin := append-rootfs | pad-extra 128k | imx-sdcard-imx-uboot
+  IMAGE/sysupgrade.bin := sysupgrade-tar | append-metadata
+endef
+TARGET_DEVICES += alientek_imx6ull-mini
+
 define Device/technexion_imx7d-pico-pi
```

#### (3) 修改 `target/linux/imx/cortexa7/base-files/etc/board.d/02_network`

```diff
--- a/target/linux/imx/cortexa7/base-files/etc/board.d/02_network
+++ b/target/linux/imx/cortexa7/base-files/etc/board.d/02_network
@@ -5,6 +5,7 @@ board=$(board_name)
 board_config_update
 
 case "$board" in
+alientek,imx6ull-mini|\
 technexion,imx7d-pico-pi)
 	ucidef_set_interface_lan "eth0"
 	;;
```

#### (4) 修改 `target/linux/imx/cortexa7/base-files/lib/upgrade/platform.sh`

```diff
--- a/target/linux/imx/cortexa7/base-files/lib/upgrade/platform.sh
+++ b/target/linux/imx/cortexa7/base-files/lib/upgrade/platform.sh
@@ -4,6 +4,7 @@ RAMFS_COPY_BIN='blkid jffs2reset'
 
 enable_image_metadata_check() {
 	case "$(board_name)" in
+	alientek,imx6ull-mini|\
 	technexion,imx7d-pico-pi)
 		REQUIRE_IMAGE_METADATA=1
 		;;
@@ -15,6 +16,7 @@ platform_check_image() {
 	local board=$(board_name)
 
 	case "$board" in
+	alientek,imx6ull-mini|\
 	technexion,imx7d-pico-pi)
 		return 0
 		;;
@@ -28,6 +30,7 @@ platform_do_upgrade() {
 	local board=$(board_name)
 
 	case "$board" in
+	alientek,imx6ull-mini|\
 	technexion,imx7d-pico-pi)
 		imx_sdcard_do_upgrade "$1"
 		;;
@@ -38,6 +41,7 @@ platform_copy_config() {
 	local board=$(board_name)
 
 	case "$board" in
+	alientek,imx6ull-mini|\
 	technexion,imx7d-pico-pi)
 		imx_sdcard_copy_config
 		;;
@@ -48,6 +52,7 @@ platform_pre_upgrade() {
 	local board=$(board_name)
 
 	case "$board" in
+	alientek,imx6ull-mini|\
 	technexion,imx7d-pico-pi)
 		imx_sdcard_pre_upgrade
 		;;
```

---

## 五、配置生成、编译步骤与问题处理记录

### 1. 生成 `.config`（含 LuCI 与 NAND 工具）

```bash
cd /home/lixiang/imx6ull/openwrt
rm -rf tmp/
cat > .config << 'EOF'
CONFIG_TARGET_imx=y
CONFIG_TARGET_imx_cortexa7=y
CONFIG_TARGET_imx_cortexa7_DEVICE_alientek_imx6ull-mini=y
CONFIG_PACKAGE_luci=y
CONFIG_PACKAGE_ubi-utils=y
CONFIG_PACKAGE_nand-utils=y
EOF
make defconfig
```

### 2. 源码预下载与编译

```bash
# 预下载源码包
make download -j8

# 补充下载未在默认 download 列表中的 tools/lz4（离线构建排坑记录）
make tools/lz4/download V=s

# 启动编译（7.7 GiB 内存建议 -j8 避免链接期 OOM）
make -j8
```

> **编译排坑与结果记录**：
> 1. **离线编译间接依赖缺失**：OpenWrt 25.12 的 `make download` 不会递归拉取部分宿主/构建期依赖包，实际补充下载了 `tools/lz4`、`ncurses`、`lua`、`ucert`、`csstidy`、`musl-fts`、`libmd`、`libsepol`、`pcre2`、`libpcap`、`linux-atm`、`openssl`、`libselinux`；
> 2. **`f2fs-tools 1.16.0` 与 musl 1.2.5 / GCC 14 冲突**：musl 1.2.5 将 `lseek64` 定义为宏 `#define lseek64 lseek`，导致 `lib/libf2fs_io.c:73` 报错 `conflicting types for 'lseek'`。新增补丁 `package/utils/f2fs-tools/patches/010-fix-musl-lseek64.patch` 将 `#ifndef HAVE_LSEEK64` 改为 `#if !defined(HAVE_LSEEK64) && !defined(lseek64)` 后编译通过；
> 3. **实机首启 `MXS NAND: DMA read error`**：U-Boot 2022.01 的 `mx6ullevk.c` 未调用 `setup_gpmi_nand()`，且 `crm_regs.h` 中 `MXC_CCM_CS2CDR_ENFC_CLK_SEL` 漏判了 `is_mx6ull()`，导致 `GPMI_IO` 停留在默认关闭的 `pll2_pfd0` 时钟源。已在 `0002` 补丁中修复 `crm_regs.h` 并在 `board_init()` 中调用 `setup_gpmi_nand()` 切换至 `pll2_pfd2_396m` + 开启 `APBHDMA`；
> 4. **最终产出（已全部编译通过）**：
>    - `bin/targets/imx/cortexa7/openwrt-imx-cortexa7-alientek_imx6ull-mini-squashfs-combined.bin`（**22 MB**，TF 卡整卡烧录镜像）
>    - `bin/targets/imx/cortexa7/openwrt-imx-cortexa7-alientek_imx6ull-mini-squashfs-sysupgrade.bin`（**7.4 MB**，在线升级包）
>    - `bin/targets/imx/cortexa7/openwrt-imx-cortexa7-alientek_imx6ull-mini-uImage`（**4.2 MB**，Linux 6.12.120 内核）
>    - `bin/targets/imx/cortexa7/u-boot-mx6ull_alientek_mini/u-boot-dtb.imx`（U-Boot 2022.01 镜像）

---

## 六、编译完成后上板验证与 Phase B（NAND 固化）规划

### 1. Phase A：TF 卡烧录与最小系统验收

编译完成后，目标镜像位于 `bin/targets/imx/cortexa7/`：
- 整卡烧录镜像：`openwrt-imx-cortexa7-alientek_imx6ull-mini-squashfs-combined.bin`
- 在线升级镜像：`openwrt-imx-cortexa7-alientek_imx6ull-mini-squashfs-sysupgrade.bin`

烧录到 TF 卡（将 `/dev/sdX` 替换为实际 TF 卡设备名）：
```bash
sudo dd if=bin/targets/imx/cortexa7/openwrt-imx-cortexa7-alientek_imx6ull-mini-squashfs-combined.bin of=/dev/sdX bs=4M status=progress conv=fsync
```

将底板拨码开关切至 **MicroSD 启动**（`D1=ON, D7=ON`，其余 `OFF`），接好 `USB_TTL`（115200 8N1）与网线，上电后逐项核验：
1. **U-Boot 阶段**：确认打印内存为 `256 MiB`，能正常识别 `MMC 0` 并自动执行 `/boot.scr`。
2. **Linux/OpenWrt 启动**：
   - `free -m`：总内存约 256MB；
   - `ip a` / `ping`：`eth0`（LAN8720A）链路正常，默认 LAN IP `192.168.1.1`，浏览器可打开 LuCI；
   - `cat /proc/mtd`：确认识别到板载 Micron NAND 及 `bootloader`、`u-boot-env`、`ubi` 三个分区；
   - `mtdinfo /dev/mtd2`：确认实际 NAND 容量（256MB 还是 512MB）与 Page/Eraseblock 参数（2048B / 128KiB）；
   - `echo 1 > /sys/class/leds/alientek:beep/brightness` 测试蜂鸣器，`reboot` 测试看门狗软重启。

### 2. Phase B：固化到板载 512MB NAND（已完成并实机验收通过）

#### (1) 实测 NAND 物理参数
通过 Phase A TF 卡启动后在 Linux 6.12 下执行 `mtdinfo /dev/mtd2` 确认板载颗粒为 **Micron MT29F4G08ABADAWP (512 MiB SLC)**：
- `Eraseblock size`：`128 KiB (131072 B)`
- `Minimum I/O unit size (PAGESIZE)`：`2048 B`
- `Sub-page size (SUBPAGESIZE)`：`2048 B`（GPMI BCH 不支持子页写）
- `OOB size`：`64 B`，`LEB size`：`124 KiB (126976 B)`
- 分区规划：`mtd0 bootloader (4 MiB)` / `mtd1 u-boot-env (1 MiB)` / `mtd2 ubi (507 MiB)`

#### (2) Phase B 核心代码改动汇总
1. **U-Boot 双启动 + NAND UBI + 8-bit BCH ECC 对齐**（`package/boot/uboot-imx/patches/0002-arm-imx6ull-add-alientek-imx6ull-mini-support.patch`）：
   - `mx6ullevk.c`：`setup_gpmi_nand()` 显式配置 15 根 NAND 引脚、`ENFC_CLK = 19.8 MHz`（`PODF(4)|PRED(3)|SEL(3)`）与 `APBHDMA` 时钟；`mxs_nand.c` 增加 `is_mx6ull()` 判断与 `GPMI_CTRL1_DECOUPLE_CS | GPMI_CTRL1_GANGED_RDYBUSY`。
   - `imx6ull-alientek-mini.dts`：`&gpmi` 使用 `fsl,legacy-bch-geometry;`、`nand-ecc-strength = <8>`、`nand-ecc-step-size = <512>`。
   - `mx6ull_alientek_mini_defconfig`：启用 `CONFIG_DM_MTD=y` + `CONFIG_NAND_MXS_DT=y`、`CONFIG_FIT=y`、`CONFIG_CMD_UBI=y`、`CONFIG_CMD_MTDPARTS=y`、`CONFIG_ENV_IS_IN_NAND=y`（`mtd1` `0x400000`），并配置 **TF 卡优先、无卡自动走 NAND UBI** 的双启动 `CONFIG_BOOTCOMMAND`：
     ```text
     mmc dev 0; if mmc rescan; then if load mmc 0:1 0x82000000 /boot.scr; then source 0x82000000; fi; fi; setenv bootargs console=ttymxc0,115200 ubi.mtd=ubi; ubi part ubi && ubi read 0x82000000 kernel && bootm 0x82000000
     ```
2. **FIT 内核镜像 + NAND UBI 打包配方**（`target/linux/imx/image/cortexa7.mk` & `bootscript-alientek_imx6ull-mini`）：
   - 内核格式切换为 `kernel-bin | fit none` 并指定 `DEVICE_DTS_LOADADDR := 0x83000000`；
   - `KERNEL_IN_UBI := 1`，`PAGESIZE := 2048`，`BLOCKSIZE := 128k`，`SUBPAGESIZE := 2048`；
   - 一次编译同时产出 TF 卡整卡镜像 `squashfs-combined.bin`、NAND 首次刷机镜像 `squashfs-nand-factory.ubi` 与在线升级包 `squashfs-sysupgrade.bin`。
3. **双启动自动识别的 `sysupgrade` 与 `uboot-envtools`**：
   - `target/linux/imx/cortexa7/base-files/lib/upgrade/platform.sh`：根据 `/proc/cmdline` 是否含 `ubi.mtd=` 自动在 `nand_do_upgrade`（NAND 模式）和 `imx_sdcard_do_upgrade`（TF 卡模式）间切换；
   - `package/boot/uboot-tools/uboot-envtools/files/imx_cortexa7`：注册 `alientek,imx6ull-mini` 对应 `/dev/mtd1 0x0 0x20000 0x20000 8`。

#### (3) Phase B 实机排坑记录（关键经验）
1. **U-Boot `MXS NAND: DMA read error`**：除 `crm_regs.h` 补齐 `is_mx6ull()` 外，99 MHz `GPMI_IO` 在 ONFI Mode 0 初始化阶段过快，降至 **19.8 MHz** 并开启 `GPMI_CTRL1_DECOUPLE_CS | GPMI_CTRL1_GANGED_RDYBUSY` 后稳定识别 `NAND: 512 MiB`。
2. **FIT 内核卡死在 `Starting kernel ...`**：FIT 中内嵌的 DTB 位于 `0x8341a484`（仅 4 字节对齐），而 Linux 6.x ARM 要求 FDT 地址必须 **8 字节对齐**；在 `cortexa7.mk` 增加 `DEVICE_DTS_LOADADDR := 0x83000000` 并用 `0x82000000` 加载 FIT 后，U-Boot 将 DTB 重定位至 `0x83000000`，内核瞬间启动。
3. **U-Boot `ubi part ubi` 全盘报 `-74 (ECC error)`**：`CONFIG_NAND_MXS_DT` 在 Kconfig 中依赖 `CONFIG_DM_MTD`。此前 `defconfig` 未写 `CONFIG_DM_MTD=y`，导致 `CONFIG_NAND_MXS_DT` 被静默丢弃、驱动退化为非 DT 模式从而忽略了 `fsl,legacy-bch-geometry`，U-Boot 按 4-bit ECC 解码 Linux 6.12 写入的 8-bit ECC 数据。补上 `CONFIG_DM_MTD=y` 后 U-Boot 与 Linux 6.12 / `kobs-ng` / Boot ROM 四方 BCH 几何参数完全一致（8-bit / 512B / GF13 / Meta=10B），`ubi0` 零错挂载。
4. **实际 NAND 启动拨码**：正点原子 Mini V1.7 底板实测 **NAND 启动拨码为 `D1=ON, D5=ON, D8=ON`**（其余 `OFF`），TF 卡启动为 `D1=ON, D7=ON`。

#### (4) NAND 刷机流程与最终验收结果
从 TF 卡启动进入 OpenWrt 后通过 `scp -O` 上传 `u-boot-dtb.imx` 与 `openwrt-imx-cortexa7-alientek_imx6ull-mini-squashfs-nand-factory.ubi` 至 `/tmp/`，在串口执行：
```sh
flash_erase /dev/mtd0 0 0
flash_erase /dev/mtd1 0 0
kobs-ng init -x -v --chip_0_device_path=/dev/mtd0 /tmp/u-boot-dtb.imx
ubiformat /dev/mtd2 -y -f /tmp/openwrt-imx-cortexa7-alientek_imx6ull-mini-squashfs-nand-factory.ubi
sync
```
断电拔掉 TF 卡、拨码切至 **NAND 启动（`D1=ON, D5=ON, D8=ON`）** 重新上电，实机验收全部通过：
- Boot ROM → U-Boot 2022.01（`256 MiB DRAM`, `512 MiB NAND`, `eth0`）；
- U-Boot 零 ECC 错误挂载 `ubi`（`good PEBs: 4052, bad PEBs: 4, corrupted PEBs: 0`），加载 4.1 MiB FIT 内核至 `0x82000000`，FDT 至 `0x83000000`；
- Linux 6.12.120 挂载 `ubiblock0_1 (squashfs)` 为根文件系统，自动切换 `UBIFS (ubi0:2, rootfs_data)` 为 `/overlay`（可用空间 **471 MiB**）；
- `eth0`（LAN8720A）100Mbps Full 链路正常，LuCI 与 OpenWrt 25.12-SNAPSHOT 终端均正常工作。
