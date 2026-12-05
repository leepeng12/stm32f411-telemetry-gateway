# 第三方软件声明

项目随源码交付下列第三方组件。各文件中的版权声明继续适用。

| 组件 | 项目中的位置 | 上游与许可 |
|---|---|---|
| FreeRTOS Kernel V11.2.0 | `third_party/FreeRTOS/` | [FreeRTOS/FreeRTOS-Kernel](https://github.com/FreeRTOS/FreeRTOS-Kernel/tree/V11.2.0) · [MIT 许可](third_party/FreeRTOS/LICENSE.md) |
| Arm CMSIS-Core | `core/cmsis_compiler.h`、`core/cmsis_gcc.h`、`core/cmsis_version.h`、`core/core_cm4.h`、`core/mpu_armv7.h` | [Arm CMSIS 5](https://github.com/ARM-software/CMSIS_5) · [Apache 2.0 许可](licenses/CMSIS-Core-Apache-2.0.txt) |
| STMicroelectronics CMSIS Device F4 | `core/stm32f4xx.h`、`core/stm32f411xe.h`、`core/system_stm32f4xx.h` | [STM32 CMSIS Device F4](https://github.com/STMicroelectronics/cmsis-device-f4) · [上游 Apache 2.0 许可](licenses/ST-CMSIS-Device-F4.txt) |

上位机脚本通过 pip 安装 [pySerial](https://pypi.org/project/pyserial/3.5/)。其源码由对应 Python 包分发。
