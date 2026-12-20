#include "Common.h"
#include "Storage.h"
#include "Themes.h"
#include "Utils.h"
#include "Menu.h"
#include "Draw.h"
#include <LittleFS.h>
#include <nvs.h>
#include <nvs_flash.h>
#include <qrcode.h>

static void displayQRCode(esp_qrcode_handle_t qrcode)
{
  int size = esp_qrcode_get_size(qrcode);

  for(int y = 0 ; y < size ; y++)
    for(int x = 0 ; x < size ; x++)
      if(esp_qrcode_get_module(qrcode, x, y))
        spr.fillRect(2 + x * 4, 170 - 2 - size * 4 + y * 4, 4, 4, TH.text);
}

static void drawAboutCommon(uint8_t arrow)
{
  if(arrow & 3) spr.fillRect(282, 11, 22, 3, TH.text_muted);
  if(arrow & 2) spr.fillTriangle(279, 12, 285, 8, 285, 16, TH.text_muted);
  if(arrow & 1) spr.fillTriangle(307, 12, 301, 8, 301, 16, TH.text_muted);

  spr.setTextDatum(TL_DATUM);
  spr.setTextColor(TH.text_muted);
  spr.drawString(RECEIVER_DESC, 0, 0, FONT_LARGE);
  spr.setTextColor(TH.text);
  spr.drawString(getVersion(), 2, 25, FONT_SMALL);
}

//
// Show HELP screen
//
void drawAboutHelp(uint8_t arrow)
{
  drawAboutCommon(arrow);
  esp_qrcode_config_t qrcode_config = ESP_QRCODE_CONFIG_DEFAULT();
  qrcode_config.display_func = displayQRCode;
  esp_qrcode_generate(&qrcode_config, MANUAL_URL);
  spr.drawString("扫描二维码查看", 130, 70 + 16 * -1, FONT_SMALL);
  spr.drawString("用户手册。", 130, 70 + 16 * 0, FONT_SMALL);
  spr.drawString("按编码器按钮", 130, 70 + 16 * 1, FONT_SMALL);
  spr.drawString("继续。", 130, 70 + 16 * 2, FONT_SMALL);
  if(arrow)
  {
    spr.drawString("旋转编码器查看", 130, 70 + 16 * 3, FONT_SMALL);
    spr.drawString("下一页。", 130, 70 + 16 * 4, FONT_SMALL);
  }
  else
  {
    spr.drawString("再次查看本页面：", 130, 70 + 16 * 4, FONT_SMALL);
    spr.drawString("菜单->设置->关于。", 130, 70 + 16 * 5, FONT_SMALL);
  }
  spr.pushSprite(0, 0);
}

//
// First-boot provisioning screen: the caller has just opened the AP hotspot
// (netOpenAP). Show a QR code pointing at the built-in config page instead of
// the user manual, plus the hotspot name and the 60 s auto-close notice.
//
static void displayQRCodeFirstBoot(esp_qrcode_handle_t qrcode)
{
  const int size = esp_qrcode_get_size(qrcode);

  // 原来固定 4 px/格、x 从 214 起，30 多个格子的二维码右边会跑出 320 的屏；
  // 现在按可用空间算出每格像素数，并贴着右边缘放，保证整张码都在屏内。
  int px = 100 / size;
  if(px < 1) px = 1;
  const int side = size * px;
  const int x0 = DISPLAY_WIDTH - 6 - side;
  const int y0 = 30;

  for(int y = 0 ; y < size ; y++)
    for(int x = 0 ; x < size ; x++)
      if(esp_qrcode_get_module(qrcode, x, y))
        spr.fillRect(x0 + x * px, y0 + y * px, px, px, TH.text);
}

//
// 配网页：首次开机和 设置→Wi-Fi→临时热点 用同一张手册页。临时热点由主循环
// 绘制，热点看门狗结束会话（或被别的 Wi-Fi 模式替换）时自动收起。
//
static bool apInfoUi = false;

bool apInfoShowing()
{
  return(apInfoUi);
}

void apInfoShow()
{
  apInfoUi = true;
}

void apInfoHide()
{
  apInfoUi = false;
}

void drawFirstBoot(bool temp)
{
  spr.fillSprite(TH.bg);
  spr.setTextDatum(TL_DATUM);

  spr.setTextColor(TH.text_muted);
  spr.drawString(temp ? "临时热点配网" : "首次开机配置", 0, 4, FONT_LARGE);

  // 文字全部收在 y=36~156：原来最后两行在 148 / 166，166 那行整个掉到
  // 170 px 的屏外，看着就是"字跑到下面、显示不全"。
  spr.setTextColor(TH.text);
  spr.drawString("热点已打开", 0, 36, FONT_SMALL);
  spr.drawString(RECEIVER_NAME "（无密码）", 0, 52, FONT_SMALL);
  spr.drawString("手机连接热点后扫码，", 0, 76, FONT_SMALL);
  spr.drawString("打开网页配置 Wi-Fi、", 0, 92, FONT_SMALL);
  spr.drawString("网络电台和音频接线。", 0, 108, FONT_SMALL);
  spr.drawString("或浏览器访问 10.1.1.1", 0, 124, FONT_SMALL);

  // 两种入口都挂在同一个临时热点会话上：无连接 90 秒后热点关闭、页面收起。
  // 合并成一行，既放得下也不和右下角的二维码抢位置。
  spr.setTextColor(TH.text_muted);
  spr.drawString(temp ? "90秒无连接自动关，点按返回"
                     : "90秒无连接自动关，稍后返回",
                 0, 140, FONT_SMALL);

  esp_qrcode_config_t qrcode_config = ESP_QRCODE_CONFIG_DEFAULT();
  qrcode_config.display_func = displayQRCodeFirstBoot;
  esp_qrcode_generate(&qrcode_config, "http://10.1.1.1");

  spr.pushSprite(0, 0);
}

//
// Show SYSTEM screen
//
static void drawAboutSystem(uint8_t arrow)
{
  drawAboutCommon(arrow);

  char text[100];
  sprintf(
    text,
    "CPU: %s r%i, %luMHz",
    ESP.getChipModel(),
    ESP.getChipRevision(),
    ESP.getCpuFreqMHz()
  );
  spr.drawString(text, 2, 70 + 16 * -1, FONT_SMALL);

  // 这几行原来超过 320px 宽，右边会被裁掉；改成短标签，一行放得下。
  sprintf(
    text,
    "FLASH %luM  %luk/%luk  FS %luk/%luk",
    ESP.getFlashChipSize() / (1024U * 1024U),
    ESP.getFreeSketchSpace() / 1024U,
    (ESP.getFreeSketchSpace() - ESP.getSketchSize()) / 1024U,
    (unsigned long)LittleFS.totalBytes() / 1024U,
    (unsigned long)(LittleFS.totalBytes() - LittleFS.usedBytes()) / 1024U
  );
  spr.drawString(text, 2, 70 + 16 * 0, FONT_SMALL);

  // R647 审查修复（B7）：nvs_get_stats 失败时结构体是未初始化的栈垃圾，
  // 不再当真数字显示，失败时这一行显示 "—"。
  nvs_stats_t nvs_stats;
  if(nvs_get_stats(STORAGE_PARTITION, &nvs_stats) == ESP_OK)
    sprintf(
      text,
      "NVS %u/%u/%u",
      nvs_stats.total_entries,
      nvs_stats.used_entries,
      nvs_stats.free_entries
    );
  else
    strcpy(text, "NVS —");
  spr.drawString(text, 2, 70 + 16 * 1, FONT_SMALL);

  sprintf(
    text,
    "MEM %luk/%luk  PSRAM %luk/%luk",
    ESP.getHeapSize()/1024U, ESP.getFreeHeap()/1024U,
    ESP.getPsramSize()/1024U, ESP.getFreePsram()/1024U
  );
  spr.drawString(text, 2, 70 + 16 * 2, FONT_SMALL);

  sprintf(
    text,
    "MAC %s",
    getMACAddress()
  );
  spr.drawString(text, 2, 70 + 16 * 3, FONT_SMALL);

  char *ip = getWiFiIPAddress();
  if(*ip)
    sprintf(text, "IP %s", ip);
  else
    strcpy(text, "IP 未连接");
  spr.drawString(text, 2, 70 + 16 * 4, FONT_SMALL);

  sprintf(
    text,
    "Display %06lX",
    (unsigned long)tft.getDisplayId()
  );
  spr.drawString(text, 2, 70 + 16 * 5, FONT_SMALL);

  for(int i=0 ; i<8 ; i++)
  {
    uint16_t rgb = (i&1? 0x001F:0) | (i&2? 0x07E0:0) | (i&4? 0xF800:0);
    spr.fillRect(i*40, 176, 40, 20, rgb);
  }
  spr.pushSprite(0, 0);
}

//
// Show AUTHORS screen
//
static void drawAboutAuthors(uint8_t arrow)
{
  drawAboutCommon(arrow);
  // FIRMWARE_URL 42 个字符，一行 336px 会被裁掉，拆两行显示。
  spr.drawString("https://github.com/esp32-si4732/", 2, 25 + 16, FONT_SMALL);
  spr.drawString("/ats-mini", 2, 25 + 16 * 2, FONT_SMALL);
  spr.drawString(AUTHORS_LINE1, 2, 90, FONT_SMALL);
  spr.drawString(AUTHORS_LINE2, 2, 90 + 16, FONT_SMALL);
  spr.drawString(AUTHORS_LINE3, 2, 90 + 16 * 2, FONT_SMALL);
  spr.drawString(AUTHORS_LINE4, 2, 90 + 16 * 3, FONT_SMALL);
  spr.pushSprite(0, 0);
}

//
// Draw ABOUT screens
//
void drawAbout()
{
  switch(doAbout(0))
  {
    case 0: drawAboutHelp(1); break;
    case 1: drawAboutAuthors(3); break;
    case 2: drawAboutSystem(2); break;
    default: break;
  }
}
