#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <ctype.h>
#include <time.h>
#include "../inc/def.h"
#include "../inc/tms_tms.h"
#include "../inc/tms_md5.h"
#include "../inc/display.h"
#include "../inc/mqtt.h"
#include <coredef.h>
#include <struct.h>
#include <poslib.h>

// Definisi RTC_time
typedef struct RTC_TIME
{
    uint8_t sec;
    uint8_t min;
    uint8_t hour;
    uint8_t day;
    uint8_t month;
    uint16_t year;
    uint8_t wDay;
} RTC_time;

// Deklarasi fungsi eksternal
extern int sysSetRTC_lib(RTC_time *rtc);

#define WIFI_ALERT 1

const APP_MSG App_Msg = {
    "Demo",
    "Demo-App",
    "V.3.1.0",
    "VANSTONE",
    __DATE__ " " __TIME__,
    "",
    0,
    0,
    0,
    "00001001140616"};
#define ERR_NO_CONTENTLEN -1
#define ERR_CONLEN_FORMAT_WRONG -2
int _IS_GPRS_ENABLED_ = 0;

unsigned char TMS_UPDATE_TYPE[3];

void alert_wifi();
URL_ENTRY tmsEntry;
int PMflag = 1;
void MenuThread();
cJSON *enabled_menu = NULL;

// Fungsi HTTP GET
static int httpGetText(const char *host, const char *path, char *buffer, int bufSize)
{
    int ret;
    void *sock = NULL;
    char request[512];
    int total = 0;
    int contentLength = -1;
    int chunked = 0;
    int err;

    sock = net_connect(NULL, host, "80", 10000, 0, &err);
    if (sock == NULL) {
        MAINLOG_L1("[TIME] net_connect failed to %s, err=%d", host, err);
        return -1;
    }

    snprintf(request, sizeof(request),
             "GET %s HTTP/1.1\r\n"
             "Host: %s\r\n"
             "Connection: close\r\n"
             "\r\n",
             path, host);
    ret = net_write(sock, (unsigned char*)request, strlen(request), 0);
    if (ret < 0) {
        net_close(sock);
        return -1;
    }

    int inHeader = 1;
    int bodyStart = 0;
    while (1) {
        ret = net_read(sock, (unsigned char*)buffer + total, bufSize - total - 1, 5000);
        if (ret <= 0) break;
        total += ret;
        buffer[total] = 0;

        if (inHeader) {
            char *endHeader = strstr(buffer, "\r\n\r\n");
            if (endHeader) {
                inHeader = 0;
                bodyStart = endHeader - buffer + 4;
                char *header = buffer;
                char *lineEnd;
                while ((lineEnd = strstr(header, "\r\n")) != NULL && lineEnd < endHeader) {
                    *lineEnd = 0;
                    if (strncasecmp(header, "Content-Length:", 15) == 0) {
                        contentLength = atoi(header + 15);
                    } else if (strncasecmp(header, "Transfer-Encoding:", 18) == 0) {
                        if (strstr(header, "chunked") != NULL)
                            chunked = 1;
                    }
                    header = lineEnd + 2;
                }
                if (bodyStart < total) {
                    memmove(buffer, buffer + bodyStart, total - bodyStart);
                    total -= bodyStart;
                } else {
                    total = 0;
                }
                buffer[total] = 0;
                break;
            }
        }
    }

    if (contentLength > 0) {
        while (total < contentLength) {
            ret = net_read(sock, (unsigned char*)buffer + total, bufSize - total - 1, 5000);
            if (ret <= 0) break;
            total += ret;
            buffer[total] = 0;
        }
    } else if (chunked) {
        while (1) {
            ret = net_read(sock, (unsigned char*)buffer + total, bufSize - total - 1, 5000);
            if (ret <= 0) break;
            total += ret;
            buffer[total] = 0;
        }
    } else {
        while (1) {
            ret = net_read(sock, (unsigned char*)buffer + total, bufSize - total - 1, 5000);
            if (ret <= 0) break;
            total += ret;
            buffer[total] = 0;
        }
    }

    net_close(sock);
    buffer[total] = 0;
    return total > 0 ? 0 : -1;
}

// Mendapatkan waktu lokal dari worldtimeapi.org
static int getHttpLocalTime(RTC_time *rtc)
{
    char response[2048];
    if (httpGetText("worldtimeapi.org", "/api/ip", response, sizeof(response)) != 0) {
        MAINLOG_L1("[HTTPTIME] Gagal mengakses worldtimeapi.org");
        return -1;
    }

    cJSON *root = cJSON_Parse(response);
    if (!root) {
        MAINLOG_L1("[HTTPTIME] Gagal parse JSON");
        return -1;
    }

    cJSON *ut = cJSON_GetObjectItem(root, "unixtime");
    cJSON *off = cJSON_GetObjectItem(root, "raw_offset");
    if (!ut || !cJSON_IsNumber(ut) || !off || !cJSON_IsNumber(off)) {
        MAINLOG_L1("[HTTPTIME] Field unixtime atau raw_offset tidak ditemukan");
        cJSON_Delete(root);
        return -1;
    }

    time_t t_utc = ut->valueint64;
    int offset = off->valueint64;
    time_t t_local = t_utc + offset;

    struct tm *tm = gmtime(&t_local);
    rtc->year = tm->tm_year + 1900;
    rtc->month = tm->tm_mon + 1;
    rtc->day = tm->tm_mday;
    rtc->hour = tm->tm_hour;
    rtc->min = tm->tm_min;
    rtc->sec = tm->tm_sec;
    rtc->wDay = tm->tm_wday;

    MAINLOG_L1("[HTTPTIME] Waktu lokal diterima: %04d-%02d-%02d %02d:%02d:%02d",
               rtc->year, rtc->month, rtc->day, rtc->hour, rtc->min, rtc->sec);

    cJSON_Delete(root);
    return 0;
}

// Mendapatkan offset zona waktu dari ip-api.com
static int getTimezoneOffset(int *offsetHours)
{
    char response[1024];
    char *p;
    int offsetSeconds = 0;

    if (httpGetText("ip-api.com", "/json/", response, sizeof(response)) != 0) {
        MAINLOG_L1("[TIME] gagal ip-api");
        return -1;
    }

    p = strstr(response, "\"offset\":");
    if (p == NULL) {
        MAINLOG_L1("[TIME] field offset not found");
        return -1;
    }
    p += 9;
    offsetSeconds = atoi(p);

    if (offsetSeconds == 0) {
        MAINLOG_L1("[TIME] offset = 0 (parse gagal?)");
        return -1;
    }

    *offsetHours = offsetSeconds / 3600;
    MAINLOG_L1("[TIME] detected offset: %d", *offsetHours);
    return 0;
}

// Fungsi untuk menambah hari ke RTC_time (sederhana, menangani pergantian bulan)
static void addDaysToRTC(RTC_time *rtc, int days)
{
    if (days == 0) return;
    int days_in_month[] = {31, 28, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31};
    int y = rtc->year;
    int m = rtc->month;
    int d = rtc->day + days;

    // Periksa kabisat
    if (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)) days_in_month[1] = 29;
    else days_in_month[1] = 28;

    while (d > days_in_month[m-1]) {
        d -= days_in_month[m-1];
        m++;
        if (m > 12) {
            m = 1;
            y++;
            if (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)) days_in_month[1] = 29;
            else days_in_month[1] = 28;
        }
    }
    while (d < 1) {
        m--;
        if (m < 1) {
            m = 12;
            y--;
            if (y % 4 == 0 && (y % 100 != 0 || y % 400 == 0)) days_in_month[1] = 29;
            else days_in_month[1] = 28;
        }
        d += days_in_month[m-1];
    }
    rtc->year = y;
    rtc->month = m;
    rtc->day = d;
    // wDay tidak diupdate, tidak masalah
}

void connectWifi()
{
    int ret;
    unsigned char recv[512];
    RTC_time rtcTime;
    int connected = 0;

    int timezone = 7;

    if (WifiAutoConnect() == 0)
        connected = 1;

    if (!connected && CheckSSIDwifi() == 1) {
        char ssid[128] = {0};
        char pass[128] = {0};
        int fileLen;

        fileLen = GetFileSize_Api("/ext/ssid.txt");
        if (fileLen > 0 && fileLen < (int)sizeof(ssid)) {
            ReadFile_Api("/ext/ssid.txt", (unsigned char*)ssid, 0, (unsigned int*)&fileLen);
            ssid[fileLen] = '\0';
            char *p = strchr(ssid, '\n');
            if (p) *p = '\0';
        }

        fileLen = GetFileSize_Api("/ext/pass.txt");
        if (fileLen > 0 && fileLen < (int)sizeof(pass)) {
            ReadFile_Api("/ext/pass.txt", (unsigned char*)pass, 0, (unsigned int*)&fileLen);
            pass[fileLen] = '\0';
            char *p = strchr(pass, '\n');
            if (p) *p = '\0';
        }

        if (ssid[0] && pass[0]) {
            ret = wifiAPConnect_lib((unsigned char*)ssid, (unsigned char*)pass);
            if (ret == 0) {
                connected = 1;
                WifiRememberCredential((unsigned char*)ssid, (unsigned char*)pass);
            }
        }
    }

    if (!connected) {
        ret = WifiConnect();
        if (ret == 0) connected = 1;
    }

    if (!connected) {
        MAINLOG_L1("[WIFI] Tidak dapat terhubung ke WiFi");
        return;
    }

    if (getHttpLocalTime(&rtcTime) == 0) {
        ret = sysSetRTC_lib(&rtcTime);
        MAINLOG_L1("[HTTPTIME] sysSetRTC_lib ret = %d", ret);
    }
    else {
        MAINLOG_L1("[HTTPTIME] gagal, fallback NTP");

        const char *ntpServers[] = {
            "time.windows.com",
            // "pool.ntp.org",
            // "id.pool.ntp.org",
            // "time.google.com"
        };

        int ntpSuccess = 0;
        for (int i = 0; i < sizeof(ntpServers)/sizeof(ntpServers[0]); i++) {
            const char *ntpServer = ntpServers[i];
            MAINLOG_L1("[NTP] trying %s", ntpServer);

            ret = wifiCtrl_lib(0, ntpServer, strlen(ntpServer), recv, sizeof(recv));
            MAINLOG_L1("[NTP] wifiCtrl_lib(0) ret = %d", ret);

            if (ret == 0) {
                ret = wifiCtrl_lib(1, ntpServer, strlen(ntpServer), recv, sizeof(recv));
                MAINLOG_L1("[NTP] wifiCtrl_lib(1) ret = %d", ret);

                if (ret == 0) {
                    ntpSuccess = 1;
                    break;
                }
            }
            Delay_Api(1000);
        }

        if (ntpSuccess) {
            sysGetRTC_lib(&rtcTime); // UTC

            ret = sysSetRTC_lib(&rtcTime);
            MAINLOG_L1("[NTP] sysSetRTC_lib ret = %d", ret);

            // === dynamic timezone from IP ===
            int offsetHour;
            // if (getTimezoneOffset(&offsetHour) == 0) {
            //     timezone = offsetHour;
            //     char tz[16];
            //     sprintf(tz, "UTC%d", offsetHour);
            //     sysSetTimezone_lib(32);

            //     MAINLOG_L1("[TIME] Dynamic timezone: %s", tz);
            // }
            // else {
            //     sysSetTimezone_lib(32); // fallback
            //     MAINLOG_L1("[TIME] Fallback timezone UTC+7");
            // }

            // verifikasi
            sysGetRTC_lib(&rtcTime);
            MAINLOG_L1("[RTC] Final UTC stored: %04d-%02d-%02d %02d:%02d:%02d",
                       rtcTime.year, rtcTime.month, rtcTime.day,
                       rtcTime.hour, rtcTime.min, rtcTime.sec);
        }
        else {
            MAINLOG_L1("[NTP] semua server gagal");
        }
    }
}

void InitSys(void)
{
    int ret;
    unsigned char bp[32];
    char disBuff[5];
    unsigned char recv[512];
    RTC_time rtcTime;
    int sock = -1;

    SetApiCoreLogLevel(1);
    initParam();
    initDeviceType();

    piccLight_lib(0x01, 1); Delay_Api(1000); piccLight_lib(0x01, 0);
    piccLight_lib(0x02, 1); Delay_Api(1000); piccLight_lib(0x02, 0);
    piccLight_lib(0x03, 1); Delay_Api(1000); piccLight_lib(0x03, 0);
    piccLight_lib(0x04, 1); Delay_Api(1000); piccLight_lib(0x04, 0);

#ifdef __WIFI__
    connectWifi();
#else
    NetModuleOper_Api(WIFI, 0);
    NetModuleOper_Api(GPRS, 1);
#endif

    net_init();
    initMqttOs();

    ret = fibo_thread_create(MenuThread, "mainMenu", 14 * 1024, NULL, 24);
    MAINLOG_L1("fibo_thread_create: %d", ret);

#ifdef __TMSTHREAD__
    ret = fibo_thread_create(TMSThread, "TMSThread", 14 * 1024, NULL, 24);
    MAINLOG_L1("fibo_thread_create: %d", ret);
#endif

    memset(bp, 0, sizeof(bp));
    ret = sysReadBPVersion_lib(bp);
    MAINLOG_L1("Firmware Version == %d, version: %s", ret, bp);

    memset(bp, 0, sizeof(bp));
    ret = sysReadVerInfo_lib(5, bp);
    MAINLOG_L1("Version: %s", bp);

    apply_sync_menu_from_file();
    PiccOpen_Api();

#ifdef WIFI_ALERT
    ret = fibo_thread_create(alert_wifi, "alert_wifi", 14 * 1024, NULL, 24);
    MAINLOG_L1("fibo_thread_create alert wifi: %d", ret);
#endif

    PayPass_Init_Api();
    PayWave_Init_Api();
    AddCapkExample();
    PayPassAddAppExp(0);
    PayWaveAddAppExp();
}

void alert_wifi()
{
    while (1) {
        Delay_Api(5 * 1000);
        if (wifiGetLinkStatus_lib() != 2) {
            if (WifiRecoverConnection() != 0) {
                int ret = PlayMP3FileFromDir("/ext/tts5", "hubungkan_wifi");
                MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir ret=%d", ret);
                if (ret == 0) {
                    MAINLOG_L1("[TTS-MP3] MP3 play failed, fallback to AppPlayTip");
                    AppPlayTip("Please connect this device to wifi");
                }
            }
        }
    }
}

void init_menus()
{
    MAINLOG_L1("Masuk init_menus()");

    enabled_menu = cJSON_CreateObject();
    cJSON *menu_array = cJSON_CreateArray();

    for (int i = 0; i < pszItemsCount; i++)
    {
        MAINLOG_L1("Inserting menu item: %s", pszItems[i]);
        cJSON_AddItemToArray(menu_array, cJSON_CreateString(pszItems[i]));
    }

    cJSON_AddItemToObject(enabled_menu, "enabled_menu", menu_array);

    char *json_str = cJSON_Print(enabled_menu);
    MAINLOG_L1("json_str = %s", json_str);
    free(json_str);
}

void apply_sync_menu_from_file()
{
    char str_buffer[1025];
    memset(str_buffer, 0, sizeof(str_buffer));

    int ret = 0;
    int fileLen = 0;
    int loc = 0;

    fileLen = GetFileSize_Api("/ext/sync_menu.txt");
    ret = ReadFile_Api("/ext/sync_menu.txt", str_buffer, loc, &fileLen);

    if (ret != 0)
    {
        init_menus();
        return;
    }

    cJSON *menuJson = cJSON_Parse(str_buffer);
    cJSON *enabled_menu_array = cJSON_GetObjectItem(menuJson, "enabled_menu");

    if (menuJson != NULL && cJSON_IsArray(enabled_menu_array))
    {
        enabled_menu = menuJson;
    }
    else
    {
        init_menus();
        cJSON_Delete(menuJson);
    }
}

void GetIccID()
{
    int ret;
    unsigned char ICCID[13];
    memset(ICCID, 0, sizeof(ICCID));
    ret = wirelessGetccID_lib(ICCID);
    MAINLOG_L1("ICCID === %d:%s", ret, ICCID);
}

int AppMain(int argc, char **argv)
{
    SystemInit_Api(argc, argv);
    mainThreadID = fibo_thread_id();
    InitSys();

    unsigned char *serialNumber[2];
    PEDReadPinPadSn_Api(serialNumber);
    MAINLOG_L1("serial = %s", serialNumber);
    saveSSID("/ext/serial.txt", serialNumber);

    while (1) {
        Delay_Api(1000);
    }
    return 0;
}