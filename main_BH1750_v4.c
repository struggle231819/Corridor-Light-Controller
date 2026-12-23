/*============================================================================
 楼道声光控制照明灯  v16.1 复查修正版(倒计时对齐整10秒 + 光照出错作废 + 按键设工作时段 + 上电09:40:00)

 一句话: 工作时段(默认18:00-6:00, 可用按键K1改)且环境暗(<50lx)时, 拍一下手灯亮10秒;
         再拍手重新计10秒; 不在时段或环境亮时拍手无效(设置时段期间灯强制灭)。
         屏幕上实时显示 时间 / 光照 / 灯状态和倒计时 / 当前在不在工作时段。

 板子: STC89C52RC 系统板 V1.0, 11.0592MHz, 12T
 灯:   板载 D3 = P3.7, 低电平点亮; D1=P3.5 / D2=P3.6 强制灭(=1)
 声音: OUT = P3.2, 有声音时输出低电平
 按键: K1 = P2.0, 按下=低电平(接地型), 长按/短按用来设置工作(启动/关闭)时段
 时钟: DS3231 上电默认写入 2026-12-18 09:40:00, 之后按真实时间一直走
 I2C:  三路互相独立, 各自两根线:
       bus0 OLED   SCL=P1.0  SDA=P1.1
       bus1 BH1750 SCL=P2.4  SDA=P2.5
       bus2 DS3231 SCL=P2.2  SDA=P2.3
============================================================================*/


/*============================================================================
 ★★★ 先看这里: 整份代码的"思路地图" ★★★

 【一】程序本质 = 三个动作无限循环
        ┌────────────────┐   ┌────────────────┐   ┌────────────────┐
        │  1. 采集输入    │ ->│  2. 做决定      │ ->│  3. 输出结果    │
        │ 光/时间/声音/键 │   │ Control_Task   │   │ 灯(P3.7)/OLED  │
        └────────────────┘   └────────────────┘   └────────────────┘
   采集:  光照 -> cur_lux        时间 -> cur_h/cur_m/cur_s
          声音 -> sound_flag(拍手一次置1)      按键 -> 设置工作时段 on/off
   决定:  几种条件(工作时段 / 够暗 / 有拍手 / 正在设置)组合,
          算出: 灯亮不亮、倒计时还剩几秒
   输出:  LAMP 引脚给高低电平; Display_Refresh 把状态写到屏幕

 【二】代码靠"两层"合作干活(前后台系统)
   第一层: 定时器0中断 T0_ISR(每1ms自动进来一次) —— 只做"快而小"的事:
           (1) 每5ms采一次声音引脚, 攒够15ms低电平就置一次 sound_flag
           (2) 每5ms置一次 f5 (给光照状态机当节拍)
           (3) 数节拍, 到点就置 f20(20ms) / f200(200ms) / sec_flag(1秒)
           (4) 看到主循环的 cnt_reset=1(刚开灯/续时)就把1秒节拍清零重新数,
               保证亮灯时长是整整10秒, 不受自由秒节拍相位影响
           中断里 绝不 读传感器、绝不 刷屏, 因为那些很慢会把中断拖死。
   第二层: 主循环 while(1) —— 看到旗子才干活:
           f5    -> BH1750_Task()  推进一步光照测量(每5ms走一小步, 不卡)
           f200  -> 读 DS3231 时间
           sec   -> 灯倒计时减1(刚开灯/续时的那一拍不减, 见 cnt_reset)
           f20   -> Control_Task() 决定开灯/关灯/续10秒; Key_Task() 扫描按键
           每圈  -> 设置模式? Display_SetMode 画设置画面 : Display_Refresh 按需刷屏
   这就像"前台接待(中断只登记需求), 后台主管(主循环逐个处理)"。

 【三】各模块一句话(按代码从上到下顺序)
   delay_ms      : 粗延时, 只在开机初始化用
   三路I2C驱动   : 一套收发函数, 用 s_bus 变量切换操作哪一路
   字库 F8X16    : 每个字符16字节点阵, 存在ROM里
   OLED系列函数  : 给SSD1306发命令/发显存; 查表把字符变成点阵写到屏幕
   BH1750系列    : 光照传感器; 状态机每5ms推进一步; 通信出错立即作废光照数据
   DS3231系列    : 实时时钟; 一次连读秒分时3字节; 上电写默认时间09:40:00
   T0_ISR        : 1ms闹钟; 采样声音 + 攒节拍旗子 + 对齐倒计时节拍
   InWindow      : 当前时间在不在工作时段(on_h:on_m ~ off_h:off_m)里
   Control_Task  : 核心决策(四个判断条件, 见函数上方详解)
   Display_xxx   : 屏幕显示, 带记忆(值没变就不重画); 另有设置画面的刷新函数
   Key_xxx       : 单按键 K1 的短按/长按识别, 设置工作时段(启动/关闭时间)
   main          : 初始化 + while(1) 主循环

 【四】为什么要这样改(优化版的设计理由)
   (1) 光照采集不再 delay_ms(200) 死等: 死等会把主循环卡住205ms, 拍手要等
       很久才反应、屏幕也顿。改成"状态机": 分5ms/200ms几步, 每步只花几十us。
   (2) 灯亮期间不再用光照强制关灯: 板载LED离传感器很近, 一亮就把读数照到
       50lx以上, 旧逻辑下一次采样就把灯自己灭了。现在灯亮只受时段和倒计时管。
   (3) 上电增加 lux_valid: 第一次光照没读回来前 cur_lux=0 会被误当"很暗",
       加个"有效标志", 没读到有效光照前一律不允许声控开灯。
   (4) 拍手解锁要连续2次高电平: 触发后只松1次就解锁, 信号边沿抖一下会重复触发。
   (5) 时钟一次连读3字节: 3次I2C事务变1次, 快3倍, 且秒分时是同一时刻的。
   (6) 刷屏带记忆: 静态字只画一次, 动态区变了才重画, 流量小、不闪、反应快。
   (7) 定时初值四舍五入成922: 921.6 按四舍五入取整, 和注释一致。
   (8) 按键设置工作时段(v15): 题目(7)要求"设置启动和关闭时间", 所以按键改的是
       工作时段 on_h:on_m ~ off_h:off_m(决定灯什么时候允许工作), 不改实时时钟;
       实时时钟只负责报时, 两者比较得出 WORK/STOP。
   (9) 倒计时对齐(v16): 旧写法用自由运行的秒旗子 remain--, 拍手时刻落在秒周期
       任何位置, 实际亮灯只有 9~10 秒(平均9.5秒)。现在开灯/续时置 cnt_reset=1,
       T0中断把 ms 清零从这一刻重新数满10个整秒, 亮灯时长稳定为 10.0 秒左右。
   (10) 光照出错立即作废(v16): 传感器通信失败时把 lux_valid 清0, 不再拿旧的
        cur_lux 去判断"够不够暗", 防止传感器掉线后凭过期数据误开灯。

 【五】建议的阅读顺序(第一次看别从头硬啃)
   1. main() 最下面那个循环 -> 知道程序每秒在干嘛
   2. Control_Task() -> 知道"灯什么时候亮/灭"
   3. T0_ISR() -> 知道旗子从哪来、拍手怎么被识别
   4. 最后再回头看 I2C/OLED/BH1750/DS3231 这些驱动细节
   5. 按键设置工作时段: 看十五、按键部分

 【六】板载按键 K1(P2.0) 设置工作时段怎么用
   正常画面下: 长按 2 秒 -> 进入设置:
       第1行显示 "ON 18:00"(启动时间), 第2行显示 "OFF 06:00"(关闭时间),
       第3行显示 "SET TIME"; 正在调的那一位数字一闪一闪(亮640ms灭640ms)。
       进入时默认先调"启动时"(第1行"时"位闪烁)。
   短按     -> 当前闪烁的那一位 +1 (时 0~23 循环, 分 0~59 循环)
   长按2秒  -> 存下这一项, 跳到下一项: 启动时 -> 启动分 -> 关闭时 -> 关闭分
   在"关闭分"上长按2秒 -> 保存并退出设置, 新的时段立刻生效
   (例如调成 ON 09:45 / OFF 09:50, 那么 09:45:00 到点自动变 WORK 可声控,
    09:50:00 到点立即强制灭灯并变 STOP。)
   设置期间: 灯强制熄灭, 拍手无效(不会误开灯)。
   注意1: 按键是"接低电平有效"的接地型按键; 如果板子按键是接VCC的,
          把下面 KEY_DOWN_LEVEL 改成 1; 如果K1不在P2.0, 改 KEY1 的引脚即可。
   注意2: 工作时段只存在内存变量里, 复位/断电重上电后回到默认 18:00~06:00;
          实时时间在 RTC_WRITE_ON_BOOT=1 时也每次上电重置为 09:40:00。
          所以拍视频时烧录后不要按复位, 设好时段直接演到底即可。
============================================================================*/


#include <reg52.h>      /* 51单片机寄存器定义: P0-P3、TMOD、TH0、EA 等名字都来自这里 */
#include <intrins.h>    /* _nop_() 空指令: 让CPU空转一个机器周期, 用来凑I2C时序延时 */


/*============================================================================
 一、引脚定义
 sbit 是 Keil C51 特有语法: 给"某一个引脚位"起名字,
 之后写 LAMP=0 就等价于把 P3.7 拉低。
============================================================================*/
sbit SOUND_DO = P3^2;   /* 声音模块数字口: 安静=高电平, 有声音=低电平 */
sbit LAMP     = P3^7;   /* 板载 D3 灯: 低电平点亮(写0亮, 写1灭) */
sbit LED_D1   = P3^5;   /* 板载另外两个灯, 本程序不用, 上电写1强制熄灭 */
sbit LED_D2   = P3^6;
sbit KEY1     = P2^0;   /* 板载按键 K1: 用来设置工作时段(若实际不在P2.0, 只改这一行) */

/* 三路 I2C 各自的时钟线(SCL)和数据线(SDA)。
   I2C 只用两根线就能挂器件, 这里三个模块各给一组, 互不干扰 */
sbit SCL0 = P1^0;  sbit SDA0 = P1^1;   /* bus0: OLED */
sbit SCL1 = P2^4;  sbit SDA1 = P2^5;   /* bus1: BH1750 光照传感器 */
sbit SCL2 = P2^2;  sbit SDA2 = P2^3;   /* bus2: DS3231 实时时钟 */


/*============================================================================
 二、参数(想改效果就改这里)
============================================================================*/
#define LUX_DARK_TH     50    /* "暗"的门槛: 光照低于50lx才算暗, 允许声控开灯 */
#define LAMP_DELAY_S    10    /* 每次拍手后灯保持亮的秒数 */
#define ON_HOUR         18    /* 工作时段默认起点 18:00 (上电初值, 可用按键改) */
#define ON_MIN          0
#define OFF_HOUR        6     /* 工作时段默认终点 6:00 (上电初值, 可用按键改) */
#define OFF_MIN         0
/* 实时时钟(DS3231)上电默认写入的时间: 09:40:00 */
#define RTC_HOUR        9
#define RTC_MIN         40
#define RTC_SEC         0
/* 1 = 每次上电/复位都把实时时间重置成上面的 09:40:00 (烧录后一定是9:40开始走;
       注意: 拍视频途中别按复位键, 一按又回到09:40)
   0 = 只在芯片掉过电(OSF=1)时才写, 平时保留芯片自己正在走的时间 */
#define RTC_WRITE_ON_BOOT 1
#define LAMP_ON         0     /* 灯是低电平点亮: "亮"对应写0 */
#define LAMP_OFF        1     /* "灭"对应写1 */
/* 灯亮期间要不要"环境强光提前关灯":
   0     = 不提前关(推荐)。原因: 板载灯自己就会把光照读数抬高, 提前关会误灭自己。
   >0 时 = 例如改成 1000, 环境光超过1000lx才提前关 */
#define FORCE_OFF_LUX   0
/* 按键参数: 按键按下时P2.0的电平。接地型按键(另一端接GND, 按下为低)填0;
   如果实测按下时引脚变高(接VCC型), 就改成1 */
#define KEY_DOWN_LEVEL  0
/* 长按判定时间: 按键每20ms扫描一次, 100次 = 2000ms = 2秒 */
#define KEY_LONG_TICKS  100


/*============================================================================
 三、定时器0的1ms初值怎么算
 51是12T单片机: 12个晶振周期 = 1个机器周期。
   11.0592MHz / 12 = 921600 个机器周期/秒, 即每个机器周期约 1.085us。
   要定时1ms, 需要数 921600/1000 = 921.6 个, 四舍五入 = 922 个。
 方式1是16位向上计数: 从初值数到65536就溢出进中断,
   所以初值 = 65536 - 922 = 64614 (拆成高8位给TH0, 低8位给TL0)。
============================================================================*/
#define FOSC_HZ         11059200UL
#define T0_1MS_CNT      ((unsigned int)((FOSC_HZ / 12UL + 500UL) / 1000UL))  /* +500再/1000 = 四舍五入 */
#define T0_1MS_H        ((unsigned char)((65536UL - T0_1MS_CNT) / 256))      /* 初值高8位 -> TH0 */
#define T0_1MS_L        ((unsigned char)((65536UL - T0_1MS_CNT) % 256))      /* 初值低8位 -> TL0 */


/*============================================================================
 四、粗延时
 思路: 内层空转114次, 每次约10个机器周期(含2个nop), 合计约1ms。
 只在上电初始化时用(等屏幕稳定、等传感器复位), 正常运行时一律不再死等。
============================================================================*/
void delay_ms(unsigned int ms)
{
    unsigned int i;
    while(ms--) for(i = 0; i < 114; i++){ _nop_(); _nop_(); }
}


/*============================================================================
 五、三路复用的 I2C 驱动
 【I2C 是什么】
   SCL=时钟线(主机产生方波), SDA=数据线(双向)。协议就四条规矩:
   (1) SCL 高电平期间 SDA 必须稳定; SDA 只能在 SCL 低电平时改变。
   (2) 唯一例外: SCL高时 SDA 下降 = 起始(START); SCL高时 SDA 上升 = 停止(STOP)。
   (3) 每传8位, 第9个时钟由接收方拉低 SDA 表示"收到了"(ACK=0), 不拉低=NACK=1。
   (4) 51的IO口是"准双向口": 写1=松开(靠上拉变高, 可被外部拉低), 写0=死死拉低。
       所以"写1"就等于"释放总线/准备读", 正好符合I2C的开漏要求。

 【本文件的复用技巧】
   三组引脚共用同一套收发函数。全局变量 s_bus 记住"现在操作哪一路",
   宏 SCL_W / SDA_W 根据 s_bus 把写操作转发到对应的引脚上。
   切总线只需一句 I2C_Select(0/1/2), 后面的 Start/SendByte/Stop 都通用。
============================================================================*/
static unsigned char s_bus = 0;   /* 当前总线: 0=OLED  1=BH1750  2=DS3231 */

/* 每个电平至少保持4个nop(约4.3us), 把I2C速度压到几十kHz, 保证慢模块跟得上 */
#define I2C_DLY()  do { _nop_(); _nop_(); _nop_(); _nop_(); } while(0)
/* 往当前总线的SCL写电平: 谁被选中就写谁 */
#define SCL_W(v)   do { if(s_bus==0) SCL0=(v); else if(s_bus==1) SCL1=(v); else SCL2=(v); } while(0)
/* 往当前总线的SDA写电平 */
#define SDA_W(v)   do { if(s_bus==0) SDA0=(v); else if(s_bus==1) SDA1=(v); else SDA2=(v); } while(0)
/* 读当前总线SDA引脚的电平(读之前要先 SDA_W(1) 释放总线, 让外设来拉) */
#define SDA_R()    ((s_bus==0) ? SDA0 : ((s_bus==1) ? SDA1 : SDA2))

/* 切换当前操作的总线(0/1/2), 只是改个变量, 不耗时 */
void I2C_Select(unsigned char b) { s_bus = b; }

/* 初始化: 把三路 SCL/SDA 全部写1释放, 所有总线处于空闲高电平状态 */
void I2C_Init(void)
{
    s_bus = 0;
    SCL0=1; SDA0=1; SCL1=1; SDA1=1; SCL2=1; SDA2=1;
}

/* 起始信号: 趁 SCL 高电平把 SDA 从高拉到低
   顺序: 先确保两线都高 -> 在SCL高时拉低SDA(=START) -> 再拉低SCL进入数据传输 */
void I2C_Start(void)
{
    SDA_W(1); SCL_W(1); I2C_DLY();
    SDA_W(0); I2C_DLY();      /* SCL高期间 SDA下降 = START */
    SCL_W(0); I2C_DLY();      /* 拉低SCL, 之后才允许改SDA */
}

/* 停止信号: 趁 SCL 高电平把 SDA 从低拉到高, 总线回到空闲 */
void I2C_Stop(void)
{
    SDA_W(0); SCL_W(1); I2C_DLY();
    SDA_W(1); I2C_DLY();      /* SCL高期间 SDA上升 = STOP */
}

/* 发送一个字节(高位先发), 返回第9时隙收到的应答: 0=ACK对方收了, 1=NACK没人应 */
unsigned char I2C_SendByte(unsigned char dat)
{
    unsigned char i, ack;
    for(i = 0; i < 8; i++)
    {
        /* 此刻SCL是低的, 允许把这一位放到SDA上: 取最高位(0x80) */
        SDA_W((dat & 0x80) ? 1 : 0);
        dat <<= 1;                     /* 左移一位, 下一轮发次高位 */
        I2C_DLY();
        SCL_W(1); I2C_DLY();           /* SCL拉高: 对方在这一刻读取SDA */
        SCL_W(0);                      /* SCL拉低: 这一位结束 */
    }
    /* 8位发完, 进入第9个时钟: 我方先释放SDA, 把决定权交给对方 */
    SDA_W(1); I2C_DLY();
    SCL_W(1); I2C_DLY();
    ack = SDA_R();                     /* 对方收到会拉低 -> 读到0=ACK */
    SCL_W(0);
    return ack;
}

/* 读一个字节(高位先收), 参数ack: 1=读完回ACK(还要继续读), 0=回NACK(最后一个) */
unsigned char I2C_RecvByte(unsigned char ack)
{
    unsigned char i, dat = 0;
    SDA_W(1);                          /* 释放SDA, 让对端驱动数据线 */
    for(i = 0; i < 8; i++)
    {
        dat <<= 1;                     /* 左移, 空出最低位给新来的位 */
        SCL_W(1); I2C_DLY();           /* 拉高SCL: 对方此时把这一位放在SDA上 */
        if(SDA_R()) dat |= 0x01;       /* 读到1就把最低位置1 */
        SCL_W(0); I2C_DLY();           /* 拉低SCL: 这一位结束 */
    }
    /* 第9个时钟: 我方驱动SDA, 拉低=ACK(继续), 释放=NACK(结束) */
    SDA_W(ack ? 0 : 1); I2C_DLY();
    SCL_W(1); I2C_DLY();
    SCL_W(0);
    SDA_W(1);                          /* 读完释放SDA */
    return dat;
}


/*============================================================================
 六、全局状态变量(中断和主循环共享的数据, 速查表)
============================================================================
 volatile  : 告诉编译器"这个变量会被中断偷偷改", 每次都老老实实从内存读写,
             不许优化进寄存器(否则主循环可能永远看不到中断的修改)。
 bit       : 51特有的"位变量", 只占1位, 置位/清位是单条指令,
             中断和主循环同时访问也不会出现"改一半被打断"的问题(天生安全)。
 名字含义  : f5/f20/f200/sec_flag 是"节拍旗子", 中断置1, 主循环看到后清0干活。
============================================================================*/
volatile bit sound_flag = 0;   /* 拍到一次有效声音: 中断置1, Control_Task处理完清0 */
volatile bit sec_flag   = 0;   /* 每过1秒置1: 给灯倒计时减1用 */
/* 倒计时相位对齐旗子: 灯刚点亮/被再次拍手续时时, Control_Task置1;
   T0中断看到后把 ms 和 sec_flag 清零, 让1秒节拍从灯亮的这一刻重新数,
   保证亮灯时长是整整 10 秒, 而不是由自由运行的秒节拍决定(否则可能只有9秒多) */
volatile bit cnt_reset  = 0;
volatile bit f5 = 0, f20 = 0, f200 = 0;   /* 5ms旗子 / 20ms旗子 / 200ms旗子 */

unsigned char cur_h = 9, cur_m = 40, cur_s = 0;   /* 当前时间(从DS3231读来), 先给默认09:40:00 */
unsigned int  cur_lux = 0;         /* 当前光照值, 单位lx */
bit lux_valid = 0;                 /* 有没有成功读过一次光照? 没读到前不许开灯(防上电误触发) */
unsigned char lamp_on = 0, remain = 0;   /* lamp_on: 灯是否亮着; remain: 倒计时还剩几秒 */

/* 工作时段(决定灯什么时候允许声控), 上电取默认宏值, 可用按键现场修改并自动生效 */
unsigned char on_h = ON_HOUR, on_m = ON_MIN;     /* 当前生效的"启动时间": 时、分 */
unsigned char off_h = OFF_HOUR, off_m = OFF_MIN; /* 当前生效的"关闭时间": 时、分 */

/* 按键设置工作时段用的状态(见十五、按键部分):
   set_mode : 0=正常模式  1=正在设置工作时段
   set_field: 设置中正在调第几项: 0=启动时 1=启动分 2=关闭时 3=关闭分
   set_on_h/set_on_m/set_off_h/set_off_m: 设置过程中的临时副本,
              全部调完在"关闭分"上长按2秒才一次性写回 on_h/on_m/off_h/off_m */
unsigned char set_mode = 0;
unsigned char set_field = 0;
unsigned char set_on_h = ON_HOUR, set_on_m = ON_MIN;
unsigned char set_off_h = OFF_HOUR, set_off_m = OFF_MIN;


/*============================================================================
 七、8x16 字符点阵字库
 【原理: OLED 怎么显示一个字符】
   SSD1306 屏幕是 128列 x 64行像素, 显存按"页"组织: 共8页, 每页8行。
   一个 8x16 字符 = 宽8列 x 高16行 = 正好占两页(上页8行 + 下页8行)。
   页内每个字节竖着对应8个像素: 字节某位=1 那个像素就亮。
   所以 F8X16[字符][0..7] 是字符上半部8列, [8..15] 是下半部8列, 共16字节。
 code 关键字: 数组放进程序ROM(Flash), 不占宝贵的内部RAM。
 FONT_MAP  : 字符 -> 下标的对照表, 只收录本程序用到的32个字符, 省ROM空间。
             查到下标就用 F8X16[下标]; 查不到一律当下标0(空白), 不会跑飞。
============================================================================*/
unsigned char code F8X16[32][16] = {
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00},
{0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x00,0x01,0x01,0x01,0x01,0x01,0x01,0x01},
{0x00,0xE0,0x10,0x08,0x08,0x10,0xE0,0x00,0x00,0x0F,0x10,0x20,0x20,0x10,0x0F,0x00},
{0x00,0x10,0x10,0xF8,0x00,0x00,0x00,0x00,0x00,0x20,0x20,0x3F,0x20,0x20,0x00,0x00},
{0x00,0x70,0x08,0x08,0x08,0x88,0x70,0x00,0x00,0x30,0x28,0x24,0x22,0x21,0x30,0x00},
{0x00,0x30,0x08,0x88,0x88,0x48,0x30,0x00,0x00,0x18,0x20,0x20,0x20,0x11,0x0E,0x00},
{0x00,0x00,0xC0,0x20,0x10,0xF8,0x00,0x00,0x00,0x07,0x04,0x24,0x24,0x3F,0x24,0x00},
{0x00,0xF8,0x08,0x88,0x88,0x08,0x08,0x00,0x00,0x19,0x21,0x20,0x20,0x11,0x0E,0x00},
{0x00,0xE0,0x10,0x88,0x88,0x18,0x00,0x00,0x00,0x0F,0x11,0x20,0x20,0x11,0x0E,0x00},
{0x00,0x38,0x08,0x08,0xC8,0x38,0x08,0x00,0x00,0x00,0x00,0x3F,0x00,0x00,0x00,0x00},
{0x00,0x70,0x88,0x08,0x08,0x88,0x70,0x00,0x00,0x1C,0x22,0x21,0x21,0x22,0x1C,0x00},
{0x00,0xE0,0x10,0x08,0x08,0x10,0xE0,0x00,0x00,0x00,0x31,0x22,0x22,0x11,0x0F,0x00},
{0x00,0x00,0x00,0xC0,0xC0,0x00,0x00,0x00,0x00,0x00,0x30,0x30,0x00,0x00,0x00,0x00},
{0x00,0x00,0xC0,0x38,0xE0,0x00,0x00,0x00,0x20,0x3C,0x23,0x02,0x02,0x27,0x38,0x20},
{0x08,0xF8,0x88,0x88,0x88,0x70,0x00,0x00,0x20,0x3F,0x20,0x20,0x20,0x11,0x0E,0x00},
{0xC0,0x30,0x08,0x08,0x08,0x08,0x38,0x00,0x07,0x18,0x20,0x20,0x20,0x10,0x08,0x00},
{0x08,0xF8,0x08,0x08,0x08,0x10,0xE0,0x00,0x20,0x3F,0x20,0x20,0x20,0x10,0x0F,0x00},
{0x08,0xF8,0x88,0x88,0xE8,0x08,0x10,0x00,0x20,0x3F,0x20,0x20,0x23,0x20,0x18,0x00},
{0x08,0xF8,0x88,0x88,0xE8,0x08,0x10,0x00,0x20,0x3F,0x20,0x00,0x03,0x00,0x00,0x00},
{0x00,0x08,0x08,0xF8,0x08,0x08,0x00,0x00,0x00,0x20,0x20,0x3F,0x20,0x20,0x00,0x00},
{0x08,0xF8,0x88,0xC0,0x28,0x18,0x08,0x00,0x20,0x3F,0x20,0x01,0x26,0x38,0x20,0x00},
{0x08,0xF8,0x08,0x00,0x00,0x00,0x00,0x00,0x20,0x3F,0x20,0x20,0x20,0x20,0x30,0x00},
{0x08,0xF8,0xF8,0x00,0xF8,0xF8,0x08,0x00,0x20,0x3F,0x00,0x3F,0x00,0x3F,0x20,0x00},
{0x08,0xF8,0x30,0xC0,0x00,0x08,0xF8,0x08,0x20,0x3F,0x20,0x00,0x07,0x18,0x3F,0x00},
{0xE0,0x10,0x08,0x08,0x08,0x10,0xE0,0x00,0x0F,0x10,0x20,0x20,0x20,0x10,0x0F,0x00},
{0x08,0xF8,0x08,0x08,0x08,0x08,0xF0,0x00,0x20,0x3F,0x21,0x01,0x01,0x01,0x00,0x00},
{0x08,0xF8,0x88,0x88,0x88,0x88,0x70,0x00,0x20,0x3F,0x20,0x00,0x03,0x0C,0x30,0x20},
{0x00,0x70,0x88,0x08,0x08,0x08,0x38,0x00,0x00,0x38,0x20,0x21,0x21,0x22,0x1C,0x00},
{0x18,0x08,0x08,0xF8,0x08,0x08,0x18,0x00,0x00,0x00,0x20,0x3F,0x20,0x00,0x00,0x00},
{0x08,0xF8,0x08,0x00,0x00,0x08,0xF8,0x08,0x00,0x1F,0x20,0x20,0x20,0x20,0x1F,0x00},
{0xF8,0x08,0x00,0xF8,0x00,0x08,0xF8,0x00,0x03,0x3C,0x07,0x00,0x07,0x3C,0x03,0x00},
{0x08,0x18,0x68,0x80,0x80,0x68,0x18,0x08,0x20,0x30,0x2C,0x03,0x03,0x2C,0x30,0x20}
};
/* 下标对应关系: 0=空格  1='-'  2..11=数字0-9  12=':'  13..31=用得到的字母 */
unsigned char code FONT_MAP[] = " -0123456789:ABCDEFIKLMNOPRSTUWX";


/*============================================================================
 八、OLED 显示驱动 (bus0, 器件地址 0x78)
 【原理: 给 SSD1306 发数据的格式】
   每次 I2C 事务: [0x78写地址] -> [控制字节] -> [命令或数据...]
   控制字节 0x00 = 后面跟的是"命令"(设置模式、清屏等)
   控制字节 0x40 = 后面跟的是"显存数据"(要显示的像素点阵)
   屏幕显存按页寻址: 先发命令设定"从第几页第几列开始写",
   然后连续发字节, 每发一个字节列地址自动+1, 写完一页自动翻下一页。
 【屏幕布局(16列 x 8页, 每字符8列宽x2页高)】
   页0-1 : 第1行  "TIME 18:00:00"
   页2-3 : 第2行  "LUX: 00000 DARK"
   页4-5 : 第3行  "LAMP:OFF" / "LAMP:ON T:10"
   页6-7 : 第4行  "18:00-06:00 WORK"(左边12字符是时段, 右边4字符列12~15是WORK/STOP)
============================================================================*/
#define OLED_ADDR 0x78

/* 发一条命令: 起始 -> 写地址 -> 0x00(命令标志) -> 命令字节 -> 停止 */
static void OLED_WCmd(unsigned char cmd)
{
    I2C_Select(0);
    I2C_Start();
    I2C_SendByte(OLED_ADDR); I2C_SendByte(0x00); I2C_SendByte(cmd);
    I2C_Stop();
}

/* 设置接下来从哪写: page=0..7 第几页, x=0..127 第几列
   列地址要拆成两半发: 低4位命令 0x0x, 高4位命令 0x1x */
void OLED_SetPos(unsigned char x, unsigned char page)
{
    OLED_WCmd(0xB0 + page);              /* 0xB0~0xB7: 选页 */
    OLED_WCmd(0x00 + (x & 0x0F));        /* 列地址低4位 */
    OLED_WCmd(0x10 + ((x >> 4) & 0x0F)); /* 列地址高4位 */
}

/* 清屏: 8页, 每页从列0开始连续写128个0x00(全黑) */
void OLED_Clear(void)
{
    unsigned char page, col;
    for(page = 0; page < 8; page++)
    {
        OLED_SetPos(0, page);
        I2C_Select(0);
        I2C_Start();
        I2C_SendByte(OLED_ADDR); I2C_SendByte(0x40);   /* 0x40: 后面是显存数据 */
        for(col = 0; col < 128; col++) I2C_SendByte(0x00);
        I2C_Stop();
    }
}

/* 上电初始化: 照 SSD1306 手册常用配置逐条发命令(顺序基本固定, 不用背) */
void OLED_Init(void)
{
    delay_ms(200);                      /* 等屏幕电源稳定 */
    OLED_WCmd(0xAE);                    /* 关显示(配置期间不亮) */
    OLED_WCmd(0x20); OLED_WCmd(0x02);   /* 页寻址模式 */
    OLED_WCmd(0xB0);                    /* 初始页0 */
    OLED_WCmd(0xC8);                    /* 行扫描方向反转(按实际屏幕安装方向) */
    OLED_WCmd(0x00);                    /* 列低4位=0 */
    OLED_WCmd(0x10);                    /* 列高4位=0 */
    OLED_WCmd(0x40);                    /* 显示起始行=0 */
    OLED_WCmd(0x81); OLED_WCmd(0xCF);   /* 对比度(亮度) */
    OLED_WCmd(0xA1);                    /* 列映射: 左右反向 */
    OLED_WCmd(0xA6);                    /* 正常显示(不是反白) */
    OLED_WCmd(0xA8); OLED_WCmd(0x3F);   /* 多路复用率=64行(128x64屏用) */
    OLED_WCmd(0xA4);                    /* 按显存内容显示 */
    OLED_WCmd(0xD3); OLED_WCmd(0x00);   /* 显示偏移=0 */
    OLED_WCmd(0xD5); OLED_WCmd(0x80);   /* 时钟分频/振荡频率 */
    OLED_WCmd(0xD9); OLED_WCmd(0xF1);   /* 预充电周期 */
    OLED_WCmd(0xDA); OLED_WCmd(0x12);   /* COM引脚硬件配置(128x64用) */
    OLED_WCmd(0xDB); OLED_WCmd(0x40);   /* VCOMH电平 */
    OLED_WCmd(0x8D); OLED_WCmd(0x14);   /* 开内部电荷泵(升压, 必须开否则不亮) */
    OLED_WCmd(0xAF);                    /* 开显示 */
    OLED_Clear();
}

/* 显示一个字符串: 从(x, page)开始, 每个字符宽8列、高16行(占page和page+1两页)
 【思路】一个字符要写上下两半, 所以外层 p 循环2次:
         p=0 写上半页的8字节, p=1 写下半页的8字节。
         每个字符先查 FONT_MAP 得到字库下标 idx, 再把 F8X16[idx] 的8字节发出去。
         字符串发完为止(遇到结尾的 0 停止)。 */
void OLED_ShowString(unsigned char x, unsigned char page, char *str)
{
    unsigned char p, i, idx;
    char *s;
    for(p = 0; p < 2; p++)
    {
        OLED_SetPos(x, page + p);          /* 定位到这一行的上/下半页起始列 */
        I2C_Select(0);
        I2C_Start();
        I2C_SendByte(OLED_ADDR); I2C_SendByte(0x40);   /* 进入写显存模式 */
        s = str;
        while(*s)                          /* 逐个字符处理, 直到字符串结尾0 */
        {
            idx = 0;                       /* 默认下标0(空白) */
            for(i = 0; i < 32; i++) if(FONT_MAP[i] == *s) { idx = i; break; }  /* 查表 */
            for(i = 0; i < 8; i++) I2C_SendByte(F8X16[idx][p * 8 + i]);        /* 发这一半的8列 */
            s++;                           /* 下一个字符 */
        }
        I2C_Stop();
    }
}

/* 显示 n 位十进制数(不够n位前面补0, 比如5位显示 00042)
 【思路】从最高位的权 d=10^(n-1) 开始:
         当前位 = (v / d) % 10, 再把 d 除以10, 一位一位剥下来转成ASCII字符。
         例: v=123, n=3 -> d=100: 1, d=10: 2, d=1: 3 */
void OLED_ShowNum(unsigned char x, unsigned char page, unsigned int v, unsigned char n)
{
    char buf[8];
    unsigned char i;
    unsigned int d = 1;
    for(i = 1; i < n; i++) d *= 10;                 /* 求10^(n-1) */
    for(i = 0; i < n; i++) { buf[i] = (char)(v / d % 10) + '0'; d /= 10; }  /* 每位转ASCII */
    buf[n] = 0;                                     /* C字符串结尾标志 */
    OLED_ShowString(x, page, buf);                  /* 当字符串显示出去 */
}


/*============================================================================
 九、BH1750 光照传感器 (bus1: SCL=P2.4 SDA=P2.5, ADDR接GND)
 【模块是什么】数字光照传感器, 内部把光强转成16位数字, 读出来除以1.2就是lx。
 【地址】ADDR接GND时 7位地址=0x23, 加上读写位: 写地址 0x46, 读地址 0x47。
 【指令(一个字节)】
   0x01 = 上电(必须先发);  0x07 = 复位;
   0x10 = 连续高分辨率测量; 0x20 = 单次高分辨率测量(测完自动休眠)。
 【本文件的做法: 状态机(重点!)】
   旧版流程是 发0x01 -> delay_ms(5) -> 发0x20 -> delay_ms(200) -> 读,
   一条直路但中间死等205ms, 主循环全被卡住。
   新版把这条直路拆成4个"小步", 每5ms只走一步就返回, 主循环继续干别的:
      待机IDLE --发0x01--> 等上电WAIT_PWR --等5ms后发0x20--> 等转换WAIT_CONV
      --等200ms后读2字节--> 回到IDLE接着下一轮
      任何一步没收到ACK(0) -> 记错误标志并把 lux_valid 清0(旧光照数据立即作废,
      不再拿过期值判断暗不暗) -> 进 RETRY 等500ms 后从IDLE重来(自动热插拔重试)
  【换算】lx = 原始值/1.2, 用整数 (raw*10+6)/12 实现四舍五入。
============================================================================*/
#define BH_W 0x46
#define BH_R 0x47
bit bh_present = 0;   /* 最近一次通信有没有探测到传感器 */
bit bh_error = 0;     /* 最近一次通信有没有出错(屏幕显示 I2C ERR) */

/* 状态机四个状态的名字(用宏起名, 比裸写0/1/2/3好读) */
#define BH_IDLE       0   /* 空闲: 马上发起一轮新测量 */
#define BH_WAIT_PWR   1   /* 已发0x01上电, 等5ms */
#define BH_WAIT_CONV  2   /* 已发0x20开始转换, 等200ms再读 */
#define BH_RETRY      3   /* 出错后等500ms再重回IDLE重试 */
static unsigned char bh_state = BH_IDLE;   /* 当前处于哪个状态 */
static unsigned char bh_tick  = 0;         /* 当前状态里已过了几个5ms */

/* 给BH1750发一条命令; 返回 0=对方应答(成功), 1=没应答(失败)
 说明: 发送期间短暂 EA=0 关总中断几微秒, 防止T0中断正好插进I2C时序中间;
       结束时 EA=ea 恢复原来的中断开关状态, 不影响别的中断。 */
unsigned char BH1750_Cmd(unsigned char cmd)
{
    unsigned char ack;
    bit ea;
    ea = EA; EA = 0;                   /* 记住原中断状态并暂时关闭 */
    I2C_Select(1);                     /* 选 bus1(BH1750) */
    I2C_Start();
    ack = I2C_SendByte(BH_W);          /* 第1字节: 写地址, 器件应答说明它在线 */
    if(ack == 0) ack = I2C_SendByte(cmd);  /* 对方在线才发第2字节: 命令 */
    I2C_Stop();
    EA = ea;                           /* 恢复中断 */
    return ack;
}

/* 上电初始化(只开机调用一次): 发上电0x01 -> 等5ms -> 复位0x07 -> 等5ms
   探测不到就置错误标志返回, 之后由状态机在 RETRY/IDLE 里自动重试 */
void BH1750_Init(void)
{
    bh_present = 0;
    bh_error = 0;
    if(BH1750_Cmd(0x01) != 0) { bh_error = 1; return; }  /* 上电命令没应答 */
    bh_present = 1;                 /* 收到ACK => 器件确实在 */
    delay_ms(5);
    if(BH1750_Cmd(0x07) != 0) { bh_error = 1; return; }  /* 复位 */
    delay_ms(5);
}

/* 读出2字节测量结果并换算成lx存进 cur_lux; 返回 0=成功, 1=失败
 说明: EA=0 保护"重复起始+读2字节"的完整时序不让中断打断 */
unsigned char BH1750_ReadRaw(void)
{
    unsigned char h, l;
    unsigned long raw;
    bit ea;
    ea = EA; EA = 0;
    I2C_Select(1);
    I2C_Start();
    if(I2C_SendByte(BH_R) != 0)        /* 发读地址0x47, 没ACK说明读失败 */
    {
        I2C_Stop();
        EA = ea;
        return 1;
    }
    h = I2C_RecvByte(1);               /* 高8位, 回ACK表示"还要继续读" */
    l = I2C_RecvByte(0);               /* 低8位, 回NACK表示"读完了" */
    I2C_Stop();
    EA = ea;
    raw = ((unsigned int)h << 8) | l;  /* 高8位左移8位 + 低8位 = 16位原始值 */
    cur_lux = (unsigned int)((raw * 10UL + 6UL) / 12UL);   /* 除以1.2并四舍五入 */
    return 0;
}

/* 光照状态机: 由主循环每5ms(f5旗子)调用一次, 每次只走一小步就返回, 绝不阻塞
 【每个状态在等什么】
   IDLE      : 立刻发0x01, 成功->去WAIT_PWR; 失败->记NO SENSOR, 去RETRY
   WAIT_PWR  : 等1个5ms节拍(5ms到了) -> 发0x20开始转换 -> 去WAIT_CONV
   WAIT_CONV : 等40个5ms节拍(200ms到了) -> 读结果 -> 回到IDLE
   RETRY     : 等100个5ms节拍(500ms到了) -> 回IDLE重新开始
 【为什么200ms】手册写高分辨率转换典型120ms、最大180ms, 留余量取200ms。 */
void BH1750_Task(void)
{
    switch(bh_state)
    {
    case BH_IDLE:
        if(BH1750_Cmd(0x01) != 0)      /* 上电命令失败: 传感器没接/接触不良 */
        {
            bh_present = 0; bh_error = 1;          /* 屏幕显示 NO SENSOR */
            lux_valid = 0;                         /* 光照数据作废, 不许再凭旧值开灯 */
            bh_state = BH_RETRY; bh_tick = 0;      /* 500ms后再试 */
        }
        else
        {
            bh_present = 1; bh_error = 0;
            bh_state = BH_WAIT_PWR; bh_tick = 0;   /* 去等5ms */
        }
        break;

    case BH_WAIT_PWR:
        if(++bh_tick >= 1)             /* 过了1个5ms节拍 = 5ms已到 */
        {
            if(BH1750_Cmd(0x20) != 0)  /* 发单次高分辨率测量命令 */
            {
                bh_error = 1; lux_valid = 0;       /* 出错: 旧光照值作废 */
                bh_state = BH_RETRY; bh_tick = 0;
            }
            else
            {
                bh_state = BH_WAIT_CONV; bh_tick = 0;   /* 去等转换完成 */
            }
        }
        break;

    case BH_WAIT_CONV:
        if(++bh_tick >= 40)            /* 40个5ms = 200ms转换时间到 */
        {
            if(BH1750_ReadRaw() != 0)  /* 读结果失败 */
            {
                bh_error = 1; lux_valid = 0;       /* 出错: 旧光照值作废 */
                bh_state = BH_RETRY; bh_tick = 0;
            }
            else
            {
                bh_error = 0; lux_valid = 1;        /* 拿到有效光照, 允许声控判断 */
                bh_state = BH_IDLE; bh_tick = 0;    /* 马上开始下一轮 */
            }
        }
        break;

    case BH_RETRY:
        if(++bh_tick >= 100)           /* 100个5ms = 500ms后重试 */
        {
            bh_state = BH_IDLE; bh_tick = 0;
        }
        break;

    default:                           /* 异常状态兜底: 回到IDLE */
        bh_state = BH_IDLE; bh_tick = 0;
        break;
    }
}


/*============================================================================
 十、DS3231 实时时钟 (bus2: SCL=P2.2 SDA=P2.3)
 【模块是什么】自带晶振+纽扣电池的走时芯片, 掉电也继续计时。
 【数据格式】寄存器里是 BCD 码: 高4位=十位, 低4位=个位, 如 0x18 表示18,
             所以读出来要 Bcd2Dec 转普通数, 写进去要 Dec2Bcd 转BCD码。
 【寄存器地址】0x00秒 0x01分 0x02时 0x04日 0x05月 0x06年 0x0E控制 0x0F状态
 【0x02时寄存器】bit6=1 表示12小时制, =0 表示24小时制; 读时两种都兼容。
 【0x0F状态寄存器】bit7=OSF: 为1表示"曾经彻底掉电, 时间不可信", 需要重设时间并清OSF。
 【器件地址】写 0xD0, 读 0xD1 (7位地址0x68 左移1位加读写位)
 【读寄存器的套路】先"写"一个寄存器地址(告诉它从哪读), 再重复起始+读地址, 然后收字节。
============================================================================*/
#define DS_W 0xD0
#define DS_R 0xD1

/* 十进制 -> BCD: 如 18 -> 0x18 (十位放高4位, 个位放低4位) */
unsigned char Dec2Bcd(unsigned char d) { return (d / 10 << 4) | (d % 10); }
/* BCD -> 十进制: 如 0x18 -> 18 */
unsigned char Bcd2Dec(unsigned char b) { return (b >> 4) * 10 + (b & 0x0F); }

/* 写单个寄存器: a=寄存器地址, d=要写的值 */
void DS_WReg(unsigned char a, unsigned char d)
{
    bit ea;
    ea = EA; EA = 0;
    I2C_Select(2);
    I2C_Start(); I2C_SendByte(DS_W); I2C_SendByte(a); I2C_SendByte(d); I2C_Stop();
    EA = ea;
}

/* 读单个寄存器: 先写寄存器地址 -> 重复起始 -> 发读地址 -> 收1字节(回NACK) -> 停止
   注意: 只有 RTC_WRITE_ON_BOOT=0 时 DS3231_Init 才会调用它;
   默认 RTC_WRITE_ON_BOOT=1 用不到, 所以用 #if 包起来不参与编译,
   否则 Keil 链接时会报 "UNCALLED SEGMENT"(L16) 未调用函数警告。 */
#if (RTC_WRITE_ON_BOOT == 0)
unsigned char DS_RReg(unsigned char a)
{
    unsigned char d;
    bit ea;
    ea = EA; EA = 0;
    I2C_Select(2);
    I2C_Start(); I2C_SendByte(DS_W); I2C_SendByte(a);   /* 先写: 指定要读哪个寄存器 */
    I2C_Start(); I2C_SendByte(DS_R);                    /* 重复起始(不发STOP), 转为读 */
    d = I2C_RecvByte(0);                                /* 只收1字节, 回NACK结束 */
    I2C_Stop();
    EA = ea;
    return d;
}
#endif

/* 一次连读 秒/分/时(寄存器0x00起的3个字节), 直接把结果写进传入的变量
 【为什么这么读】旧版分3次事务各读1个寄存器:
   (1) 3次I2C比1次慢约3倍;
   (2) 三次读数不是同一时刻的, 万一读完"秒"刚好进位, 会读出"59秒+下一分"的错位。
   现在一次事务连续读3字节, 三个数是同一时刻的快照, 又快又准。
 返回: 0=成功, 1=失败(失败时外面保留旧时间不变) */
unsigned char DS3231_ReadTime(unsigned char *h, unsigned char *m, unsigned char *s)
{
    unsigned char r_sec, r_min, r_hour, hour12, pm;
    bit ea;
    ea = EA; EA = 0;
    I2C_Select(2);
    I2C_Start();
    if(I2C_SendByte(DS_W) != 0) { I2C_Stop(); EA = ea; return 1; }  /* 写地址无应答 */
    I2C_SendByte(0x00);                 /* 指定从寄存器0x00(秒)开始 */
    I2C_Start();                        /* 重复起始, 不释放总线 */
    if(I2C_SendByte(DS_R) != 0) { I2C_Stop(); EA = ea; return 1; }  /* 读地址无应答 */
    r_sec  = I2C_RecvByte(1);           /* 第1字节: 秒, 回ACK: 还要下一个 */
    r_min  = I2C_RecvByte(1);           /* 第2字节: 分, 回ACK: 还要下一个 */
    r_hour = I2C_RecvByte(0);           /* 第3字节: 时, 回NACK: 到此结束 */
    I2C_Stop();
    EA = ea;

    *s = Bcd2Dec(r_sec & 0x7F);         /* 秒: bit7是保留位, 屏蔽掉后转十进制 */
    *m = Bcd2Dec(r_min & 0x7F);         /* 分: bit7保留位屏蔽 */
    if(r_hour & 0x40)                   /* bit6=1 -> 芯片处于12小时制, 要换算成24小时 */
    {
        pm = r_hour & 0x20;             /* bit5=1 表示下午(PM) */
        hour12 = Bcd2Dec(r_hour & 0x1F);/* 1..12的小时数 */
        if(hour12 == 12) hour12 = 0;    /* 12点先按0点算, 避免 12+12=24 */
        if(pm) hour12 += 12;            /* 下午再+12 */
        *h = hour12;
    }
    else
    {
        *h = Bcd2Dec(r_hour & 0x3F);    /* 24小时制: 取低6位直接转 */
    }
    return 0;
}

/* 把默认时间 2026-12-18 09:40:00 写进 DS3231 并清OSF的公共小函数
   写入顺序: 先时、再分、最后写秒 -> 写秒的一瞬间秒数正好从00开始起走 */
void DS3231_WriteDefault(void)
{
    DS_WReg(0x02, Dec2Bcd(RTC_HOUR));  /* 时=09, bit6=0 => 24小时制 */
    DS_WReg(0x01, Dec2Bcd(RTC_MIN));   /* 分=40 */
    DS_WReg(0x00, Dec2Bcd(RTC_SEC));   /* 秒=00 */
    DS_WReg(0x04, Dec2Bcd(18));        /* 日=18 */
    DS_WReg(0x05, Dec2Bcd(12));        /* 月=12 */
    DS_WReg(0x06, Dec2Bcd(26));        /* 年=26 */
    DS_WReg(0x0E, 0x00);               /* 控制寄存器: 回正常走时 */
    DS_WReg(0x0F, 0x00);               /* 清OSF掉电标志: 标记时间有效 */
}

/* 初始化:
   RTC_WRITE_ON_BOOT=1(默认): 每次上电都写回 09:40:00, 写完由芯片自己按真实时间走;
   RTC_WRITE_ON_BOOT=0: 只在芯片曾经完全掉电(OSF=1)时才写默认时间。
   说明: 先写时、分, 最后写秒 -> 写秒的一瞬间秒数才从00开始走,
         所以写完再接着写日/月/年(时间很短)不影响走时精度。 */
void DS3231_Init(void)
{
#if RTC_WRITE_ON_BOOT
    DS3231_WriteDefault();             /* 每次上电强制设为 09:40:00 */
#else
    if(DS_RReg(0x0F) & 0x80)           /* 读状态寄存器, bit7(OSF)=1 说明掉过电? */
    {
        DS3231_WriteDefault();
    }
#endif
}


/*============================================================================
 十一、定时器0中断 T0_ISR —— 整个程序的"心跳", 每1ms自动进来一次
 【怎么运作】硬件每1ms把计数器加满溢出, CPU立刻跳到这里执行, 执行完自动返回。
   方式1不会自动重装初值, 所以进来第一件事就是手动写回 TH0/TL0。
   static 局部变量: 只在第一次初始化, 以后每次进来都记得上次的值
                    (相当于只属于这个函数的"私有全局变量")。
 【中断里只做4件小事(极快, 几十us就返回)】
   (1) 声音采集 + 消抖判定 -> 置 sound_flag
   (2) 每5ms置一次 f5 -> 通知主循环推进一步光照状态机
   (3) 数节拍, 到点置 f20(20ms) / f200(200ms) / sec_flag(1秒)
   (4) 若主循环置了 cnt_reset(刚开灯/续时): 清 ms 和 sec_flag,
       让1秒节拍从此刻重新数满10个整秒(保证延时是整10秒)
   绝不在中断里读传感器、刷屏, 否则会把主循环和别的中断都拖卡。 */
/*============================================================================*/
void T0_ISR(void) interrupt 1
{
    static unsigned char smp = 0;      /* 5ms分频: 每5次1ms中断 = 5ms */
    static unsigned char low = 0;      /* 连续采到"有声(低)"的次数 */
    static unsigned char lock = 0;     /* 本轮声音事件已触发过, 锁住防重复触发 */
    static unsigned char hi_cnt = 0;   /* 解除锁之前连续采到"安静(高)"的次数 */
    static unsigned int  ms = 0;       /* 1ms累加计数, 满1000就是1秒 */
    static unsigned char c20 = 0, c200 = 0;   /* 20ms / 200ms 分频计数(不超过200, 用8位够) */

    TH0 = T0_1MS_H; TL0 = T0_1MS_L;   /* 重装1ms初值, 开始下一轮计时 */

    ms++;                              /* 1ms计数加1 */
    if(cnt_reset)                      /* 主循环刚开灯/续时: 1秒节拍对齐到此刻重数 */
    {
        cnt_reset = 0;                 /* 清旗子 */
        ms = 0;                        /* 1ms累加清零, 下一整秒从此刻开始 */
        sec_flag = 0;                  /* 丢掉旧的秒到旗子, 防止立刻误减1 */
    }
    if(++smp >= 5)                     /* 每5ms进来一次这个分支 */
    {
        smp = 0;
        f5 = 1;                        /* 给主循环的5ms节拍旗子(光照状态机用) */

        /* ---- 声音识别(软件消抖) ----
           每5ms只看一眼声音引脚 SOUND_DO:
           走线1(有声=低): 连续3次低(3x5ms=15ms)才算一次"有效拍手",
                          只抖一两下的毛刺会被滤掉(要求里的防误触发)。
                          触发后 lock=1锁住: 即使声音一直低着, 也只算触发一次。
           走线2(安静=高): 连续2次高(2x5ms=10ms)才解除 lock,
                          并且把连续低计数清零; 只松1次就解锁容易被边沿抖动骗到。 */
        if(SOUND_DO == 0)              /* 有声音 = 低电平 */
        {
            hi_cnt = 0;                /* 一旦见低, 安静计数清零 */
            if(low < 3) low++;         /* 连续低次数最多记到3 */
            if(low == 3 && !lock) { sound_flag = 1; lock = 1; }   /* 凑满15ms且未锁: 触发! */
        }
        else                           /* 安静 = 高电平 */
        {
            low = 0;                   /* 低计数清零 */
            if(lock) { if(++hi_cnt >= 2) { lock = 0; hi_cnt = 0; } }  /* 连续安静10ms才解锁 */
        }
    }
    if(ms >= 1000) { ms = 0; sec_flag = 1; }              /* 1秒到: 通知主循环倒计时减1 */
    if(++c20  >= 20)  { c20  = 0; f20  = 1; }             /* 20ms到: 通知主循环做控制判断 */
    if(++c200 >= 200) { c200 = 0; f200 = 1; }             /* 200ms到: 通知主循环读时钟 */
}


/*============================================================================
 十二、工作时段判断 InWindow —— "现在允许不允许灯工作?"
 【思路】把"时:分"统一换算成"一天的第几分钟"(时x60+分), 再比较大小。
   参与比较的四个数: 当前时间 cur_h:cur_m, 启动时间 on_h:on_m, 关闭时间 off_h:off_m。
   (on/off 不再用固定宏, 而是变量, 所以按键改完立刻按新时段判断)
   默认 18:00~6:00: 起点>终点, 属于跨午夜, 拆成两段:
       晚上 now>=18:00 || 凌晨 now<6:00  => 在时段内
   通式: 起<=止(同一天内) 用 起<=now<止; 起>止(跨午夜) 用 now>=起 || now<止。
   举例: 按键设成 启动09:45 / 关闭09:50 -> 起<止, 只在 09:45:00~09:49:59 内返回1。
============================================================================*/
bit InWindow(void)
{
    unsigned int now = cur_h * 60 + cur_m;     /* 当前是今天第几分钟 */
    unsigned int st  = on_h * 60 + on_m;       /* 启动分钟(变量, 按键可改) */
    unsigned int en  = off_h * 60 + off_m;     /* 关闭分钟(变量, 按键可改) */
    if(st <= en) return (now >= st && now < en);   /* 不跨午夜: 普通区间 */
    return (now >= st || now < en);                /* 跨午夜: 晚上一段 || 凌晨一段 */
}


/*============================================================================
 十三、控制决策 Control_Task —— 全程序的"大脑"
 调用: 主循环每20ms一次(上电时先立刻跑一次)。
 输出: 改 LAMP 引脚电平, 以及 lamp_on(灯状态) 和 remain(倒计时秒数);
       开灯/续时时同时置 cnt_reset=1(让T0中断把1秒节拍对齐到此刻, 保证整10秒)。

 【四个判断条件, 按优先级从高到低排】
   条件A 强制关灯(最高优先):
      - 不在工作时段(不在 on_h:on_m ~ off_h:off_m 内); 或
      - 灯现在灭着, 且 "光照不达标"(lux_valid=0 未知/出错, 或 cur_lux>=50); 或
      - 正在按键设置工作时段(set_mode=1)
     满足就: 关灯, 倒计时清0, 并把残留的 sound_flag 丢弃
     (丢弃的原因: 环境亮/白天时拍手不能被"存起来", 否则一进夜里灯会凭空亮)。
   条件B 有拍手(sound_flag=1)且上面没被强制关:
      -> 开灯; 倒计时重新设为10秒, 同时置 cnt_reset=1 让1秒节拍从这一刻重新数
         (灯本来亮着再拍手 = 重新计满10秒, 满足要求4)。
   条件C 灯亮着 且 倒计时 remain 减到0:
      -> 关灯。
   三个条件都不满足 -> 什么也不做, 保持现状。

 【重点: 为什么灯亮着就不再判断光照?(v13改动的核心)】
   板载灯D3和BH1750在同一块板上, 距离很近。灯一亮, 传感器测到的读数立刻被
   灯光抬到50lx以上。如果灯亮时还按 "cur_lux>=50 就关灯" 来判, 下一次采样
   (约0.2~0.5秒后)就会把灯自己灭掉, 10秒延迟就白做了。
   所以现在: 光照只在"灯灭着、要不要允许开灯"时用来把关;
             灯亮着时只认"时段到点"和"10秒倒计时"。
   如果确实想要"环境强光提前关灯", 把上面 FORCE_OFF_LUX 改成>0(如1000)即可。
   说明: 正因为灯亮时不看光照, 灯亮期间拍手依然能重置倒计时(条件B), 这符合
         要求4; 如果环境光照本身没变, 灯灭后 clap 仍被光照条件把关。
============================================================================*/
void Control_Task(void)
{
    unsigned char force_off;           /* 1=本周期必须关灯 */

    force_off = 0;                     /* 默认不强关 */
    if(!InWindow()) force_off = 1;     /* 情况1: 不在工作时段(on_h:on_m ~ off_h:off_m) */
    if(!lamp_on && !(lux_valid && cur_lux < LUX_DARK_TH))
        force_off = 1;                 /* 情况2: 灯灭着且光照不达标(未知/出错/偏亮) */
    if(set_mode) force_off = 1;        /* 情况3: 正在用按键设置工作时段, 强制关灯并忽略拍手 */

#if (FORCE_OFF_LUX > 0)
    if(lamp_on && lux_valid && cur_lux >= FORCE_OFF_LUX) force_off = 1;  /* 可选的强光提前关灯 */
#endif

    if(force_off)                      /* 条件A: 强制关灯 */
    {
        sound_flag = 0;                /* 丢掉残留的拍手标志, 防止"攒着"到夜里误触发 */
        LAMP = LAMP_OFF; lamp_on = 0; remain = 0;
    }
    else if(sound_flag)                /* 条件B: 有拍手 -> 开灯/续时 */
    {
        sound_flag = 0;                /* 拍手标志用掉清零 */
        LAMP = LAMP_ON; lamp_on = 1; remain = LAMP_DELAY_S;  /* 灯亮 + 倒计时重置10秒 */
        cnt_reset = 1;                 /* 通知T0中断: 1秒节拍从此刻重新数(保证整10秒) */
    }
    else if(lamp_on && remain == 0)    /* 条件C: 倒计时走完 -> 关灯 */
    {
        LAMP = LAMP_OFF; lamp_on = 0;
    }
}


/*============================================================================
 十四、显示部分(按需刷新)
 【旧版问题】每250ms把整屏4行(约600字节)全部重发一遍:
   ① I2C很慢, 白花时间; ② 内容没变也重画, 容易闪。
 【新版思路】"记住上次画了什么"——每个动态区域配一个 shown_xxx 变量:
   - 要让"第1行时间"重画, 先看秒数 cur_s 和上次画的 shown_s 一样不一样;
     不一样才重画, 画完把 shown_s 更新成现在的秒数。
   - 其他行同理: 光照一行看 状态/数值/明暗; 灯一行看 亮灭/倒计时; 底行看 时段。
   - 变量初值故意设成正常情况永远达不到的数(0xFF / 0xFFFF), 保证开机第一次
     调用时全部必画一遍。
   - 固定不变的文字(如"TIME " "LUX:")用 Display_DrawStatic 开机只画一次。
   主循环每圈都调用 Display_Refresh(), 数据没变时只做几次比较(几微秒),
   一变(比如拍手亮灯)基本立刻显示, 不用等250ms的固定节拍。
============================================================================*/
static unsigned char shown_s = 0xFF;      /* 上次画的秒 */
static unsigned char shown_st = 0xFF;     /* 上次画的光照显示状态(0/1/3/2) */
static unsigned char shown_dark = 0xFF;   /* 上次画的是DARK还是BRT */
static unsigned int  shown_lux = 0xFFFF;  /* 上次画的光照数值 */
static unsigned char shown_on = 0xFF;     /* 上次画的灯亮灭 */
static unsigned char shown_remain = 0xFF; /* 上次画的倒计时 */
static unsigned char shown_win = 0xFF;    /* 上次画的WORK/STOP */

/* 把当前生效的工作时段画到第4行左边: 格式 "HH:MM-HH:MM " 共12个字符(列0~11)
   例: on=18:00 off=6:00 -> "18:00-06:00 "。
   不用 sprintf(51上太占空间), 手动把每一位数字转成字符拼进 buf。
   按键保存新时段后也会调用它, 让底行立即显示新时段。 */
void Display_DrawWindowText(void)
{
    char buf[14];
    unsigned char p = 0;
    buf[p++] = (char)('0' + on_h / 10);    /* 启动 时十位 */
    buf[p++] = (char)('0' + on_h % 10);    /* 启动 时个位 */
    buf[p++] = ':';
    buf[p++] = (char)('0' + on_m / 10);    /* 启动 分十位 */
    buf[p++] = (char)('0' + on_m % 10);    /* 启动 分个位 */
    buf[p++] = '-';
    buf[p++] = (char)('0' + off_h / 10);   /* 关闭 时十位 */
    buf[p++] = (char)('0' + off_h % 10);   /* 关闭 时个位 */
    buf[p++] = ':';
    buf[p++] = (char)('0' + off_m / 10);   /* 关闭 分十位 */
    buf[p++] = (char)('0' + off_m % 10);   /* 关闭 分个位 */
    buf[p++] = ' ';                        /* 末尾留一格空格, 和第4行右边隔开 */
    buf[p] = 0;                            /* 字符串结束标志 */
    OLED_ShowString(0, 6, buf);
}

/* 固定文字, 上电画一次就够了 */
void Display_DrawStatic(void)
{
    OLED_ShowString(0, 0, "TIME ");        /* 第1行前缀, 列0~4 */
    OLED_ShowString(0, 2, "LUX:");         /* 第2行前缀, 列0~3 */
    OLED_ShowString(0, 4, "LAMP:");        /* 第3行前缀, 列0~4 */
    Display_DrawWindowText();              /* 第4行左边时段 "HH:MM-HH:MM ", 列0~11 */
}

void Display_Refresh(void)
{
    unsigned char st, dark, win;

    /* ---------- 第1行: 时间 "TIME 18:00:00" ----------
       秒一变, 就把时:分:秒整行重画(分/时变化肯定伴随秒变化, 所以不用单独判断) */
    if(cur_s != shown_s)
    {
        shown_s = cur_s;                              /* 记住已画的秒 */
        OLED_ShowNum(5 * 8, 0, cur_h, 2);             /* 时, 第5~6列(x=字符号x8像素) */
        OLED_ShowString(7 * 8, 0, ":");               /* 冒号, 第7列 */
        OLED_ShowNum(8 * 8, 0, cur_m, 2);             /* 分, 第8~9列 */
        OLED_ShowString(10 * 8, 0, ":");              /* 冒号, 第10列 */
        OLED_ShowNum(11 * 8, 0, cur_s, 2);            /* 秒, 第11~12列 */
    }

    /* ---------- 第2行: 光照 "LUX: 00000 DARK" ----------
       先判断当前要显示哪一类:
       st=0: 没探测到传感器 -> "NO SENSOR"
       st=1: 通信出错       -> "I2C ERR"
       st=3: 上电还没读完第一轮 -> "WAIT"
       st=2: 正常           -> 5位数字 + 空格 + DARK/BRT */
    if(!bh_present)        st = 0;
    else if(bh_error)      st = 1;
    else if(!lux_valid)    st = 3;
    else                   st = 2;
    dark = (cur_lux < LUX_DARK_TH) ? 1 : 0;           /* 1=暗(DARK), 0=够亮(BRT) */

    if(st != shown_st)                  /* 显示状态变了: 整块区域重写 */
    {
        shown_st = st;
        /* 第4~15列共12个字符=96像素, 一次写满, 把上次残留的内容全部盖掉。
           例如 "NO SENSOR " 是10个字符(列4~13), 再补2个空格(列14~15)。 */
        if(st == 0)      { OLED_ShowString(4 * 8, 2, "NO SENSOR ");  OLED_ShowString(14 * 8, 2, "  "); }
        else if(st == 1) { OLED_ShowString(4 * 8, 2, "I2C ERR   ");  OLED_ShowString(14 * 8, 2, "  "); }
        else if(st == 3) { OLED_ShowString(4 * 8, 2, "WAIT      ");  OLED_ShowString(14 * 8, 2, "  "); }
        else
        {
            OLED_ShowNum(4 * 8, 2, cur_lux, 5);       /* 光照数值5位, 列4~8 */
            OLED_ShowString(9 * 8, 2, " ");           /* 第9列空格隔开 */
            OLED_ShowString(10 * 8, 2, dark ? "DARK" : "BRT ");  /* 列10~13, 都是4字符 */
        }
        shown_lux = cur_lux; shown_dark = dark;       /* 记住了 */
    }
    else if(st == 2 && (cur_lux != shown_lux || dark != shown_dark))
    {
        /* 正常状态, 数值变了 或 明暗结论变了: 只重画数值和明暗, 不动别的 */
        shown_lux = cur_lux; shown_dark = dark;
        OLED_ShowNum(4 * 8, 2, cur_lux, 5);
        OLED_ShowString(9 * 8, 2, " ");
        OLED_ShowString(10 * 8, 2, dark ? "DARK" : "BRT ");
    }

    /* ---------- 第3行: 灯和倒计时 "LAMP:ON  T:10" / "LAMP:OFF" ----------
       亮灭变了 或 倒计时数字变了 才重画 */
    if(lamp_on != shown_on || (lamp_on && remain != shown_remain))
    {
        shown_on = lamp_on; shown_remain = remain;
        if(lamp_on)
        {
            OLED_ShowString(5 * 8, 4, "ON ");         /* 列5~7 */
            OLED_ShowString(8 * 8, 4, "T:");          /* 列8~9 */
            OLED_ShowNum(10 * 8, 4, remain, 2);       /* 列10~11, 剩余秒数 */
        }
        else
        {
            OLED_ShowString(5 * 8, 4, "OFF");         /* 列5~7 */
            OLED_ShowString(8 * 8, 4, "    ");        /* 列8~11写4个空格, 清掉旧倒计时 */
        }
    }

    /* ---------- 第4行右边: 当前是否在工作时段 "WORK/STOP" (列12~15) ----------
       左边时段文字由 Display_DrawWindowText 画(列0~11), 这里只负责右边4个字符 */
    win = InWindow() ? 1 : 0;
    if(win != shown_win)
    {
        shown_win = win;
        OLED_ShowString(12 * 8, 6, win ? "WORK" : "STOP");  /* 列12~15 */
    }
}


/*============================================================================
 十五、板载按键 K1 设置"工作时段"(启动时间 / 关闭时间)
 【为什么调的是工作时间而不是实时时间】
   题目要求(7): 定时启动、设置启动和关闭时间, 到时启动和关闭。
   所以按键改的是"允许工作的时段"(启动 on_h:on_m, 关闭 off_h:off_m),
   实时时钟(DS3231)不动, 它只负责报"现在几点";
   程序拿 cur_h:cur_m 和 on/off 比较(InWindow)得出 WORK 还是 STOP。
 【单按键怎么调 4 个数字: "长按换项, 短按+1, 最后长按保存"】
   set_mode : 0=正常模式  1=设置模式
   set_field: 设置中正在调第几项:
       0 = 启动"时" -> 1 = 启动"分" -> 2 = 关闭"时" -> 3 = 关闭"分"
   操作流程:
     正常画面 长按2秒 -> 进入设置, 从第0项(启动时)开始
     短按             -> 当前项 +1 (时 0~23, 分 0~59, 到顶回0循环)
     长按2秒          -> 跳到下一项 (0->1->2->3)
     在第3项(关闭分)再长按2秒 -> 一次性把四项写回 on_h/on_m/off_h/off_m, 退出
   【设置画面长什么样】
     第1行(page0): "ON 18:00"   启动时间, 正在调的那一位数字闪烁
     第2行(page2): "OFF 06:00"  关闭时间, 正在调的那一位数字闪烁
     第3行(page4): "SET TIME"   提示正处于设置状态(进入时画好, 退出时恢复"LAMP:")
     闪烁节奏: key_blink 每20ms加1, 取第5位(32)判断: 0=亮的半拍, 1=灭的半拍;
              正在调的那一位在"灭的半拍"里显示成两个空格 -> 看起来一闪一闪。
   【设置期间的安全】set_mode=1 时 Control_Task 强制关灯并丢弃拍手, 不会乱亮。
   【保存之后】只改内存里的 on/off 变量, 立刻按新时段判断;
              底行时段文字立即重画(Display_DrawWindowText), WORK/STOP 随之更新。
============================================================================*/
static unsigned char set_disp_field = 0xFF;  /* 上次画时正在调第几项 */
static unsigned char set_disp_vis   = 0xFF;  /* 上次画时编辑位亮(1)/灭(0) */
static unsigned char set_disp_onh   = 0xFF;  /* 上次画的启动时 */
static unsigned char set_disp_onm   = 0xFF;  /* 上次画的启动分 */
static unsigned char set_disp_offh  = 0xFF;  /* 上次画的关闭时 */
static unsigned char set_disp_offm  = 0xFF;  /* 上次画的关闭分 */
static unsigned int  key_blink      = 0;     /* 每20ms加1, 控制闪烁节奏 */

/* 短按事件: 当前正在调的那一项 +1 (到顶回0循环) */
void Key_Short(void)
{
    if(set_mode != 1) return;          /* 正常模式下短按没有作用 */
    switch(set_field)
    {
    case 0: if(++set_on_h  >= 24) set_on_h  = 0; break;   /* 启动 时: 23后回0 */
    case 1: if(++set_on_m  >= 60) set_on_m  = 0; break;   /* 启动 分: 59后回0 */
    case 2: if(++set_off_h >= 24) set_off_h = 0; break;   /* 关闭 时: 23后回0 */
    case 3: if(++set_off_m >= 60) set_off_m = 0; break;   /* 关闭 分: 59后回0 */
    default: break;
    }
    key_blink = 0;                     /* 闪一下重置, 让刚改的数字立刻显示出来 */
}

/* 长按(满2秒)事件: 进入设置 / 跳到下一项 / 保存退出 */
void Key_Long(void)
{
    if(set_mode == 0)                  /* ① 正常 -> 进入设置, 从第0项"启动时"开始调 */
    {
        set_mode = 1;
        set_field = 0;
        set_on_h  = on_h;              /* 拷贝当前生效时段当起点, 不用从0数 */
        set_on_m  = on_m;
        set_off_h = off_h;
        set_off_m = off_m;
        key_blink = 0;
        /* 第3行改成设置提示 "SET TIME", 并把右边的倒计时区清成空格 */
        OLED_ShowString(0, 4, "SET TIME");      /* 列0~7 */
        OLED_ShowString(8 * 8, 4, "    ");      /* 列8~11 */
        set_disp_field = 0xFF;         /* 让设置画面下一圈强制重画 */
    }
    else if(set_field < 3)             /* ② 还没到最后一项 -> 跳到下一项 */
    {
        set_field++;
        key_blink = 0;                 /* 新的一项从"亮"开始闪 */
    }
    else                               /* ③ 在最后一项(关闭分)长按 -> 保存并退出 */
    {
        on_h = set_on_h;   on_m = set_on_m;     /* 四项一次性写回生效变量 */
        off_h = set_off_h; off_m = set_off_m;
        set_mode = 0;
        set_field = 0;

        /* 恢复被设置画面改掉的固定文字, 并按新时段重画底行左边 */
        OLED_ShowString(0, 0, "TIME ");        /* 第1行前缀 */
        OLED_ShowString(0, 2, "LUX:");         /* 第2行前缀 */
        OLED_ShowString(0, 4, "LAMP:");        /* 第3行前缀 */
        Display_DrawWindowText();              /* 第4行左边 "HH:MM-HH:MM " */
        /* 把所有"上次画的值"设成非法值, 让正常画面下一圈全部重画一遍 */
        shown_s = 0xFF; shown_st = 0xFF; shown_dark = 0xFF;
        shown_lux = 0xFFFF; shown_on = 0xFF; shown_remain = 0xFF; shown_win = 0xFF;
    }
}

/* 按键扫描: 主循环每20ms(f20分支)调用一次
   作用: 消抖、计时, 在合适的时机调用 Key_Short() 或 Key_Long()
   (1) 消抖: 读到的电平必须连续2次(40ms)一样, 才确认按键状态真的变了
   (2) 计时: 确认按下后 hold 每20ms加1; 松手时还没满2秒 -> 一次"短按"
   (3) 长按: 按住满 KEY_LONG_TICKS(100次=2秒)立刻发一次"长按"并置 long_fired=1,
             这样稍后松手时不会再补发一次短按(否则一次长按会变成两件事) */
void Key_Task(void)
{
    static unsigned char stable = 0;     /* 消抖后的稳定状态: 0=松开 1=按下 */
    static unsigned char db_cnt = 0;     /* 电平变化连续计数(消抖用) */
    static unsigned char long_fired = 0; /* 本次按下是否已经触发过长按 */
    static unsigned int  hold = 0;       /* 本次按下已经持续了几个20ms */
    unsigned char raw;                   /* 本次读到的原始状态: 1=按下 */

    raw = (KEY1 == KEY_DOWN_LEVEL) ? 1 : 0;   /* 读引脚并换算成"是否按下" */

    if(raw != stable)                    /* 和稳定状态不同: 可能在抖动 */
    {
        if(++db_cnt >= 2)                /* 连续2次(40ms)都不同: 确认真的变了 */
        {
            db_cnt = 0;
            stable = raw;
            if(stable == 1)              /* 刚按下: 计时从0开始 */
            {
                hold = 0;
                long_fired = 0;
            }
            else                         /* 刚松开: 之前没发过长按 => 这是一次短按 */
            {
                if(!long_fired) Key_Short();
            }
        }
    }
    else
    {
        db_cnt = 0;                      /* 状态稳定, 抖动计数清零 */
    }

    if(stable == 1)                      /* 按住期间: 每20ms累计一次按住时间 */
    {
        if(hold < 60000) hold++;         /* 设上限防止一直按着溢出 */
        if(!long_fired && hold >= KEY_LONG_TICKS)   /* 满2秒: 触发长按(一次按下只发一次) */
        {
            long_fired = 1;
            Key_Long();
        }
    }

    key_blink++;                         /* 闪烁节拍加1(20ms一格) */
}

/* 设置模式画面刷新: 主循环在 set_mode!=0 时调用它, 代替正常的 Display_Refresh
   两行内容一次画全, 并用空格补齐到屏幕最右端, 把正常画面的字彻底盖掉:
     第1行(page0): "ON "  + 时(列3~4) + ":"(列5) + 分(列6~7) + 8个空格(列8~15)
     第2行(page2): "OFF " + 时(列4~5) + ":"(列6) + 分(列7~8) + 7个空格(列9~15)
   闪烁原理: key_blink 每20ms加1, 第5位(32)每32次(640ms)翻转:
             该位=0 -> vis=1 亮的半拍显示数字; =1 -> vis=0 灭的半拍显示两个空格 */
void Display_SetMode(void)
{
    unsigned char vis;                   /* 1=编辑位显示数字, 0=显示空格(灭) */
    vis = (key_blink & 32) ? 0 : 1;

    if(set_mode == 0) return;            /* 防御: 正常模式不该调到这里 */

    /* 画面内容都没变就不重画(同一个半拍里主循环会转很多圈) */
    if(vis == set_disp_vis && set_field == set_disp_field &&
       set_on_h == set_disp_onh && set_on_m == set_disp_onm &&
       set_off_h == set_disp_offh && set_off_m == set_disp_offm) return;
    set_disp_vis = vis; set_disp_field = set_field;
    set_disp_onh = set_on_h; set_disp_onm = set_on_m;
    set_disp_offh = set_off_h; set_disp_offm = set_off_m;

    /* ---- 第1行: 启动时间 "ON 18:00" ---- */
    OLED_ShowString(0, 0, "ON ");                      /* 列0~2 */
    if(set_field == 0 && !vis) OLED_ShowString(3 * 8, 0, "  ");      /* 灭的半拍留空 */
    else                       OLED_ShowNum(3 * 8, 0, set_on_h, 2);  /* 启动时 列3~4 */
    OLED_ShowString(5 * 8, 0, ":");                    /* 列5 */
    if(set_field == 1 && !vis) OLED_ShowString(6 * 8, 0, "  ");
    else                       OLED_ShowNum(6 * 8, 0, set_on_m, 2);  /* 启动分 列6~7 */
    OLED_ShowString(8 * 8, 0, "        ");             /* 列8~15: 8个空格补齐 */

    /* ---- 第2行: 关闭时间 "OFF 06:00" ---- */
    OLED_ShowString(0, 2, "OFF ");                     /* 列0~3 */
    if(set_field == 2 && !vis) OLED_ShowString(4 * 8, 2, "  ");
    else                       OLED_ShowNum(4 * 8, 2, set_off_h, 2); /* 关闭时 列4~5 */
    OLED_ShowString(6 * 8, 2, ":");                    /* 列6 */
    if(set_field == 3 && !vis) OLED_ShowString(7 * 8, 2, "  ");
    else                       OLED_ShowNum(7 * 8, 2, set_off_m, 2); /* 关闭分 列7~8 */
    OLED_ShowString(9 * 8, 2, "       ");              /* 列9~15: 7个空格补齐 */
}


/*============================================================================
 十六、主函数 main
 【初始化顺序(为什么这么排)】
   1) 先关灯、灭无关灯 —— 上电先保证安全状态
   2) I2C_Init  —— 三路总线先释放成空闲
   3) OLED_Init + 画固定文字 —— 屏幕最先弄好, 没反应最容易发现
   4) BH1750_Init 探测并复位光照模块; DS3231_Init 把实时时间设为 09:40:00
   5) 配置并启动定时器0中断:
        TMOD=(TMOD&0xF0)|0x01 只改低4位(定时器0)=方式1(16位), 高4位(定时器1)不动
        ET0=1 允许T0中断; TR0=1 开始计数; EA=1 打开总中断(三者缺一不可)
   6) 预先置 f200=1, f20=1: 让主循环第一圈就立刻读时间、立刻做控制判断
   7) 进 while(1) 主循环, 永不退出
   说明: 每次复位/重新上电都会重新写 09:40:00 并把工作时段恢复默认 18:00~06:00
         (工作时段只存在内存里, 想在掉电后保留需要另加EEPROM存储)

 【主循环一圈干的事(从上到下, 都是"看旗子干活")】
   f5    -> BH1750_Task(): 光照状态机前进一步(每5ms一步)
   f200  -> DS3231_ReadTime(): 读一次时间(每200ms)
   sec   -> 灯倒计时 remain 减1(每秒; 刚开灯/续时对齐节拍的那一拍由 cnt_reset 跳过)
   f20   -> Control_Task(): 决定开灯/关灯/续10秒(每20ms); 同时 Key_Task() 扫描按键
   每圈  -> set_mode!=0 时 Display_SetMode()(设置画面闪烁), 否则 Display_Refresh()
            (正常画面有变化才重画)
============================================================================*/
void main(void)
{
    LAMP = LAMP_OFF;          /* 上电第一件事: 关灯, 防误亮 */
    LED_D1 = 1; LED_D2 = 1;   /* 板载另两个灯不用, 写1强制熄灭 */
    I2C_Init();               /* 三路I2C总线释放为空闲高电平 */
    OLED_Init();              /* 屏幕上电初始化+清屏 */
    Display_DrawStatic();     /* 固定文字只画这一次 */
    BH1750_Init();            /* 光照模块探测+复位 */
    DS3231_Init();            /* 时钟模块: 上电把实时时间设为 09:40:00 */

    TMOD = (TMOD & 0xF0) | 0x01;   /* 定时器0设方式1(16位), 不影响定时器1 */
    TH0 = T0_1MS_H; TL0 = T0_1MS_L;/* 装1ms初值 */
    ET0 = 1; TR0 = 1; EA = 1;      /* 允许T0中断 / 让T0跑 / 开总中断 */

    f200 = 1;   /* 上电立刻读一次真实时间 */
    f20  = 1;   /* 上电立刻做一次控制判断, 确保初始灯状态正确 */

    while(1)    /* 主循环: 永不退出, 周而复始看旗子干活 */
    {
        if(f5)   { f5 = 0;   BH1750_Task(); }       /* 旗子置1 -> 清0 -> 推进一步光照测量 */
        if(f200) { f200 = 0; DS3231_ReadTime(&cur_h, &cur_m, &cur_s); }  /* 读时间 */
        /* 倒计时每秒减1; cnt_reset=1 表示刚开灯/续时正在重新对齐节拍, 本拍不减 */
        if(sec_flag) { sec_flag = 0; if(!cnt_reset && lamp_on && remain) remain--; }
        if(f20)  { f20 = 0;  Control_Task(); Key_Task(); }  /* 每20ms: 控制判断 + 扫描按键 */
        if(set_mode) Display_SetMode();             /* 设置工作时段中: 显示 ON/OFF 两行闪烁画面 */
        else         Display_Refresh();             /* 正常显示: 有变化才真正写屏 */
    }
}