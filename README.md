# Modbus 物联网网关项目

## 项目简介
基于 STM32 + Linux 的工业物联网网关，实现：
- DS18B20 温度采集
- Modbus RTU 从站（STM32）
- Modbus RTU 主站 + TCP Server + MQTT 上报（Linux）

## 硬件连接

### STM32 接线
| 模块 | 引脚 | STM32 引脚 |
|------|------|------------|
| DS18B20 | VCC | 3.3V |
| DS18B20 | DQ | PB5（需 4.7kΩ 上拉到 3.3V） |
| DS18B20 | GND | GND |
| USB 转 TTL | TX | PA10（RX） |
| USB 转 TTL | RX | PA9（TX） |
| USB 转 TTL | GND | GND |

### Linux 端
- USB 转 TTL 插入电脑，传递给虚拟机
- 设备路径：`/dev/ttyUSB0`

## 编译与运行

### STM32 端（Keil）
- 芯片：STM32F103C8T6
- 工程目录：`stm32/`

### Linux 端
```bash
cd linux
make
sudo ./modbus_gateway

# 测试 TCP Server
telnet 127.0.0.1 8888

# 测试 MQTT
mosquitto_sub -h localhost -t sensor/data -v

依赖
sudo apt install libmodbus-dev libcjson-dev libmosquitto-dev mosquitto