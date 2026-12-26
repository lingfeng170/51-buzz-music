/* 神的随波逐流 | 全曲单声部，134 BPM，约 3 分 56 秒循环
 * JP2 的 5-6 脚（FM-EN 与 P36）短接，P3.6 经 Q1 驱动 LS1。
 * 低电平发声，高电平静音。P3.6 复用 /WR，播放时不访问片外数据存储器。
 * S1 默认低音短脉冲，S2 更低，S3 同 S1 音区但加宽脉冲。按键从头播放。
 * S4 与红外接收共用 P3.2，本程序不使用该按键。
 */
#include <REG52.H>
//蜂鸣器和按键引脚自定义即可
sbit KEY1 = P3^5;           /* S1 */
sbit KEY2 = P3^4;           /* S2 */
sbit KEY3 = P3^3;           /* S3 */
sbit BUZZER = P3^6;         /* JP2 FM-EN */

#define FOSC 11059200UL
#define TIMER_HZ (FOSC / 12UL)
/* 频率单位为 0.01 Hz。每个完整周期溢出一次，四舍五入到最近的计数值。 */
#define RELOAD(hz100) (65536UL - (TIMER_HZ * 100UL + (hz100)/2UL) / (hz100))
enum Pitch { REST, Ab4, Bb4, C5, Eb5, E5, F5, Gb5, G5, Ab5, Bb5, B5, C6, Db6, Eb6, PITCH_COUNT };
/* S1、S3 比原调低 5 个半音，S2 比原调低一个八度。
 * T2 负责音高，T1 控制每周期低电平的长度。 */
static unsigned int code pitch_reload[2][PITCH_COUNT] = {
    {0, RELOAD(31113UL), RELOAD(34923UL), RELOAD(39200UL), RELOAD(46616UL),
        RELOAD(49388UL), RELOAD(52325UL), RELOAD(55437UL), RELOAD(58733UL),
        RELOAD(62225UL), RELOAD(69846UL), RELOAD(73999UL), RELOAD(78399UL),
        RELOAD(83061UL), RELOAD(93233UL)},
    {0, RELOAD(20765UL), RELOAD(23308UL), RELOAD(26163UL), RELOAD(31113UL),
        RELOAD(32963UL), RELOAD(34923UL), RELOAD(36999UL), RELOAD(39200UL),
        RELOAD(41530UL), RELOAD(46616UL), RELOAD(49388UL), RELOAD(52325UL),
        RELOAD(55437UL), RELOAD(62225UL)}
};
/* 单位为机器周期，S3 使用双倍脉宽，低音区限制最大脉宽。 */
static unsigned char code peak_width[3][PITCH_COUNT] = {
    {0, 112, 112, 109, 92, 87, 82, 77, 73, 69, 61, 58, 54, 51, 46},
    {0, 192, 184, 164, 138, 130, 123, 116, 109, 103, 92, 87, 82, 77, 69},
    {0, 224, 224, 218, 184, 174, 164, 154, 146, 138, 122, 116, 108, 102, 92}
};
static unsigned char voice;
static volatile unsigned char width_reload;

/* 起音和时长均按 5 ms 计。乐谱保存在片内程序存储器中。 */
typedef struct {
    unsigned int start;
    unsigned char pitch;
    unsigned int length;
} Note;
#include "score.h"
#define SONG_SIZE (sizeof(song) / sizeof(song[0]))

/* T2 自动重装，每周期产生一个短脉冲。T1 方式 1 到时立即关断。
 * 两个中断均为高优先级，T0 的节拍更新不会拉长通电脉冲。 */
void timer2_isr(void) interrupt 5
{
    TF2 = 0;
    TH1 = 0xFF;
    TL1 = width_reload;
    TF1 = 0;
    BUZZER = 0;
    TR1 = 1;
}

void timer1_isr(void) interrupt 3
{
    BUZZER = 1;
    TR1 = 0;
}

static void silence(void)
{
    ET2 = 0;
    TR2 = 0;
    TF2 = 0;
    TR1 = 0;
    TF1 = 0;
    BUZZER = 1;
}

/* 长音约 20 ms 渐强、30 ms 轻收、30 ms 渐弱。短装饰音自动截短包络。
 * gain 取 1..8。仅更新一个字节，下一周期生效，不复位正在运行的 T2。 */
static void envelope(unsigned char peak, unsigned char age, unsigned int left)
{
    unsigned char gain, width;
    if (age < 4) gain = 2 + 2 * age;
    else if (age < 7) gain = 8;
    else if (age < 10) gain = 7;
    else gain = 6;
    if (left < gain) gain = (unsigned char)left;
    width = (unsigned char)(((unsigned int)peak * gain + 4) >> 3);
    /* 为启动及中断响应预留约 8 个机器周期，最窄仍保留有效脉冲。 */
    if (width < 16) width = 16;
    width_reload = (unsigned char)(0U - (width - 8U));
}

static void start_note(unsigned char pitch)
{
    unsigned int reload_value;
    reload_value = pitch_reload[voice == 1 ? 1 : 0][pitch];
    RCAP2H = (unsigned char)(reload_value >> 8);
    RCAP2L = (unsigned char)reload_value;
    TH2 = 0xFF;
    TL2 = 0xE0;              /* 首个脉冲尽快起音，后续自动重装完整周期 */
    TF2 = 0;
    ET2 = 1;
    TR2 = 1;
}

/* T0 方式 2，每 192 个机器周期溢出一次，24 次恰好 5 ms。
 * 中断只产生时基，换音不重置 T0，长时间播放不会累加软件延时。 */
static volatile unsigned char ticks;
static unsigned char divider;
void timer0_isr(void) interrupt 1
{
    if (--divider == 0) {
        divider = 24;
        ++ticks;
    }
}

static void init_board(void)
{
    EA = 0;
    BUZZER = 1;              /* 先关闭 Q1，按键口置高以读取低电平按下 */
    KEY1 = 1;
    KEY2 = 1;
    KEY3 = 1;
    T2CON = 0x00;
    ET2 = 0;
    PT2 = 1;
    TR0 = 0;
    TR1 = 0;
    TF1 = 0;
    TMOD = 0x12;             /* T1 方式 1 单次关断，T0 方式 2 保持节拍 */
    PT1 = 1;
    ET1 = 1;
    TH0 = 256 - 192;
    TL0 = TH0;
    TF0 = 0;
    divider = 24;
    ticks = 0;
    ET0 = 1;
    EA = 1;
    TR0 = 1;
}

/* 每 5 ms 查询一次。稳定 4 拍后只触发一次，长按不重复重启。 */
static unsigned char read_key(void)
{
    static unsigned char last, stable;
    unsigned char k = 0;
    if (!KEY1) k = 1;
    else if (!KEY2) k = 2;
    else if (!KEY3) k = 3;
    if (k != last) {
        last = k;
        stable = 0;
    }
    if (stable < 4 && ++stable == 4) return k;
    return 0;
}

void main(void)
{
    unsigned int position = 0;
    unsigned int index = 0;
    unsigned int remaining = 0;
    unsigned char consumed = 0;

    unsigned char k, pitch, age = 0, peak = 0;
    voice = 0;
    init_board();
    for (;;) {
        if (consumed == ticks) continue;
        ++consumed;   /* 与 ticks 同为 8 位，按相同的规则回绕 */
        k = read_key();
        if (k) {
            silence();
            voice = k - 1;
            index = 0;
            remaining = 0;
            position = song[0].start - 20;  /* 留 100 ms 静音，再从引子开始 */
            continue;
        }
        if (++position == LOOP_TICKS) {
            position = 0;
            index = 0;
            remaining = 0;
            silence();
        }
        if (remaining) {
            --remaining;
            if (remaining) {
                if (age < 10) ++age;  /* 长音保持延音阶段 */
                envelope(peak, age, remaining);
            } else silence();
        }
        if (index < SONG_SIZE && position == song[index].start) {
            pitch = song[index].pitch;
            remaining = song[index].length;
            age = 0;
            peak = peak_width[voice][pitch];
            envelope(peak, age, remaining);
            start_note(pitch);
            ++index;
        }
    }
}
