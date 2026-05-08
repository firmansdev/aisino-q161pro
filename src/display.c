// Proteksi global agar HTTP tidak disconnect saat MQTT aktif
int http_connection_active = 0;
/*
 * display.c
 *
 *  Created on: Oct 25, 2021
 *      Author: Administrator
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <MQTTClient.h>
#include <MQTTFreeRTOS.h> 
#include "../inc/def.h"
#include "../inc/tms_md5.h"
#include "../inc/tms_tms.h"
#include "../inc/display.h"
#include "../inc/number_helper.h"
#include "../inc/uthash/utarray.h"
#include "../inc/mqtt.h"
#include "../inc/nobu_nfc.h"
#include "../inc/Card.h"

#include <coredef.h>
#include <struct.h>
#include <poslib.h>
#include <cJSON.h>

// We will capture the real function pointers for AppPlayTip and Beep_Api
// before the macro in the header redirects those names. To be safe, if the
// header already defines macros, undef them here so we can take the real
// addresses. After we capture pointers, the header macros will cause other
// compilation units to call our wrappers instead.
#ifdef AppPlayTip
#undef AppPlayTip
#endif
#ifdef Beep_Api
#undef Beep_Api
#endif

// function pointer to original implementations (populated from real symbols)
static void (*real_AppPlayTip)(char *msg) = NULL;

// initialize real function pointer for AppPlayTip at load-time. We do not
// capture Beep_Api here because that symbol is declared in poslib.h and
// creating/undefining macros across headers is fragile. Beep wrapper will call
// poslib's Beep_Api directly when audible.
static void __attribute__((constructor)) init_real_sound_ptrs(void) {
	real_AppPlayTip = (void(*)(char *))AppPlayTip;
}

static unsigned char *t_sBuf = NULL;
static unsigned char *t_rBuf = NULL;
static unsigned char *t_rBufQR = NULL;
static unsigned char *t_sBuf2 = NULL;
static unsigned char *t_rBuf2 = NULL;
static unsigned char *t_rBufQR2 = NULL;
static unsigned char *t_sBufQR2 = NULL;

int payment_amount = 0;
typedef void (*func_ptr)();

void DispMainNobu();
void DynamicNfcMenu();
void QRpos();
int WifiConnect();
void DispMainNobuSetting();
void DispVersionApp();
void SyncData();
void SelectSettingsMenu();
void listTransaction();
void downloadUpdate();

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

URL_ENTRY tmsEntry;

void SetTmsUpdateProgress(int row, const char *data);
char *preprocessJsonString(char *input);
int httpSyncV2JSON(int *packLen, char *extracted, const char *url, const char* method);
char g_qr_static[4096] = {0};
char g_api_url[256] = {0};
char g_api_header[128] = {0};
char g_qr_home_type[16] = {0};
char g_timezone[16] = {0};
char g_merchant_id_nobu[128] = {0};
char g_external_store_id[128] = {0};
char g_aisino_title[128] = {0};

static char g_dynamic_qr_last[1024] = {0};
static int g_have_dynamic_qr_last = 0;

static void mainlog_chunked(const char *label, const char *s)
{
	if (!label) label = "";
	if (!s) {
		MAINLOG_L1("%s(null)", label);
		return;
	}

	const size_t chunkSize = 120;
	size_t len = strlen(s);
	if (len == 0) {
		MAINLOG_L1("%s(empty)", label);
		return;
	}

	for (size_t off = 0; off < len; off += chunkSize) {
		char buf[121];
		size_t n = len - off;
		if (n > chunkSize) n = chunkSize;
		memcpy(buf, s + off, n);
		buf[n] = '\0';
		MAINLOG_L1("%s[%u/%u]=%s", label, (unsigned)off, (unsigned)len, buf);
	}
}

static void setTimeZone(const char *timezone)
{
	if (timezone && timezone[0]) {
		MAINLOG_L1("Setting timezone to '%s'", timezone);
		int tz = atoi(timezone);   // convert string ke int
		MAINLOG_L1("Parsed timezone = %d", tz);
		int test = sysSetTimezone_lib(tz);
		if (test != 0) {
			MAINLOG_L1("sysSetTimezone_lib failed with code %d for timezone '%s'", test, timezone);
		} else {
			strncpy(g_timezone, timezone, sizeof(g_timezone) - 1);
			g_timezone[sizeof(g_timezone) - 1] = '\0';
			MAINLOG_L1("timezone(saved) = %s", g_timezone);
			saveSSID("/ext/timezone.txt", g_timezone);
		}
	}
}

static char *sanitize_embedded_json_quotes(const char *in)
{
	if (!in) return NULL;

	size_t len = strlen(in);
	char *out = (char *)malloc(len + 1);
	if (!out) return NULL;

	size_t j = 0;
	for (size_t i = 0; i < len; ++i) {
		unsigned char c = (unsigned char)in[i];
		if (c == 0xDD) {
			out[j++] = '"';
			continue;
		}

		// Also handle UTF-8 encoding of 'Ý' (0xC3 0x9D)
		if (c == 0xC3 && (i + 1) < len && (unsigned char)in[i + 1] == 0x9D) {
			out[j++] = '"';
			++i;
			continue;
		}

		out[j++] = in[i];
	}
	out[j] = '\0';
	return out;
}

static const char *cjson_as_string(const cJSON *item, char *tmp, size_t tmpLen)
{
	if (!tmp || tmpLen == 0) return "";
	tmp[0] = '\0';

	if (!item) return "";
	if (cJSON_IsString(item) && item->valuestring) return item->valuestring;
	if (cJSON_IsNumber(item)) {
		// Most IDs/status fields are integers; print without decimals when possible.
		long long vi = (long long)item->valueint64;
		if ((double)vi == item->valuedouble) {
			snprintf(tmp, tmpLen, "%lld", vi);
		} else {
			snprintf(tmp, tmpLen, "%.10g", item->valuedouble);
		}
		return tmp;
	}
	if (cJSON_IsBool(item)) return cJSON_IsTrue(item) ? "true" : "false";
	if (cJSON_IsNull(item)) return "null";
	return "";
}

static int parse_full_url_to_entry(const char *fullUrl, URL_ENTRY *entry, char *outPath, size_t outPathSize)
{
	if (!fullUrl || !*fullUrl || !entry || !outPath || outPathSize == 0) return -1;

	memset(entry, 0, sizeof(*entry));
	outPath[0] = '\0';

	const char *p = fullUrl;
	if (strncmp(p, "https://", 8) == 0) {
		entry->protocol = PROTOCOL_HTTPS;
		p += 8;
	} else if (strncmp(p, "http://", 7) == 0) {
		entry->protocol = PROTOCOL_HTTP;
		p += 7;
	} else {
		entry->protocol = PROTOCOL_HTTP;
	}

	const char *slash = strchr(p, '/');
	const char *hostEnd = slash ? slash : (p + strlen(p));
	if (hostEnd <= p) return -1;

	char hostPort[MAX_DOMAIN_LENGTH] = {0};
	size_t hostLen = (size_t)(hostEnd - p);
	if (hostLen >= sizeof(hostPort)) hostLen = sizeof(hostPort) - 1;
	memcpy(hostPort, p, hostLen);
	hostPort[hostLen] = '\0';

	char *colon = strchr(hostPort, ':');
	if (colon) {
		*colon = '\0';
		strncpy(entry->domain, hostPort, sizeof(entry->domain) - 1);
		entry->domain[sizeof(entry->domain) - 1] = '\0';
		strncpy(entry->port, colon + 1, sizeof(entry->port) - 1);
		entry->port[sizeof(entry->port) - 1] = '\0';
	} else {
		strncpy(entry->domain, hostPort, sizeof(entry->domain) - 1);
		entry->domain[sizeof(entry->domain) - 1] = '\0';
		if (entry->protocol == PROTOCOL_HTTPS) strncpy(entry->port, "443", sizeof(entry->port) - 1);
		else strncpy(entry->port, "80", sizeof(entry->port) - 1);
		entry->port[sizeof(entry->port) - 1] = '\0';
	}

	if (slash) {
		strncpy(outPath, slash, outPathSize - 1);
		outPath[outPathSize - 1] = '\0';
	} else {
		strncpy(outPath, "/", outPathSize - 1);
		outPath[outPathSize - 1] = '\0';
	}

	return 0;
}

static int httpPostJsonToFullUrl(char *outResp, size_t outRespSize, const char *fullUrl, const char *contentType, cJSON *jsonBody)
{
	if (!outResp || outRespSize == 0 || !fullUrl || !*fullUrl) return -1;
	outResp[0] = '\0';

	URL_ENTRY entry;
	char path[MAX_PATH_LENGTH] = {0};
	if (parse_full_url_to_entry(fullUrl, &entry, path, sizeof(path)) != 0) {
		MAINLOG_L1("dynamicHome: parse url gagal: %s", fullUrl);
		return -1;
	}

	int connRet = dev_connect(&entry, 10);
	MAINLOG_L1("dynamicHome: dev_connect ret=%d proto=%d domain=%s port=%s path=%s", connRet, entry.protocol, entry.domain, entry.port, path);
	if (connRet < 0) {
		return -1;
	}

	char *bodyStr = NULL;
	int bodyLen = 0;
	if (jsonBody) {
		bodyStr = cJSON_PrintUnformatted(jsonBody);
		if (!bodyStr) {
			MAINLOG_L1("dynamicHome: gagal serialize JSON body");
			dev_disconnect();
			return -1;
		}
		bodyLen = (int)strlen(bodyStr);
	}

	const char *ct = (contentType && *contentType) ? contentType : "application/json";

	unsigned char packData[RECEIVE_BUF_SIZE + 1];
	memset(packData, 0, sizeof(packData));

	int headerLen = snprintf((char *)packData, sizeof(packData),
						"POST %s HTTP/1.1\r\n"
						"Host: %s\r\n"
						"User-Agent: Apache-HttpClient/4.3.5 (java 1.5)\r\n"
						"Connection: Close\r\n"
						"Accept: */*\r\n"
						"Content-Type: %s\r\n"
						"Content-Length: %d\r\n"
						"\r\n",
						path,
						entry.domain,
						ct,
						bodyLen);

	if (headerLen < 0 || headerLen >= (int)sizeof(packData)) {
		MAINLOG_L1("dynamicHome: header terlalu besar");
		if (bodyStr) free(bodyStr);
		dev_disconnect();
		return -1;
	}

	if (bodyStr && bodyLen > 0) {
		if (headerLen + bodyLen >= (int)sizeof(packData)) {
			MAINLOG_L1("dynamicHome: body terlalu besar");
			free(bodyStr);
			dev_disconnect();
			return -1;
		}
		memcpy(packData + headerLen, bodyStr, bodyLen);
	}
	if (bodyStr) free(bodyStr);

	int sendLen = headerLen + bodyLen;
	int sret = dev_send(packData, sendLen);
	if (sret != 0) {
		MAINLOG_L1("dynamicHome: dev_send gagal: %d", sret);
		dev_disconnect();
		return sret;
	}

	int recvLen = dev_recv(packData, RECEIVE_BUF_SIZE, 20);
	if (recvLen <= 0) {
		MAINLOG_L1("dynamicHome: dev_recv gagal: %d", recvLen);
		dev_disconnect();
		return recvLen;
	}
	packData[recvLen] = '\0';

	// Log raw response ke MAINLOG saja (sesuai request)
	MAINLOG_L1("dynamicHome: raw resp len=%d\n%s", recvLen, packData);

	// Coba ekstrak JSON saja kalau ada
	char *obj_start = strchr((char *)packData, '{');
	char *arr_start = strchr((char *)packData, '[');
	char *json_start = NULL;
	if (obj_start && arr_start) json_start = (arr_start < obj_start) ? arr_start : obj_start;
	else json_start = obj_start ? obj_start : arr_start;

	if (json_start) {
		char closing = (*json_start == '[') ? ']' : '}';
		char *json_end = strrchr(json_start, closing);
		if (json_end) {
			size_t json_len = (size_t)(json_end - json_start + 1);
			if (json_len >= outRespSize) json_len = outRespSize - 1;
			memcpy(outResp, json_start, json_len);
			outResp[json_len] = '\0';
		} else {
			strncpy(outResp, json_start, outRespSize - 1);
			outResp[outRespSize - 1] = '\0';
		}
	} else {
		// kalau bukan JSON, simpan raw (dipotong)
		strncpy(outResp, (char *)packData, outRespSize - 1);
		outResp[outRespSize - 1] = '\0';
	}

	dev_disconnect();
	return 0;
}

// int getHour(void)   { return 11; }
// int getMinute(void) { return 10; }
// int getSecond(void) { return 52; }

const char *pszTitle = "Menu";
// daftar text menu function
const char *pszItems[] = {
	"Dynamic QR",
	"Dynamic NFC",
	"Serial Number",
	"List Transaction",
	"Setting Wifi",
	"Sync Data",
	"Update App",
	"Version App",
};
const int pszItemsCount = sizeof(pszItems) / sizeof(pszItems[0]);

// daftar semua menu function
const func_ptr menu_functions_list[] = {
	DispMainNobu,
	DynamicNfcMenu,
	DispMainNobuSetting,
	listTransaction,
	WifiConnect,
	SyncData,
	downloadUpdate,
	DispVersionApp,
};

static void play_pembayaran_diterima_mp3_or_tts(void)
{
	int sz = GetFileSize_Api((char *)"/ext/tts5/pembayaran_diterima.mp3");
	MAINLOG_L1("[TTS-MP3] pembayaran_diterima size=%d", sz);
	if (sz > 0) {
		int ret = PlayMP3FileFromDir("/ext/tts5", "pembayaran_diterima");
		MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir ret=%d", ret);
		if (ret == 0)
			return;
		MAINLOG_L1("[TTS-MP3] MP3 play failed, fallback to PlayTipIfAudible");
	}
	PlayTipIfAudible("Pembayaran Diterima");
}

void CardNFC(const char *partnerReferenceNo, const int amount, const char *invoiceUrl) 
{
    char  *response = (char *)calloc(RECVPACKLEN, sizeof(char));
    // char tempAmount[20] = {0};
    // sprintf(tempAmount, "%d", amount);
    // get serial number
    int fileLength = 0;
    char *serialNumber = (char*)calloc(2048, sizeof(char));
    fileLength = GetFileSize_Api("/ext/serial.txt");
    int readFileReturn = ReadFile_Api("/ext/serial.txt", serialNumber, 0, &fileLength);

    MAINLOG_L1("Serial numbernya = %s", serialNumber);
    
    if (readFileReturn == 3) {
        free(serialNumber);
        free(response);
        ScrCls_Api();
        ScrDisp_Api(LINE1, 0, "Tidak Ada Serial Number Harap ", CDISP);
        ScrDisp_Api(LINE2, 0, "Sync Terlebih Dahulu", CDISP);
        WaitEnterAndEscKey_Api(12);
        return;
    }

    char tempAmount[20] = {0};
    sprintf(tempAmount, "%d", amount);

    char* data = (char *)calloc(513, sizeof(char));
    int data_len = 0;
    int key = 0;

    ScrCls_Api();
    ScrDisp_Api(LINE4, 0, "Tap Your QR NFC Here", CDISP);
    ScrDisp_Api(LINE6, 0, "Amount:", CDISP);
    ScrDisp_Api(LINE7, 0, tempAmount, CDISP);
    KBFlush_Api();

    while (1) {
        key = GetKey_Api();
        if (key == ESC || key == ENTER) break;

        int check_card = PiccCheck();
        if (check_card != 0x00) continue;

        int ret = read_qris_cpm_data_using_picc(data, &data_len);
        MAINLOG_L1("Data QR = %s", data);
        MAINLOG_L1("Card NFC status: %d", ret);

        if (ret == 0) {
            MAINLOG_L1("Card NFC data: %s", data);
            MAINLOG_L1("Card NFC Length : %d", data_len);

            // Tembak API
            int   response_length = 0;
            const char *url       = "/transactions-services/nobu-cpm/create-payment";

            cJSON *body = cJSON_CreateObject();
            cJSON_AddStringToObject(body, "qrContent", data);
            cJSON_AddStringToObject(body, "serialNumber", serialNumber);
            cJSON_AddStringToObject(body, "partnerReferenceNo", partnerReferenceNo);
            cJSON_AddNumberToObject(body, "amount", amount);
			cJSON_AddStringToObject(body, "invoiceUrl", invoiceUrl);

			MAINLOG_L1("INVOICE URL = %s", invoiceUrl);

            memset(response, 0, sizeof(char) * RECVPACKLEN);

			http_connection_active = 1;
			int httpReturn = httpRequestJSON(&response_length, response, url, "POST", body);
			http_connection_active = 0;
            cJSON_Delete(body);

            if (httpReturn != 0) {
                MAINLOG_L1("Gagal create payment");
                continue;
            }

            MAINLOG_L1("JSON to parse = %s", response);
            cJSON *responseJSON = cJSON_Parse(response);

            if (responseJSON == NULL) {
                MAINLOG_L1("Gagal parse response");
                continue;
            }

            cJSON *invoiceUrl = cJSON_GetObjectItem(responseJSON, "invoiceURL");
            cJSON *status    = cJSON_GetObjectItem(responseJSON, "status");
            
            if (invoiceUrl != NULL && invoiceUrl->valuestring != NULL 
                && strcmp(invoiceUrl->valuestring, "null") != 0 
                && strlen(invoiceUrl->valuestring) > 0) 
            {
                MAINLOG_L1("Invoice URL = %s", invoiceUrl->valuestring);
				secscrOpen_lib();
				secscrSetBackLightMode_lib(2);
				secscrSetAttrib_lib(4, 1);
				secscrCls_lib();

				{
					char amtWords[256] = {0};
					const char *amtTok = tempAmount;
					int spoken = 0;
					if (amtTok && strlen(amtTok) > 0) {
						amountToWordsID(amtTok, amtWords);
					}
					
					if (amtWords[0]) {
						char sentence[384] = {0};
						snprintf(sentence, sizeof(sentence), "%s rupiah", amtWords);
						{
							play_pembayaran_diterima_mp3_or_tts();
							int ret = AppPlayTipviaMP3FromDir("/ext/tts5", sentence);
							MAINLOG_L1("[TTS-MP3] AppPlayTipviaMP3FromDir ret=%d", ret);
							if (ret != 0) {
								MAINLOG_L1("[TTS-MP3] sentence MP3 failed, fallback to PlayTipIfAudible");
								PlayTipIfAudible(sentence);
							}
						}
						spoken = 1;
					}
					if (!spoken) {
						play_pembayaran_diterima_mp3_or_tts();
					}
				}

				char amtClean[64] = {0};
				char formattedNumber[20];

                const char *amtSrc = tempAmount;
				MAINLOG_L1("amtSrc: %s", amtSrc);
                if (amtSrc) {
                    int j = 0;
                    for (int i = 0; amtSrc[i] != '\0' && j < (int)sizeof(amtClean)-1; i++) {
                        if (amtSrc[i] >= '0' && amtSrc[i] <= '9') {
                            amtClean[j++] = amtSrc[i];
                        } else if (amtSrc[i] == '.' || amtSrc[i] == ',') {
                            break; 
                        }
                    }
                    if (j == 0) strcpy(amtClean, "0");
                } else {
                    strcpy(amtClean, "0");
                }

                formatRupiah(amtClean, formattedNumber);

                size_t flen = strlen(formattedNumber);
                if (flen >= 3) {
                    char *tail = formattedNumber + flen - 3;
                    if ((tail[0] == '.' || tail[0] == ',') && tail[1] == '0' && tail[2] == '0') {
                        *tail = '\0';
                    }
                }
				char successMsg[64];
				char amountMsg[64];
				char secDisplay[40];
				MAINLOG_L1("formattedNumber: %s", formattedNumber);
                // AppPlayTip("Payment Success");
                int qrRet = QREncodeString(invoiceUrl->valuestring, 3, 3, QRBMP, 3);
                if (qrRet == 0) {
                    ScrCls_Api();  
					MAINLOG_L1("masuk qrRet");
					snprintf(successMsg, sizeof(successMsg), "Pembayaran Diterima");
					snprintf(amountMsg, sizeof(amountMsg), "Rp. %s", formattedNumber);
					ScrDisp_Api(LINE1, 0, successMsg, CDISP);
					ScrDisp_Api(LINE2, 0, amountMsg, CDISP);
					secscrCls_lib();
					snprintf(secDisplay, sizeof(secDisplay), "Rp. %s", formattedNumber);
					secscrPrint_lib(0, 0, 0, secDisplay);
                    ScrDisp_Api(LINE4, 0, "E-Receipt", CDISP);        
                    ScrDispImage_Api(QRBMP, 40, 70);         
					KBFlush_Api(); // drop residual key events before countdown starts

                    for (int i = 30; i > 0; i--) {
                        char buf[4];
                        if (i >= 10) {
                            buf[0] = '0' + (i / 10);
                            buf[1] = '0' + (i % 10);
                            buf[2] = '\0';
                        } else {
                            buf[0] = '0' + i;
                            buf[1] = '\0';
                        }
                        ScrDisp_Api(LINE3, 0, "          ", CDISP);  // clear
                        ScrDisp_Api(LINE3, 0, buf, CDISP);            // countdown
						int key = WaitAnyKey_Api(1); // keep MQTT/WiFi scheduling healthy
						if (key == ESC || key == ENTER) {
							MAINLOG_L1("QR closed early by key: %d", key);
							break;
						}
                    }
					secscrCls_lib();
					KBFlush_Api();
                }
                cJSON_Delete(responseJSON);
                break; 
            }

            if (status != NULL && strcmp(status->valuestring, "OK") == 0) {
                ScrCls_Api();
                ScrDisp_Api(LINE6, 0, "Payment Received!", CDISP);
                cJSON_Delete(responseJSON);
                break;
            }

            if (status != NULL && strcmp(status->valuestring, "TRY AGAIN") == 0) {
                ScrCls_Api();
                ScrDisp_Api(LINE5, 0, "ERROR", CDISP);
                ScrDisp_Api(LINE7, 0, "Please Restart NFC", CDISP);
                ScrDisp_Api(LINE8, 0, "System!", CDISP);
                cJSON_Delete(responseJSON);
                break;
            }

            cJSON_Delete(responseJSON);
        } else {
			secscrCls_lib();
            MAINLOG_L1("Card NFC error: %d", ret);
        }
    }
    
    free(response);
    free(data);
    free(serialNumber);
}

// void CardNFC(const char *partnerReferenceNo, const int amount) 
// {
// 	char  *response = (char *)calloc(RECVPACKLEN, sizeof(char));
	
// 	// get serial number
// 	int fileLength = 0;
// 	char *serialNumber = (char*)calloc(2048, sizeof(char));
// 	fileLength = GetFileSize_Api("/ext/serial.txt");
// 	int readFileReturn = ReadFile_Api("/ext/serial.txt", serialNumber, 0, &fileLength);

// 	MAINLOG_L1("Serial numbernya = %s", serialNumber);
	
// 	if (readFileReturn == 3) {
// 		free(serialNumber);
// 		free(response);
// 		ScrCls_Api();
// 		ScrDisp_Api(LINE1, 0, "Tidak Ada Serial Number Harap ", CDISP);
// 		ScrDisp_Api(LINE2, 0, "Sync Terlebih Dahulu", CDISP);
// 		WaitEnterAndEscKey_Api(12);
// 		return;
// 	}

// 	// int amount = 1000;

// 	char tempAmount[20] = {0};
// 	sprintf(tempAmount, "%d", amount);

// 	char* data = (char *)calloc(513, sizeof(char));
// 	int data_len = 0;
// 	int key = 0;

// 	ScrCls_Api();
// 	ScrDisp_Api(LINE4, 0, "Tap Your Card Here", CDISP);
// 	ScrDisp_Api(LINE6, 0, "Amount:", CDISP);
// 	ScrDisp_Api(LINE7, 0, tempAmount, CDISP);
// 	KBFlush_Api();
	

// 	int mqttConnect = 0;

// 	while (1) {
		
// 		// if (mqttConnect == 0) {
//        	//  	mQTTMainThread("payment-pos", 1);  
// 		// 	MAINLOG_L1("MQTT Connect cardnfc");
//         // 	mqttConnect = 1;
//    		// }

// 		key = GetKey_Api();
// 		// MAINLOG_L1("Pressed key = %d", key);
// 		if (key == ESC || key == ENTER) {
// 			MAINLOG_L1("Tombol ESC atau ENTER ditekan, keluar loop");
// 			break;
// 		}

// 		int check_card = PiccCheck();
// 		if (check_card != 0x00) {
//        		 continue;
// 		}

// 		int ret = read_qris_cpm_data_using_picc(data, &data_len);
// 		MAINLOG_L1("Data QR = %s", data);
// 		MAINLOG_L1("Card NFC status: %d", ret);

// 		// int ret = 0;
// 		// strcpy(data, "hQVDUFYwMWFfTwegAAAGAiAgUAdxcmlzY3BtWgqTYARBMBIwhRAPXyAURUFTVE1BTiBOVVJVTCBISUtNQUhfLQRpZGVuX1AQdGVsOjA4NTc3MTg3ODAwMZ8lAlEBYwmfdAYxMjM0NTY=");

// 		if (ret == 0) {
// 			MAINLOG_L1("Card NFC data: %s", data);
// 			MAINLOG_L1("Card NFC Length : %d", data_len);

// 			// Tembak api
// 			int   response_length = 0;
// 			const char *url       = "/transactions-services/nobu-cpm/create-payment";

// 			MAINLOG_L1("Checkpoint 1");

// 			cJSON *body = cJSON_CreateObject();
// 			cJSON_AddStringToObject(body, "qrContent", data);
// 			cJSON_AddStringToObject(body, "serialNumber", serialNumber);
// 			cJSON_AddStringToObject(body, "partnerReferenceNo", partnerReferenceNo);
// 			cJSON_AddNumberToObject(body, "amount", amount);

// 			MAINLOG_L1("Checkpoint 2"); 

// 			memset(response, 0, sizeof(char) * RECVPACKLEN);

// 			MAINLOG_L1("Checkpoint 3");

// 			int httpReturn = httpRequestJSON(&response_length, response, url, "POST", body);
// 			MAINLOG_L1("HTTP return = %d", httpReturn);
// 			MAINLOG_L1("Checkpoint 4");

// 			cJSON_Delete(body);

// 			MAINLOG_L1("Checkpoint 5");

// 			if (httpReturn != 0) {
// 				MAINLOG_L1("Gagal create payment");
// 				continue;
// 			}

// 			MAINLOG_L1("JSON to parse = %s", response);
// 			cJSON *responseJSON = cJSON_Parse(response);
		
// 			MAINLOG_L1("Checkpoint 6");

// 			if (responseJSON == NULL) {
// 				MAINLOG_L1("Gagal parse response");
// 				continue;
// 			}

// 			MAINLOG_L1("Checkpoint 7");

// 			// cJSON *status = cJSON_GetObjectItem(responseJSON, "status");
// 			cJSON *message = cJSON_GetObjectItem(responseJSON, "message");
// 			cJSON *invoiceUrl = cJSON_GetObjectItem(responseJSON, "invoiceUrl");
// 			MAINLOG_L1("Checkpoint 8");

// 			if (invoiceUrl == NULL || invoiceUrl->valuestring == NULL) {
// 				invoiceUrl = cJSON_CreateString("https://www.google.com");
// 			}

// 			MAINLOG_L1("invoice url = %s", invoiceUrl->valuestring);

// 			if(invoiceUrl != NULL && invoiceUrl->valuestring != NULL) {
// 				// AppPlayTip("Payment Success");
// 			    int ret = QREncodeString(invoiceUrl, 3, 3, QRBMP, 3);
// 				if (ret == 0) {
// 					ScrCls_Api(); 
// 					ScrDisp_Api(LINE2, 0, "E-Receipt", CDISP);     
// 					ScrDispImage_Api(QRBMP, 30, 65);         
// 					for (int i = 30; i > 0; i--) {
// 						char buf[4]; 
// 						if (i >= 100) {	
// 							buf[0] = '9';
// 							buf[1] = '9';
// 							buf[2] = '\0';
// 						} else if (i >= 10) {
// 							buf[0] = '0' + (i / 10);
// 							buf[1] = '0' + (i % 10);
// 							buf[2] = '\0';
// 						} else {
// 							buf[0] = '0' + i;
// 							buf[1] = '\0';
// 						}
// 						ScrDisp_Api(LINE1, 0, "          ", CDISP);        // clear old number
// 						ScrDisp_Api(LINE1, 0, buf, CDISP);                // show countdown
// 						Delay_Api(1000);                                  // wait 1 second
// 					}
// 					DispMainFace();
// 					break;
// 				}
				
// 			}

// 			if (message != NULL && strcmp(message->valuestring, "OK") == 0) {
// 				// ScrCls_Api();
// 				// ScrDisp_Api(LINE6, 0, "Payment Received!", CDISP);
// 				// WaitEnterAndEscKey_Api(12);
// 				MAINLOG_L1("response message OK");
// 				break;
// 				// continue;
// 			}

// 			if (message != NULL && strcmp(message->valuestring, "TRY AGAIN") == 0) {
// 				ScrCls_Api();
// 				ScrDisp_Api(LINE5, 0, "ERROR", CDISP);
// 				ScrDisp_Api(LINE7, 0, "Please Restart NFC", CDISP);
// 				ScrDisp_Api(LINE8, 0, "System!", CDISP);
// 				break;
// 			}

// 			MAINLOG_L1("Checkpoint 9");
// 		} else {
// 			MAINLOG_L1("Card NFC error: %d", ret);
// 			break;
// 		}

// 		MAINLOG_L1("Checkpoint 10");
// 	}
	
// 		free(response);
// 		free(data);
// 		free(serialNumber);
// }


void QRCodeDisp()
{
	u8 OutBuf[1024];
	int ret;
	struct _LCDINFO lcdInfo;

	memset(&lcdInfo, 0, sizeof(lcdInfo));
	ScrGetInfo_Api(&lcdInfo);

	memset(OutBuf, 0, sizeof(OutBuf));
	strcpy(OutBuf, "https://www.vanstone.com.cn/en");
	ret = QREncodeString(OutBuf, 3, 3, QRBMP, 2.5);
	ScrCls_Api();
	scrSetBackLightMode_lib(2, 1000);
	ScrDispImage_Api(QRBMP, 0, 10);

}

 void generatePartnerReference(char *buffer, size_t bufferLen)
{
    if (buffer == NULL || bufferLen == 0) {
        return;
    }

    unsigned char rawTime[8] = {0};
    char timestamp[20] = {0};

    GetSysTime_Api(rawTime);
    BcdToAsc_Api(timestamp, rawTime, 14);

    snprintf(buffer, bufferLen, "AISINO-%s", timestamp);
}


void DynamicNfcMenu(void)
{
    unsigned char amountBuf[16] = {0};
    char formattedAmount[32] = {0};
    int digitCount;
    int amountValue;

    while (1) {
        ScrCls_Api();
        ScrDisp_Api(LINE1, 0, "Dynamic NFC", CDISP);
        ScrDisp_Api(LINE2, 0, "Masukkan Nominal", CDISP);
        ScrBrush_Api();

        digitCount = inputNumber(amountBuf, 4, 1, LINE4, 0, CDISP);
        if (digitCount < 0) {
            ScrCls_Api();
            ScrDisp_Api(LINE1, 0, "Transaksi dibatalkan", CDISP);
            WaitEnterAndEscKey_Api(5);
            return;
        }
        if (digitCount == 0) {
            ScrCls_Api();
            ScrDisp_Api(LINE1, 0, "Nominal Tidak", CDISP);
            ScrDisp_Api(LINE2, 0, "Boleh Kosong", CDISP);
            WaitEnterAndEscKey_Api(5);
            continue;
        }

        if (digitCount >= (int)sizeof(amountBuf)) {
            digitCount = sizeof(amountBuf) - 1;
        }
        amountBuf[digitCount] = '\0';

        amountValue = atoi((char *)amountBuf);
        if (amountValue < 1) {
            ScrCls_Api();
            ScrDisp_Api(LINE1, 0, "Pastikan Jumlah Lebih", CDISP);
            ScrDisp_Api(LINE2, 0, "Dari 1 Rupiah", CDISP);
            WaitEnterAndEscKey_Api(5);
            continue;
        }
        break;
    }

    formatRupiah((char *)amountBuf, formattedAmount);
    MAINLOG_L1("Dynamic NFC amount = %s (raw=%s)", formattedAmount, amountBuf);

    char partnerReference[80] = {0};
    generatePartnerReference(partnerReference, sizeof(partnerReference));
    saveSSID("/ext/partner_ref_pos.txt", partnerReference);
    MAINLOG_L1("Dynamic NFC partnerReference = %s", partnerReference);

    CardNFC(partnerReference, amountValue, "");
}


// int hitCallbackApi(const char *partnerReferenceNo, const char *serialNumber, char *responseOut)
// {
//     static u8 packData[RECEIVE_BUF_SIZE] = {0};
//     int packLen = 0;
//     int ret = 0;

//     portClose_lib(10);
//     int portOpenRet = portOpen_lib(10, NULL);
//     Delay_Api(20);
//     MAINLOG_L1("portOpen_lib ret = %d", portOpenRet);
//     if (portOpenRet != 0) {
//         MAINLOG_L1("ERROR: gagal buka port");
//         return -1;
//     }
//     portFlushBuf_lib(10);
//     MAINLOG_L1("Port dibuka dan buffer di-flush");

//     // ===== Connect ke server =====
// 	memset(&tmsEntry, 0, sizeof(tmsEntry));
// 	tmsEntry.protocol = PROTOCOL;
// 	strcpy(tmsEntry.domain, DOMAIN);
// 	strcpy(tmsEntry.port, PORT);
// 	ret = dev_connect(&tmsEntry, 5);  // timeout 5 detik

//     if (ret != 0) {
//         MAINLOG_L1("ERROR: dev_connect gagal, ret = %d", ret);
//         dev_disconnect();
//         return -1;
//     }
//     MAINLOG_L1("dev_connect sukses");

//     // ===== Buat JSON request =====
//     cJSON *root = cJSON_CreateObject();
//     if (!root) {
//         MAINLOG_L1("ERROR: gagal create cJSON object");
//         dev_disconnect();
//         return -1;
//     }

//     cJSON_AddStringToObject(root, "partnerReferenceNo", partnerReferenceNo);
//     cJSON_AddStringToObject(root, "serialNumber", serialNumber);

//     char *bodyStr = cJSON_PrintUnformatted(root);
//     if (!bodyStr) {
//         MAINLOG_L1("ERROR: gagal print JSON");
//         cJSON_Delete(root);
//         dev_disconnect();
//         return -1;
//     }

//     int dataLen = strlen(bodyStr);
//     MAINLOG_L1("JSON Body = %s", bodyStr);
//     MAINLOG_L1("Data length = %d", dataLen);

//     // ===== Build HTTP Request =====
//     char urlPath[128];
//     sprintf(urlPath, "POST /transactions-services/nobu-mpm/query-qris");

//     memset(packData, 0, sizeof(packData));
//     sprintf((char *)packData, "%s HTTP/1.1\r\n", urlPath);
//     sprintf((char *)(packData + strlen((char *)packData)), "Host: %s\r\n", DOMAIN);
//     strcat((char *)packData, "Connection: Keep-Alive\r\n");
//     strcat((char *)packData, "Content-Type: application/json\r\n");
//     sprintf((char *)(packData + strlen((char *)packData)), "Content-Length: %d\r\n", dataLen);
//     strcat((char *)packData, "User-Agent: Apache-HttpClient/4.3.5 (java 1.5)\r\n");
//     strcat((char *)packData, "Accept-Encoding: gzip,deflate\r\n\r\n");
//     memcpy(packData + strlen((char *)packData), bodyStr, dataLen);

//     int headerLen = strlen((char *)packData);
//     packLen = headerLen + dataLen;

//     free(bodyStr);
//     cJSON_Delete(root);

//     MAINLOG_L1("HTTP Request built, total length = %d", packLen);
//     MAINLOG_L1("Contents of packData before dev_send:\n%s", packData);
//     MAINLOG_L1("packLen being sent = %d", packLen);

//     // ===== Kirim request =====
//     ret = dev_send(packData, packLen);
//     MAINLOG_L1("dev_send returned = %d", ret);
//     if (ret != 0) {
//         MAINLOG_L1("ERROR: dev_send failed, ret = %d", ret);
//         dev_disconnect();
//         return ret;
//     }

//     // ===== Terima response =====
//     int recvLen = dev_recv(packData, RECEIVE_BUF_SIZE, 10);
//     if (recvLen <= 0) {
//         MAINLOG_L1("ERROR: dev_recv gagal, recvLen = %d", recvLen);
//         dev_disconnect();
//         return -1;
//     }

//     packData[recvLen] = '\0';
//     MAINLOG_L1("Full HTTP Response:\n%s", packData);

//     // ===== Copy JSON response =====
//     char *json_start = strchr((char *)packData, '{');
//     if (!json_start) {
//         MAINLOG_L1("ERROR: JSON response tidak ditemukan");
//         dev_disconnect();
//         return -1;
//     }

//     strcpy(responseOut, json_start);
//     MAINLOG_L1("responseOut = %s", responseOut);

// 	// ===== Parse JSON untuk cek status =====
//     cJSON *jsonResp = cJSON_Parse(json_start);
//     if (!jsonResp) {
//         MAINLOG_L1("ERROR: gagal parse JSON response");
//         dev_disconnect();
//         return -1;
//     }

//     cJSON *status = cJSON_GetObjectItem(jsonResp, "status");
//     if (!status || strcmp(status->valuestring, "success") != 0) {
//         // Jika status bukan "success", kembalikan error
//         cJSON_Delete(jsonResp);
//         dev_disconnect();
//         return -1;
//     }

//     cJSON_Delete(jsonResp);

//     // ===== Tutup koneksi =====
//     // dev_disconnect();
//     return 0;
// }


void DispMainFace(void)
{
	ScrCls_Api();
	scrSetBackLightMode_lib(2, 1000);

	char g_timezone_str[16] = {0};

	// int fileTimeZone = GetFileSize_Api("/ext/timezone.txt");

	// if (fileTimeZone > 0)
	// {
	// 	MAINLOG_L1("timezone.txt size = %d, reading content...", fileTimeZone);
	// 	int ret2 = ReadFile_Api("/ext/timezone.txt", g_timezone_str, 0, &fileTimeZone);
	// 	g_timezone_str[fileTimeZone] = '\0';
	
	// 	MAINLOG_L1("timezone.txt isi = %s, ret = %d", g_timezone_str, ret2);
	// 	// setTimeZone(g_timezone_str);
	
	// }

	int fileLenTZ = GetFileSize_Api("/ext/timezone.txt");
	MAINLOG_L1("timezone.txt size = %d", fileLenTZ);
	
	if (fileLenTZ > 0 && fileLenTZ < sizeof(g_timezone_str)) {
		int ret5 = ReadFile_Api("/ext/timezone.txt", g_timezone_str, 0,&fileLenTZ);
		g_timezone_str[fileLenTZ] = '\0';
	
		MAINLOG_L1("ReadFile_Api timezone.txt ret=%d len=%d isi=%s", ret5, fileLenTZ, g_timezone_str);
	
		setTimeZone(g_timezone_str);
	}

	if (G_sys_param.sound_level < 0) {
        G_sys_param.sound_level = 0;
        saveParam();
    } else if (G_sys_param.sound_level > 5) {
        G_sys_param.sound_level = 5;
        saveParam();
    }
    int fileLen = GetFileSize_Api("/ext/qr_static.txt");
    if (fileLen > 0) {
		int readLen = fileLen;
		if (readLen >= (int)sizeof(g_qr_static)) readLen = (int)sizeof(g_qr_static) - 1;
		int ret = ReadFile_Api("/ext/qr_static.txt", g_qr_static, 0, &readLen);
		g_qr_static[readLen] = '\0';
		MAINLOG_L1("ReadFile_Api qr_static.txt ret = %d, fileLen = %d, readLen = %d", ret, fileLen, readLen);
		mainlog_chunked("qr_static.txt isi ", g_qr_static);
		{
			cJSON *tmpRoot = cJSON_Parse(g_qr_static);
			if (tmpRoot) {
				char *pretty = cJSON_Print(tmpRoot);
				if (pretty) {
					mainlog_chunked("qr_static.txt pretty ", pretty);
					free(pretty);
				}
				cJSON_Delete(tmpRoot);
			}
		}
		if (fileLen > readLen) {
			MAINLOG_L1("qr_static.txt truncated: fileLen=%d buf=%d", fileLen, (int)sizeof(g_qr_static));
		}
    } else {
        g_qr_static[0] = '\0';
    }

    int fileLen2 = GetFileSize_Api("/ext/aisino_title.txt");
    if (fileLen2 > 0) {
        int ret = ReadFile_Api("/ext/aisino_title.txt", g_aisino_title, 0, &fileLen2);
        MAINLOG_L1("ReadFile_Api aisino_title.txt ret = %d, len = %d, isi = %s", ret, fileLen2, g_aisino_title);
        g_aisino_title[fileLen2] = '\0';
    } else {
        g_aisino_title[0] = '\0';
    }

	// const char *mp3Path = "/ext/eng/payment_receivee.mp3";
    // int sz = GetFileSize_Api((char*)mp3Path);
    // if (sz <= 0) {
    //     MAINLOG_L1("[MP3] NOT FOUND or empty: %s (GetFileSize=%d)", mp3Path, sz);
    // } else {
    //     MAINLOG_L1("[MP3] FOUND: %s (size=%d bytes)", mp3Path, sz);
    // }
	
	// If MP3 assets are missing but a TTS zip was pushed by POS Download Tool
	// to /ext/, extract it once to make /ext/tts/*.mp3 available.
	{
		const char *zipCandidates[] = {
			"/ext/tts5_adr.zip",
			"/ext/TTS5_ADR.ZIP",
			"/ext/tts5.zip",
			"/ext/TTS5.ZIP",
			"/ext/downFile.zip",
			"/ext/q161pro.zip",
			"/ext/tms/tts5_adr.zip",
			"/ext/tms/downFile.zip",
		};
		const char *ttsProbeMp3 = "/ext/tts5/dua.mp3";
		static int lastProbeSz = 0x7fffffff;
		static int lastZipSz = 0x7fffffff;
		static int lastZipBadSz = 0x7fffffff;
		static int listedExtOnce = 0;

		int probeSz = GetFileSize_Api((char*)ttsProbeMp3);
		if (probeSz <= 0) {
			const char *foundZip = NULL;
			int zipSz = 0;
			for (unsigned int i = 0; i < (sizeof(zipCandidates) / sizeof(zipCandidates[0])); i++) {
				int sz = GetFileSize_Api((char*)zipCandidates[i]);
				if (sz > 0) {
					foundZip = zipCandidates[i];
					zipSz = sz;
					break;
				}
			}
			int zipBadSz = GetFileSize_Api((char*)"/ext/tts5_adr.zip.bad");
			if (probeSz != lastProbeSz || zipSz != lastZipSz || zipBadSz != lastZipBadSz) {
				MAINLOG_L1("[TTS] probe=%s size=%d; zip=%s size=%d; bad=%s size=%d",
					ttsProbeMp3, probeSz, foundZip ? foundZip : "(not found)", zipSz, "/ext/tts5_adr.zip.bad", zipBadSz);
				lastProbeSz = probeSz;
				lastZipSz = zipSz;
				lastZipBadSz = zipBadSz;
			}
			if (foundZip != NULL && zipSz > 0) {
				char badPath[96];
				memset(badPath, 0, sizeof(badPath));
				sprintf(badPath, "%s.bad", foundZip);

				MAINLOG_L1("[TTS] zip found: %s (size=%d). extracting to /ext/ ...", foundZip, zipSz);
				int unzipRet = fileunZip_lib((unsigned char*)foundZip, (unsigned char*)"/ext/");
				MAINLOG_L1("[TTS] fileunZip_lib ret=%d", unzipRet);
				if (unzipRet == 0) {
					int delRet = DelFile_Api((unsigned char*)foundZip);
					MAINLOG_L1("[TTS] DelFile_Api zip ret=%d", delRet);
				} else {
					int rnRet = ReNameFile_Api((unsigned char*)foundZip, (unsigned char*)badPath);
					MAINLOG_L1("[TTS] unzip failed; ReNameFile_Api ret=%d -> %s", rnRet, badPath);
				}
			} else {
				if (!listedExtOnce) {
					listedExtOnce = 1;
					MAINLOG_L1("[TTS] zip not found in known paths; listing /ext/ ...");
					folderFileLog((unsigned char*)"/ext/");
					MAINLOG_L1("[TTS] listing /ext/tms/ ...");
					folderFileLog((unsigned char*)"/ext/tms/");
				}
			}
		}
	}

	
	const char *p1 = "/ext/tts5/pembayaran_diterima.mp3";
	const char *p2 = "/ext/tts5/satu.mp3";
	const char *p3 = "/ext/tts5/dua.mp3";
	const char *p4 = "/ext/tts5/seratus.mp3";
	const char *p5 = "/ext/tts5/seribu.mp3";
	const char *p6 = "/ext/tts5/hubungkan_wifi.mp3";
	const char *p7 = "/ext/tts5/koneksi_berhasil.mp3";

	MAINLOG_L1("[MP3] size eng=%d", GetFileSize_Api((char*)p1));
	MAINLOG_L1("[MP3] size en=%d", GetFileSize_Api((char*)p2));
	MAINLOG_L1("[MP3] size english=%d", GetFileSize_Api((char*)p3));
	MAINLOG_L1("[MP3] size seratus=%d", GetFileSize_Api((char*)p4));
	MAINLOG_L1("[MP3] size seribu=%d", GetFileSize_Api((char*)p5));
	MAINLOG_L1("[MP3] size wifi=%d", GetFileSize_Api((char*)p6));
	MAINLOG_L1("[MP3] size koneksi berhasil=%d", GetFileSize_Api((char*)p7));
    unsigned char *qrStr;
    const char *title;

	int fileLenType = GetFileSize_Api("/ext/qr_home_type.txt");
	if (fileLenType > 0 && fileLenType < (int)sizeof(g_qr_home_type)) {
		int ret = ReadFile_Api("/ext/qr_home_type.txt", g_qr_home_type, 0, &fileLenType);
		g_qr_home_type[fileLenType] = '\0';
		MAINLOG_L1("ReadFile_Api qr_home_type.txt ret=%d len=%d isi=%s", ret, fileLenType, g_qr_home_type);
	} else if (g_qr_home_type[0] == '\0') {
		strncpy(g_qr_home_type, "static", sizeof(g_qr_home_type) - 1);
		g_qr_home_type[sizeof(g_qr_home_type) - 1] = '\0';
	}

	int fileLenApiUrl = GetFileSize_Api("/ext/api_url.txt");
	if (fileLenApiUrl > 0 && fileLenApiUrl < (int)sizeof(g_api_url)) {
		int ret = ReadFile_Api("/ext/api_url.txt", g_api_url, 0, &fileLenApiUrl);
		g_api_url[fileLenApiUrl] = '\0';
		MAINLOG_L1("ReadFile_Api api_url.txt ret=%d len=%d isi=%s", ret, fileLenApiUrl, g_api_url);
		mainlog_chunked("api_url.txt isi ", g_api_url);
	}
	int fileLenApiHeader = GetFileSize_Api("/ext/api_header.txt");
	if (fileLenApiHeader > 0 && fileLenApiHeader < (int)sizeof(g_api_header)) {
		int ret = ReadFile_Api("/ext/api_header.txt", g_api_header, 0, &fileLenApiHeader);
		g_api_header[fileLenApiHeader] = '\0';
		MAINLOG_L1("ReadFile_Api api_header.txt ret=%d len=%d isi=%s", ret, fileLenApiHeader, g_api_header);
	}

	char dynamicJson[RECVPACKLEN] = {0};
	char extractedDynamicQr[1024] = {0};
	int haveDynamicQr = g_have_dynamic_qr_last;
	if (strcmp(g_qr_home_type, "dynamic") == 0 && g_api_url[0] && g_qr_static[0]) {
		cJSON *body = NULL;
		{
			cJSON *qrStaticObj = cJSON_Parse(g_qr_static);
			if (qrStaticObj && cJSON_IsObject(qrStaticObj)) {
				body = qrStaticObj; 
			} else {
				if (qrStaticObj) cJSON_Delete(qrStaticObj);
				body = cJSON_CreateObject();
				cJSON_AddStringToObject(body, "qr_static", g_qr_static);
			}
		}
		http_connection_active = 1;
		int dret = httpPostJsonToFullUrl(dynamicJson, sizeof(dynamicJson), g_api_url, g_api_header, body);
		http_connection_active = 0;
		cJSON_Delete(body);
		MAINLOG_L1("dynamicHome: http ret=%d", dret);

		if (dret == 0 && dynamicJson[0]) {
			cJSON *root = cJSON_Parse(dynamicJson);
			if (root) {
				const char *keys[] = {"encryptedData", "encrypted_data", "qr", "qr_string", "qr_dynamic", "qris", "qr_data", "data", "result"};
				for (int i = 0; i < (int)(sizeof(keys) / sizeof(keys[0])); i++) {
					cJSON *it = cJSON_GetObjectItem(root, keys[i]);
					if (it && cJSON_IsString(it) && it->valuestring && it->valuestring[0]) {
						strncpy(extractedDynamicQr, it->valuestring, sizeof(extractedDynamicQr) - 1);
						extractedDynamicQr[sizeof(extractedDynamicQr) - 1] = '\0';
						break;
					}

					if (it && cJSON_IsObject(it)) {
						cJSON *it2 = cJSON_GetObjectItem(it, "encryptedData");
						if (!it2) it2 = cJSON_GetObjectItem(it, "encrypted_data");
						if (!it2) it2 = cJSON_GetObjectItem(it, "qr");
						if (!it2) it2 = cJSON_GetObjectItem(it, "qr_string");
						if (!it2) it2 = cJSON_GetObjectItem(it, "qris");
						if (it2 && cJSON_IsString(it2) && it2->valuestring && it2->valuestring[0]) {
							strncpy(extractedDynamicQr, it2->valuestring, sizeof(extractedDynamicQr) - 1);
							extractedDynamicQr[sizeof(extractedDynamicQr) - 1] = '\0';
							break;
						}
					}
				}
				cJSON_Delete(root);

				if (extractedDynamicQr[0]) {
					strncpy(g_dynamic_qr_last, extractedDynamicQr, sizeof(g_dynamic_qr_last) - 1);
					g_dynamic_qr_last[sizeof(g_dynamic_qr_last) - 1] = '\0';
					g_have_dynamic_qr_last = 1;
					haveDynamicQr = 1;
					MAINLOG_L1("dynamicHome: extracted encryptedData len=%d", (int)strlen(g_dynamic_qr_last));
				} else {
					MAINLOG_L1("dynamicHome: no encryptedData in response, keep last");
				}
			} else {
				MAINLOG_L1("dynamicHome: JSON parse gagal, keep last");
			}
		} else if (dret != 0) {
			MAINLOG_L1("dynamicHome: http error ret=%d, keep last", dret);
		} else {
			MAINLOG_L1("dynamicHome: empty response, keep last");
		}
	}

	if (g_qr_static[0] == '\0' && g_aisino_title[0] == '\0') {
        qrStr = "www.uruz.id";
        title = "URUZ TECH";
        int ret = QREncodeString(qrStr, 3, 3, QRBMP, 2.9);
        ScrClsRam_Api();
        ScrDispRam_Api(LINE4, 0, title, CDISP);
        ScrDispImage_Api(QRBMP, 92, 110);
        // ScrDispRam_Api(LINE9, 0, App_Msg.Version, CDISP);
        ScrBrush_Api();
    } else {
		char qrBuffer[512];
		const char baseUrl[] = "http://tableqr.uruz.id/tableqr/#/order?params=";
		// const char baseUrl[] = "http://cool.uruz.id/tableqr/#/order?params=";
		if (strcmp(g_qr_home_type, "dynamic") == 0 && haveDynamicQr && g_dynamic_qr_last[0]) {
			snprintf(qrBuffer, sizeof(qrBuffer), "%s%s", baseUrl, g_dynamic_qr_last);
    		qrStr = qrBuffer;

			MAINLOG_L1("Displaying DYNAMIC home QR: %s", qrStr);
		} else {
			qrStr = g_qr_static[0] ? g_qr_static : "www.uruz.id";
		}
        title = g_aisino_title[0] ? g_aisino_title : "URUZ TECH";
		double qrSize = (strlen(qrStr) < 20) ? 4.8 : 2.9;
        int ret = QREncodeString(qrStr, 3, 3, QRBMP, qrSize);
        ScrClsRam_Api();
        ScrDispRam_Api(LINE2, 0, title, CDISP);
		int qrX = 30;
		int qrY = 60;
		size_t qrLen = (qrStr != NULL) ? strlen((const char *)qrStr) : 0;
		if (qrLen <= 320) {
			qrX = 60;
			qrY = 60;
		}
		ScrDispImage_Api(QRBMP, qrX, qrY);
        // ScrDispRam_Api(LINE9, 0, App_Msg.Version, CDISP);
        ScrBrush_Api();
	}
}

int WaitEvent(void)
{
	u8 Key;
	int TimerId;

	TimerId = TimerSet_Api();
	while (1)
	{
		if (TimerCheck_Api(TimerId, 30 * 1000) == 1)
		{
			SysPowerStand_Api();
			return 0xfe;
		}
		Key = GetKey_Api();
		if (Key != 0)
			return Key;
	}

	return 0;
}
#define TIMEOUT -2




#ifndef VOLUME_BAR_LINE
  #ifdef LINE12
    #define VOLUME_BAR_LINE LINE12
  #elif defined(LINE11)
    #define VOLUME_BAR_LINE LINE11
  #elif defined(LINE10)
    #define VOLUME_BAR_LINE LINE10
  #else
    #define VOLUME_BAR_LINE 10
  #endif
#endif

#ifndef VOLUME_ICON_X
  #define VOLUME_ICON_X 0     
#endif
#ifndef VOLUME_ICON_Y
  #define VOLUME_ICON_Y 200   
#endif

#ifndef VOL_ICON0
  #define VOL_ICON0 "VOL0.bmp"
  #define VOL_ICON1 "VOL1.bmp"
  #define VOL_ICON2 "VOL2.bmp"
  #define VOL_ICON3 "VOL3.bmp"
  #define VOL_ICON4 "VOL4.bmp"
  #define VOL_ICON5 "VOL5.bmp"
#endif

#ifndef SCREEN_COLS
	// Estimated character columns per line for centering; adjust if your device differs
	#define SCREEN_COLS 32
#endif

#ifndef MENU_UP_TEXT
  #define MENU_UP_TEXT   "UP  Volume Up"
#endif
#ifndef MENU_DOWN_TEXT
  #define MENU_DOWN_TEXT "DOWN  Volume Down"
#endif


static int isArrowUpKey(int key) {
    int match = 0;
#ifdef UP
    if (key == UP) match = 1;
#endif
#ifdef KEY_UP
    if (key == KEY_UP) match = 1;
#endif
#ifdef VK_UP
    if (key == VK_UP) match = 1;
#endif
    if (key == 0x26) match = 1;           
    if (match) MAINLOG_L1("[VOL] isArrowUpKey matched key=%d (0x%02X)", key, key);
    return match;
}

static int isArrowDownKey(int key) {
    int match = 0;
#ifdef DOWN
    if (key == DOWN) match = 1;
#endif
#ifdef KEY_DOWN
    if (key == KEY_DOWN) match = 1;
#endif
#ifdef VK_DOWN
    if (key == VK_DOWN) match = 1;
#endif
    if (key == 0x28) match = 1;          
    if (match) MAINLOG_L1("[VOL] isArrowDownKey matched key=%d (0x%02X)", key, key);
    return match;
}

// static void showVolumeBar(void) {
//     char line[64];
//     char bar[8] = {0};
//     int lvl = G_sys_param.sound_level;

//     if (lvl < 0) lvl = 0;
//     if (lvl > 5) lvl = 5;

//     for (int i = 0; i < 5; ++i) {
//         bar[i] = (i < lvl) ? '=' : '-';
//     }

//     const char *label;
//     switch (lvl) {
//         case 0: label = "Mute"; break;
//         case 1: label = "Low";  break;
//         case 2: label = "Low+"; break;
//         case 3: label = "Med";  break;
//         case 4: label = "High"; break;
//         default: label = "Max"; break; // lvl=5
//     }

//     snprintf(line, sizeof(line), "Volume [%s] %d/5 %s", bar, lvl, label);

//     ScrClrLine_Api(VOLUME_BAR_LINE, VOLUME_BAR_LINE);
//     ScrDisp_Api(VOLUME_BAR_LINE, 0, line, CDISP);
//     ScrBrush_Api();

//     MAINLOG_L1("[VOL] showVolumeBar level=%d line='%s'", lvl, line);
// }


void PlayTipIfAudible(const char *msg) {
	if (G_sys_param.sound_level > 0) {
		if (real_AppPlayTip) real_AppPlayTip((char *)msg);
		else MAINLOG_L1("[VOL] No real_AppPlayTip available, cannot play tip='%s'", msg);
	} else {
		MAINLOG_L1("[VOL] Muted, suppress tip='%s'", msg);
	}
}

void BeepIfAudible(int times) {
	if (G_sys_param.sound_level > 0) {
		
		Beep_Api((unsigned char)times);
	} else {
		MAINLOG_L1("[VOL] Muted, suppress beep x%d", times);
	}
}

static int g_volumeHotkeysEnabled = 0;

static void showVolumeBar(void) {
    char line[64];
    char bar[8] = {0};
    int lvl = G_sys_param.sound_level;
    if (lvl < 0) lvl = 0;
    if (lvl > 5) lvl = 5;
    for (int i = 0; i < 5; ++i) {
        bar[i] = (i < lvl) ? '=' : '-';
    }
    const char *label;
    switch (lvl) {
        case 0: label = "Mute"; break;
        case 1: label = "Low";  break;
        case 2: label = "Low+"; break;
        case 3: label = "Med";  break;
        case 4: label = "High"; break;
        default: label = "Max"; break;
    }
    const char *icons[6] = { VOL_ICON0, VOL_ICON1, VOL_ICON2, VOL_ICON3, VOL_ICON4, VOL_ICON5 };
    const char *icon = icons[lvl];
    snprintf(line, sizeof(line), "Volume [%s] %d/5 %s", bar, lvl, label);
	// Move down one line and center horizontally
	int centerCol = 0;
	int maxCols = SCREEN_COLS;
	int len = (int)strlen(line);
	if (len < maxCols) {
		centerCol = (maxCols - len) / 2;
		if (centerCol < 0) centerCol = 0;
	}
	ScrClrLine_Api(VOLUME_BAR_LINE + 1, VOLUME_BAR_LINE + 1);
	ScrDisp_Api(VOLUME_BAR_LINE + 1, centerCol, line, CDISP);
    int fsize = GetFileSize_Api(icon);
    if (fsize > 0) {
        ScrDispImage_Api(icon, VOLUME_ICON_X, VOLUME_ICON_Y);
        MAINLOG_L1("[VOL] Icon '%s' shown lvl=%d", icon, lvl);
    } else {
        MAINLOG_L1("[VOL] Icon '%s' missing lvl=%d", icon, lvl);
    }
    ScrBrush_Api();
    MAINLOG_L1("[VOL] showVolumeBar lvl=%d text='%s'", lvl, line);
}

static int handleVolumeHotkey(int key) {
    int before = G_sys_param.sound_level;
    int handled = 0;
    if (isArrowUpKey(key)) {
        if (G_sys_param.sound_level < 5) {
            G_sys_param.sound_level++;
            saveParam();
            if (before == 0)
                PlayTipIfAudible("Unmute");
            else
                PlayTipIfAudible("Volume up");
            MAINLOG_L1("[VOL] UP before=%d after=%d", before, G_sys_param.sound_level);
        } else {
            PlayTipIfAudible("Max volume");
            MAINLOG_L1("[VOL] UP at max=%d", before);
        }
        handled = 1;
    } else if (isArrowDownKey(key)) {
        if (G_sys_param.sound_level > 0) {
            G_sys_param.sound_level--;
            saveParam();
            if (G_sys_param.sound_level == 0) {
                MAINLOG_L1("[VOL] DOWN -> mute (before=%d)", before);
            } else {
                PlayTipIfAudible("Volume down");
                MAINLOG_L1("[VOL] DOWN before=%d after=%d", before, G_sys_param.sound_level);
            }
        } else {
            MAINLOG_L1("[VOL] DOWN already muted");
        }
        handled = 1;
    }
    if (handled) showVolumeBar();
    return handled;
}
int ShowMenuItem(const char *Title, const char *menu[], u8 ucLines, u8 ucStartKey, u8 ucEndKey, int IsShowX, u8 ucTimeOut)
{
	MAINLOG_L1("ucStartKey = %d", ucStartKey);
	MAINLOG_L1("ucEndKey = %d", ucEndKey);

	u8 IsShowTitle, cur_screen, OneScreenLines, Cur_Line, i, t;
	int nkey;
	char dispbuf[50];

	memset(dispbuf, 0, sizeof(dispbuf));

	if (Title != NULL)
	{
		IsShowTitle = 1;
		OneScreenLines = 12;
	}
	else
	{
		IsShowTitle = 0;
		OneScreenLines = 13;
	}
	IsShowX -= 1;
	cur_screen = 0;

	while (1)
	{
		ScrClsRam_Api();
		if (IsShowTitle)
			ScrDisp_Api(LINE1, 0, (char *)Title, CDISP);
		Cur_Line = LINE1 + IsShowTitle;

		for (i = 0; i < OneScreenLines; i++)
		{
			t = i + cur_screen * OneScreenLines;
			if (t >= ucLines || menu[t] == NULL) //
			{
				break;
			}
			memset(dispbuf, 0, sizeof(dispbuf));
			strcpy(dispbuf, menu[t]);
			ScrDispRam_Api(Cur_Line++, 0, dispbuf, FDISP);
		}

		if (g_volumeHotkeysEnabled) {
			showVolumeBar();
		}

		ScrBrush_Api();
		MAINLOG_L1("after ScrBrush_Api");
		nkey = WaitAnyKey_Api(ucTimeOut);
		MAINLOG_L1("WaitAnyKey_Api aa:%d", nkey);
		if (g_volumeHotkeysEnabled && handleVolumeHotkey(nkey)) {
			MAINLOG_L1("[MENU] Volume hotkey consumed key=%d (0x%02X), kembali redraw menu", nkey, nkey);
            continue;
        }

		if (nkey == ESC) {
            MAINLOG_L1("[MENU] ESC ditekan, keluar menu");
            return nkey;
        }
        if (nkey == TIMEOUT) {
            MAINLOG_L1("[MENU] Timeout (-2), keluar menu");
            return nkey;
        }
        if ((nkey >= ucStartKey) && (nkey <= ucEndKey)) {
            MAINLOG_L1("[MENU] Pilih item angka=%d rentang=[%d..%d]", nkey, ucStartKey, ucEndKey);
            return nkey;
        }

        if (nkey != 0) {
            MAINLOG_L1("[MENU] Key tidak dikenali key=%d (0x%02X) diabaikan", nkey, nkey);
        }

		// switch (nkey)
		// {
		// case ESC:
		// case TIMEOUT:
		// 	return nkey;
		// default:
		// 	if ((nkey >= ucStartKey) && (nkey <= ucEndKey))
		// 		return nkey;
		// 	break;
		// }
	};
}

void KeepMainLcdAlive(void)
{
    static int counter = 0;
    counter++;
	
    if (counter >= 200) {
        counter = 0;
        ScrBrush_Api();  
    }
}

// When set, SelectMainMenu() will return so MenuThread can show DispMainFace.
static volatile int g_exit_to_mainface = 0;



void MenuThread()
{
    while (1)
    {
		g_exit_to_mainface = 0;
        DispMainFace();
		
		int reason = mqttMainThreadV2();
		MAINLOG_L1("[MenuThread] mqttMainThreadV2 reason=%d", reason);
		KeepMainLcdAlive();
		if (reason == 1) {
			SelectMainMenu();
		}
		
		Delay_Api(100);
		
    }
}

int exists_in_truth_values(const char *value, const char *truth_values[], size_t truth_size)
{
	for (size_t i = 0; i < truth_size; i++)
	{
		if (strcmp(truth_values[i], value) == 0)
		{
			return 1;
		}
	}
	return 0; 
}

int find_index_in_cJSON_array(cJSON *array, cJSON *item)
{
	int index = 0;
	cJSON *element;
	cJSON_ArrayForEach(element, array)
	{
		if (element == item)
		{
			return index;
		}
		index++;
	}
	return -1; 
}

void remove_invalid_items_from_json(cJSON *json_array, const char *truth_values[], size_t truth_size)
{
	int index = 0;
	cJSON *item = NULL;

	for (int i = cJSON_GetArraySize(json_array) - 1; i >= 0; i--)
	{
		item = cJSON_GetArrayItem(json_array, i);
		if (!exists_in_truth_values(item->valuestring, truth_values, truth_size))
		{
			cJSON_DeleteItemFromArray(json_array, i);
		}
	}
}

static void VolumeUpFromMain(void) {
	if (G_sys_param.sound_level >= 5) {
		PlayTipIfAudible("Max volume");
	} else {
		int before = G_sys_param.sound_level;
		G_sys_param.sound_level++;
		saveParam();
		if (before == 0)
			PlayTipIfAudible("Unmute");
		else
			PlayTipIfAudible("Volume up");
	}
	showVolumeBar();
}

static void VolumeDownFromMain(void) {
	if (G_sys_param.sound_level <= 0) {
		MAINLOG_L1("[VOL] Already muted");
	
	} else {
		G_sys_param.sound_level--;
		saveParam();
		if (G_sys_param.sound_level == 0) {
			MAINLOG_L1("[VOL] Mute activated");
		} else {
			PlayTipIfAudible("Volume down");
		}
	}
	showVolumeBar();
}

void SelectMainMenu(void)
{

	ScrBrush_Api();
	char resultJSON;
	int ret;
	unsigned char recv[512];
	RTC_time rtcTime;
	int nSelcItem = 1;
	int PackLen = 0;

	unsigned char outData[64], outKSN[32], data[25000 + 1];
	memset(outData, 0, sizeof(outData));
	memset(outKSN, 0, sizeof(outKSN));

	while (1)
	{
		// struktur json enabled_menu
		// {
		// 	"enabled_menu": ["POS QR", "Dynamic QR", "Sync Data", "Setting Wifi", "List Transaction", "Serial Number", "Update App", "Static QR"]
		// }

		cJSON *enabled_menu_array_orig = cJSON_GetObjectItem(enabled_menu, "enabled_menu");
		cJSON *enabled_menu_array = cJSON_Duplicate(enabled_menu_array_orig, 1);

		remove_invalid_items_from_json(enabled_menu_array, pszItems, pszItemsCount);

		// print enabled_menu_array json
		char *json_str = cJSON_Print(enabled_menu_array);
		MAINLOG_L1("enabled_menu json_str = %s", json_str);
		free(json_str);

		int enabled_menu_size = cJSON_GetArraySize(enabled_menu_array);
		MAINLOG_L1("enabled_menu_size = %d", enabled_menu_size);

		// char menus[TOTAL_MENU][50]; // menampung string menu yang ditampilkan
		char *menus[TOTAL_MENU];
		char *excluded_menus[TOTAL_MENU];
		char *included_menus[TOTAL_MENU];

		for (int i = 0; i < TOTAL_MENU; ++i) {
			menus[i] = (char *)malloc(sizeof(char) * 50);
			excluded_menus[i] = (char *)malloc(sizeof(char) * 50);
			included_menus[i] = (char *)malloc(sizeof(char) * 50);
		}

		UT_array *menu_functions_used;
		utarray_new(menu_functions_used, &ut_ptr_icd);

		// masukkin ke excluded menus
		int excluded_menu_size = 0;
		for (int i = 0; i<TOTAL_MENU; ++i) {
			if (strcmp(pszItems[i], "Setting Wifi") == 0 ||
				strcmp(pszItems[i], "Sync Data") == 0 ||
				strcmp(pszItems[i], "Update App") == 0 ||
				strcmp(pszItems[i], "Version App") == 0 ||
				strcmp(pszItems[i], "Card") == 0) {
				strcpy(excluded_menus[excluded_menu_size], pszItems[i]);

				++excluded_menu_size;
			}
		}

		// masukking ke included menus
		int included_menu_size = 0;
		for (int i = 0; i<enabled_menu_size; ++i) {
			cJSON *item = cJSON_GetArrayItem(enabled_menu_array, i);

			if (strcmp(item->valuestring, "Setting Wifi") == 0 ||
				strcmp(item->valuestring, "Sync Data") == 0 ||
				strcmp(item->valuestring, "Update App") == 0 ||
				strcmp(item->valuestring, "Version App") == 0 ||
				strcmp(item->valuestring, "Card") == 0 ||
				strcmp(item->valuestring, "POS QR") == 0) {
				continue;
			}
				strcpy(included_menus[included_menu_size], item->valuestring);
				++included_menu_size;
		}

		int display_count = 0;     
		int selectable_count = 0; 

		for (int i = 0; i < included_menu_size; ++i) {
			char *item = included_menus[i];

			for (int j = 0; j < TOTAL_MENU; ++j) {
				if (strcmp(pszItems[j], item) == 0) {
					// Number only selectable items
					sprintf(menus[display_count], "%d. %s", selectable_count + 1, pszItems[j]);
					MAINLOG_L1("Masukkin Menu (selectable) %d = %s", display_count, menus[display_count]);

					utarray_push_back(menu_functions_used, &menu_functions_list[j]);
					MAINLOG_L1("Masukkin Function idx=%d = %s", selectable_count, pszItems[j]);

					++display_count;
					++selectable_count;
					break;
				}
			}
		}

		MAINLOG_L1("selectable_count (after included) = %d", selectable_count);

		for (int i = 0; i < excluded_menu_size; ++i) {
			char *item = excluded_menus[i];

			for (int j = 0; j < TOTAL_MENU; ++j) {
				if (strcmp(pszItems[j], item) == 0) {
					sprintf(menus[display_count], "%d. %s", selectable_count + 1, pszItems[j]);
					MAINLOG_L1("Masukkin Menu (selectable) %d = %s", display_count, menus[display_count]);

					utarray_push_back(menu_functions_used, &menu_functions_list[j]);
					MAINLOG_L1("Masukkin Function idx=%d = %s", selectable_count, pszItems[j]);

					++display_count;
					++selectable_count;

					if (strcmp(pszItems[j], "Update App") == 0) {
						sprintf(menus[display_count], "%d. Settings Volume", selectable_count + 1);
						// strcpy(menus[display_count], "Settings Volume");
						MAINLOG_L1("Masukkin Info-Only %d = %s", display_count, menus[display_count]);
						func_ptr settings_volume_func = SelectSettingsMenu;
                        utarray_push_back(menu_functions_used, &settings_volume_func);
						++display_count;
						++selectable_count;
					}

					break;
				}
			}
		}

		nSelcItem = ShowMenuItem(pszTitle, menus, display_count, DIGITAL1, DIGITAL1 + selectable_count - 1, 0, 60);
		MAINLOG_L1("Selected menu number = %d", nSelcItem);

		//		char sound_string[1000];
		//		numberToWords(1234567, sound_string);
		//		strcat(sound_string, " rupiah");
		//
		//		MAINLOG_L1("SOUND PLAYED: %s", sound_string);
		//		AppPlayTip(sound_string);

		switch (nSelcItem)
		{
		case DIGITAL1:
			( *((func_ptr*) utarray_eltptr(menu_functions_used, 0)) )();
			break;
		case DIGITAL2:
			( *((func_ptr*) utarray_eltptr(menu_functions_used, 1)) )();
			break;
		case DIGITAL3:
			( *((func_ptr*) utarray_eltptr(menu_functions_used, 2)) )();
			break;
		case DIGITAL4:
			( *((func_ptr*) utarray_eltptr(menu_functions_used, 3)) )();
			break;
		case DIGITAL5:
			( *((func_ptr*) utarray_eltptr(menu_functions_used, 4)) )();
			break;
		case DIGITAL6:
			( *((func_ptr*) utarray_eltptr(menu_functions_used, 5)) )();
			break;
		case DIGITAL7:
			( *((func_ptr*) utarray_eltptr(menu_functions_used, 6)) )();
			break;
		case DIGITAL8:
			if (utarray_len(menu_functions_used) >= 8) { ( *((func_ptr*) utarray_eltptr(menu_functions_used, 7)) )(); }
			break;
		case DIGITAL9:
			if (utarray_len(menu_functions_used) >= 9) { ( *((func_ptr*) utarray_eltptr(menu_functions_used, 8)) )(); }
			break;
		// NOTE: If menu grows beyond 9 items, extend switch for DIGITAL10+, etc.
		case ESC:
			return;
		default:
			break;
		}

		// If a flow requested returning to main face (e.g., after invoice), exit menu loop.
		if (g_exit_to_mainface) {
			MAINLOG_L1("[MENU] Exit to main face requested");
			g_exit_to_mainface = 0;
			return;
		}

		ScrDispRam_Api(12, 0, App_Msg.Version, CDISP);
		
		cJSON_Delete(enabled_menu_array);
		utarray_free(menu_functions_used);
		for (int i = 0; i < TOTAL_MENU; ++i) {
			free(menus[i]);
			free(excluded_menus[i]);
			free(included_menus[i]);
		}
	}

}

void downloadUpdate()
{
	ScrCls_Api();
	MAINLOG_L1("ABC, 1023423");
	set_tms_download_flag(1);
}

// void listTransaction()
// {
// 	ScrClsRam_Api();
// 	ScrDisp_Api(LINE1, 0, "List Transaction", CDISP);
// 	char *input_json = "| | | {\"data\":[{\"id\":\"111\",\"tanggal\":\"12/06/24\",\"status\":\"0\",\"jam\":\"15:20\"},{\"id\":\"112\",\"tanggal\":\"12/06/24\",\"status\":\"0\",\"jam\":\"15:20\"}]} + + +";

// 	char *json_string = preprocessJsonString(input_json);
// 	MAINLOG_L1("parsing JSON:%s", json_string);
// 	cJSON *json = cJSON_Parse(json_string);

// 	if (json == NULL)
// 	{
// 		MAINLOG_L1("Error parsing JSON: %s\n", cJSON_GetErrorPtr());
// 		free(json_string); // Free dynamically allocated memory
// 		return;
// 	}
// 	MAINLOG_L1("Parsed JSON:\n%s\n", cJSON_Print(json));
// 	cJSON_Delete(json);
// 	free(json_string);
// 	return;
// }

static void showInvoiceQR(const char *tanggal, const char *amountRaw, const char *invoice) {
    if (!invoice || !*invoice) {
        ScrClsRam_Api();
        ScrDisp_Api(LINE1, 0, "Invoice kosong", CDISP);
        ScrBrush_Api();
        Delay_Api(2000);
        return;
    }
    char amtFmt[32] = {0};
    if (amountRaw && *amountRaw) {
        formatRupiah(amountRaw, amtFmt);
    } else {
        strcpy(amtFmt, "0");
    }
    int qrRet = QREncodeString(invoice, 3, 3, QRBMP, 3);
    ScrClsRam_Api();
    ScrDisp_Api(LINE1, 0, "Invoice QR", CDISP);
    ScrDisp_Api(LINE2, 0, tanggal ? tanggal : "-", CDISP);
    char amtLine[48];
    snprintf(amtLine, sizeof(amtLine), "Rp. %s", amtFmt);
    ScrDisp_Api(LINE3, 0, amtLine, CDISP);
    if (qrRet == 0) {
        ScrDispImage_Api(QRBMP, 45, 75);
    } else {
        ScrDisp_Api(LINE5, 0, "QR gagal", CDISP);
    }
    ScrDisp_Api(11, 0, "[ESC] Kembali", CDISP);
    ScrBrush_Api();
    WaitEnterAndEscKey_Api(120);
}


static void renderTxnPage(cJSON *arr, int page, int perPage) {
    int total = cJSON_GetArraySize(arr);
    int start = page * perPage;
    int end = start + perPage;
    if (end > total) end = total;

    ScrClsRam_Api();
    char header[48];
    snprintf(header, sizeof(header), "List Transaction");
    ScrDisp_Api(LINE1, 0, header, CDISP);
    ScrDisp_Api(LINE2, 0, " Pilih [1-5]", CDISP);
    ScrDisp_Api(LINE3, 0, "Tgl        Amount", CDISP);
    int line = LINE4;
    for (int i = start; i < end; ++i) {
        cJSON *item = cJSON_GetArrayItem(arr, i);
        if (!item) break;


        cJSON *tanggal = cJSON_GetObjectItem(item, "trans_date");
        cJSON *amount  = cJSON_GetObjectItem(item, "amount");

        char amtRaw[32] = {0};
        if (amount && amount->valuestring) {
            const char *src = amount->valuestring;
            int j = 0;
            for (int k = 0; src[k] != '\0' && j < (int)sizeof(amtRaw)-1; ++k) {
                if (src[k] >= '0' && src[k] <= '9') {
                    amtRaw[j++] = src[k];
                } else if (src[k] == '.' || src[k] == ',') {
                    break;
                }
            }
            if (j == 0) strcpy(amtRaw, "0");
        } else {
            strcpy(amtRaw, "0");
        }

        char amtFmt[24] = "-";
        if (amtRaw[0]) {
            char tmp[24] = {0};
            formatRupiah(amtRaw, tmp);
            snprintf(amtFmt, sizeof(amtFmt), "%s", tmp);
        }

        char tglShown[16] = "-";
        if (tanggal && tanggal->valuestring) {
            const char *td = tanggal->valuestring;
            if (strlen(td) >= 10) {
                memcpy(tglShown, td, 10);
                tglShown[10] = '\0';
            } else {
                snprintf(tglShown, sizeof(tglShown), "%s", td);
            }
        }

        char lineBuf[72];
        snprintf(lineBuf, sizeof(lineBuf), "%-10s Rp. %-12s", tglShown, amtFmt);
        ScrDisp_Api(line++, 0, lineBuf, CDISP);
    }
	ScrDisp_Api(11, 0, "[ESC] Kembali", CDISP);

    ScrBrush_Api();
}


void listTransaction()
{
	ScrClsRam_Api();
    ScrDisp_Api(LINE1, 0, "List Transaction", CDISP);
    ScrDisp_Api(LINE2, 0, "Loading...", CDISP);
    ScrBrush_Api();
    char serialNumber[256] = {0};
    int snLen = GetFileSize_Api("/ext/serial.txt");
    if (snLen > 0 && snLen < (int)sizeof(serialNumber)) {
        ReadFile_Api("/ext/serial.txt", serialNumber, 0, &snLen);
        serialNumber[snLen] = '\0';
    }

    char url[256];
    if (serialNumber[0]) {
        snprintf(url, sizeof(url),
                 "/transactions-services/transactions/listTransactionAisino?serialNumber=%s",
                 serialNumber);
    } else {
        snprintf(url, sizeof(url),
                 "/transactions-services/transactions/listTransactionAisino");
    }

    cJSON *dummyObj = cJSON_CreateObject(); 
    char apiResp[RECVPACKLEN] = {0};
    int packLen = 0;
	http_connection_active = 1;
	int httpRet = httpRequestJSON(&packLen, apiResp, url, "GET", dummyObj);
	http_connection_active = 0;
    cJSON_Delete(dummyObj);

    MAINLOG_L1("listTransaction GET httpRet=%d resp=%s", httpRet, apiResp);

    cJSON *root = NULL;
    cJSON *data = NULL;
    if (httpRet == 0) {
        root = cJSON_Parse(apiResp);
        if (root) {
            if (cJSON_IsArray(root)) {
                data = root;
            } else {
                data = cJSON_GetObjectItem(root, "data");
                if (!data) {
                    cJSON *result = cJSON_GetObjectItem(root, "result");
                    if (result) data = cJSON_GetObjectItem(result, "data");
                }
            }
        }
    }

    if (!data || !cJSON_IsArray(data)) {
        const char *fallback =
            "{\"data\":["
            "{\"trans_date\":\"2025-11-10 15:27:45\",\"amount\":\"1000\",\"invoice_url\":\"https://inv.example.com/i/111\"},"
            "{\"trans_date\":\"2025-11-10 15:16:31\",\"amount\":\"250000\",\"invoice_url\":\"https://inv.example.com/i/112\"},"
            "{\"trans_date\":\"2025-11-10 14:44:20\",\"amount\":\"3300\",\"invoice_url\":\"https://inv.example.com/i/113\"}"
            "]}";
        MAINLOG_L1("Fallback dummy JSON");
        if (root) cJSON_Delete(root);
        root = cJSON_Parse(fallback);
        if (!root) {
            ScrClsRam_Api();
            ScrDisp_Api(LINE1, 0, "List Transaction", CDISP);
            ScrDisp_Api(LINE3, 0, "Parse gagal", CDISP);
            ScrBrush_Api();
            Delay_Api(2000);
            return;
        }
        data = cJSON_GetObjectItem(root, "data");
    }

    int perPage = 6;
    int page = 0;
    int total = cJSON_GetArraySize(data);
    if (total == 0) {
        ScrClsRam_Api();
        ScrDisp_Api(LINE1, 0, "List Transaction", CDISP);
        ScrDisp_Api(LINE3, 0, "Tidak ada transaksi", CDISP);
        ScrBrush_Api();
        if (root && root != data) cJSON_Delete(root);
        Delay_Api(2000);
        return;
    }
    int totalPages = (total + perPage - 1) / perPage;
	KBFlush_Api();
    while (1) {
        renderTxnPage(data, page, perPage);
        int key = WaitAnyKey_Api(60);
        if (key == ESC || key == TIMEOUT) break;
		if (key == TIMEOUT || key == 0) continue;
        if (key == ENTER) { page = (page + 1) % totalPages; continue; }

        int selectedIdx = -1;
#ifdef DIGITAL1
        if (key >= DIGITAL1 && key < DIGITAL1 + perPage) selectedIdx = (key - DIGITAL1);
#endif
        if (selectedIdx == -1 && key >= '1' && key <= '6') selectedIdx = (key - '1');
        if (selectedIdx >= 0) {
            int globalIdx = page * perPage + selectedIdx;
            if (globalIdx < total) {
                cJSON *item = cJSON_GetArrayItem(data, globalIdx);
                if (item) {
                    cJSON *tanggal = cJSON_GetObjectItem(item, "trans_date");
                    cJSON *amount  = cJSON_GetObjectItem(item, "amount");
                    cJSON *invoice = cJSON_GetObjectItem(item, "invoice_url");

                    char amtClean[32] = "0";
                    if (amount && amount->valuestring) {
                        const char *src = amount->valuestring;
                        int j = 0;
                        for (int k = 0; src[k] != '\0' && j < (int)sizeof(amtClean)-1; ++k) {
                            if (src[k] >= '0' && src[k] <= '9') amtClean[j++] = src[k];
                            else if (src[k] == '.' || src[k] == ',') break;
                        }
                        if (j == 0) strcpy(amtClean, "0");
                    }

                    showInvoiceQR(
                        (tanggal && tanggal->valuestring) ? tanggal->valuestring : "-",
                        amtClean,
                        (invoice && invoice->valuestring) ? invoice->valuestring : ""
                    );
                }
            }
        }
    }

    if (root && root != data) cJSON_Delete(root);
    return;
}


char *preprocessJsonString(char *input)
{
	char *processed = strdup(input); // Duplicate the input string
	char *ptr = processed;

	// Remove "|" characters
	char *pipe;
	while ((pipe = strchr(ptr, '|')) != NULL)
	{
		memmove(pipe, pipe + 1, strlen(pipe));
	}

	// Remove "+" characters
	char *plus;
	while ((plus = strchr(ptr, '+')) != NULL)
	{
		memmove(plus, plus + 1, strlen(plus));
	}

	return processed;
}

void StaticQR()
{
	ScrClsRam_Api();
	ScrDisp_Api(LINE1, 0, "Static QR Nobu", CDISP);
	memset(&tmsEntry, 0, sizeof(tmsEntry));
	int ret = 0;
	unsigned char recv[512];
	RTC_time rtcTime;
	int nSelcItem = 1;
	int PackLen = 0;
	char numStr[5];
	dev_disconnect();
	memset(&tmsEntry, 0, sizeof(tmsEntry));
	tmsEntry.protocol = PROTOCOL;
	strcpy(tmsEntry.domain, DOMAIN);
	strcpy(tmsEntry.port, PORT);
	MAINLOG_L1("TMS: nembak api dev_connect() hasil connect= %d", ret);
	if (ret < 0)
	{
		dev_disconnect();
		ScrCls_Api();
		ScrDisp_Api(LINE1, 0, "Gagal konek Pastikan", CDISP);
		ScrDisp_Api(LINE2, 0, "Device Terhubung", CDISP);
		ScrDisp_Api(LINE3, 0, "Dengan Internet", CDISP);
		WaitEnterAndEscKey_Api(5);
		return;
	}

	t_sBuf = malloc(SENDPACKLEN);
	if (t_sBuf == NULL)
	{
		MAINLOG_L1("!!! t_sBuf == NULL, MALLOC FAILED !!!");
		return _TMS_E_MALLOC_NOTENOUGH;
	}

	t_rBuf = malloc(RECVPACKLEN);
	if (t_rBuf == NULL)
	{
		MAINLOG_L1("!!! t_rBuf == NULL, MALLOC FAILED !!!");
		free(t_sBuf);

		return _TMS_E_MALLOC_NOTENOUGH;
	}
	t_rBufQR = malloc(RECVPACKLEN);
	if (t_rBufQR == NULL)
	{
		MAINLOG_L1("!!! t_rBuf == NULL, MALLOC FAILED !!!");
		free(t_rBufQR);

		return _TMS_E_MALLOC_NOTENOUGH;
	}
	memset(t_sBuf, 0, SENDPACKLEN);
	memset(t_rBufQR, 0, SENDPACKLEN);
	ScrCls_Api();
	ScrDisp_Api(1, 0, "Create QR...", LDISP);
	ret = httpPost(t_sBuf, &PackLen, t_rBufQR, "0");
	MAINLOG_L1("TMS: nembak api httpPost() hasil ret= %d", ret);
	if (ret == 0)
	{
		dev_disconnect();
		QRDispTestNobu(t_rBufQR, numStr, "static");
	}
	else
	{
		dev_disconnect();
		ScrDisp_Api(1, 0, "Gagal Membuat QR", CDISP);
		WaitEnterAndEscKey_Api(5);
	}
	dev_disconnect();
	free(t_rBufQR);
	free(t_sBuf);
	free(t_rBufQR2);
	free(t_sBuf2);
}
void testMqtt()
{
	MAINLOG_L1("testMqtt");
	ScrClsRam_Api();
	ScrDisp_Api(LINE1, 0, "Mqtt", CDISP);
	mQTTMainThread("payment", 0);
	if (G_sys_param.con == 1) {
		MAINLOG_L1("[testMqtt] Exit requested (con=1), return to main face");
		G_sys_param.con = 0;
		g_exit_to_mainface = 1;
		return;
	}
	ScrBrush_Api();
}

void QRpos()
{
	MAINLOG_L1("QRpos");
	char *param = "POS";

	ScrClsRam_Api();
	ScrDisp_Api(LINE1, 0, "POS QR", CDISP);
	// ScrDisp_Api(LINE1, 0, "Waiting QR ...", CDISP);
	if (strcmp((char *)param, "POS") == 0)
	{
		dev_disconnect();
		mQTTMainThread("payment-pos", 0);
		if (G_sys_param.con == 1) {
			MAINLOG_L1("[QRpos] Exit requested (con=1), return to main face");
			G_sys_param.con = 0;
			g_exit_to_mainface = 1;
			return;
		}
	}

	ScrBrush_Api();
}

void SyncData(void)
{
	dev_disconnect();

	char resultJSON;
	int ret = 0;
	unsigned char recv[512];
	RTC_time rtcTime;
	int nSelcItem = 1;

	memset(&tmsEntry, 0, sizeof(tmsEntry));
	tmsEntry.protocol = PROTOCOL;
	strcpy(tmsEntry.domain, DOMAIN);
	strcpy(tmsEntry.port, PORT);

	MAINLOG_L1("Protocol = %d", tmsEntry.protocol);
	MAINLOG_L1("Domain = %s", tmsEntry.domain);
	MAINLOG_L1("PORT = %s", tmsEntry.port);

	ScrCls_Api();
	ScrDisp_Api(1, 0, "Sync...", LDISP);

	ret = dev_connect(&tmsEntry, 5);
	MAINLOG_L1("TMS: nembak api dev_connect() hasil connect= %d", ret);
	if (ret < 0)
	{
		dev_disconnect();
		ScrCls_Api();
		ScrDisp_Api(LINE1, 0, "Gagal konek Pastikan", CDISP);
		ScrDisp_Api(LINE2, 0, "Device Terhubung", CDISP);
		ScrDisp_Api(LINE3, 0, "Dengan Internet", CDISP);
		WaitEnterAndEscKey_Api(5);
		return;
	}

	// make request
	int   response_length       = 0;
	const char *url             = "/settings-services/settings/syncDataAisino";
	char  response[RECVPACKLEN] = {0};
	
	ret = httpSyncV2JSON(&response_length, response, url, "POST");
	dev_disconnect();
	MAINLOG_L1("TMS: nembak api httpSyncV2JSON hasil ret = %d", ret);
	if (ret != 0)
	{
		ScrCls_Api();
		// ScrDisp_Api(LINE1, 0, "Sync Gagal Pastikan", CDISP);
		// ScrDisp_Api(LINE2, 0, "Serial Number Benar", CDISP);
		ScrDisp_Api(LINE1, 0, "Sync Gagal", CDISP);
		ScrDisp_Api(LINE2, 0, "Mohon Coba Lagi!", CDISP);
		WaitEnterAndEscKey_Api(12);
		return;
	}
	mainlog_chunked("response sync data ", response);

	// Struktur response
	// {
  //   "status": "OK",
  //   "sync_data": {
  //       "id": 0,
  //       "merchant_name": "Uruzdemofnb",
  //       "merchant_status": "0"
  //   },
  //   "sync_menu": {
  //       "enabled_menu": [
  //           "Dynamic QR",
  //           "POS QR",
  //           "Setting Wifi",
  //           "Serial Number",
  //           "Sync Data",
  //           "List Transaction",
  //           "Update App",
  //           "Display QR"
  //       ]
  //   }
	// }

	cJSON *rootJSON = cJSON_Parse(response);
	if (rootJSON == NULL) {
		MAINLOG_L1("Error parsing JSON: %s\n", cJSON_GetErrorPtr());
		return;
	}

	// Some backends wrap the actual payload in a string field called "response".
	// That embedded JSON sometimes uses 0xDD (shown as 'Ý') instead of '"'.
	cJSON *responseJSON = rootJSON;
	cJSON *parsedResponseJSON = NULL;
	{
		cJSON *embedded = cJSON_GetObjectItem(rootJSON, "response");
		if (embedded) {
			if (cJSON_IsString(embedded) && embedded->valuestring) {
				char *sanitized = sanitize_embedded_json_quotes(embedded->valuestring);
				if (sanitized) {
					parsedResponseJSON = cJSON_Parse(sanitized);
					free(sanitized);
				}
				if (parsedResponseJSON) {
					responseJSON = parsedResponseJSON;
				} else {
					MAINLOG_L1("SyncData: failed to parse embedded response JSON: %s", cJSON_GetErrorPtr());
				}
			} else if (cJSON_IsObject(embedded)) {
				// If it's already an object, use it directly.
				responseJSON = embedded;
			}
		}
	}

	mainlog_chunked("JSON to parse ", response);

	MAINLOG_L1("responseJSON ptr = %p", (void *)responseJSON);

	MAINLOG_L1("Checkpoint 1");

	cJSON *sync_data = cJSON_GetObjectItem(responseJSON, "sync_data");
	cJSON *sync_menu = cJSON_GetObjectItem(responseJSON, "sync_menu");
	// cJSON *sync_settings = cJSON_GetObjectItem(responseJSON, "sync_settings");
	if (!sync_data || !sync_menu) {
		MAINLOG_L1("SyncData: missing required fields (sync_data=%s, sync_menu=%s)", sync_data ? "ok" : "null", sync_menu ? "ok" : "null");
		ScrCls_Api();
		ScrDisp_Api(LINE1, 0, "Sync Gagal", CDISP);
		ScrDisp_Api(LINE2, 0, "Data Tidak Valid", CDISP);
		WaitEnterAndEscKey_Api(10);
		if (parsedResponseJSON) cJSON_Delete(parsedResponseJSON);
		cJSON_Delete(rootJSON);
		return;
	}

	saveSSID("/ext/qr_static.txt", "");
	g_qr_static[0] = '\0';
	saveSSID("/ext/aisino_title.txt", "");
	g_aisino_title[0] = '\0';

	saveSSID("/ext/merchant_id_nobu.txt", "");
	g_merchant_id_nobu[0] = '\0';
	saveSSID("/ext/external_store_id.txt", "");
	g_external_store_id[0] = '\0';	

	// sync_data
	if(sync_data) {
		cJSON *merchant_id_nobu = cJSON_GetObjectItem(sync_data, "merchant_id_nobu");
		cJSON *external_store_id = cJSON_GetObjectItem(sync_data, "external_store_id");
		if(merchant_id_nobu && merchant_id_nobu->valuestring) {
			strncpy(g_merchant_id_nobu, merchant_id_nobu->valuestring, sizeof(g_merchant_id_nobu)-1);
			g_merchant_id_nobu[sizeof(g_merchant_id_nobu)-1] = '\0';
			int saveMerchantId = saveSSID("/ext/merchant_id_nobu.txt", g_merchant_id_nobu);
			MAINLOG_L1("saveMerchant = %d", saveMerchantId);
		}

		if(external_store_id && external_store_id->valuestring) {
			strncpy(g_external_store_id, external_store_id->valuestring, sizeof(g_external_store_id)-1);
			g_external_store_id[sizeof(g_external_store_id)-1] = '\0';
			int saveStoreId = saveSSID("/ext/external_store_id.txt", g_external_store_id);
			MAINLOG_L1("saveStore = %d", saveStoreId);
		}
	}
	
	// sync settings
	cJSON *sync_settings = cJSON_GetObjectItem(responseJSON, "sync_settings");
	MAINLOG_L1("sync_settings ptr = %p", (void *)sync_settings);
	if (sync_settings) {
		char *sync_settings_dbg = cJSON_PrintUnformatted(sync_settings);
		if (sync_settings_dbg) {
			mainlog_chunked("sync_settings json ", sync_settings_dbg);
			free(sync_settings_dbg);
		}
	}
	
	if (sync_settings) {
		MAINLOG_L1("sync_settings = %s", cJSON_Print(sync_settings));
		cJSON *qr_static = cJSON_GetObjectItem(sync_settings, "qr_static");
		cJSON *timezone = cJSON_GetObjectItem(sync_settings, "timezone");
		cJSON *aisino_title = cJSON_GetObjectItem(sync_settings, "aisino_title");
		cJSON *api_url = cJSON_GetObjectItem(sync_settings, "api_url");
		cJSON *api_header = cJSON_GetObjectItem(sync_settings, "api_header");
		cJSON *qr_home_type = cJSON_GetObjectItem(sync_settings, "qr_home_type");

		if (!qr_static) {
			MAINLOG_L1("qr_static = null");
		} else if (cJSON_IsString(qr_static) && qr_static->valuestring) {
			MAINLOG_L1("qr_static(str) = %s", qr_static->valuestring);
		} else {
			char *qr_static_dbg = cJSON_PrintUnformatted(qr_static);
			if (qr_static_dbg) {
				mainlog_chunked("qr_static(json) ", qr_static_dbg);
				free(qr_static_dbg);
				char *qr_static_pretty = cJSON_Print(qr_static);
				if (qr_static_pretty) {
					mainlog_chunked("qr_static(pretty) ", qr_static_pretty);
					free(qr_static_pretty);
				}
			} else {
				MAINLOG_L1("qr_static = (non-string)");
			}
		}
		MAINLOG_L1("aisino_title = %s", aisino_title ? aisino_title->valuestring : "null");
		MAINLOG_L1("api_url = %s", api_url ? api_url->valuestring : "null");
		MAINLOG_L1("api_header = %s", api_header ? api_header->valuestring : "null");
		MAINLOG_L1("qr_home_type = %s", qr_home_type ? qr_home_type->valuestring : "null");
		MAINLOG_L1("timezone = %s", timezone ? timezone->valuestring : "null");

		// qr_static can be a string or an object; persist as a compact string either way.
		if (qr_static) {
			const char *src = NULL;
			char *tmp = NULL;
			if (cJSON_IsString(qr_static) && qr_static->valuestring) {
				src = qr_static->valuestring;
			} else {
				tmp = cJSON_PrintUnformatted(qr_static);
				src = tmp;
			}
			if (src && src[0]) {
				size_t srcLen = strlen(src);
				if (srcLen >= sizeof(g_qr_static)) {
					MAINLOG_L1("SyncData: qr_static too long (%u), truncating to %u", (unsigned)srcLen, (unsigned)(sizeof(g_qr_static) - 1));
				}
				strncpy(g_qr_static, src, sizeof(g_qr_static)-1);
				g_qr_static[sizeof(g_qr_static)-1] = '\0';
				int saveStatic = saveSSID("/ext/qr_static.txt", g_qr_static);
				MAINLOG_L1("saveStatic = %d", saveStatic);
			}
			if (tmp) free(tmp);
		}
		if (aisino_title && aisino_title->valuestring) {
			strncpy(g_aisino_title, aisino_title->valuestring, sizeof(g_aisino_title)-1);
			g_aisino_title[sizeof(g_aisino_title)-1] = '\0';
			int saveTitle = saveSSID("/ext/aisino_title.txt", g_aisino_title);
			MAINLOG_L1("saveTitle = %d", saveTitle);
		}

		if(api_url && api_url->valuestring) {
			strncpy(g_api_url, api_url->valuestring, sizeof(g_api_url)-1);
			g_api_url[sizeof(g_api_url)-1] = '\0';
			MAINLOG_L1("api_url = %s", g_api_url);
			saveSSID("/ext/api_url.txt", g_api_url);
		}

		if(api_header && api_header->valuestring) {
			strncpy(g_api_header, api_header->valuestring, sizeof(g_api_header)-1);
			g_api_header[sizeof(g_api_header)-1] = '\0';
			MAINLOG_L1("api_header = %s", g_api_header);
			saveSSID("/ext/api_header.txt", g_api_header);
		}

		if (qr_home_type && qr_home_type->valuestring) {
			strncpy(g_qr_home_type, qr_home_type->valuestring, sizeof(g_qr_home_type) - 1);
			g_qr_home_type[sizeof(g_qr_home_type) - 1] = '\0';
			MAINLOG_L1("qr_home_type(saved) = %s", g_qr_home_type);
			saveSSID("/ext/qr_home_type.txt", g_qr_home_type);
		}

		if (timezone && timezone->valuestring) {
			MAINLOG_L1("Timezone from server: '%s'", timezone->valuestring);
			setTimeZone(timezone->valuestring);

			// // MAINLOG_L1("Setting timezone to '%s'", timezone);
			// int tz = atoi(timezone->valuestring);   // convert string ke int
			// MAINLOG_L1("Parsed timezone = %d", tz);
			// int test = sysSetTimezone_lib(tz);
			// // int test = sysSetTimezone_lib(28);
			// if (test != 0) {
			// 	MAINLOG_L1("sysSetTimezone_lib failed with code %d for timezone '%s'", test, timezone->valuestring);
			// }
			// MAINLOG_L1("sysSetTimezone_lib returned %d for timezone '%s'", test, timezone->valuestring);
			// char domain[] = "time.windows.com";
			// ret = wifiCtrl_lib(0, domain, strlen(domain), recv, 512);
			// MAINLOG_L1("wifiCtrl_lib(0) : %d", ret);
			// ret = wifiCtrl_lib(1, domain, strlen(domain), recv, 512);
			// MAINLOG_L1("wifiCtrl_lib(1) : %d", ret);
			// strncpy(g_timezone, tz, sizeof(g_timezone) - 1);
			// g_timezone[sizeof(g_timezone) - 1] = '\0';
			// MAINLOG_L1("timezone(saved) = %s", g_timezone);
			// saveSSID("/ext/timezone.txt", g_timezone);
		}


	}

	MAINLOG_L1("Checkpoint 2");

	// sync data
	cJSON *alias = cJSON_GetObjectItem(sync_data, "id");
	cJSON *merchant_name = cJSON_GetObjectItem(sync_data, "merchant_name");
	cJSON *merchant_status = cJSON_GetObjectItem(sync_data, "merchant_status");

	MAINLOG_L1("Checkpoint 3");
	{
		char aliasTmp[32];
		char statusTmp[32];
		const char *aliasStr = cjson_as_string(alias, aliasTmp, sizeof(aliasTmp));
		const char *nameStr  = cjson_as_string(merchant_name, statusTmp, sizeof(statusTmp));
		// reuse buffer for status after nameStr is used
		const char *statusStr = cjson_as_string(merchant_status, statusTmp, sizeof(statusTmp));

		MAINLOG_L1("alias = %s", aliasStr[0] ? aliasStr : "(empty)");
		MAINLOG_L1("merchant_name = %s", nameStr[0] ? nameStr : "(empty)");
		MAINLOG_L1("merchant_status = %s", statusStr[0] ? statusStr : "(empty)");

		if (aliasStr[0]) saveSSID("/ext/alias.txt", aliasStr);
		if (nameStr[0]) saveSSID("/ext/merchant.txt", nameStr);
		if (statusStr[0]) saveSSID("/ext/status.txt", statusStr);
	}

	MAINLOG_L1("Checkpoint 4");

	// sync menu
	cJSON_Delete(enabled_menu);
	enabled_menu = cJSON_Duplicate(sync_menu, 1);

	if (enabled_menu) {
		char *menu_str_dbg = cJSON_Print(enabled_menu);
		MAINLOG_L1("After SyncData, enabled_menu = %s", menu_str_dbg);
		free(menu_str_dbg);
	}

	MAINLOG_L1("Checkpoint 5");

	char *sync_menu_str = cJSON_Print(enabled_menu);
	saveSSID("/ext/sync_menu.txt", sync_menu_str);
	MAINLOG_L1("sync_menu_str = %s", sync_menu_str);

	MAINLOG_L1("Checkpoint 6");

	if (parsedResponseJSON) cJSON_Delete(parsedResponseJSON);
	cJSON_Delete(rootJSON);
	free(sync_menu_str);

	MAINLOG_L1("Checkpoint 7");

	ScrCls_Api();
	ScrDisp_Api(1, 0, "Sync Berhasil", CDISP);
	WaitEnterAndEscKey_Api(10);
	ScrBrush_Api();
}



// accept JSON as response
int httpSyncV2JSON(int *packLen, char *extracted, const char *url, const char *method)
{
	cJSON *root = cJSON_CreateObject();
	char *out = NULL;
	
	int      dataLen                    = 0;
	int      i                          = 0;
	static unsigned char sendBuf[SENDPACKLEN];
	static unsigned char recvBuf[RECVPACKLEN + 1];
	u8       buf[64]                    = {0};
	u8       tmp[64]                    = {0};
	u8       timestamp[16]              = {0};
	u8       md5src[1024]               = {0};

	unsigned char *serialNumber[2];
	unsigned char result;
	result = PEDReadPinPadSn_Api(serialNumber);
	cJSON_AddStringToObject(root, "id", serialNumber);
	MAINLOG_L1("serial = %s", serialNumber);

	out = cJSON_PrintUnformatted(root);
	dataLen = strlen(out);

	strcat((char *)sendBuf, method);
	strcat((char *)sendBuf, " ");
	strcat((char *)sendBuf, url);
	strcat((char *)sendBuf, " HTTP/1.1\r\n");

	/// ========== TimeStamp & Sign
	memset(timestamp, 0, sizeof(timestamp));
	GetSysTime_Api(tmp);
	BcdToAsc_Api((char *)timestamp, (unsigned char *)tmp, 14);

	memset(tmp, 0x20, sizeof(tmp));
	memset(buf, 0x20, sizeof(buf));

	memcpy(tmp, TmsStruct.sn, strlen(TmsStruct.sn));
	memcpy(buf, timestamp, strlen((char *)timestamp));

	for (i = 0; i < 50; i++)
	{
		tmp[i] ^= buf[i];
	}

	memset(buf, 0x20, sizeof(buf));
	memcpy(buf, "998876511QQQWWeerASDHGJKL", strlen("998876511QQQWWeerASDHGJKL"));

	for (i = 0; i < 50; i++)
	{
		tmp[i] ^= buf[i];
	}
	tmp[50] = 0;

	memcpy(md5src, out, dataLen);
	BcdToAsc_Api((char *)(md5src + dataLen), (unsigned char *)tmp, 100);

	// MD5
	_tms_MDString((char *)md5src, (unsigned char *)buf);

	memset(tmp, 0, sizeof(tmp));
	BcdToAsc_Api((char *)tmp, (unsigned char *)buf, 32);

	sprintf((char *)sendBuf + strlen((char *)sendBuf), "Content-Length: %d\r\n", strlen((char *)out));

	strcat((char *)sendBuf, "Content-Type: application/json\r\n");

	sprintf((char *)sendBuf + strlen((char *)sendBuf), "Host: %s\r\n", DOMAIN);

	strcat((char *)sendBuf, "Connection: Keep-Alive\r\n");

	strcat((char *)sendBuf, "User-Agent: Apache-HttpClient/4.3.5 (java 1.5)\r\n");

	strcat((char *)sendBuf, "Accept-Encoding: gzip,deflate\r\n\r\n");

	memcpy(sendBuf + strlen((char *)sendBuf), out, dataLen);

	*packLen = strlen((char *)sendBuf);
	free(out);
	cJSON_Delete(root);

	int ret = 0;
	MAINLOG_L1("payload length=%d", *packLen);
	MAINLOG_L1("payload head=%.*s", 200, sendBuf);
	MAINLOG_L1("payload length %d = ", *packLen);
	ret = dev_send(sendBuf, *packLen);
	int ret2 = 0;
	MAINLOG_L1("return code dev_send = %d", ret);
	int total = 0;
	while (total < (int)sizeof(recvBuf) - 1) {
		int want = RECEIVE_BUF_SIZE;
		int remain = ((int)sizeof(recvBuf) - 1) - total;
		if (want > remain) want = remain;
		ret2 = dev_recv(recvBuf + total, want, 10);
		if (ret2 <= 0) break;
		total += ret2;
		if (ret2 < want) break;
	}
	recvBuf[total] = '\0';
	MAINLOG_L1("return code dev_recv = %d total=%d", ret2, total);
	mainlog_chunked("response ", (char *)recvBuf);

	if (ret != 0) {
		MAINLOG_L1("dev_send gagal");
		return ret;
	}

	// Find the start of the JSON (first occurrence of '{')
	const char *json_start = strchr((char *)recvBuf, '{');

	if (json_start == NULL) {
		MAINLOG_L1("Error: No JSON found in the response!\n");
		return -1;
	}

	strncpy(extracted, json_start, RECVPACKLEN - 1);
	extracted[RECVPACKLEN - 1] = '\0';
	return 0;
}

// int httpRequestJSON(int *packLen,
// 					char *extracted,
// 					const char *url,
// 					const char *method,
// 					cJSON *body)
// {
// 	dev_disconnect();

// 	memset(&tmsEntry, 0, sizeof(tmsEntry));
// 	tmsEntry.protocol = PROTOCOL;
// 	strcpy(tmsEntry.domain, DOMAIN);
// 	strcpy(tmsEntry.port, PORT);

// 	MAINLOG_L1("Protocol = %d", tmsEntry.protocol);
// 	MAINLOG_L1("Domain = %s", tmsEntry.domain);
// 	MAINLOG_L1("PORT = %s", tmsEntry.port);

// 	int devConnectRet = dev_connect(&tmsEntry, 5);
// 	MAINLOG_L1("TMS: nembak api dev_connect() hasil connect= %d", devConnectRet);
// 	MAINLOG_L1("devConnectRet = %d", devConnectRet);
// 	if (devConnectRet < 0)
// 	{
// 		dev_disconnect();
// 		ScrCls_Api();
// 		ScrDisp_Api(LINE1, 0, "Gagal konek Pastikan", CDISP);
// 		ScrDisp_Api(LINE2, 0, "Device Terhubung", CDISP);
// 		ScrDisp_Api(LINE3, 0, "Dengan Internet", CDISP);
// 		WaitEnterAndEscKey_Api(5);
// 		return -1;
// 	}

// 	// print body content
// 	char *printed = cJSON_Print(body);
// 	if (printed) {
// 		MAINLOG_L1("JSON body = %s", printed);
// 		free(printed);
// 	}

// 	// 1) Serialize the JSON body once
// 	char *out = cJSON_PrintUnformatted(body);
// 	if (!out)
// 	{
// 		MAINLOG_L1("Error: failed to serialize JSON body");
// 		return -1;
// 	}
// 	int dataLen = strlen(out);

// 	// 2) Prepare signature (unchanged from yours, but be SURE none of those routines overflow)
// 	//    ... your timestamp, XOR, MD5 code here ...
// 	//    Assume the result string (hex MD5) ends up in `char signature[33]` (32 hex + NUL).

// 	// 3) Build the HTTP header + blank line in one snprintf()
// 	//    Leave enough room for headers + body; SENDPACKLEN must be big enough!
// 	unsigned char packData[RECEIVE_BUF_SIZE] = {0};
// 	int headerLen = snprintf((char *)packData,
// 							 sizeof(packData),
// 							 "%s %s HTTP/1.1\r\n"
// 							 "Host: %s\r\n"
// 							 "User-Agent: Apache-HttpClient/4.3.5 (java 1.5)\r\n"
// 							 "Connection: Keep-Alive\r\n"
// 							 "Accept-Encoding: gzip,deflate\r\n"
// 							 "Content-Type: application/json\r\n"
// 							 "Content-Length: %d\r\n"
// 							 "\r\n",
// 							 method,
// 							 url,
// 							 DOMAIN,
// 							 dataLen);

// 	if (headerLen < 0 || headerLen + dataLen >= sizeof(packData))
// 	{
// 		MAINLOG_L1("Error: headers too large (%d + %d >= %zu)",
// 				   headerLen, dataLen, sizeof(packData));
// 		free(out);
// 		return -1;
// 	}

// 	// 4) Append the body
// 	memcpy(packData + headerLen, out, dataLen);
// 	packData[headerLen + dataLen] = '\0'; // not strictly needed for send(), but useful for debug

// 	free(out);

// 	*packLen = headerLen + dataLen;
// 	MAINLOG_L1("Sending request:\n%s", packData);

// 	// 5) Send & receive
// 	int ret = dev_send(packData, *packLen);
// 	if (ret != 0)
// 	{
// 		MAINLOG_L1("dev_send failed: %d", ret);
// 		return ret;
// 	}

// 	// memset(packData, 0, sizeof(char) * RECEIVE_BUF_SIZE);
// 	int recvLen = dev_recv(packData, RECEIVE_BUF_SIZE, 10);
// 	MAINLOG_L1("recvLen = %d", recvLen);
// 	if (recvLen <= 0)
// 	{
// 		MAINLOG_L1("dev_recv failed: %d", recvLen);
// 		return recvLen;
// 	}
// 	packData[recvLen] = '\0';
// 	MAINLOG_L1("Response: %s", packData);

// 	// 6) Extract JSON payload
// 	char *json_start = strchr((char *)packData, '{'); 
// 	if (!json_start)
// 	{
// 		MAINLOG_L1("Error: no JSON found in response");
// 		return -1;
// 	}
// 	strcpy(extracted, json_start);
// 	return 0;
// }

// ...existing code...
int httpRequestJSON(int *packLen,
	char *extracted,
	const char *url,
	const char *method,
	cJSON *body)
{
	// Proteksi: jika MQTT aktif, jangan disconnect
	// extern volatile int mqtt_connection_active;
	// if (!mqtt_connection_active) {
		// dev_disconnect();
	// }

    memset(&tmsEntry, 0, sizeof(tmsEntry));
    tmsEntry.protocol = PROTOCOL;
    strcpy(tmsEntry.domain, DOMAIN);
    strcpy(tmsEntry.port, PORT);

	int connRet = dev_connect(&tmsEntry, 5);
	MAINLOG_L1("httpRequestJSON dev_connect ret=%d proto=%d domain=%s port=%s url=%s",
			  connRet, tmsEntry.protocol, tmsEntry.domain, tmsEntry.port, url ? url : "(null)");
	if (connRet < 0) {
		MAINLOG_L1("httpRequestJSON: dev_connect gagal (akan coba recover koneksi & retry)");

#ifdef __WIFI__
		// Attempt to recover WiFi connection once, then retry connect.
		int wret = WifiRecoverConnection();
		MAINLOG_L1("httpRequestJSON: WifiRecoverConnection ret=%d", wret);
#endif

		connRet = dev_connect(&tmsEntry, 8);
		MAINLOG_L1("httpRequestJSON retry dev_connect ret=%d proto=%d domain=%s port=%s",
				  connRet, tmsEntry.protocol, tmsEntry.domain, tmsEntry.port);
		if (connRet < 0) {
			MAINLOG_L1("httpRequestJSON: dev_connect gagal (final)");
			return -1;
		}
	}

    char *out = NULL;
    int dataLen = 0;

    // Body hanya untuk selain GET
    if (method && strcmp(method, "GET") != 0 && body) {
        out = cJSON_PrintUnformatted(body);
        if (!out) {
            MAINLOG_L1("httpRequestJSON: gagal serialize JSON body");
            dev_disconnect();
            return -1;
        }
        dataLen = (int)strlen(out);
    }

    unsigned char packData[RECEIVE_BUF_SIZE + 1];
    memset(packData, 0, sizeof(packData));

    int headerLen = 0;
    if (strcmp(method, "GET") == 0) {
        headerLen = snprintf((char *)packData, sizeof(packData),
                             "%s %s HTTP/1.1\r\n"
                             "Host: %s\r\n"
                             "User-Agent: Apache-HttpClient/4.3.5 (java 1.5)\r\n"
							 "Connection: Close\r\n"
                             "\r\n",
                             method, url, DOMAIN);
    } else {
        headerLen = snprintf((char *)packData, sizeof(packData),
                             "%s %s HTTP/1.1\r\n"
                             "Host: %s\r\n"
                             "User-Agent: Apache-HttpClient/4.3.5 (java 1.5)\r\n"
							 "Connection: Close\r\n"
                             "Accept-Encoding: gzip,deflate\r\n"
                             "Content-Type: application/json\r\n"
                             "Content-Length: %d\r\n"
                             "\r\n",
                             method ? method : "POST", url, DOMAIN, dataLen);
    }

    if (headerLen < 0 || headerLen >= (int)sizeof(packData)) {
        MAINLOG_L1("httpRequestJSON: header terlalu besar");
        if (out) free(out);
        dev_disconnect();
        return -1;
    }

    if (out) {
        if (headerLen + dataLen >= (int)sizeof(packData)) {
            MAINLOG_L1("httpRequestJSON: body terlalu besar");
            free(out);
            dev_disconnect();
            return -1;
        }
        memcpy(packData + headerLen, out, dataLen);
    }

    if (out) free(out);

    *packLen = headerLen + dataLen;
    MAINLOG_L1("httpRequestJSON: kirim %s %s, len=%d", method, url, *packLen);

    int sret = dev_send(packData, *packLen);
    if (sret != 0) {
        MAINLOG_L1("httpRequestJSON: dev_send gagal: %d", sret);
        dev_disconnect();
        return sret;
    }

    int recvLen = dev_recv(packData, RECEIVE_BUF_SIZE, 10);
    if (recvLen <= 0) {
        MAINLOG_L1("httpRequestJSON: dev_recv gagal: %d", recvLen);
        dev_disconnect();
        return recvLen;
    }
    packData[recvLen] = '\0';
    MAINLOG_L1("Response: %s", packData);

    // Ekstrak JSON: cari paling awal '[' atau '{', dan potong di bracket penutup
    char *obj_start = strchr((char *)packData, '{');
    char *arr_start = strchr((char *)packData, '[');
    char *json_start = NULL;
    if (obj_start && arr_start) json_start = (arr_start < obj_start) ? arr_start : obj_start;
    else json_start = obj_start ? obj_start : arr_start;

    if (!json_start) {
        MAINLOG_L1("httpRequestJSON: JSON tidak ditemukan");
        dev_disconnect();
        return -1;
    }

    char closing = (*json_start == '[') ? ']' : '}';
    char *json_end = strrchr(json_start, closing);
    if (!json_end) {
        MAINLOG_L1("httpRequestJSON: bracket penutup JSON tidak ditemukan");
        dev_disconnect();
        return -1;
    }

    size_t json_len = (size_t)(json_end - json_start + 1);
    if (json_len >= (size_t)RECVPACKLEN) {
        MAINLOG_L1("httpRequestJSON: JSON diekstrak terlalu besar len=%u", (unsigned)json_len);
        dev_disconnect();
        return -1;
    }

    memcpy(extracted, json_start, json_len);
    extracted[json_len] = '\0';
    MAINLOG_L1("httpRequestJSON: Extracted JSON len=%u", (unsigned)json_len);

	// Always close the HTTP socket after a request to avoid leaking sockets and
	// to reduce interference with long-lived MQTT connection.
	dev_disconnect();

	// Proteksi: jika MQTT aktif, jangan disconnect
	// if (!mqtt_connection_active) {
		// dev_disconnect();
	// }
    return 0;
}
// ...existing code...

void formatRupiah(const char *number, char *output)
{
	int len = strlen(number);
	int outputIndex = 0;
	int commaCount = (len - 1) / 3;

	// Iterate through the input number string
	for (int i = 0; i < len; ++i)
	{
		// Copy the digit
		output[outputIndex++] = number[i];

		// Insert a period if needed
		if ((len - i - 1) % 3 == 0 && i != len - 1)
		{
			output[outputIndex++] = '.';
		}
	}

	// Null-terminate the output string
	output[outputIndex] = '\0';
}

void DispMainNobu(void)
{
	char TempBuf2[1025];
	int Len2 = 0, ret4 = 0, loc2 = 0;
	int fileLen2 = 0;
	int diff2 = 0;

	memset(TempBuf2, 0, sizeof(TempBuf2));
	portClose_lib(10);
	portOpen_lib(10, NULL);
	portFlushBuf_lib(10);
	fileLen2 = GetFileSize_Api("/ext/status.txt");
	memset(TempBuf2, 0, sizeof(TempBuf2));
	ret4 = ReadFile_Api("/ext/status.txt", TempBuf2, loc2, &fileLen2);
	MAINLOG_L1("readfile = %s", TempBuf2);
	int number = atoi(TempBuf2);
	if (ret4 == 3)
	{
		return;
	}
	if (number == 1)
	{
		MAINLOG_L1("readfile masuk if = %s", TempBuf2);
		ScrClsRam_Api();
		ScrDisp_Api(LINE1, 0, "QR Nobu", CDISP);
		GetScanfTest();
	}
}

// void DispMainNobuSetting(void)
// {
// 	char TempBuf2[1025];
// 	int Len2 = 0, ret2 = 0, loc2 = 0;
// 	int fileLen2 = 0;
// 	int diff2 = 0;

// 	memset(TempBuf2, 0, sizeof(TempBuf2));
// 	portClose_lib(10);
// 	portOpen_lib(10, NULL);
// 	portFlushBuf_lib(10);
// 	fileLen2 = GetFileSize_Api("/ext/serial.txt");
// 	MAINLOG_L1("readfile = %d", fileLen2);
// 	memset(TempBuf2, 0, sizeof(TempBuf2));
// 	ret2 = ReadFile_Api("/ext/serial.txt", TempBuf2, loc2, &fileLen2);
// 	MAINLOG_L1("readfile = %d", ret2);
// 	MAINLOG_L1("readfile = %s", TempBuf2);
// PWD:
// 	ScrCls_Api();
// 	if (ret2 == 0)
// 	{
// 		char combinedText[50]; 
// 		ScrClsRam_Api();
// 		sprintf(combinedText, "Serial Number : %s", TempBuf2);
// 		ScrDisp_Api(LINE1, 0, "Serial Number", CDISP);
// 		ScrDisp_Api(LINE2, 0, TempBuf2, CDISP);
// 		int ret = QREncodeString(TempBuf2, 3, 3, QRBMP, 2.9);
// 		ScrDispImage_Api(QRBMP, 92, 110);
// 		ScrBrush_Api();
// 		WaitEnterAndEscKey_Api(120);
// 	}
// }

void DispMainNobuSetting(void)
{
    char TempBuf2[1025];
    int Len2 = 0, ret2 = 0, loc2 = 0;
    int fileLen2 = 0;
    int diff2 = 0;

    memset(TempBuf2, 0, sizeof(TempBuf2));
    portClose_lib(10);
    portOpen_lib(10, NULL);
    portFlushBuf_lib(10);

    fileLen2 = GetFileSize_Api("/ext/serial.txt");
    MAINLOG_L1("readfile size = %d", fileLen2);

    if (fileLen2 <= 0) {
        ScrClsRam_Api();
        ScrDisp_Api(LINE1, 0, "Serial Number", CDISP);
        ScrDisp_Api(LINE2, 0, "File serial kosong", CDISP);
        ScrBrush_Api();
        WaitEnterAndEscKey_Api(12);
        return;
    }
    if (fileLen2 >= (int)sizeof(TempBuf2)) {
        fileLen2 = (int)sizeof(TempBuf2) - 1;
    }

    ret2 = ReadFile_Api("/ext/serial.txt", TempBuf2, loc2, &fileLen2);
    MAINLOG_L1("ReadFile_Api ret=%d len=%d raw='%s'", ret2, fileLen2, TempBuf2);

PWD:
    ScrCls_Api();
    if (ret2 == 0)
    {
        TempBuf2[fileLen2] = '\0';

        while (fileLen2 > 0) {
            char c = TempBuf2[fileLen2 - 1];
            if (c == '\r' || c == '\n' || c == ' ' || c == '\t') {
                TempBuf2[fileLen2 - 1] = '\0';
                fileLen2--;
            } else {
                break;
            }
        }

        if (TempBuf2[0] == '\0') {
            ScrClsRam_Api();
            ScrDisp_Api(LINE1, 0, "Serial Number", CDISP);
            ScrDisp_Api(LINE2, 0, "Serial kosong", CDISP);
            ScrBrush_Api();
            WaitEnterAndEscKey_Api(12);
            return;
        }

        char combinedText[80];
        snprintf(combinedText, sizeof(combinedText), TempBuf2);

        ScrClsRam_Api();
        ScrDisp_Api(LINE1, 0, "Serial Number", CDISP);
        ScrDisp_Api(LINE2, 0, TempBuf2, CDISP);

        int qrRet = QREncodeString(combinedText, 3, 3, QRBMP, 5.6);
        MAINLOG_L1("QREncodeString ret=%d payload='%s'", qrRet, combinedText);

        if (qrRet == 0) {
            ScrDispImage_Api(QRBMP, 50, 70);
        } else {
            ScrDisp_Api(LINE4, 0, "QR gagal dibuat", CDISP);
        }

        ScrBrush_Api();
        WaitEnterAndEscKey_Api(120);
    }
}

void DispVersionApp(void)
{
	ScrClsRam_Api();
	ScrDisp_Api(LINE1, 0, "Version App", CDISP);
	ScrDisp_Api(LINE3, 0, App_Msg.Version, CDISP);
	ScrBrush_Api();
	WaitEnterAndEscKey_Api(120);
}

void readFilewifi()
{
	char TempBuf[1025];
	int Len = 0, ret = 0, loc = 0;
	int fileLen = 0;
	int diff = 0;

	memset(TempBuf, 0, sizeof(TempBuf));
	portClose_lib(10);
	portOpen_lib(10, NULL);
	portFlushBuf_lib(10);
	fileLen = GetFileSize_Api("/ext/myfile.txt");
	MAINLOG_L1("readfile = %d", fileLen);
	memset(TempBuf, 0, sizeof(TempBuf));
	ret = ReadFile_Api("/ext/myfile.txt", TempBuf, loc, &fileLen);
	MAINLOG_L1("readfile = %d", ret);
	MAINLOG_L1("readfile = %s", TempBuf);
}

void SelectSettingsMenu(void)
{
	int nSelcItem = 1;
	const char *pszTitle = "Settings Volume";
	const char *volumeMenuItems[] = {
		"UP   Volume Up",
		"DOWN Volume Down",
	};

	g_volumeHotkeysEnabled = 1;

	while (1)
	{
		nSelcItem = ShowMenuItem(pszTitle, volumeMenuItems, 2, DIGITAL1, DIGITAL2, 0, 60);
		MAINLOG_L1("ShowMenuItem = %d", nSelcItem);
		switch (nSelcItem)
		{
		case DIGITAL1:
			MAINLOG_L1("[VOL] Digit 1 pressed (info only, no action)");
			continue;
		case DIGITAL2:
			MAINLOG_L1("[VOL] Digit 2 pressed (info only, no action)");
			continue;
		case ESC:
		case TIMEOUT:
			goto exit_settings_menu;
		default:
			break;
		}
	}

exit_settings_menu:
	g_volumeHotkeysEnabled = 0;
	return;
}
void OutputAPDU(char *FileName)
{
	char TempBuf[1025];
	int Len = 0, ret = 0, loc = 0;
	int fileLen = 0;
	int diff = 0;

	memset(TempBuf, 0, sizeof(TempBuf));
	portClose_lib(10);
	portOpen_lib(10, NULL);
	portFlushBuf_lib(10);
	fileLen = GetFileSize_Api(FileName);

	while (loc < fileLen)
	{
		diff = fileLen - loc;
		if (diff > 1024)
		{
			Len = 1024;
		}
		else if (diff <= 1024)
		{
			Len = diff;
		}

		memset(TempBuf, 0, sizeof(TempBuf));
		ret = ReadFile_Api(FileName, TempBuf, loc, &Len);

		if (ret == 0)
		{
			portSends_lib(10, TempBuf, Len);
			Delay_Api(20);
			loc += Len;
		}
		else
		{
			break;
		}
	}

	TipAndWaitEx_Api("finish");
	portClose_lib(10);
	DelFile_Api(FileName);
}

// ***********************************************************   Test Functions **************************************************************

void segmentScreed()
{
	secscrOpen_lib();
	secscrSetBackLightMode_lib(2);
	secscrSetAttrib_lib(4, 1);
	secscrCls_lib();
	secscrPrint_lib(0, 0, 0, "Q161 TMS");
}

void delFolder()
{
	int ret = -1;

	ret = DelFile_Api("/ext/hindi/aaa.mp3");
	TipAndWaitEx_Api("ret = %d", ret);
}

void testKeyValue()
{
	int ret = -1;
	while (1)
	{
		ret = GetKey_Api();
		MAINLOG_L1("GetKey = %d", ret);
	}
}

void AESEncryption()
{
	// The length of data to be encrypted and decrypted should be times of 16

	int ret = -1;
	unsigned char key[32];
	unsigned char data[16 * 3];
	unsigned char encryptedData[64];
	unsigned char decryptedData[16 * 3];
	unsigned char tmp[16 * 3];

	memset(key, 0, sizeof(key));
	memset(data, 0, sizeof(data));
	AscToBcd_Api(key, "11223344556677889900AABBCCDDEEFF00112233445566778899AABBCCDDFFEE", 64);
	AscToBcd_Api(data, "ABCDEF1234567890ABCDEFBCDEAF982FABCDEF1234567890ABCDEFBCDEAF982F7890ABCDEFBCDEAF982FABCDEF123456", 96);

	ret = AES_Api(data, 48, encryptedData, key, 256, 1);
	memset(tmp, 0, sizeof(tmp));
	BcdToAsc_Api(tmp, encryptedData, 2 * sizeof(encryptedData));
	MAINLOG_L1("AES Encrypt = %d, data = %s", ret, tmp);

	ret = AES_Api(encryptedData, 48, decryptedData, key, 256, 0);
	memset(tmp, 0, sizeof(tmp));
	BcdToAsc_Api(tmp, decryptedData, 96);
	MAINLOG_L1("AES Decrypt = %d, data = %s", ret, tmp);
}

void QRDispTest()
{
	int ret;

	unsigned char *qrStr = "upi://pay?pa=staticbp.BJP0000000000113@axisbank&pn=TESTONBOARD&am=1.00&mc=5099&cu=INR&tr=GTZDQR010682024320134924";

	ret = QREncodeString(qrStr, 15, 3, QRBMP, 1.5);
	ScrCls_Api();
	ScrDispImage_Api(QRBMP, 10, 10);

	TipAndWaitEx_Api("Press to show next QR");

	ret = QREncodeString(qrStr, 15, 3, QRBMP, 2);
	ScrCls_Api();
	ScrDispImage_Api(QRBMP, 10, 10);

	TipAndWaitEx_Api("Press to show logo");

	ScrDispImage_Api(AISINO_LOGO, 86, 94);
}

void GetScanfTest()
{
	u8 buf[10];
	memset(buf, 0, sizeof(buf));

	int ret;
	ScrDisp_Api(LINE2, 0, "Input Amount", CDISP);
	//	ScrDisp_Api(LINE3, 0, "And Refrence", CDISP);
	ScrDisp_Api(LINE4, 0, "PLS input Amount", LDISP);
	ret = inputNumber(buf, 4, 1, 3, 0, RDISP);
	MAINLOG_L1("GetScanfTest = %s", buf);
	MAINLOG_L1("GetScanfTest = %d", ret);
	if (ret == 0)
	{
		ScrCls_Api();
		ScrDisp_Api(LINE1, 0, "Pastikan Jumlah Lebih", CDISP);
		ScrDisp_Api(LINE2, 0, "Dari 1 Rupiah", CDISP);
		WaitEnterAndEscKey_Api(120);
		return;
	}
	else if (ret > 0)
	{
		unsigned char outBuf[17];
		unsigned char reference[17];
		char tampil[20];
		memset(outBuf, 0, sizeof(outBuf));
		snprintf(tampil, sizeof(tampil), "Rp. %s", buf);
		ScrCls_Api();
		ScrDisp_Api(LINE1, 0, "QR Nobu", CDISP);
		ScrDisp_Api(LINE2, 0, "Input Amount", CDISP);
		ScrDisp_Api(LINE4, 0, tampil, RDISP);
		ScrDisp_Api(LINE5, 0, "Ref (Optional)", RDISP);
		ret = GetScanfEx_Api(MMI_NUMBER | MMI_LETTER, 0, 16, outBuf, 10000, 5, 5, 20, MMI_LETTER);
		MAINLOG_L1("GetScanfTest = %d", ret);
		memcpy(reference, outBuf + 1, outBuf[0]);
		if (ret == 0x0D)
		{
			prosesQr(buf, reference);
		}
	}
}

/**
 * buffer: buffer to save the input value
 * fontSize:
 *		ScrFontSet_Api(0), ScrFontSet_Api(2): max length = 42
 *		ScrFontSet_Api(1): max length = 32
 * 		ScrFontSet_Api(3), ScrFontSet_Api(4), ScrFontSet_Api(5);: max length = 10
 * dispOnMainScreen:
 * 		0 - don't display on main screen
 * 		1 - display on both of main screen and second screen
 * mainScreenRow: the row to display on main screen
 * mainScreenColum: the start column to display on main screen
 * atr: Align, LDISP, CDISP, RDISP
 */
int inputNumber(unsigned char *buffer, int fontSize, int dispOnMainScreen, int mainScreenRow, int mainScreenColum, unsigned char atr)
{
	int finish = 0;
	int loc = 0;
	int ret = 0;
	int maxLen = 0;
	memset(buffer, '\0', sizeof(buffer));
	char formattedNumber[20];
	char originalFormattedNumber[20];

	secscrOpen_lib();
	secscrSetBackLightMode_lib(2);
	secscrSetAttrib_lib(4, 1);
	secscrCls_lib();

	if (fontSize == 0 || fontSize == 2)
	{
		maxLen = 42;
	}
	else if (fontSize == 1)
	{
		maxLen = 32;
	}
	else if (fontSize == 3 || fontSize == 4 || fontSize == 5)
	{
		maxLen = 10;
	}

	while (finish == 0)
	{
		ret = 0;
		ret = GetKey_Api();

		if ((ret != 0) && (ret != 8) && (ret != 13) && (ret != 27) && (loc >= maxLen))
		{
			BeepIfAudible(1);
			continue;
		}

		switch (ret)
		{
		case '0':
		case '1':
		case '2':
		case '3':
		case '4':
		case '5':
		case '6':
		case '7':
		case '8':
		case '9':
			buffer[loc] = ret;
			loc++;
			formatRupiah(buffer, formattedNumber);
			secscrPrint_lib(0, 0, 0, formattedNumber);
			if (dispOnMainScreen == 1)
			{
				snprintf(originalFormattedNumber, sizeof(originalFormattedNumber), "Rp. %s", formattedNumber);
				ScrDisp_Api(mainScreenRow, mainScreenColum, originalFormattedNumber, atr);
			}
			break;

		case 8: // Delete
			if (loc > 0)
			{
				loc--;
				buffer[loc] = '\0';
				secscrCls_lib();
				ScrClrLine_Api(mainScreenRow, mainScreenRow);

				if (strlen(buffer) > 0)
				{
					formatRupiah(buffer, formattedNumber);
					secscrPrint_lib(0, 0, 0, formattedNumber);
					if (dispOnMainScreen == 1)
					{
						snprintf(originalFormattedNumber, sizeof(originalFormattedNumber), "Rp. %s", formattedNumber);
						ScrDisp_Api(mainScreenRow, mainScreenColum, originalFormattedNumber, atr);
					}
				}
			}
			else
			{
				BeepIfAudible(1);
			}
			break;
		case 13: // confirm
			finish = 1;
			secscrCls_lib();
			if (dispOnMainScreen == 1)
			{
				ScrClrLine_Api(mainScreenRow, mainScreenRow);
			}
			return loc;
		case 27: // Cancel
			memset(buffer, '\0', sizeof(buffer));
			loc = 0;
			finish = 1;
			secscrCls_lib();
			if (dispOnMainScreen == 1)
			{
				ScrClrLine_Api(mainScreenRow, mainScreenRow);
			}
			return -1;
		default:
			break;
		}
	}

	return 0;
}

int prosesQr(char *buf, unsigned char *reference)
{
	char resultJSON;
	int ret = 0;
	unsigned char recv[512];
	RTC_time rtcTime;
	int nSelcItem = 1;
	int PackLen = 0;
	ScrCls_Api();
	ScrDisp_Api(1, 0, "Create QR...", LDISP);
	int condition = 1;

	MAINLOG_L1("GetScanfTest kondisi %d", condition);
	MAINLOG_L1("GetScanfTest berapa lama");
	if (condition == 1)
	{
		dev_disconnect();
		memset(&tmsEntry, 0, sizeof(tmsEntry));
		tmsEntry.protocol = PROTOCOL;
		strcpy(tmsEntry.domain, DOMAIN);
		strcpy(tmsEntry.port, PORT);
		ret = dev_connect(&tmsEntry, 5);
		MAINLOG_L1("TMS: nembak api dev_connect() hasil connect= %d", ret);
		if (ret < 0)
		{
			dev_disconnect();
			ScrCls_Api();
			ScrDisp_Api(LINE1, 0, "Gagal konek Pastikan", CDISP);
			ScrDisp_Api(LINE2, 0, "Device Terhubung", CDISP);
			ScrDisp_Api(LINE3, 0, "Dengan Internet", CDISP);
			WaitEnterAndEscKey_Api(5);
			return;
		}
		MAINLOG_L1("GetScanfTest berapa lama");
		t_sBuf = malloc(SENDPACKLEN);
		if (t_sBuf == NULL)
		{
			MAINLOG_L1("!!! t_sBuf == NULL, MALLOC FAILED !!!");
			return _TMS_E_MALLOC_NOTENOUGH;
		}

		t_rBuf = malloc(RECVPACKLEN);
		if (t_rBuf == NULL)
		{
			MAINLOG_L1("!!! t_rBuf == NULL, MALLOC FAILED !!!");
			free(t_sBuf);

			return _TMS_E_MALLOC_NOTENOUGH;
		}
		t_rBufQR = malloc(RECVPACKLEN);
		if (t_rBufQR == NULL)
		{
			MAINLOG_L1("!!! t_rBuf == NULL, MALLOC FAILED !!!");
			free(t_rBufQR);

			return _TMS_E_MALLOC_NOTENOUGH;
		}
		memset(t_sBuf, 0, SENDPACKLEN);
		memset(t_rBufQR, 0, SENDPACKLEN);
		ret = httpPost(t_sBuf, &PackLen, t_rBufQR, buf);
		MAINLOG_L1("TMS: nembak api httpPost() hasil ret= %d", ret);
		if (ret == 0)
		{
			dev_disconnect();
			MAINLOG_L1("QR Code berhasil dibuat: %s", t_rBufQR);
			QRDispTestNobu(t_rBufQR, buf, "payment-pos");
		}
		else
		{
			dev_disconnect();
			ScrDisp_Api(1, 0, "Gagal Membuat QR", CDISP);
			WaitEnterAndEscKey_Api(5);
		}
		dev_disconnect();
		free(t_rBufQR);
		free(t_sBuf);
		free(t_rBufQR2);
		free(t_sBuf2);
	}
	if (condition == 0)
	{
		ScrCls_Api();
		ScrDisp_Api(LINE1, 0, "Pastikan Jumlah Lebih", CDISP);
		ScrDisp_Api(LINE2, 0, "Dari 1 Rupiah", CDISP);
		WaitEnterAndEscKey_Api(120);
		GetScanfTest();
	}
}

void RSATest()
{
	int ret, pubkidx, prikidx, DataOutLen, encryptedDataLen;
	unsigned char pucModulus[1024 + 1];
	unsigned short usExpLen = 0;
	unsigned int puiExp = 0;
	unsigned char pucKeyInfoOut[512];
	unsigned char pucDataOut[512];
	unsigned char pucDataIn[30];
	unsigned char tmp[1024];
	unsigned char encryptedData[512];

	pubkidx = 1;
	prikidx = 2;
	memset(pucModulus, 0, sizeof(pucModulus));
	ret = RsaGenStoreKey_lib(pubkidx, prikidx, 1024, pucModulus, &usExpLen, &puiExp);
	Delay_Api(5000);
	MAINLOG_L1("RSA - RsaGenStoreKey_lib = %d", ret);

	memset(pucDataIn, 0, sizeof(pucDataIn));
	memset(pucDataIn, 0x4B, 16);
	memset(pucDataOut, 0, sizeof(pucDataOut));
	ret = RsaPublicEncrypt_lib(pubkidx, pucDataOut, &DataOutLen, pucKeyInfoOut, pucDataIn, 16, 1);
	MAINLOG_L1("RSA - RsaPublicEncrypt_lib = %d ,DataOutLen:%d", ret, DataOutLen);
	memset(tmp, 0, sizeof(tmp));
	BcdToAsc_Api(tmp, pucDataOut, 2 * DataOutLen);
	MAINLOG_L1("RSA - pucDataOut = %s", tmp);
	memset(tmp, 0, sizeof(tmp));
	BcdToAsc_Api(tmp, pucKeyInfoOut, 512);
	MAINLOG_L1("RSA - pucKeyInfoOut = %s", tmp);

	memset(encryptedData, 0, sizeof(encryptedData));
	memcpy(encryptedData, pucDataOut, DataOutLen);
	memset(pucDataOut, 0, sizeof(pucDataOut));
	memset(pucKeyInfoOut, 0, sizeof(pucKeyInfoOut));
	ret = RsaPrivDecrypt_lib(prikidx, pucDataOut, &DataOutLen, pucKeyInfoOut, encryptedData, DataOutLen, 1);
	MAINLOG_L1("RSA - RsaPrivDecrypt_lib = %d, DataOutLen:%d", ret, DataOutLen);
	memset(tmp, 0, sizeof(tmp));
	BcdToAsc_Api(tmp, pucDataOut, 2 * DataOutLen);
	MAINLOG_L1("RSA - pucDataOut = %s", tmp);
	memset(tmp, 0, sizeof(tmp));
	BcdToAsc_Api(tmp, pucKeyInfoOut, 512);
	MAINLOG_L1("RSA - pucKeyInfoOut = %s", tmp);

	memset(pucDataIn, 0, sizeof(pucDataIn));
	memset(pucDataIn, 0x31, 16);
	memset(pucDataOut, 0, sizeof(pucDataOut));
	ret = RsaPrivEncrypt_lib(prikidx, pucDataOut, &DataOutLen, pucKeyInfoOut, pucDataIn, 16, 0);
	MAINLOG_L1("RSA - RsaPrivEncrypt_lib = %d ,DataOutLen:%d", ret, DataOutLen);
	memset(tmp, 0, sizeof(tmp));
	BcdToAsc_Api(tmp, pucDataOut, 2 * DataOutLen);
	MAINLOG_L1("RSA - pucDataOut = %s", tmp);
	memset(tmp, 0, sizeof(tmp));
	BcdToAsc_Api(tmp, pucKeyInfoOut, 512);
	MAINLOG_L1("RSA - pucKeyInfoOut = %s", tmp);
}

void CBCEn()
{

	//	TMK    under Master TMK    --> F7F7AC0DA56696E793C0BC5804CD0DE3903921B4AFCEADE3 DD73F6
	//	Clear TMK                --> 5D16BF67F7AD04677F4A10B915A1929EFDE32FAD26F44CDF DD73F6
	//
	//
	//
	//	Pin Session Under TMK    -->    DDF8EE4CA6E4E559A3E107F7BE5E6F67101F1720D00E5552 E6A469
	//	Clear Pin session        --> 464FFDE9D37C250DAE8FC8B5AD6D2591C2FE68618C9402C2 E6A469
	//
	//
	//
	//	Data Session Under TMK    --> 7CF6D607C5D977E96571674E56B6217691487F2522A97806 201F33
	//	Clear Data Session        --> 0B37E9DC3B672FDF025837542FE93179A8F470EC6713D361 201F33
	//
	//	Before Ecnrypt,Part 1, Len 16
	//	303030354B616C616930303030303030
	//
	//	After Ecnrypt,Part 1, Len 16
	//	82788AD2B22D201402DBA99E604D1443

	unsigned char tmp[16];
	unsigned char tmp1[16];
	unsigned char iv[8];
	unsigned char outKCV[17], outKCVLen[3];

	int ret = -1;
	unsigned char mKeyIdx = 0;
	unsigned char wKeyIdx = 1;

	memset(tmp, 0, sizeof(tmp));
	memset(tmp1, 0, sizeof(tmp1));
	memset(outKCVLen, 0, sizeof(outKCVLen));
	memset(outKCV, 0, sizeof(outKCV));
	memset(iv, 0, sizeof(iv));

	ret = PedWriteMkWithKCV(mKeyIdx, 0x03, 1, "\x46\x4F\xFD\xE9\xD3\x7C\x25\x0D\xAE\x8F\xC8\xB5\xAD\x6D\x25\x91\xC2\xFE\x68\x61\x8C\x94\x02\xC2", 0x06, 0x03, "\xE6\xA4\x69", 3, outKCV, outKCVLen, NULL);
	MAINLOG_L1("PedWriteMkWithKCV-MK = %d", ret);
	ret = PedWriteMkWithKCV(mKeyIdx, wKeyIdx, 2, "\xF7\xF7\xAC\x0D\xA5\x66\x96\xE7\x93\xC0\xBC\x58\x04\xCD\x0D\xE3\x90\x39\x21\xB4\xAF\xCE\xAD\xE3", 0x86, 0x03, "\xFE\xFC\x4B", 3, outKCV, outKCVLen, NULL);
	MAINLOG_L1("PedWriteMkWithKCV-WK = %d", ret);

	AscToBcd_Api(tmp, "303030354B616C616930303030303030", 32);
	AscToBcd_Api(iv, "0000000000000000", 16);
	ret = PEDDesCBC_Api(wKeyIdx, 0x03, 0x02, tmp, 16, iv, tmp1);
	MAINLOG_L1("PEDDesCBC_Api = %d", ret);
	memset(tmp, 0, sizeof(tmp));
	BcdToAsc_Api(tmp, tmp1, 32);
	MAINLOG_L1("ENC DATA new = %s", tmp);

	/*unsigned char plaintextMasterKey[16];
	unsigned char ciphertextWorkKey[16];
	int masterKeyIndex = 0;
	int workKeyIndex = 1;

	memset(plaintextMasterKey, 0, sizeof(plaintextMasterKey));
	memset(ciphertextWorkKey, 0, sizeof(ciphertextWorkKey));
	AscToBcd_Api(plaintextMasterKey, "ABABABABABABABABABABABABABABABAB", 32);
	AscToBcd_Api(ciphertextWorkKey, "BCBCBCBCBCBCBCBCBCBCBCBCBCBCBCBC", 32);
	PEDWriteMKey_Api(masterKeyIndex, 0x03, plaintextMasterKey);
	PEDWriteWKey_Api(masterKeyIndex, workKeyIndex, 0x83, ciphertextWorkKey);*/
}

void writeFile()
{
	DelFile_Api("/ext/myfile.txt");
	int ret = 0;
	unsigned int size = 0;
	unsigned char buffer[13] = "Hello World!";
	size = GetFileSize_Api("/ext/myfile.txt");
	TipAndWaitEx_Api("size=%d", size);

	ret = WriteFile_Api("/ext/myfile.txt", buffer, size, sizeof(buffer));
	TipAndWaitEx_Api("ret=%d", ret);

	size = 0;
	size = GetFileSize_Api("/ext/myfile.txt");
	TipAndWaitEx_Api("size=%d", size);
}

double convertStringToDouble1(const char *str)
{
	double result;
	sscanf(str, "%lf", &result);
	return result;
}

double convertStringToDouble2(const char *str)
{
	double sign = 1.0;
	double result = 0.0;
	int decimalCount = 0;
	int i = 0;

	if (str[0] == '-')
	{
		sign = -1.0;
		i = 1;
	}

	for (; str[i] != '\0'; i++)
	{
		if (str[i] == '.')
		{
			decimalCount = 1;
			continue;
		}

		int digit = str[i] - '0';
		result = result * 10 + digit;
		if (decimalCount > 0)
			decimalCount *= 10;
	}

	result /= decimalCount;
	result *= sign;

	return result;
}

void json()
{
	// 1697735560000
	cJSON *setting = NULL;
	cJSON *settingVer = NULL;
	double f = 0.0;
	char *p = NULL;
	char *msg = "{\"success\":true,\"success\":true,\"status\":\"PENDING\",\"states\":[\"PENDING\"],\"setting\":{\"mqttEnabled\":true,\"settingVer\":\"1697735560000.3322\"}}";

	cJSON *settingJson = cJSON_Parse(msg);
	MAINLOG_L1("settingJson = %s", cJSON_Print(settingJson));
	setting = cJSON_GetObjectItem(settingJson, "setting");
	settingVer = cJSON_GetObjectItem(setting, "settingVer");
	p = settingVer->valuestring;
	MAINLOG_L1("settingJson-value:%s", p);
	f = convertStringToDouble1(p);
	MAINLOG_L1("settingJson-value:%.4lf", f);
	f = convertStringToDouble2(p);
	MAINLOG_L1("settingJson-value:%.4lf", f);
	free(settingJson);
	settingJson = NULL;
}

void dukptTDES()
{
	int ret = -1;
	int i = 0;
	u8 IPEK[17];
	u8 KSN[11];
	u8 KSNOut[11];
	u8 EcryptedData[529];
	u8 originalData[529];
	char ksnAsc[21];
	char pinBlockAsc[17];

	memset(IPEK, 0, sizeof(IPEK));
	memset(KSN, 0, sizeof(KSN));
	memset(KSNOut, 0, sizeof(KSNOut));
	memset(EcryptedData, 0, sizeof(EcryptedData));
	memset(ksnAsc, 0, sizeof(ksnAsc));
	memset(pinBlockAsc, 0, sizeof(pinBlockAsc));

	AscToBcd_Api(IPEK, "59CE902D70AD9E8215A522EC0C8ADC30", 32);
	AscToBcd_Api(KSN, "FFFF0060000227000000", 20);
	AscToBcd_Api(originalData, "708201019F3303E0F8C88701019F0607A00000052410104F07A000000524101057136522361000423154D27032260660000000000F9F0E0510100000009F0F05A468FC98009F0D05A468FC98005F24032703315F25032203019F2608F83F9D5F1F4925B39F2701805F280203569F3602026A9F3704C6EE23549F3901009F40057000B0A001950500800088009B02E8008407A00000052410105F2A0203565F3401019F0702A9009F080200029F090200649F1A0203569F1E0836303030303233349F3501229F4104049629425008444F4D45535449439F34031F03029A032401119C01009F02060000000022559F03060000000000009F1208444F4D45535449438A025A31000000", 528);

	ret = PedDukptWriteTIK_Api(1, 0, 16, IPEK, KSN, 0);
	MAINLOG_L1("DUKPT- write key = %d", ret);

	while (i < 20)
	{
		ret = -1;
		memset(originalData, 0, sizeof(originalData));
		AscToBcd_Api(originalData, "708201019F3303E0F8C88701019F0607A00000052410104F07A000000524101057136522361000423154D27032260660000000000F9F0E0510100000009F0F05A468FC98009F0D05A468FC98005F24032703315F25032203019F2608F83F9D5F1F4925B39F2701805F280203569F3602026A9F3704C6EE23549F3901009F40057000B0A001950500800088009B02E8008407A00000052410105F2A0203565F3401019F0702A9009F080200029F090200649F1A0203569F1E0836303030303233349F3501229F4104049629425008444F4D45535449439F34031F03029A032401119C01009F02060000000022559F03060000000000009F1208444F4D45535449438A025A31000000", 528);

		memset(EcryptedData, 0, sizeof(EcryptedData));
		memset(KSNOut, 0, sizeof(KSNOut));
		ret = PedDukptTdes_Api(1, 2, 0, "\x00\x00\x00\x00\x00\x00\x00\x00", originalData, 528 / 2, 3, EcryptedData, KSNOut);
		memset(originalData, 0, sizeof(originalData));
		memset(ksnAsc, 0, sizeof(ksnAsc));
		BcdToAsc_Api(originalData, EcryptedData, 528);
		BcdToAsc_Api(ksnAsc, KSNOut, 20);
		MAINLOG_L1("DUKPT-EN  data = %s", originalData);
		MAINLOG_L1("DUKPT-EN  ret = %d, ksn = %s", ret, ksnAsc);

		memset(originalData, 0, sizeof(originalData));
		ret = PedDukptTdes_Api(1, 2, 0, "\x00\x00\x00\x00\x00\x00\x00\x00", EcryptedData, 528 / 2, 2, originalData, KSNOut);
		memset(EcryptedData, 0, sizeof(EcryptedData));
		BcdToAsc_Api(EcryptedData, originalData, 528);
		MAINLOG_L1("DUKPT-DE  data = %s", EcryptedData);

		i++;
	}
}

void dukpt_16()
{
	int ret = -1;
	u8 IPEK[17];
	u8 KSN[11];
	u8 KSNOut[11];
	u8 PINBlockOut[9];
	char ksnAsc[21];
	char pinBlockAsc[17];

	memset(IPEK, 0, sizeof(IPEK));
	memset(KSN, 0, sizeof(KSN));
	memset(KSNOut, 0, sizeof(KSNOut));
	memset(PINBlockOut, 0, sizeof(PINBlockOut));
	memset(ksnAsc, 0, sizeof(ksnAsc));
	memset(pinBlockAsc, 0, sizeof(pinBlockAsc));

	AscToBcd_Api(IPEK, "59CE902D70AD9E8215A522EC0C8ADC30", 32);
	AscToBcd_Api(KSN, "FFFF0060000227000000", 20);

	ret = PedDukptWriteTIK_Api(1, 0, 16, IPEK, KSN, 0);
	MAINLOG_L1("DUKPT- write key = %d", ret);

	ret = PedGetPinDukpt_Api(1, 1, 4, 6, "6799900000070017", KSNOut, PINBlockOut);
	BcdToAsc_Api(ksnAsc, KSNOut, 20);
	BcdToAsc_Api(pinBlockAsc, PINBlockOut, 16);
	MAINLOG_L1("DUKPT- PedGetPinDukpt = %d, KSNOut = %s, PINBlock = %s", ret, ksnAsc, pinBlockAsc);
}

void dukpt_19()
{
	int ret = -1;
	u8 IPEK[17];
	u8 KSN[11];
	u8 KSNOut[11];
	u8 PINBlockOut[9];
	char ksnAsc[21];
	char pinBlockAsc[17];

	memset(IPEK, 0, sizeof(IPEK));
	memset(KSN, 0, sizeof(KSN));
	memset(KSNOut, 0, sizeof(KSNOut));
	memset(PINBlockOut, 0, sizeof(PINBlockOut));
	memset(ksnAsc, 0, sizeof(ksnAsc));
	memset(pinBlockAsc, 0, sizeof(pinBlockAsc));

	AscToBcd_Api(IPEK, "59CE902D70AD9E8215A522EC0C8ADC30", 32);
	AscToBcd_Api(KSN, "FFFF0060000227000000", 20);

	ret = PedDukptWriteTIK_Api(1, 0, 16, IPEK, KSN, 0);
	MAINLOG_L1("DUKPT- write key = %d", ret);

	ret = PedGetPinDukpt_Api(1, 1, 4, 6, "6799998900000070017", KSNOut, PINBlockOut);
	BcdToAsc_Api(ksnAsc, KSNOut, 20);
	BcdToAsc_Api(pinBlockAsc, PINBlockOut, 16);
	MAINLOG_L1("DUKPT- PedGetPinDukpt = %d, KSNOut = %s, PINBlock = %s", ret, ksnAsc, pinBlockAsc);
}

int httpPost(u8 *packData, int *packLen, char *extracted, char *amount)
{
    MAINLOG_L1("TMS: Tms_CreatePacket()");

    cJSON *root = NULL;
    char *out = NULL;
    int dataLen, i;
    u8 buf[64], tmp[64], timestamp[16], urlPath[128], md5src[1024];

    memset(urlPath, 0, sizeof(urlPath));
    root = cJSON_CreateObject();

    char TempBuf2[1025];
    int ret4 = 0, loc2 = 0, fileLen3 = 0;

    // ===== Buka port & baca alias =====
    memset(TempBuf2, 0, sizeof(TempBuf2));
    portClose_lib(10);
    portOpen_lib(10, NULL);
    portFlushBuf_lib(10);

    fileLen3 = GetFileSize_Api("/ext/alias.txt");
    MAINLOG_L1("readfile = %d", fileLen3);
    memset(TempBuf2, 0, sizeof(TempBuf2));
    ret4 = ReadFile_Api("/ext/alias.txt", TempBuf2, loc2, &fileLen3);
    MAINLOG_L1("readfile = %d", ret4);
    MAINLOG_L1("readfile = %s", TempBuf2);

    if (ret4 == 3)
    {
        dev_disconnect();
        ScrCls_Api();
        ScrDisp_Api(LINE1, 0, "Tidak Ada Serial Number Harap ", CDISP);
        ScrDisp_Api(LINE2, 0, "Sync Terlebih Dahulu", CDISP);
        WaitEnterAndEscKey_Api(12);
        return -1;
    }

    int number = atoi(TempBuf2);

    // ===== Baca serial number =====
    int fileLength = GetFileSize_Api("/ext/serial.txt");
    char *serialNumber = (char*)calloc(2048, sizeof(char));
    int readFileReturn = ReadFile_Api("/ext/serial.txt", serialNumber, 0, &fileLength);
    MAINLOG_L1("serial number = %s", serialNumber);
    MAINLOG_L1("read serial number = %d", readFileReturn);

    // ===== Buat JSON request =====
    cJSON_AddStringToObject(root, "serialNumber", serialNumber);
    cJSON_AddNumberToObject(root, "id", number);
    cJSON_AddStringToObject(root, "payment_type", "qris_dynamic");

    if (strcmp(amount, "0") != 0)
        cJSON_AddNumberToObject(root, "amount", atoi(amount));

    sprintf((char *)urlPath, "POST /transactions-services/transactions/aisinoQRV2");

    out = cJSON_PrintUnformatted(root);
    dataLen = strlen(out);

    memcpy(packData + strlen((char *)packData), urlPath, strlen((char *)urlPath));
    strcat((char *)packData, " HTTP/1.1\r\n");

    // ===== TimeStamp & Sign =====
    memset(timestamp, 0, sizeof(timestamp));
    GetSysTime_Api(tmp);
    BcdToAsc_Api((char *)timestamp, (unsigned char *)tmp, 14);

    memset(tmp, 0x20, sizeof(tmp));
    memset(buf, 0x20, sizeof(buf));

    memcpy(tmp, TmsStruct.sn, strlen(TmsStruct.sn));
    memcpy(buf, timestamp, strlen((char *)timestamp));

    for (i = 0; i < 50; i++)
        tmp[i] ^= buf[i];

    memset(buf, 0x20, sizeof(buf));
    memcpy(buf, "998876511QQQWWeerASDHGJKL", strlen("998876511QQQWWeerASDHGJKL"));

    for (i = 0; i < 50; i++)
        tmp[i] ^= buf[i];

    tmp[50] = 0;
    memset(buf, 0, sizeof(buf));
    memset(md5src, 0, sizeof(md5src));

    memcpy(md5src, out, dataLen);
    BcdToAsc_Api((char *)(md5src + dataLen), (unsigned char *)tmp, 100);

    _tms_MDString((char *)md5src, (unsigned char *)buf);
    memset(tmp, 0, sizeof(tmp));
    BcdToAsc_Api((char *)tmp, (unsigned char *)buf, 32);

    sprintf(packData + strlen((char *)packData), "Content-Length: %d\r\n", strlen(out));
    strcat(packData, "Content-Type: application/json\r\n");
    sprintf(packData + strlen((char *)packData), "Host: %s\r\n", DOMAIN);
    strcat(packData, "Connection: Keep-Alive\r\n");
    strcat(packData, "User-Agent: Apache-HttpClient/4.3.5 (java 1.5)\r\n");
    strcat(packData, "Accept-Encoding: gzip,deflate\r\n\r\n");

    memcpy(packData + strlen((char *)packData), out, dataLen);

    *packLen = strlen((char *)packData);
    free(out);
    cJSON_Delete(root);
    free(serialNumber);

   int ret = dev_send(packData, *packLen);
    int ret2 = dev_recv(packData, RECEIVE_BUF_SIZE, 10);
    
    // Pastikan data yang diterima null-terminated
    if (ret2 > 0 && ret2 < RECEIVE_BUF_SIZE) {
        packData[ret2] = '\0';
    }
    
    MAINLOG_L1("nembak api httpPost() - ret1 = %d, ret2 = %d", ret, ret2);
    MAINLOG_L1("Full HTTP Response:\n%s", packData);

    // ===== Ambil QRIS & partnerReferenceNo =====
    char *qris_start = strstr(packData, "| | |");
    char *qris_end = strstr(packData, " + + +");
    
    if (qris_start != NULL && qris_end != NULL)
    {
        // Extract QRIS code
        qris_start += strlen("| | | "); // Move pointer to start of QRIS data
        int qris_length = qris_end - qris_start;
        strncpy(extracted, qris_start, qris_length);
        extracted[qris_length] = '\0';
        MAINLOG_L1("Extracted QRIS: %s", extracted);

        // Extract partnerReferenceNo (after the semicolon)
        char *partner_ref_start = strstr(qris_end, "; ");
		MAINLOG_L1("partner_ref_start: %s", partner_ref_start);
        if (partner_ref_start != NULL)
        {
            partner_ref_start += strlen("; "); // Move pointer to start of partnerReferenceNo
			MAINLOG_L1("partner_ref_start: %s", partner_ref_start);
         	 char *partner_ref_end = strpbrk(partner_ref_start, " \r\n;\""); 
			MAINLOG_L1("partner_ref_end: %s", partner_ref_end);
			int partner_ref_length = partner_ref_end ? (partner_ref_end - partner_ref_start) : strlen(partner_ref_start);
			MAINLOG_L1("partner_ref_length: %d", partner_ref_length);
			// Validasi panjang UUID agar tidak kependekan
			if (partner_ref_length < 10 || partner_ref_length > 128) {
				MAINLOG_L1("partnerReferenceNo tidak valid");
				return -1;
			}
            
            char partnerRef[128];
			
			if (partner_ref_length >= sizeof(partnerRef)) {
			MAINLOG_L1("partnerReferenceNo terlalu panjang");
			return -1;
			}

            strncpy(partnerRef, partner_ref_start, partner_ref_length);
            partnerRef[partner_ref_length] = '\0';
            
            // Save partnerReferenceNo to file
			int retSave = saveSSID("/ext/partner_ref.txt", partnerRef);
			MAINLOG_L1("partnerReferenceNo saved to SSID: %s, ret=%d", partnerRef, retSave);

            return 0; // Success
        }
        else
        {
            MAINLOG_L1("Partner reference not found in response");
            return -1;
        }
    }
    else
    {
        MAINLOG_L1("Response format tidak dikenali");
        return -1;
    }
}

void SetTmsUpdateProgress(int row, const char *data)
{
	MAINLOG_L1("TMS: SetTmsUpdateProgress(row = %d)", row);

	if (row == -1)
	{
		return;
	}

	ScrClrLine_Api(row, row);
	ScrDispRam_Api(row, 0, data, CDISP);
	ScrBrush_Api();
}

int QRInvoice(char *final_url)
{
	int ret;
	ret = QREncodeString(final_url, 3, 3, QRBMP, 2.9);
	MAINLOG_L1("qr terakhir = %s", final_url);
	char TempBuf2[1025];
	int Len2 = 0, ret4 = 0, loc2 = 0;
	int fileLen2 = 0;
	int diff2 = 0;

	memset(TempBuf2, 0, sizeof(TempBuf2));
	portClose_lib(10);
	portOpen_lib(10, NULL);
	portFlushBuf_lib(10);
	fileLen2 = GetFileSize_Api("/ext/merchant.txt");
	memset(TempBuf2, 0, sizeof(TempBuf2));
	ScrBrush_Api();
	ret4 = ReadFile_Api("/ext/merchant.txt", TempBuf2, loc2, &fileLen2);
	MAINLOG_L1("readfile = %s", TempBuf2);
	ScrCls_Api();
	ScrDispImage_Api(QRBMP, 60, 65);
	ScrDisp_Api(LINE2, 0, "Scan Invoice", CDISP);
	int leng = 60;
	char str[256];
	while (1)
	{
		sprintf(str, "%d", leng);
		sprintf(str + strlen(str), "s");
		ScrDisp_Api(LINE1, 0, str, CDISP);
		leng--;
		if (leng == 0)
		{
			ScrBrush_Api();
			break;
		}
		int Result = 0;
		Result = GetKey_Api();
		if (Result == 0x1B)
		{
			ScrBrush_Api();
			break;
		}
		Delay_Api(1000);
	}
	return 0;
}

int QRDispTestNobu(unsigned char *qrStr, char *amount, char *param)
{
	MAINLOG_L1("qrStr = %s", qrStr);
	MAINLOG_L1("amount = %s", amount);
	MAINLOG_L1("param = %s", param);
	int ret;
	char amountnya[200] = "";
	char partnerRefBuff[256] = {0};
	char partnerRefPos[256]	= {0};
	char formattedNumber[20];
	formatRupiah(amount, formattedNumber);
	ret = QREncodeString(qrStr, 3, 3, QRBMP, 2.9);
	MAINLOG_L1("qr berhasil didapatkan")

	// logMessage('generate qr')
	MAINLOG_L1("qr terakhir = %s", qrStr);
	char TempBuf2[1025];
	int Len2 = 0, ret4 = 0, loc2 = 0;
	int fileLen2 = 0;
	int diff2 = 0;

	int fileLenPartnerRef = GetFileSize_Api("/ext/partner_ref.txt");

	if (fileLenPartnerRef > 0 && fileLenPartnerRef < sizeof(partnerRefBuff)) {
		ReadFile_Api("/ext/partner_ref.txt", partnerRefBuff, 0, &fileLenPartnerRef);
		partnerRefBuff[fileLenPartnerRef] = '\0';
		MAINLOG_L1("PartnerRef len = %d, isi = [%s]", strlen(partnerRefBuff), partnerRefBuff);

		MAINLOG_L1("PartnerRef dari file = %s", partnerRefBuff);
	} else {
		MAINLOG_L1("File partner_ref.txt kosong atau terlalu besar");
	}

	int fileLenPartnerRefPos = GetFileSize_Api("/ext/partner_ref_pos.txt");

	if (fileLenPartnerRefPos > 0 && fileLenPartnerRefPos < sizeof(partnerRefPos)) {
		ReadFile_Api("/ext/partner_ref_pos.txt", partnerRefPos, 0, &fileLenPartnerRefPos);
		partnerRefPos[fileLenPartnerRefPos] = '\0';
		MAINLOG_L1("PartnerRefPos len = %d, isi = [%s]", strlen(partnerRefPos), partnerRefPos);

		MAINLOG_L1("PartnerRefPos dari file = %s", partnerRefPos);
	} else {
		MAINLOG_L1("File partner_ref_pos.txt kosong atau terlalu besar");
	}

	memset(TempBuf2, 0, sizeof(TempBuf2));
	portClose_lib(10);
	portOpen_lib(10, NULL);
	portFlushBuf_lib(10);
	fileLen2 = GetFileSize_Api("/ext/merchant.txt");
	memset(TempBuf2, 0, sizeof(TempBuf2));
	ret4 = ReadFile_Api("/ext/merchant.txt", TempBuf2, loc2, &fileLen2);
	MAINLOG_L1("readfile = %s", TempBuf2);
	ScrCls_Api();
	ScrDisp_Api(LINE2, 0, TempBuf2, CDISP);
	sprintf(amountnya, "Rp. %s", formattedNumber);
	ScrDispImage_Api(QRBMP, 45, 65);
	ScrDisp_Api(LINE10, 0, amountnya, CDISP);
	// ScrDisp_Api(11, 0, "[1] = Cek Pembayaran", CDISP);
	
	MAINLOG_L1("param = %s", param);

	// if (strcmp(param, "qr") == 0) {
	// 	MAINLOG_L1("delay blocking");
	// 	Delay_Api(5000);   // delay 5 detik
	// }

	// // while (1) {
	// int key = GetKey_Api();
	// if (key == '1') {
	// 	char serialNumber[128] = {0};
	// 	int fileLenSerial = GetFileSize_Api("/ext/serial.txt");
	// 	ReadFile_Api("/ext/serial.txt", serialNumber, 0, &fileLenSerial);
	// 	MAINLOG_L1("Serial numbernya = %s", serialNumber);

	// 	MAINLOG_L1("PartnerRef dari file = %s", partnerRefBuff);

	// 	char responseOut[RECVPACKLEN] = {0};
	// 	int cbRet = hitCallbackApi(partnerRefBuff, serialNumber, responseOut);

	// 	if (cbRet == 0) {
	// 		// Callback sukses
	// 		ScrDisp_Api(0, 0, "Callback sukses", CDISP);
	// 		// ScrDisp_Api(1, 0, responseOut, CDISP);
	// 	} else {
	// 		// Callback gagal
	// 		ScrDisp_Api(0, 0, "Trx Not Found", CDISP);
	// 		// ScrDisp_Api(1, 0, responseOut, CDISP);
	// 	}

	// 	// Tunggu user tekan ESC atau ENTER untuk keluar
	// 	// while (1) {
	// 		int k = GetKey_Api();
	// 		if (k == ESC || k == ENTER) {
	// 			break;
	// 		}
	// 		Delay_Api(100);
	// 	// }

	// // int timer = 30;
	// // while (timer > 0) {
	// // 	char timerStr[32];
	// // 	sprintf(timerStr, "Tunggu %d detik...", timer);
	// // 	ScrDisp_Api(2, 0, timerStr, CDISP);
	// // 	ScrBrush_Api();
	// // 	Delay_Api(1000);
	// // 	timer--;
    // // }
    // ScrClrLine_Api(0, 0);
    // ScrClrLine_Api(1, 1);
    // ScrClrLine_Api(2, 2);
    // ScrBrush_Api();
    // break;

	// 	ScrClrLine_Api(0, 0);
	// 	ScrClrLine_Api(1, 1);
	// 	ScrBrush_Api();
	// 	break;
	// }
	// // }

	// return 0;

	
	
	MAINLOG_L1("sebelum if payment");
	MAINLOG_L1("param value='%s'", param);
	if (strcmp((char *)param, "payment-pos") == 0)
	{
		MAINLOG_L1("masuk if payment");
		mQTTMainThread(param, 0);
		MAINLOG_L1("selesai if payment");
	}
	else if (strcmp((char *)param, "static") == 0)
	{
		MAINLOG_L1("masuk if static");
		mQTTMainThread(param, 0);
		MAINLOG_L1("selesai if static");
	}
	if (G_sys_param.con == 1) {
		MAINLOG_L1("[QRDispTestNobu] Exit requested (con=1), return to main face");
		G_sys_param.con = 0;
		g_exit_to_mainface = 1;
		return 0;
	}
	MAINLOG_L1("selesai QRDispTestNobu");

	// WaitKey_Api();
	ScrBrush_Api();
	return 0;
}

void translateThreeDigits(int num, char *result)
{
	const char *digits[] = {"", "one", "two", "three", "four", "five", "six", "seven", "eight", "nine"};
	const char *tens[] = {"", "ten", "twenty", "thirty", "forty", "fifty", "sixty", "seventy", "eighty", "ninety"};
	const char *teens[] = {"ten", "eleven", "twelve", "thirteen", "fourteen", "fifteen", "sixteen", "seventeen", "eighteen", "nineteen"};

	int hundreds = num / 100;
	int tensUnits = num % 100;

	strcpy(result, "");

	if (hundreds > 0)
	{
		strcat(result, digits[hundreds]);
		strcat(result, " hundred ");
	}

	if (tensUnits >= 20)
	{
		strcat(result, tens[tensUnits / 10]);
		strcat(result, " ");
		strcat(result, digits[tensUnits % 10]);
	}
	else if (tensUnits >= 10)
	{
		strcat(result, teens[tensUnits % 10]);
	}
	else if (tensUnits > 0)
	{
		strcat(result, digits[tensUnits]);
	}
}

// Function to translate number to Indonesian words
void translateNumberToWords(int num, char *result)
{
	if (num == 0)
	{
		strcpy(result, "zero");
		return;
	}

	const char *units[] = {"", "thousand", "million", "billion", "trillion"}; // Extend as needed

	int group = 0;
	while (num > 0)
	{
		int threeDigits = num % 1000;
		char groupWords[50] = "";
		translateThreeDigits(threeDigits, groupWords);

		if (groupWords[0] != '\0')
		{
			strcat(groupWords, " ");
			strcat(groupWords, units[group]);
			strcat(groupWords, " ");
		}

		strcat(groupWords, result);
		strcpy(result, groupWords);

		num /= 1000;
		group++;
	}
}

int cekPembayaran(u8 *packData, int *packLen, char *qris, char *extracted)
{
	MAINLOG_L1("TMS: Tms_CreatePacket()");

	cJSON *root = NULL;
	char *out = NULL;

	int dataLen, i;
	u8 bufs[64], tmp[64], timestamp[16], urlPathNobu[128], md5src[1024];

	memset(urlPathNobu, 0, sizeof(urlPathNobu));
	root = cJSON_CreateObject();

	char TempBuf2[1025];
	int Len2 = 0, ret4 = 0, loc2 = 0;
	int fileLen2 = 0;
	int diff2 = 0;

	memset(TempBuf2, 0, sizeof(TempBuf2));
	portClose_lib(10);
	portOpen_lib(10, NULL);
	portFlushBuf_lib(10);
	fileLen2 = GetFileSize_Api("/ext/alias.txt");
	MAINLOG_L1("readfile = %d", fileLen2);
	memset(TempBuf2, 0, sizeof(TempBuf2));
	ret4 = ReadFile_Api("/ext/alias.txt", TempBuf2, loc2, &fileLen2);
	MAINLOG_L1("readfile = %d", ret4);
	MAINLOG_L1("readfile = %s", TempBuf2);
	if (ret4 == 3)
	{
		return;
	}
	cJSON_AddStringToObject(root, "qrisData", qris);

	sprintf((char *)urlPathNobu, "POST /transactions-services/transactions/checkTransactionStatus");

	out = cJSON_PrintUnformatted(root);
	dataLen = strlen(out);

	memcpy((char *)packData + strlen((char *)packData), urlPathNobu, strlen((char *)urlPathNobu));
	strcat((char *)packData, " HTTP/1.1\r\n");

	/// ========== TimeStamp & Sign
	memset(timestamp, 0, sizeof(timestamp));
	GetSysTime_Api(tmp);
	BcdToAsc_Api((char *)timestamp, (unsigned char *)tmp, 14);

	memset(tmp, 0x20, sizeof(tmp));
	memset(bufs, 0x20, sizeof(bufs));

	memcpy(tmp, TmsStruct.sn, strlen(TmsStruct.sn));
	memcpy(bufs, timestamp, strlen((char *)timestamp));

	for (i = 0; i < 50; i++)
	{
		tmp[i] ^= bufs[i];
	}

	memset(bufs, 0x20, sizeof(bufs));
	memcpy(bufs, "998876511QQQWWeerASDHGJKL", strlen("998876511QQQWWeerASDHGJKL"));

	for (i = 0; i < 50; i++)
	{
		tmp[i] ^= bufs[i];
	}

	tmp[50] = 0;
	memset(bufs, 0, sizeof(bufs));
	memset(md5src, 0, sizeof(md5src));

	memcpy(md5src, out, dataLen);
	BcdToAsc_Api((char *)(md5src + dataLen), (unsigned char *)tmp, 100);

	// MD5
	_tms_MDString((char *)md5src, (unsigned char *)bufs);

	memset(tmp, 0, sizeof(tmp));
	BcdToAsc_Api((char *)tmp, (unsigned char *)bufs, 32);
	/// ========== TimeStamp & Sign
	sprintf((char *)packData + strlen((char *)packData), "Content-Length: %d\r\n", strlen((char *)out));

	strcat((char *)packData, "Content-Type: application/json;charset=UTF-8\r\n");

	sprintf((char *)packData + strlen((char *)packData), "Host: %s\r\n", DOMAIN);

	strcat((char *)packData, "Connection: Keep-Alive\r\n");

	strcat((char *)packData, "User-Agent: Apache-HttpClient/4.3.5 (java 1.5)\r\n");

	strcat((char *)packData, "Accept-Encoding: gzip,deflate\r\n\r\n");

	memcpy(packData + strlen((char *)packData), out, dataLen);
	*packLen = strlen((char *)packData);
	free(out);
	cJSON_Delete(root);
	MAINLOG_L1("nembak api cekPembayaran()- packData after send = %s", packData);
	int ret = 0;
	ret = dev_send(packData, *packLen);
	MAINLOG_L1("nembak api cekPembayaran() - ret1 cuy= %d", ret);
	int ret2 = 0;
	ret2 = dev_recv(packData, RECEIVE_BUF_SIZE, 10);
	MAINLOG_L1("nembak api cekPembayaran() - ret2 after send = %d", ret2);
	MAINLOG_L1("nembak api cekPembayaran() - ret2 after send = %s", packData);
	if (strstr(packData, "| | |") != NULL && strstr(packData, " + + +") != NULL)
	{
		char *start = strstr(packData, "| | | ");
		start += strlen("| | | ");
		char *end = strstr(start, " + + +");
		if (end == NULL)
		{
			dev_disconnect();
			return;
		}

		int length = end - start;
		*extracted = (char *)malloc(length);
		if (extracted == NULL)
		{
			dev_disconnect();
			return;
		}
		strncpy(extracted, start, length);
		extracted[length] = '\0';
		return 0;
	}
	else
	{
		return -1;
	}
}