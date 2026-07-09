# 硬件连接摘要

目标开发板：`ESP32-S3-DevKitC-1-N32R16`

## 显示与触摸

| 功能 | GPIO/通道 | 说明 |
| --- | --- | --- |
| LCD MOSI | GPIO11 | ILI9488 SPI |
| LCD MISO | GPIO13 | 预留读回 |
| LCD SCK | GPIO12 | SPI 时钟 |
| LCD CS | GPIO10 | LCD 片选 |
| LCD DC | GPIO14 | 数据/命令 |
| LCD RST | GPIO21 | LCD 复位 |
| LCD BL | GPIO48 | 背光控制 |
| 触摸 SDA/SCL | TCA CH7 | 电容触摸 I2C |
| 触摸 RST | GPIO1 | 触摸复位 |
| 触摸 INT | GPIO2 | 触摸中断 |

## I2C 与监测

主 I2C 使用 GPIO8（SDA）和 GPIO9（SCL），TCA9548A 地址为 `0x70`。

| 用途 | TCA 通道/地址 |
| --- | --- |
| 光伏输入监测 | CH1，INA226 `0x40` |
| 充电器输入监测 | CH2，INA226 `0x40` |
| 开发板及模块耗电 | CH3，INA226 `0x40` |
| 外部输出直流侧消耗 | CH5，INA226 `0x40` |
| 电容触摸 | CH7 |
| BME280 | `0x76` 或 `0x77` |
| 双 BH1750 | `0x23` 和 `0x5C` |
| DS3231 | `0x68` |

## 控制与其他外设

| 功能 | GPIO | 说明 |
| --- | --- | --- |
| 220V 输出继电器 | GPIO42 | 低电平有效 |
| 风扇驱动 | GPIO15 | 低电平有效/PWM |
| 舵机 1 | GPIO16 | 双轴追踪 |
| 舵机 2 | GPIO18 | 双轴追踪 |
| DS18B20 | GPIO47 | 电源内部温度 |
| MAX98357 BCLK/LRC/DIN | GPIO4/5/6 | 音频输出基础检测 |

所有模块必须与 ESP32 共地。I2C 总线及 TCA 下游通道使用 3.3 V 逻辑，
上拉电阻应拉到 3.3 V。
