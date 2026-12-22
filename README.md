# HwsCapturePro Linux 驱动

[English quick start](quick_start.txt)

## 安装

关闭 OBS、系统相机和其他正在使用采集卡的程序。完整解压驱动包，或下载仓库源码，在包含 `setup.sh` 的目录打开终端。

```bash
find . -type f -name '*.sh' -exec chmod +x {} \;
sudo bash setup.sh
```

1. 在主菜单选择 **1 安装驱动**。
2. 选择安装方式。`1` 使用 DKMS，`2` 使用普通安装，`3` 适用于麒麟兼容安装。
3. 按回车使用默认的**可变帧率**，跟随输入信号。选择 `2` 使用**固定帧率**，按采集软件设置的帧率输出。
4. 如需联网安装缺少的依赖，输入 `y`。已安装编译工具和匹配当前内核的开发包时，可直接回车。

## 在 OBS 中使用

1. 启动 OBS，在“来源”中添加“视频采集设备”，选择对应的 **UHD Video**。
2. 添加“音频输入采集”，选择 **UHD Audio** 获取 HDMI 声音。有独立线路输入的型号也可选择 **UHD Line In**。
3. 将音频采样率设为 **48 kHz**，检查画面和音量表，录制一小段并回放。

多张采集卡同时使用时，可运行 `bash test.sh list` 查看设备列表，按视频编号和 PCI 地址匹配音视频输入。

## 更新、修复和卸载

关闭采集程序，运行 `sudo bash setup.sh`。

- **更新**　使用新版目录中的菜单 `1`。安装程序会在新驱动构建成功后自动移除旧版 `hwscapture` 或 `hwscapturepro`。
- **修复或切换帧率**　选择 `3`，沿用原安装方式并重新选择帧率。帧率模式对所有采集卡生效，重启后保留。
- **卸载**　选择 `2`。如需更换安装方式，请先卸载原安装。

## 2026.12.22.2 更新说明

统一驱动名称为 `HwsCapturePro`，改进旧版升级和多卡识别，支持多个应用同时采集同一路音频。升级后请在 OBS 中重新选择音频输入。

[中文安装指南](doc/UserGuideforLinux.chs.html) · [English installation guide](doc/UserGuideforLinux.eng.html)
