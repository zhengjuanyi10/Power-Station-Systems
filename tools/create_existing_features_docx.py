from __future__ import annotations

from datetime import datetime
from pathlib import Path
from xml.sax.saxutils import escape
from zipfile import ZIP_DEFLATED, ZipFile


OUT = Path("docs/power_station_existing_features_summary.docx")


def x(text: object) -> str:
    return escape(str(text), {'"': "&quot;"})


def r(text: str, bold: bool = False, color: str | None = None) -> str:
    props: list[str] = [
        '<w:rFonts w:ascii="Calibri" w:hAnsi="Calibri" w:eastAsia="Microsoft YaHei"/>'
    ]
    if bold:
        props.append("<w:b/>")
    if color:
        props.append(f'<w:color w:val="{color}"/>')
    return f"<w:r><w:rPr>{''.join(props)}</w:rPr><w:t>{x(text)}</w:t></w:r>"


def p(text: str = "", style: str = "Normal", bold: bool = False,
      color: str | None = None) -> str:
    return (
        "<w:p>"
        f'<w:pPr><w:pStyle w:val="{style}"/></w:pPr>'
        f"{r(text, bold=bold, color=color)}"
        "</w:p>"
    )


def mixed(parts: list[tuple[str, bool]], style: str = "Normal") -> str:
    return (
        "<w:p>"
        f'<w:pPr><w:pStyle w:val="{style}"/></w:pPr>'
        + "".join(r(text, bold=bold) for text, bold in parts)
        + "</w:p>"
    )


def bullet(text: str, level: int = 0) -> str:
    return (
        "<w:p>"
        '<w:pPr><w:pStyle w:val="BodyText"/>'
        f'<w:numPr><w:ilvl w:val="{level}"/><w:numId w:val="1"/></w:numPr>'
        "</w:pPr>"
        f"{r(text)}"
        "</w:p>"
    )


def numbered(text: str, level: int = 0) -> str:
    return (
        "<w:p>"
        '<w:pPr><w:pStyle w:val="BodyText"/>'
        f'<w:numPr><w:ilvl w:val="{level}"/><w:numId w:val="2"/></w:numPr>'
        "</w:pPr>"
        f"{r(text)}"
        "</w:p>"
    )


def cell(text: str, width: int, shade: str | None = None,
         bold: bool = False) -> str:
    shd = f'<w:shd w:fill="{shade}"/>' if shade else ""
    return (
        "<w:tc>"
        f'<w:tcPr><w:tcW w:w="{width}" w:type="dxa"/>{shd}'
        '<w:tcMar><w:top w:w="100" w:type="dxa"/>'
        '<w:bottom w:w="100" w:type="dxa"/>'
        '<w:start w:w="140" w:type="dxa"/>'
        '<w:end w:w="140" w:type="dxa"/></w:tcMar>'
        "</w:tcPr>"
        f'<w:p><w:pPr><w:pStyle w:val="TableText"/></w:pPr>{r(text, bold=bold)}</w:p>'
        "</w:tc>"
    )


def table(headers: list[str], rows: list[list[str]], widths: list[int]) -> str:
    grid = "".join(f'<w:gridCol w:w="{w}"/>' for w in widths)
    borders = (
        '<w:tblBorders>'
        '<w:top w:val="single" w:sz="4" w:space="0" w:color="BFC7D5"/>'
        '<w:left w:val="single" w:sz="4" w:space="0" w:color="BFC7D5"/>'
        '<w:bottom w:val="single" w:sz="4" w:space="0" w:color="BFC7D5"/>'
        '<w:right w:val="single" w:sz="4" w:space="0" w:color="BFC7D5"/>'
        '<w:insideH w:val="single" w:sz="4" w:space="0" w:color="D7DDE8"/>'
        '<w:insideV w:val="single" w:sz="4" w:space="0" w:color="D7DDE8"/>'
        "</w:tblBorders>"
    )
    header = "<w:tr>" + "".join(cell(h, w, "F2F4F7", True) for h, w in zip(headers, widths)) + "</w:tr>"
    body = []
    for row in rows:
        body.append("<w:tr>" + "".join(cell(v, w) for v, w in zip(row, widths)) + "</w:tr>")
    return (
        "<w:tbl>"
        '<w:tblPr><w:tblW w:w="9360" w:type="dxa"/>'
        '<w:tblInd w:w="120" w:type="dxa"/>'
        '<w:tblLayout w:type="fixed"/>'
        f"{borders}</w:tblPr>"
        f"<w:tblGrid>{grid}</w:tblGrid>"
        + header
        + "".join(body)
        + "</w:tbl>"
    )


def callout(title: str, text: str) -> str:
    return (
        "<w:tbl>"
        '<w:tblPr><w:tblW w:w="9360" w:type="dxa"/>'
        '<w:tblInd w:w="120" w:type="dxa"/>'
        '<w:tblLayout w:type="fixed"/>'
        '<w:tblBorders>'
        '<w:top w:val="single" w:sz="6" w:space="0" w:color="BFC7D5"/>'
        '<w:left w:val="single" w:sz="6" w:space="0" w:color="BFC7D5"/>'
        '<w:bottom w:val="single" w:sz="6" w:space="0" w:color="BFC7D5"/>'
        '<w:right w:val="single" w:sz="6" w:space="0" w:color="BFC7D5"/>'
        "</w:tblBorders></w:tblPr>"
        '<w:tblGrid><w:gridCol w:w="9360"/></w:tblGrid>'
        "<w:tr>"
        '<w:tc><w:tcPr><w:tcW w:w="9360" w:type="dxa"/>'
        '<w:shd w:fill="F4F6F9"/>'
        '<w:tcMar><w:top w:w="140" w:type="dxa"/><w:bottom w:w="140" w:type="dxa"/>'
        '<w:start w:w="180" w:type="dxa"/><w:end w:w="180" w:type="dxa"/></w:tcMar>'
        "</w:tcPr>"
        f'<w:p><w:pPr><w:pStyle w:val="CalloutTitle"/></w:pPr>{r(title, True, "1F4D78")}</w:p>'
        f'<w:p><w:pPr><w:pStyle w:val="CalloutText"/></w:pPr>{r(text)}</w:p>'
        "</w:tc></w:tr></w:tbl>"
    )


def styles_xml() -> str:
    return """<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<w:styles xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main">
  <w:docDefaults>
    <w:rPrDefault><w:rPr><w:rFonts w:ascii="Calibri" w:hAnsi="Calibri" w:eastAsia="Microsoft YaHei"/><w:sz w:val="22"/><w:szCs w:val="22"/><w:color w:val="000000"/></w:rPr></w:rPrDefault>
    <w:pPrDefault><w:pPr><w:spacing w:after="120" w:line="264" w:lineRule="auto"/></w:pPr></w:pPrDefault>
  </w:docDefaults>
  <w:style w:type="paragraph" w:default="1" w:styleId="Normal">
    <w:name w:val="Normal"/><w:qFormat/>
    <w:pPr><w:spacing w:after="120" w:line="264" w:lineRule="auto"/></w:pPr>
    <w:rPr><w:rFonts w:ascii="Calibri" w:hAnsi="Calibri" w:eastAsia="Microsoft YaHei"/><w:sz w:val="22"/></w:rPr>
  </w:style>
  <w:style w:type="paragraph" w:styleId="Title">
    <w:name w:val="Title"/><w:basedOn w:val="Normal"/><w:qFormat/>
    <w:pPr><w:spacing w:before="0" w:after="120"/></w:pPr>
    <w:rPr><w:rFonts w:ascii="Calibri" w:hAnsi="Calibri" w:eastAsia="Microsoft YaHei"/><w:b/><w:sz w:val="46"/><w:color w:val="0B2545"/></w:rPr>
  </w:style>
  <w:style w:type="paragraph" w:styleId="Subtitle">
    <w:name w:val="Subtitle"/><w:basedOn w:val="Normal"/>
    <w:pPr><w:spacing w:after="240"/></w:pPr>
    <w:rPr><w:rFonts w:ascii="Calibri" w:hAnsi="Calibri" w:eastAsia="Microsoft YaHei"/><w:sz w:val="24"/><w:color w:val="555555"/></w:rPr>
  </w:style>
  <w:style w:type="paragraph" w:styleId="Heading1">
    <w:name w:val="heading 1"/><w:basedOn w:val="Normal"/><w:qFormat/>
    <w:pPr><w:keepNext/><w:spacing w:before="320" w:after="160"/></w:pPr>
    <w:rPr><w:rFonts w:ascii="Calibri" w:hAnsi="Calibri" w:eastAsia="Microsoft YaHei"/><w:b/><w:sz w:val="32"/><w:color w:val="2E74B5"/></w:rPr>
  </w:style>
  <w:style w:type="paragraph" w:styleId="Heading2">
    <w:name w:val="heading 2"/><w:basedOn w:val="Normal"/><w:qFormat/>
    <w:pPr><w:keepNext/><w:spacing w:before="240" w:after="120"/></w:pPr>
    <w:rPr><w:rFonts w:ascii="Calibri" w:hAnsi="Calibri" w:eastAsia="Microsoft YaHei"/><w:b/><w:sz w:val="26"/><w:color w:val="2E74B5"/></w:rPr>
  </w:style>
  <w:style w:type="paragraph" w:styleId="Heading3">
    <w:name w:val="heading 3"/><w:basedOn w:val="Normal"/><w:qFormat/>
    <w:pPr><w:keepNext/><w:spacing w:before="160" w:after="80"/></w:pPr>
    <w:rPr><w:rFonts w:ascii="Calibri" w:hAnsi="Calibri" w:eastAsia="Microsoft YaHei"/><w:b/><w:sz w:val="24"/><w:color w:val="1F4D78"/></w:rPr>
  </w:style>
  <w:style w:type="paragraph" w:styleId="BodyText">
    <w:name w:val="Body Text"/><w:basedOn w:val="Normal"/>
    <w:pPr><w:spacing w:after="140" w:line="280" w:lineRule="auto"/></w:pPr>
    <w:rPr><w:rFonts w:ascii="Calibri" w:hAnsi="Calibri" w:eastAsia="Microsoft YaHei"/><w:sz w:val="22"/></w:rPr>
  </w:style>
  <w:style w:type="paragraph" w:styleId="TableText">
    <w:name w:val="Table Text"/><w:basedOn w:val="Normal"/>
    <w:pPr><w:spacing w:after="60" w:line="260" w:lineRule="auto"/></w:pPr>
    <w:rPr><w:rFonts w:ascii="Calibri" w:hAnsi="Calibri" w:eastAsia="Microsoft YaHei"/><w:sz w:val="20"/></w:rPr>
  </w:style>
  <w:style w:type="paragraph" w:styleId="CalloutTitle">
    <w:name w:val="Callout Title"/><w:basedOn w:val="Normal"/>
    <w:pPr><w:spacing w:after="80"/></w:pPr>
    <w:rPr><w:rFonts w:ascii="Calibri" w:hAnsi="Calibri" w:eastAsia="Microsoft YaHei"/><w:b/><w:sz w:val="22"/><w:color w:val="1F4D78"/></w:rPr>
  </w:style>
  <w:style w:type="paragraph" w:styleId="CalloutText">
    <w:name w:val="Callout Text"/><w:basedOn w:val="Normal"/>
    <w:pPr><w:spacing w:after="60" w:line="260" w:lineRule="auto"/></w:pPr>
    <w:rPr><w:rFonts w:ascii="Calibri" w:hAnsi="Calibri" w:eastAsia="Microsoft YaHei"/><w:sz w:val="20"/></w:rPr>
  </w:style>
</w:styles>"""


def numbering_xml() -> str:
    return """<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<w:numbering xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main">
  <w:abstractNum w:abstractNumId="1">
    <w:multiLevelType w:val="hybridMultilevel"/>
    <w:lvl w:ilvl="0">
      <w:start w:val="1"/><w:numFmt w:val="bullet"/><w:lvlText w:val="•"/><w:lvlJc w:val="left"/>
      <w:pPr><w:tabs><w:tab w:val="num" w:pos="720"/></w:tabs><w:ind w:left="720" w:hanging="360"/></w:pPr>
      <w:rPr><w:rFonts w:ascii="Calibri" w:hAnsi="Calibri" w:eastAsia="Microsoft YaHei" w:hint="default"/></w:rPr>
    </w:lvl>
  </w:abstractNum>
  <w:abstractNum w:abstractNumId="2">
    <w:multiLevelType w:val="hybridMultilevel"/>
    <w:lvl w:ilvl="0">
      <w:start w:val="1"/><w:numFmt w:val="decimal"/><w:lvlText w:val="%1."/><w:lvlJc w:val="left"/>
      <w:pPr><w:tabs><w:tab w:val="num" w:pos="720"/></w:tabs><w:ind w:left="720" w:hanging="360"/></w:pPr>
    </w:lvl>
  </w:abstractNum>
  <w:num w:numId="1"><w:abstractNumId w:val="1"/></w:num>
  <w:num w:numId="2"><w:abstractNumId w:val="2"/></w:num>
</w:numbering>"""


def doc_xml() -> str:
    parts: list[str] = []
    parts.append(p("户外电源及智能交互系统", "Title"))
    parts.append(p("已有功能明细与实现方式说明", "Subtitle"))
    parts.append(mixed([("文档范围：", True), ("仅整理当前项目主线软件中已经接入、可以展示并能说明实现方式的功能。", False)], "BodyText"))
    parts.append(mixed([("平台信息：", True), ("ESP32-S3-DevKitC-1-N32R16，ESP-IDF 5.5.4，ILI9488 横屏显示，电容触摸，主 I2C + TCA9548A 扩展。", False)], "BodyText"))
    parts.append(mixed([("生成时间：", True), (datetime.now().strftime("%Y-%m-%d %H:%M"), False)], "BodyText"))

    parts.append(p("1. 总体软件架构", "Heading1"))
    parts.append(p("系统采用“共享状态模型 + 多任务采样 + 本地 UI + 网页监控”的结构。各硬件驱动把最新数据写入共享状态，本地显示和网页接口从同一份状态中读取，因此显示屏、网页和控制逻辑使用的是同一套数据口径。", "BodyText"))
    parts.append(p("功能说明", "Heading2"))
    for text in [
        "上电后先把高功率输出继电器和风扇置为关闭状态，避免程序初始化阶段出现误动作。",
        "主程序启动网页监控、显示任务、外设上电自检任务和能源管理任务，各模块失败时记录日志但不阻塞本地显示主线。",
        "所有 GPIO、I2C 地址、TCA 通道、电平有效性、阈值和 Wi-Fi 参数集中在 app_config.h 中配置，便于硬件变动后统一修改。",
    ]:
        parts.append(bullet(text))
    parts.append(p("实现方式与程序逻辑", "Heading2"))
    for text in [
        "main.c 负责启动顺序：配置日志，提前关闭继电器和风扇，初始化 NVS 和 app_state，再启动网页服务、显示任务、外设初始化和能源管理任务。",
        "app_state.c 使用 FreeRTOS mutex 保护 power_station_state_t，避免 UI、网页、能源管理任务同时读写状态时出现不一致。",
        "app_config.h 作为硬件抽象层，显示、触摸、采样、继电器、风扇、舵机和网络服务都只引用配置宏，不在业务代码中散落硬编码引脚。",
    ]:
        parts.append(numbered(text))
    parts.append(table(
        ["模块", "对应文件", "实现职责"],
        [
            ["系统入口", "main.c", "安全上电、启动任务、可选服务降级。"],
            ["硬件配置", "app_config.h", "GPIO、I2C 地址、TCA 通道、阈值和有效电平。"],
            ["共享状态", "app_state.c/.h", "通过互斥锁保存电源、环境、控制和告警状态。"],
            ["I2C 复用", "app_i2c_mux.c/.h", "初始化 GPIO8/GPIO9 主 I2C，总线空闲检测，TCA 通道选择。"],
            ["本地显示", "display_lcd.c、display_touch.c、display_app.c", "LCD 底层绘图、触摸读取、页面状态机和曲线显示。"],
            ["网页监控", "web_ota.c、main/web/index.html", "HTTP 状态接口、控制接口、日志、OTA、网页曲线和 AI 分析入口。"],
        ],
        [1500, 2600, 5260],
    ))

    parts.append(p("2. 本地显示屏与触摸交互", "Heading1"))
    parts.append(p("功能说明", "Heading2"))
    for text in [
        "显示屏首页展示系统状态、电量估算、剩余可用时间、内部温度、环境温湿度、双路光强和当前控制状态。",
        "触摸页面包含电源使用情况监控入口、开关控制入口、输入/输出数据入口和单路曲线详情界面。",
        "控制界面可直接切换输出继电器、风扇手动控制和光伏追踪运动许可；所有开关状态会同步到共享状态和网页端。",
        "背光在 1 分钟无操作后关闭，下一次触摸只负责唤醒屏幕，避免唤醒动作误触发按钮；后台采样和曲线记录继续运行。",
    ]:
        parts.append(bullet(text))
    parts.append(p("实现方式与程序逻辑", "Heading2"))
    for text in [
        "display_lcd.c 使用 SPI2 驱动 ILI9488，初始化命令配置横屏、RGB666 像素格式和 8 MHz SPI 时钟；绘图接口提供矩形填充、边框和 5x7 ASCII 字符渲染。",
        "display_touch.c 通过 TCA 通道 7 访问电容触摸控制器，启动时依次探测 FT6x36、GT911、CST816 兼容地址；读取后按配置执行 XY 交换和 X/Y 反转，转换为 480x320 屏幕坐标。",
        "display_app.c 维护页面枚举和触摸命中区域。触摸采样周期为 30 ms，按下期间累计坐标，释放时取平均坐标作为一次点击，配合 250 ms/300 ms 消抖避免连点误判。",
        "UI 使用 dirty 标志进行局部刷新：首页时间、电量、温度、光强和控制按钮分别刷新；只有切换页面或必要重绘时才全屏重画，从而降低闪烁和触摸迟滞。",
    ]:
        parts.append(numbered(text))
    parts.append(p("界面结构与交互说明", "Heading2"))
    parts.append(table(
        ["界面", "显示内容", "触摸操作", "数据来源/刷新逻辑"],
        [
            ["主页", "显示系统标题、220V 输出状态、风扇状态、追踪状态、时间、电量、剩余时间、内部温度、环境温湿度和两路光强。", "左侧入口进入电源使用情况监控，右侧入口进入开关控制。", "时间约 1 秒刷新；电量、温度、光强随采样周期局部刷新，不重刷整屏。"],
            ["电源使用情况监控", "把电源数据分为输入监测和输出监测两个入口，右侧为返回竖条。", "点击上半区进入输入监测，点击下半区进入输出监测，点击右侧返回主页。", "页面本身不采样，只作为数据页面导航。"],
            ["输入监测", "显示充电输入、光伏板供电两个入口。", "点击对应区域进入该路径曲线详情，右侧竖条返回上一级。", "采样来自对应 TCA 通道的电压电流采样值。"],
            ["输出监测", "显示控制系统耗电、输出使用消耗两个入口。", "点击对应区域进入该路径曲线详情，右侧竖条返回上一级。", "控制系统耗电和输出消耗分别从对应采样路径读取。"],
            ["曲线详情", "左侧大区域显示当前路径曲线，右侧竖条返回；曲线标题显示当前路径和当前指标。", "点击左侧曲线区域循环切换 POWER、VOLTAGE、CURRENT、SHUNT；点击右侧返回菜单。", "启动后每 10 秒记录一次所有路径；最多保存 4320 点，约 12 小时。"],
            ["开关控制", "四宫格布局：220V 输出、风扇、追踪控制和返回。", "点击 220V 区切换输出状态；点击风扇区切换手动风扇；点击追踪区切换舵机追光许可；点击返回区回主页。", "按钮状态来自共享状态；改变后只刷新对应按钮块。"],
        ],
        [1450, 3100, 2400, 2410],
    ))
    parts.append(p("显示屏观感优化逻辑", "Heading2"))
    for text in [
        "首页右侧的时间、电量、剩余时间、环境温湿度和光强采用文本缓存，只有字符串变化时才清除对应区域并重画，避免每秒全屏闪烁。",
        "控制界面使用 CONTROL_DIRTY_RELAY、CONTROL_DIRTY_FAN、CONTROL_DIRTY_TRACK 三个脏标志，只刷新被触摸改变的按钮块。",
        "曲线详情页只在新采样点到来、切换指标或进入页面时重绘曲线区域，页面外壳和返回区不重复绘制。",
        "背光关闭后仍然继续执行触摸扫描和后台采样；第一次触摸只唤醒背光并设置保护标志，松手后再允许下一次点击执行功能。",
    ]:
        parts.append(bullet(text))
    parts.append(callout("实现重点", "显示屏不是简单刷整屏，而是由页面状态机、触摸坐标转换、点击平均、消抖和局部刷新共同实现可用交互。"))

    parts.append(p("3. 电源使用情况监控与曲线显示", "Heading1"))
    parts.append(p("功能说明", "Heading2"))
    for text in [
        "系统当前监测四类功率路径：充电输入、光伏板供电、控制系统耗电、输出使用消耗。",
        "每一路都显示电压、电流、功率等数据；本地屏幕中点击曲线区域可在功率、电压、电流和分流电压曲线之间循环切换。",
        "屏幕曲线采用固定量程，避免微小噪声导致纵轴不断变化；网页端也使用相同功率量程，便于两端读数一致。",
    ]:
        parts.append(bullet(text))
    parts.append(table(
        ["监控对象", "硬件路径", "屏幕/网页功率量程", "主要用途"],
        [
            ["充电输入", "TCA CH2 电压电流采样", "0-15 W", "判断外部充电器输入是否正常。"],
            ["光伏板供电", "TCA CH1 电压电流采样", "0-25 W", "记录太阳能板供电趋势和发电峰值。"],
            ["控制系统耗电", "TCA CH3 电压电流采样", "0-25 W", "估算开发板、显示屏、传感器等自身消耗。"],
            ["输出使用消耗", "TCA CH5 电压电流采样", "0-50 W", "按直流侧估算逆变器和 USB 输出负载消耗。"],
        ],
        [1800, 2500, 1800, 3260],
    ))
    parts.append(p("实现方式与程序逻辑", "Heading2"))
    for text in [
        "app_i2c_mux.c 初始化主 I2C 总线，并在每次访问下游设备前写入 TCA 通道选择字节。若 TCA 探测失败，模块会退化为离线状态，不影响 UI 继续运行。",
        "ina226_monitor.c 根据目标对象选择对应 TCA 通道，优先访问配置地址 0x40；若未找到，则扫描 0x40-0x4F，提高焊点地址变化时的容错性。",
        "采样时读取总线电压寄存器和分流电压寄存器：总线电压按 1.25 mV/LSB 换算，分流电压按 2.5 uV/LSB 换算，电流由分流电压除以采样电阻得到，功率由电压乘电流得到。",
        "display_app.c 每 10 秒采集全部监控路径并写入环形历史缓存。每路缓存 4320 个点，按 10 秒/点可覆盖约 12 小时。",
        "本地曲线绘制时把历史点映射到固定坐标系，纵轴从 0 开始，超出量程的值钳位到最大值，连续有效点用线段连接。",
        "网页端每 3 秒轮询 /api/status，把样本存入浏览器 localStorage，最多保留 24 小时；曲线使用 Canvas 绘制，功率量程与屏幕保持一致。",
    ]:
        parts.append(numbered(text))

    parts.append(p("4. 电量估算与剩余可用时间", "Heading1"))
    parts.append(p("功能说明", "Heading2"))
    for text in [
        "首页和网页同时显示电量估算百分比和剩余可用时间。",
        "估算不是单纯看电压，也不是单纯积分，而是开机电压粗估、输入输出功率积分和电压校正的组合。",
        "该估算用于显示和能源管理判断，实际精度依赖电池容量参数、采样点稳定性和后续实测校准。",
    ]:
        parts.append(bullet(text))
    parts.append(p("实现方式与程序逻辑", "Heading2"))
    for text in [
        "程序配置标称容量为 300 Wh，粗略电压范围为 10.5 V 到 12.6 V。开机时若能读到可信电池侧电压，先把电压线性映射为初始 SOC；否则使用默认初始值 72%。",
        "每次同步测量时计算输入功率 input_power = 充电输入功率 + 光伏供电功率，输出功率 output_power = 控制系统耗电 + 输出使用消耗。",
        "根据两次采样间隔进行能量积分：estimated_wh += (input_power - output_power) * elapsed_hours，并限制在 0 到电池容量之间。",
        "若当前电池电压可信，再用 95% 积分结果 + 5% 电压估计进行小比例融合，避免积分长期漂移，同时不让电压瞬时波动大幅改变电量。",
        "剩余时间按 remain_wh / output_power 估算；当输出功率低于 0.5 W 或数据不足时显示为不可估算。",
    ]:
        parts.append(numbered(text))
    parts.append(callout("算法口径", "电量估算采用 Wh 作为内部状态，屏幕显示 SOC 百分比，网页端报告再基于历史输入/消耗能量生成趋势分析。"))

    parts.append(p("5. 能源安全管理策略", "Heading1"))
    parts.append(p("功能说明", "Heading2"))
    for text in [
        "能源安全管理负责把电量、输入输出功率、内部温度和人工控制状态综合成设备运行策略。",
        "系统不会用软件替代硬件保护板、保险丝或 BMS，而是在显示、告警和输出控制层做辅助保护。",
        "当前策略重点覆盖低电量风险、高温风险、输出状态保护、风扇散热联动和告警状态同步。",
    ]:
        parts.append(bullet(text))
    parts.append(p("实现方式与程序逻辑", "Heading2"))
    for text in [
        "状态同步阶段先计算输入总功率、输出总功率、净功率、电量估算、剩余时间和充电状态，再把结果写入共享状态。",
        "apply_simple_energy_policy() 从共享状态读取 SOC、内部温度和当前模式，生成 APP_ALARM_BATTERY_LOW、APP_ALARM_INTERNAL_OVER_TEMP 等告警标志。",
        "当 SOC 低于 20% 或内部温度达到 55 ℃时，程序把 smart_output_cutoff 置位，并主动断开 220V 输出控制继电器；这属于软件层保护动作。",
        "保护恢复采用回差条件：SOC 需要恢复到 35% 以上，内部温度需要降到 48 ℃以下，才清除 smart_output_cutoff。清除保护后不会自动重新接通输出，必须由用户再次确认。",
        "风扇安全策略和温度保护相互配合：45 ℃自动开启风扇，40 ℃以下关闭自动请求；55 ℃则进入输出限制逻辑。",
        "本地显示和网页端都读取同一份告警标志和 smart_output_cutoff 状态，因此安全状态在两个界面上保持一致。",
    ]:
        parts.append(numbered(text))
    parts.append(table(
        ["安全场景", "触发条件", "软件动作", "恢复/说明"],
        [
            ["低电量保护", "SOC <= 20%", "置位低电量告警，进入保护模式，必要时断开输出。", "SOC >= 35% 后允许解除保护。"],
            ["内部高温预警", "内部温度 >= 45 ℃", "置位高温告警，自动请求风扇运行。", "温度下降后释放自动风扇请求。"],
            ["内部高温限制", "内部温度 >= 55 ℃", "置位保护切断标志，主动断开输出。", "温度 <= 48 ℃ 且电量恢复后才清除。"],
            ["输出人工确认", "保护解除后", "不自动接通高功率输出。", "用户需通过显示屏或网页再次接通。"],
        ],
        [1800, 2200, 2900, 2460],
    ))
    parts.append(callout("安全边界", "当前能源安全管理是软件辅助保护，真实电源仍需要硬件 BMS、保险丝、温控和合理线径共同保证安全。"))

    parts.append(p("6. 温湿度、内部温度与散热控制", "Heading1"))
    parts.append(p("功能说明", "Heading2"))
    for text in [
        "BME280 用于环境温度、湿度和气压采样，作为户外运行环境记录。",
        "DS18B20 用于电源内部温度采样，直接参与风扇控制和高温告警。",
        "风扇既可由本地/网页手动开启，也可由温度阈值自动开启；自动和手动请求采用 OR 逻辑，只要任一方请求，风扇就运行。",
    ]:
        parts.append(bullet(text))
    parts.append(p("实现方式与程序逻辑", "Heading2"))
    for text in [
        "environment_monitor.c 初始化 BME280 后读取温度、湿度、气压校准参数，并使用 Bosch 数据手册中的补偿公式计算实际环境数据。",
        "BH1750 与 BME280 都接入主 I2C 总线，环境采样周期为 3 秒；采样结果进入共享状态并在显示屏、网页和追光逻辑中复用。",
        "DS18B20 由 display_app.c 直接用 GPIO 时序实现 1-Wire 通信：复位、Skip ROM、Convert T、等待转换、Read Scratchpad，再把原始温度值除以 16 得到摄氏度。",
        "内部温度每 5 秒读取一次。温度达到 45 ℃时自动请求风扇开启，降到 40 ℃以下才释放自动请求，形成 5 ℃回差，避免频繁启停。",
        "风扇驱动配置为低电平有效开漏 PWM；全开或关闭时直接停止 LEDC 并保持安全电平，中间占空比时按有效电平反相换算 duty。",
    ]:
        parts.append(numbered(text))

    parts.append(p("7. 输出开关与安全保护", "Heading1"))
    parts.append(p("功能说明", "Heading2"))
    for text in [
        "显示屏和网页都能控制 220V 输出继电器，界面显示“接通/断开”状态。",
        "软件上电时先强制继电器关闭，避免复位、烧录或启动阶段误接通输出。",
        "当低电量或内部温度达到限制条件时，软件可触发智能切断输出，并在界面上显示保护状态。",
    ]:
        parts.append(bullet(text))
    parts.append(p("实现方式与程序逻辑", "Heading2"))
    for text in [
        "继电器在 app_config.h 中配置为低电平有效。main.c 上电早期先写入关闭电平，再配置 GPIO 输出，最后再写一次关闭电平，保证初始化过程稳定。",
        "display_app_set_220v_output_connected() 对外提供统一控制接口；本地触摸和网页控制都调用它或同等逻辑，避免两端状态分裂。",
        "apply_simple_energy_policy() 根据 SOC、内部温度和恢复阈值生成告警标志。当 SOC 低于 20% 或内部温度达到 55 ℃时，设置 smart_output_cutoff 并主动断开输出。",
        "保护解除需要 SOC 恢复到 35% 以上且内部温度降到 48 ℃以下；解除后输出仍保持人工控制，不自动重新接通高功率输出。",
    ]:
        parts.append(numbered(text))

    parts.append(p("8. 双光强太阳能板追踪控制", "Heading1"))
    parts.append(p("功能说明", "Heading2"))
    for text in [
        "系统使用两颗 BH1750 分别测量太阳能板两侧光照强度，通过光强差控制两个舵机同步调整太阳能板姿态。",
        "追踪功能默认关闭，用户在显示屏或网页开启后才允许舵机运动；关闭时舵机会先回中再释放 PWM，避免长时间带力。",
        "当前实现目标是让太阳能板朝光照较强一侧调整，减少两侧光强差，辅助找到当前环境下更合适的受光方向。",
    ]:
        parts.append(bullet(text))
    parts.append(p("实现方式与程序逻辑", "Heading2"))
    for text in [
        "两颗 BH1750 使用不同地址：ADDR=0 对应 0x23，ADDR=1 对应 0x5C。环境任务更新光强后，追踪逻辑每 10 秒判断一次是否需要调整。",
        "若任一光强传感器离线、最大光强低于 20 lx，或两侧光强差小于阈值，则不移动舵机。阈值取 max(30 lx, 最大光强的 4%)，兼顾暗光噪声和强光比例误差。",
        "核心算法先计算 diff = lux_addr1 - lux_addr0，再计算 normalized = diff / (lux_addr1 + lux_addr0)。normalized 表示左右光强差相对总光强的比例。",
        "normalized 再除以 0.25 得到 scaled，限制在 -1 到 1；scaled 乘以最大舵机偏移 110 us，得到目标脉宽偏移量。",
        "两个舵机控制同一块太阳能板，目标脉宽为 GPIO16 = 1500 us - offset，GPIO18 = 1500 us + offset。两个舵机同步向相反方向动作，使机械结构成对转动。",
        "舵机目标限制在 1390-1610 us，约等于中心附近正负 20 度。移动过程中每步 10 us、每步延时 25 ms，最终一次到达当前光强计算出的目标角度。",
    ]:
        parts.append(numbered(text))
    parts.append(callout("算法特点", "追踪不是固定扫动，而是按两侧光强差直接计算目标偏移；每次调整前都重新读光强，因此能适应遮挡、云层变化和太阳位置变化。"))

    parts.append(p("9. 网页监控、远程控制与 OTA", "Heading1"))
    parts.append(p("功能说明", "Heading2"))
    for text in [
        "ESP32 提供本地网页，手机或电脑打开后可查看实时状态、功率曲线、环境数据、故障诊断、电池分析和统计报告。",
        "网页支持远程控制输出开关、风扇和追踪启停，控制结果通过同一套共享状态反馈到显示屏。",
        "网页提供 OTA 固件上传入口，选择 app 固件后可通过浏览器上传并重启进入新固件。",
    ]:
        parts.append(bullet(text))
    parts.append(p("实现方式与程序逻辑", "Heading2"))
    for text in [
        "web_ota.c 启动 Wi-Fi，设备可加入配置的无线网络，同时保留备用 AP。HTTP 服务器注册首页、/api/status、/api/control、/logs、/ota 等接口。",
        "/api/status 从 app_state 读取完整系统状态，并打包成 JSON，包含电量、剩余时间、输入输出功率、环境数据、控制状态和告警标志。",
        "/api/control 解析 URL query 中的 output、fan、tracker 参数，分别调用显示层提供的控制接口，保证网页控制和本地触摸控制走同一条执行路径。",
        "网页每 3 秒轮询状态接口，把样本追加到浏览器 localStorage；本地最多保留 24 小时历史，并用梯形积分计算输入能量、消耗能量和净能量变化。",
        "OTA 接口接收上传的 .bin 文件，写入下一 OTA 分区，校验成功后设置启动分区并重启。运行日志通过环形缓冲区提供给 /logs 页面查看。",
    ]:
        parts.append(numbered(text))
    parts.append(p("网页界面结构说明", "Heading2"))
    parts.append(table(
        ["网页区域", "展示/操作内容", "实现方式"],
        [
            ["顶部状态栏", "显示项目名称、连接状态和当前设备网页连接提示。", "refresh() 成功获取 /api/status 后把连接徽标改为在线；失败时显示离线和错误信息。"],
            ["摘要卡片", "显示电量估算、剩余可用时间、当前输出消耗、电源内部温度。", "updateSummary() 从 JSON 中读取 battery、remaining_runtime_h、output_power_w 和 environment 字段。"],
            ["实时监控", "显示充电输入、光伏板供电、控制系统耗电、输出使用消耗四个数据卡片。", "updatePower() 根据 online 状态决定显示数值或 --，并把电压、电流、功率按用途分组。"],
            ["曲线显示", "四张独立功率曲线：充电输入、光伏板供电、控制系统耗电、输出使用消耗。", "drawChart() 使用 Canvas 绘制固定量程曲线；history 存在 localStorage 中，最多保留 24 小时。"],
            ["开关状态与安全监控", "提供接通/断开输出、开启/关闭风扇、开启/关闭追踪按钮，同时显示安全切断、自动风扇和告警标志。", "sendControl() 向 /api/control 发送 POST；ESP32 收到后调用本地控制接口，网页再刷新状态。"],
            ["环境与光照", "显示环境温度、湿度、气压、内部温度和两路光强。", "updateEnvironment() 读取 BME280、DS18B20、BH1750 的状态字段；离线时显示等待数据。"],
            ["故障诊断", "根据当前告警、离线数据、低电量、高温和光照数据完整性给出规则提示。", "updateDiagnosis() 在浏览器端按规则生成提示卡片，不依赖外部网络。"],
            ["电池分析", "显示规则版电池健康分析，包括 SOC、输入/消耗能量、温度和粗略容量趋势。", "analyzeBatteryHealth() 对历史数据积分并分析 SOC 变化，数据不足时只给趋势提示。"],
            ["统计报告", "显示当前记录时长内的输入能量、消耗能量、净能量变化、光伏峰值和输出峰值。", "updateReports() 基于 integrateWh() 和 peak() 生成，不足一天时按实际记录时长统计。"],
            ["AI 分析助手", "提供 AI 电池健康、AI 每日报告、AI 能源建议、AI 故障诊断和网页问答。", "runAi() 把摘要 JSON 发给代理服务，返回短文本后插入对应报告区域。"],
            ["OTA 固件更新", "选择 app 固件 .bin 后上传，设备写入 OTA 分区并重启。", "浏览器 POST 到 /ota；web_ota.c 使用 esp_ota_begin/write/end/set_boot_partition 完成升级。"],
        ],
        [1700, 3950, 3710],
    ))
    parts.append(p("网页数据流说明", "Heading2"))
    for text in [
        "ESP32 端只负责提供状态 JSON、控制接口、日志接口、网页文件和 OTA 上传接口；复杂图表和报告计算主要在浏览器端完成，减轻 ESP32 的内存压力。",
        "浏览器端每 3 秒获取一次 /api/status，把采样点整理为 chargerP、solarP、moduleP、outputP、soc、batteryV、batteryI、temp 等字段，再保存到 localStorage。",
        "曲线、统计报告和规则诊断都基于同一份 history，因此网页刷新后仍能保留最近 24 小时浏览器记录；如果换浏览器或清除缓存，历史会重新开始。",
        "远程控制按钮不直接改网页显示状态，而是先发送请求给 ESP32，等待控制接口返回后再重新读取 /api/status，保证网页显示的是设备真实状态。",
    ]:
        parts.append(bullet(text))

    parts.append(p("10. 网页规则分析、报告与 AI 助手", "Heading1"))
    parts.append(p("功能说明", "Heading2"))
    for text in [
        "网页端提供规则版故障诊断：根据告警标志、温度、SOC、采样在线状态和输出状态生成提示。",
        "网页端提供电池健康分析、每日使用报告和发电/消耗统计；不足一天时按实际记录时长统计，不做外推。",
        "网页端提供 AI 分析按钮和问答框，用于生成电池健康、每日报告、能源建议、故障诊断和自由问答的短文本分析。",
    ]:
        parts.append(bullet(text))
    parts.append(p("实现方式与程序逻辑", "Heading2"))
    for text in [
        "规则报告完全在浏览器 JavaScript 中计算：通过 localStorage 历史数据对功率曲线做梯形积分，得到充电输入 Wh、光伏供电 Wh、控制系统耗电 Wh、输出使用消耗 Wh 和净能量变化。",
        "电池健康规则分析会读取 SOC 变化、净能量变化、电池电压范围和内部温度范围；当 SOC 变化足够明显时，按 |能量变化| / |SOC 变化比例| 粗估可用容量，再与标称容量比较。",
        "AI 调用不把密钥写入固件或网页。网页只把摘要 JSON 发给 Cloudflare Worker 代理，Worker 再携带服务端 Secret 调用 DeepSeek 接口。",
        "Worker 对外提供 GET 健康检查和 POST 分析接口，开启 CORS，限制输出为中文短文本，并在请求体中传入 task、question 和 summary。",
        "AI 只生成建议和分析，不直接控制继电器、风扇或舵机；真正的控制仍由本地按钮或 /api/control 完成。",
    ]:
        parts.append(numbered(text))

    parts.append(p("11. 外设上电检测与基础维护能力", "Heading1"))
    parts.append(p("功能说明", "Heading2"))
    for text in [
        "启动后会对两个追踪舵机执行回中复位，保证追踪功能开启前机械位置可控。",
        "音频放大模块使用 I2S 输出测试音方式验证 ESP32 的 BCLK、LRCLK 和 DIN 信号能正常发出。",
        "板级检查模块可打印关键 GPIO 和总线配置，辅助后续接线排查。",
    ]:
        parts.append(bullet(text))
    parts.append(p("实现方式与程序逻辑", "Heading2"))
    for text in [
        "peripheral_bringup.c 在启动后延时 600 ms 执行舵机复位，使用 LEDC 50 Hz PWM 输出 1500 us 中位脉冲，保持 2.5 秒后停止 PWM 并把信号线拉低。",
        "音频检测创建 I2S 标准模式发送通道，按 16 kHz 采样率生成 880 Hz 方波测试数据，连续写入若干块样本，验证 I2S 发送链路。",
        "board_check.c 可按配置输出 LCD、触摸、继电器、风扇、舵机、I2C 等关键接线信息。调试时启用检查，不影响正常显示主线。",
    ]:
        parts.append(numbered(text))

    parts.append(p("12. 关键参数汇总", "Heading1"))
    parts.append(table(
        ["参数", "当前值", "程序位置", "用途"],
        [
            ["屏幕分辨率", "480 x 320", "app_config.h", "ILI9488 横屏 UI 坐标系统。"],
            ["触摸采样周期", "30 ms", "display_app.c", "控制触摸响应和 UI 循环节奏。"],
            ["屏幕背光超时", "60 s", "display_app.c", "无操作自动关闭背光，触摸唤醒。"],
            ["本地曲线采样周期", "10 s", "display_app.c", "屏幕功率曲线记录节奏。"],
            ["本地曲线缓存", "4320 点/路", "display_app.c", "约 12 小时历史曲线。"],
            ["网页轮询周期", "3 s", "index.html", "网页实时状态刷新。"],
            ["网页历史窗口", "24 h", "index.html", "浏览器本地统计和曲线窗口。"],
            ["电池容量估算", "300 Wh", "app_config.h", "SOC 和剩余时间计算基准。"],
            ["内部风扇阈值", "45 ℃开，40 ℃关", "display_app.c", "散热自动控制回差。"],
            ["保护阈值", "20%低电量，55 ℃限温", "app_config.h/display_app.c", "智能切断和告警依据。"],
            ["追踪调整周期", "10 s", "display_app.c", "光强追踪控制频率。"],
            ["舵机中心与范围", "1500 us，1390-1610 us", "display_app.c", "中心附近约正负 20 度。"],
        ],
        [1900, 1800, 2300, 3360],
    ))

    parts.append(p("13. 当前可展示能力总结", "Heading1"))
    parts.append(p("当前固件已经形成一个可演示闭环：传感器采集输入/输出/环境数据，显示屏提供本地交互和曲线，网页提供远程查看、控制、统计、OTA 和 AI 文本分析，能源管理逻辑根据电量与温度进行基础保护，光强追踪逻辑可由用户手动开启后驱动双舵机调整太阳能板方向。", "BodyText"))
    parts.append(p("以上功能的核心特点是：同一份共享状态同时支撑本地显示、网页监控和控制策略；采样和显示解耦；高功率输出默认安全关闭；所有自动控制均保留人工开关入口。", "BodyText"))

    return (
        '<?xml version="1.0" encoding="UTF-8" standalone="yes"?>'
        '<w:document xmlns:w="http://schemas.openxmlformats.org/wordprocessingml/2006/main" '
        'xmlns:r="http://schemas.openxmlformats.org/officeDocument/2006/relationships">'
        "<w:body>"
        + "".join(parts)
        + '<w:sectPr><w:pgSz w:w="12240" w:h="15840"/>'
        '<w:pgMar w:top="1440" w:right="1440" w:bottom="1440" w:left="1440" '
        'w:header="708" w:footer="708" w:gutter="0"/></w:sectPr>'
        "</w:body></w:document>"
    )


def content_types_xml() -> str:
    return """<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Types xmlns="http://schemas.openxmlformats.org/package/2006/content-types">
  <Default Extension="rels" ContentType="application/vnd.openxmlformats-package.relationships+xml"/>
  <Default Extension="xml" ContentType="application/xml"/>
  <Override PartName="/word/document.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.document.main+xml"/>
  <Override PartName="/word/styles.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.styles+xml"/>
  <Override PartName="/word/numbering.xml" ContentType="application/vnd.openxmlformats-officedocument.wordprocessingml.numbering+xml"/>
  <Override PartName="/docProps/core.xml" ContentType="application/vnd.openxmlformats-package.core-properties+xml"/>
  <Override PartName="/docProps/app.xml" ContentType="application/vnd.openxmlformats-officedocument.extended-properties+xml"/>
</Types>"""


def rels_xml() -> str:
    return """<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">
  <Relationship Id="rId1" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/officeDocument" Target="word/document.xml"/>
  <Relationship Id="rId2" Type="http://schemas.openxmlformats.org/package/2006/relationships/metadata/core-properties" Target="docProps/core.xml"/>
  <Relationship Id="rId3" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/extended-properties" Target="docProps/app.xml"/>
</Relationships>"""


def doc_rels_xml() -> str:
    return """<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Relationships xmlns="http://schemas.openxmlformats.org/package/2006/relationships">
  <Relationship Id="rIdStyles" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/styles" Target="styles.xml"/>
  <Relationship Id="rIdNumbering" Type="http://schemas.openxmlformats.org/officeDocument/2006/relationships/numbering" Target="numbering.xml"/>
</Relationships>"""


def core_xml() -> str:
    now = datetime.utcnow().strftime("%Y-%m-%dT%H:%M:%SZ")
    return f"""<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<cp:coreProperties xmlns:cp="http://schemas.openxmlformats.org/package/2006/metadata/core-properties"
 xmlns:dc="http://purl.org/dc/elements/1.1/"
 xmlns:dcterms="http://purl.org/dc/terms/"
 xmlns:dcmitype="http://purl.org/dc/dcmitype/"
 xmlns:xsi="http://www.w3.org/2001/XMLSchema-instance">
  <dc:title>户外电源及智能交互系统已有功能明细与实现方式说明</dc:title>
  <dc:creator>Codex</dc:creator>
  <cp:lastModifiedBy>Codex</cp:lastModifiedBy>
  <dcterms:created xsi:type="dcterms:W3CDTF">{now}</dcterms:created>
  <dcterms:modified xsi:type="dcterms:W3CDTF">{now}</dcterms:modified>
</cp:coreProperties>"""


def app_xml() -> str:
    return """<?xml version="1.0" encoding="UTF-8" standalone="yes"?>
<Properties xmlns="http://schemas.openxmlformats.org/officeDocument/2006/extended-properties"
 xmlns:vt="http://schemas.openxmlformats.org/officeDocument/2006/docPropsVTypes">
  <Application>Codex</Application>
</Properties>"""


def main() -> None:
    OUT.parent.mkdir(parents=True, exist_ok=True)
    with ZipFile(OUT, "w", ZIP_DEFLATED) as z:
        z.writestr("[Content_Types].xml", content_types_xml())
        z.writestr("_rels/.rels", rels_xml())
        z.writestr("word/_rels/document.xml.rels", doc_rels_xml())
        z.writestr("word/document.xml", doc_xml())
        z.writestr("word/styles.xml", styles_xml())
        z.writestr("word/numbering.xml", numbering_xml())
        z.writestr("docProps/core.xml", core_xml())
        z.writestr("docProps/app.xml", app_xml())
    print(OUT)


if __name__ == "__main__":
    main()
