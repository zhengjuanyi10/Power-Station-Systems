# 户外电源及智能交互系统

基于 ESP32-S3 和 ESP-IDF 5.5.4 开发的户外电源监测与交互固件。项目包含本地触控显示、电源输入与输出监测、环境与内部温度监测、能源安全管理、散热和输出控制、双舵机太阳能板追踪、本地网页监控、网页控制及 OTA 更新。

## 主要功能

- ILI9488 480x320 横屏界面与电容触摸交互
- 多路 INA226 电压、电流、功率采样及 12 小时趋势曲线
- BME280 温湿度/气压、双 BH1750 光照和 DS18B20 内部温度监测
- 电池电量、剩余使用时间和电池健康状态估算
- 低电量、过温、传感器异常和输出保护
- 220V 输出继电器、散热风扇和太阳能追踪开关控制
- 双光强反馈、双舵机同步的太阳能板方向调整
- ESP32 SoftAP 本地网页监控、远程控制、日志查看和 OTA
- 浏览器通过 Cloudflare Worker 调用 DeepSeek，生成简短分析和报告

完整功能和算法说明见
[`docs/power_station_existing_features_summary.docx`](docs/power_station_existing_features_summary.docx)。

## 硬件与环境

- 开发板：ESP32-S3-DevKitC-1-N32R16
- 开发框架：ESP-IDF 5.5.4
- Flash：32 MB
- 显示屏：ILI9488，SPI，480x320
- I2C 主总线：GPIO8/GPIO9
- I2C 复用器：TCA9548A
- 详细接线：[`docs/HARDWARE.md`](docs/HARDWARE.md)

## 构建与烧录

在 ESP-IDF 5.5.4 终端中执行：

```powershell
idf.py set-target esp32s3
idf.py build
idf.py -p COM12 flash monitor
```

首次使用当前 OTA 分区表时必须通过 USB 完整烧录。此后可在执行
`idf.py build` 后，将 `build/power_station.bin` 上传至网页 OTA 区域。

## 本地网页

设备启动后会创建：

```text
SSID: PowerStation-OTA
地址: http://192.168.4.1
```

热点密码在 `main/include/app_config.h` 中配置。该模式不要求 ESP32
连接外部路由器。AI 请求由手机或电脑浏览器直接访问 Cloudflare Worker，
因此使用 AI 功能的浏览器仍需具备互联网连接。

## 目录结构

```text
main/                    ESP32-S3 固件源码
main/include/            公共接口和硬件配置
main/web/index.html      嵌入固件的网页界面
tools/deepseek_worker/   Cloudflare Worker AI 代理
docs/                    接线、架构和功能说明
partitions.csv           Factory + 双 OTA 分区表
sdkconfig.defaults       可复现的 ESP-IDF 默认配置
```

`build/`、`.codex_tmp/` 和本机 VS Code 配置不属于源码，不应提交。

## AI 代理

Worker 部署方法见
[`tools/deepseek_worker/README.md`](tools/deepseek_worker/README.md)。
DeepSeek API Key 必须保存在 Cloudflare Secret 中，不得写入固件、网页或 Git
仓库。`main/web/index.html` 中仅保存公开的 Worker 访问地址。

## 开源许可

本项目使用 [MIT License](LICENSE)。
