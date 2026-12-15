#include "Common.h"
#include "Themes.h"
#include "Utils.h"
#include "Menu.h"
#include "Draw.h"

void drawLayoutDefault()
{
  // Draw preferences write request icon
  drawSaveIndicator(SAVE_OFFSET_X, SAVE_OFFSET_Y);

  // Draw BLE icon
  drawBleIndicator(BLE_OFFSET_X, BLE_OFFSET_Y);

  // Draw battery indicator & voltage
  drawBattery(BATT_OFFSET_X, BATT_OFFSET_Y);

  // R187: FM 主界面的 WiFi 状态图标（电池电压左侧）。网络播放页那份一直保留，
  // 这里是把同一图标「复制」回收音机，不是从网络播放挪过来。
  drawWiFiIndicator(WIFI_OFFSET_X, WIFI_OFFSET_Y);

  // Set font we are going to use
  spr.setFont(&lgfx::fonts::Orbitron_Light_24);

  // Draw band and mode
  drawBandAndMode(
    getCurrentBand()->bandName,
    bandModeDesc[currentMode],
    BAND_OFFSET_X, BAND_OFFSET_Y
  );

  if(switchThemeEditor())
  {
    spr.setTextDatum(TR_DATUM);
    spr.setTextColor(TH.text_warn);
    spr.drawString(TH.name, 319, BATT_OFFSET_Y + 17, FONT_SMALL);
  }

  // Draw frequency, units, and optionally highlight a digit
  drawFrequency(
    currentFrequency,
    FREQ_OFFSET_X, FREQ_OFFSET_Y,
    FUNIT_OFFSET_X, FUNIT_OFFSET_Y,
    currentCmd == CMD_FREQ ? getFreqInputPos() + (pushAndRotate ? 0x80 : 0) : 100
  );

  // Show station or channel name, if present
  const char *stationName = getStationName();
  if(*stationName == 0xFF)
    drawLongStationName(stationName + 1, MENU_OFFSET_X + 1 + 76 + MENU_DELTA_X + 2, RDS_OFFSET_Y);
  else if(*stationName)
    drawStationName(stationName, RDS_OFFSET_X, RDS_OFFSET_Y);

  // Draw left-side menu/info bar
  // @@@ FIXME: Frequency display (above) intersects the side bar!
  drawSideBar(currentCmd, MENU_OFFSET_X, MENU_OFFSET_Y, MENU_DELTA_X);

  // Draw S-meter
  drawSMeter(getStrength(rssi), METER_OFFSET_X, METER_OFFSET_Y);

  // Indicate FM pilot detection, unless the audio is pinned to mono
  // 位置沿用 ats-mini 源码里定义的 ALT_STEREO_OFFSET (251,24)：电池电压
  // “4.xxV”正下方、MHz 单位上方。默认界面原来只是把 S 表擦一道缝，
  // 这里改为和大 S 表界面一致的图标，并共用同一组坐标。
  drawStereoIndicator(ALT_STEREO_OFFSET_X, ALT_STEREO_OFFSET_Y,
    (currentMode==FM) && (fmStereoIdx!=FM_STEREO_MONO) && rx.getCurrentPilot());

  if(currentCmd == CMD_SCAN)
  {
    drawScanGraphs(currentFrequency);
  }
  else if(!drawStatus(STATUS_OFFSET_X, STATUS_OFFSET_Y))
  {
    // Show radio text if present, else show frequency scale.
    // 输入频率小键盘占满左侧时不再画刻度尺，避免与小键盘重叠。
    if(*getRadioText() || *getProgramInfo())
      drawRadioText(STATUS_OFFSET_Y, STATUS_OFFSET_Y + 25);
    else if(currentCmd != CMD_FREQENTRY)
      drawScale(currentFrequency);
  }

  // Draw RSSI and SNR last: it sits in a corner that a long station name may run into.
  drawRssiSnr(RSSI_SNR_OFFSET_X, RSSI_SNR_OFFSET_Y);
}
