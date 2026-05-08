/*
 * mqtt.c
 *
 *  Created on: 2021��10��14��
 *      Author: vanstone
 */

#include <string.h>
#include <stdio.h>
#include <stdlib.h>
#include <MQTTFreeRTOS.h>

#include "../inc/def.h"

#include <coredef.h>
#include <struct.h>
#include <poslib.h>
#include <time.h>
#include "../inc/number_helper.h"
#include <MQTTClient.h>
#include <MQTTFreeRTOS.h>
#include <cJSON.h>
#include "../inc/mqtt.h"
#include "../inc/display.h"
#include "../inc/utils.h"
#define QRBMP "QRBMP.bmp"

static void play_pembayaran_diterima_mp3_or_tts(void)
{
	int sz = GetFileSize_Api((char*)"/ext/tts5/pembayaran_diterima.mp3");
	MAINLOG_L1("[TTS-MP3] pembayaran_diterima size=%d", sz);
	if (sz > 0) {
		int ret = PlayMP3FileFromDir("/ext/tts5", "pembayaran_diterima");
		MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir ret=%d", ret);
		if (ret == 0) return;
		MAINLOG_L1("[TTS-MP3] MP3 play failed, fallback to AppPlayTip");
	}
	AppPlayTip("Pembayaran Diterima");
}

int mqttTopicRouter(MessageData *md);
int getHour(void)   { return 11; }
int getMinute(void) { return 10; }
int getSecond(void) { return 52; }
char qr_title[1024] = {0};
Network network;
MQTTClient g_mqttClient;
Network g_network;
// extern MQTTClient g_mqttClient;  // MQTT global
// extern Network g_network;
volatile int mqtt_connection_active = 0;
// Proteksi global agar HTTP tidak disconnect saat MQTT aktif
extern int http_connection_active;

// Defer CardNFC execution out of MQTT callback.
// We queue the request and ask mqttMainThreadV2() to exit, then run CardNFC
// in the same thread after MQTT disconnects (prevents UI/key conflicts).
static volatile int g_nfc_req_pending = 0;
static char g_nfc_partner_ref[128] = {0};
static int g_nfc_amount = 0;
static char g_nfc_invoice_url[512] = {0};

// Used to suppress duplicate "Pembayaran Diterima" tips from other MQTT handlers
// while CardNFC flow is active.
static volatile int g_cardnfc_active = 0;

void safe_mqtt_cleanup(MQTTClient *client, Network *net) {
    if (client) MQTTDisconnect(client);
    if (net && net->netContext) {
        net->mqttclose(net->netContext);
        net->netContext = NULL;
    }
    dev_disconnect();
    mqtt_connection_active = 0;
}


void initMqttOs(void)
{
	MQTTOS os;

	memset(&os, 0, sizeof(os));

	os.timerSet = (unsigned long (*)())TimerSet_Api;
	MQTTClientOSInit(os);
}

static void onDefaultMessageArrived(MessageData *md)
{
	MAINLOG_L1("MQTT defaultMessageArrived");
}

/*
 * Message comes in the following JSON format:
 * 1. transaction broadcasting		{"type":"TB", "msg":"Hello"}
 * 2. update notification			{"type":"UN"}
 * 3. synchronize time				{"type":"ST", "time":"20211016213200"}
 * 4. play MP3 file					{"type":"MP", "file":"2.mp3+1.mp3+3.mp3+2.mp3"}
 * 5. play amount					{"type":"TS", "amount":"12.33"}
 * Invalid messages are just ignored.
 *
 * Message should be less than 1024 bytes
 */
static void onTopicMessageArrived(MessageData *md)
{
	MAINLOG_L1("function onTopicMessageArrived");
	unsigned char buf[1024];
	unsigned char bcdtime[64], asc[12] = {0};
	char *pChar, *pDot = NULL;
	int countMP3 = 0, loc = 0, num = 0, ret, amount;
	unsigned char mp3File[10][10];

	MQTTMessage *m = md->message;

	MAINLOG_L1("MQTT message arrived");

	memcpy(buf, md->topicName->lenstring.data, md->topicName->lenstring.len);
	buf[md->topicName->lenstring.len] = 0;
	MAINLOG_L1("MQTT recv QR topic:%s", buf);

	memcpy(buf, m->payload, m->payloadlen);
	buf[m->payloadlen] = 0;
	MAINLOG_L1("MQTT recv QR message:%s", buf);

	splitStringOK(buf, 0);
}

void splitStringOK(unsigned char *extracted, int *condition)
{
    MAINLOG_L1("SplitStringOK");
    MAINLOG_L1("Isinya apa %s", extracted);
    
    char *token;
    char status[1024];
    char id[256];
    char amount[256];
    char final_url[1024];

    status[0] = '\0';
    id[0] = '\0';
    amount[0] = '\0';
    final_url[0] = '\0';

    int index = 0;
    token = strtok(extracted, ";");

    while (token != NULL) {
        if (index == 0) {
            strcpy(status, token);
        } else if (index == 1) {
            strcpy(id, token);
        } else if (index == 2) {
            strcpy(amount, token);
        } else if (index == 3) {
            strcpy(final_url, token); 
        }
        index++;
        token = strtok(NULL, ";");
    }

		if (index < 4) {
				MAINLOG_L1("Data tidak lengkap, hanya %d bagian", index);
				ScrCls_Api();
				ScrDisp_Api(LINE5, 0, "Data tidak lengkap", CDISP);
				WaitEnterAndEscKey_Api(5);
				return;
		}


    MAINLOG_L1("Status: %s, ID: %s, Amount: %s, URL: %s", status, id, amount, final_url);

    if (strcmp(status, "OK") == 0) {
        // AppPlayTip("Payment Success");
		if (!g_cardnfc_active) {
			// Old behavior (TTS):
			// AppPlayTip("Pembayaran Diterima");
			// New behavior (MP3 from /ext/tts/ with fallback):
			play_pembayaran_diterima_mp3_or_tts();
		} else {
			MAINLOG_L1("[MQTT] Suppress tip during CardNFC");
		}

        ScrCls_Api();
        ScrBrush_Api();
        ScrDisp_Api(LINE2, 0, "Scan QR", CDISP);

        int ret = QREncodeString(final_url, 3, 3, QRBMP, 2.9);

        if (ret == 0) {
            WaitEnterAndEscKey_Api(30);
        } else {
            ScrDisp_Api(LINE4, 0, "Gagal generate QR", CDISP);
            WaitEnterAndEscKey_Api(3);
        }

		if (condition == 0) {
			G_sys_param.con = 1; // request graceful shutdown handled by main loop
			ScrBrush_Api();
			return;
		} else {
			QRpos("POS2");
		}
    } else {
        ScrBrush_Api();
        ScrCls_Api();
        ScrDisp_Api(LINE5, 0, "Pembayaran Gagal", CDISP);
        WaitEnterAndEscKey_Api(5);
        ScrBrush_Api();
    }
}


// void splitStringOK(unsigned char *extracted, int *condition)
// {
// 	MAINLOG_L1("SplitStringOK");
// 	MAINLOG_L1("Isinya apa %s", extracted);
// 	if (strcmp((char *)extracted, "OK") == 0)
// 	{
// 		int ret, err;
// 		Network n;
// 		MQTTClient c;
// 		MQTTPacket_connectData data = MQTTPacket_connectData_initializer;
// 		MAINLOG_L1("MQTT Connecting to server");
// 		memset(&c, 0, sizeof(MQTTClient));
// 		c.defaultMessageHandler = onDefaultMessageArrived;
// 		n.mqttconnect = net_connect;
// 		n.mqttclose = net_close;
// 		n.mqttread = net_read;
// 		n.mqttwrite = net_write;
// 		n.netContext = n.mqttconnect(NULL, G_sys_param.mqtt_server, G_sys_param.mqtt_port, 90000, 0, &err);
// 		AppPlayTip("Payment Success");
// 		MQTTDisconnect(&c);
// 		n.mqttclose(n.netContext);
// 		G_sys_param.con = 1;
// 		ScrBrush_Api();
// 		ScrCls_Api();
// 		ScrDisp_Api(LINE5, 0, "Pembayaran Berhasil", CDISP);
// 		WaitEnterAndEscKey_Api(5);
// 		ScrBrush_Api();
// 		return;
// 	}
// 	MAINLOG_L1("split masuk sini");
// 	char *token;
// 	char status[1024]; // Allocate memory for qr
// 	char id[256];			 // Allocate memory for amount
// 	status[0] = '\0';
// 	id[0] = '\0';
// 	token = strtok(extracted, ";");
// 	if (token != NULL)
// 	{
// 		//		int number = atoi(token);  // Convert the token to an integer
// 		MAINLOG_L1("split 1 %s", token);
// 		strcpy(status, token);
// 		if (strcmp((char *)token, "OK") == 0)
// 		{
// 			AppPlayTip("Payment Success");
// 		}
// 	}

// 	// Get the second token (string part)
// 	token = strtok(NULL, ";");
// 	if (token != NULL)
// 	{
// 		MAINLOG_L1("split 2 %s", token);
// 		strcpy(id, token);
// 	}

// 	// get the third part (amount part)
// 	// token = strtok(NULL, ";");
// 	// if (token != NULL)
// 	// {
// 	// 	MAINLOG_L1("split 3 %s", token);
// 	// 	int amount = atoi(token);
// 	// 	char payment_alert[250] = {0};
// 	// 	numberToWords(amount, payment_alert);

// 	// 	sprintf(payment_alert, "Your payment of %s rupiah has been received", payment_alert);

// 	// 	AppPlayTip(payment_alert);
// 	// }
// 	char link[] = "https://hot.uruz.id/transactions-services/transactions/downloadInvoice";
// 	char amount[256]; // Example initialization, replace with actual logic
// 	amount[0] = '\0';
// 	strcpy(amount, "100");
// 	char merchant[256]; // Example initialization, replace with actual logic
// 	merchant[0] = '\0';
// 	int fileLen2, ret4, loc2 = 0;
// 	char TempBuf2[1025];
// 	fileLen2 = GetFileSize_Api("/ext/merchant.txt");
// 	memset(TempBuf2, 0, sizeof(TempBuf2));
// 	ret4 = ReadFile_Api("/ext/merchant.txt", TempBuf2, loc2, &fileLen2);
// 	MAINLOG_L1("readfile = %s", TempBuf2);
// 	strcpy(merchant, TempBuf2);
// 	int len_a = strlen(link);
// 	int len_b = strlen(id);
// 	int len_c = strlen(merchant);
// 	int final_len = len_a + 1 + len_b + 1 + len_c + 1 + 7;
// 	char final_url[final_len];
// 	int ret2;
// 	sprintf(final_url, "%s?id=%s&merchant_name=%s", link, id, merchant);
// 	MAINLOG_L1("MQTT message arrived POS %s", final_url);
// 	ret2 = QRInvoice(final_url);

// 	if (ret2 == 0)
// 	{
// 		if (condition == 0)
// 		{
// 			int ret, err;
// 			Network n;
// 			MQTTClient c;
// 			MQTTPacket_connectData data = MQTTPacket_connectData_initializer;
// 			MAINLOG_L1("MQTT Connecting to server");
// 			memset(&c, 0, sizeof(MQTTClient));
// 			c.defaultMessageHandler = onDefaultMessageArrived;
// 			n.mqttconnect = net_connect;
// 			n.mqttclose = net_close;
// 			n.mqttread = net_read;
// 			n.mqttwrite = net_write;
// 			n.netContext = n.mqttconnect(NULL, G_sys_param.mqtt_server, G_sys_param.mqtt_port, 90000, 0, &err);
// 			MQTTDisconnect(&c);
// 			n.mqttclose(n.netContext);
// 			G_sys_param.con = 1;
// 			ScrBrush_Api();
// 			return;
// 		}
// 		else
// 		{
// 			QRpos("POS2");
// 		}
// 		//		return;
// 	}
// }
static void onTopicMessageArrivedPOS(MessageData *md)
{
	// network.mqttclose(network.netContext);

	MAINLOG_L1("Start onTopicMessageArrivedPOS");
	unsigned char buf[1024];
	unsigned char bcdtime[64], asc[12] = {0};
	char *pChar, *pDot = NULL;
	int countMP3 = 0, loc = 0, num = 0, ret, amount;
	unsigned char mp3File[10][10];

	MQTTMessage *m = md->message;

	MAINLOG_L1("MQTT message arrived POS");

	memcpy(buf, md->topicName->lenstring.data, md->topicName->lenstring.len);
	buf[md->topicName->lenstring.len] = 0;
	MAINLOG_L1("MQTT recv topic:%s", buf);

	memcpy(buf, m->payload, m->payloadlen);
	buf[m->payloadlen] = 0;
	MAINLOG_L1("MQTT recv payload:%s", buf);

	if (strcmp((char *)buf, "OK") == 0)
	{
		ScrBrush_Api();
		// AppPlayTip("Payment Success");
		if (!g_cardnfc_active) {
			// Old behavior:
			// AppPlayTip("Pembayaran Diterima");
			// New behavior:
			play_pembayaran_diterima_mp3_or_tts();
		} else {
			MAINLOG_L1("[MQTT] Suppress tip during CardNFC");
		}
		ScrCls_Api();
		ScrDisp_Api(LINE5, 0, "Pembayaran Berhasil", CDISP);
		WaitEnterAndEscKey_Api(5);
		ScrBrush_Api();
		// After success, exit MQTT loop and return to main face.
		G_sys_param.con = 1;
	}
	else
	{
		MAINLOG_L1("Before calling splitStringPOS");
		splitStringPOS(buf);
		MAINLOG_L1("After calling splitStringPOS");
	}
}

static void onTopicMessageArrivedStatic(MessageData *md)
{
	unsigned char buf[1024];
	unsigned char bcdtime[64], asc[12] = {0};
	char *pChar, *pDot = NULL;
	int countMP3 = 0, loc = 0, num = 0, ret, amount;
	unsigned char mp3File[10][10];

	MQTTMessage *m = md->message;

	MAINLOG_L1("MQTT message arrived POS");

	memcpy(buf, md->topicName->lenstring.data, md->topicName->lenstring.len);
	buf[md->topicName->lenstring.len] = 0;
	MAINLOG_L1("MQTT recv topic:%s", buf);

	memcpy(buf, m->payload, m->payloadlen);
	buf[m->payloadlen] = 0;
	MAINLOG_L1("MQTT recv message:%s", buf);

	if (strcmp((char *)buf, "OK") == 0)
	{
		// AppPlayTip("Payment Success");
		if (!g_cardnfc_active) {
			// Old behavior:
			// AppPlayTip("Pembayaran Diterima");
			// New behavior:
			play_pembayaran_diterima_mp3_or_tts();
		} else {
			MAINLOG_L1("[MQTT] Suppress tip during CardNFC");
		}
	}
}

void splitStringPOS(unsigned char *extracted)
{
	MAINLOG_L1("start split masuk sini POS");
	MAINLOG_L1("extracted: %s", extracted);
	char formattedNumber[20];

	secscrOpen_lib();
	secscrSetBackLightMode_lib(2);
	secscrSetAttrib_lib(4, 1);
	secscrCls_lib();

	char buf[3];  // enough for "10", "9", ..., "1" and '\0'
	int result = split(extracted, ";");
	if (result > 0)
	{
		char *urlInvoice = get_token(3);
		char *partnerRef = get_token(4);

		saveSSID("/ext/partner_ref_pos.txt", "");

		if(partnerRef != NULL && strlen(partnerRef) > 0){
			saveSSID("/ext/partner_ref_pos.txt", partnerRef);
			MAINLOG_L1("partnerRef: %s", partnerRef);
		}

		MAINLOG_L1("partnerRef: %s", partnerRef);
		if (strcmp((char *)get_token(0), "OK") == 0)
		{
				//index 0 = ok
	  		//index 1 = UUID
			  //index 2 = amount
				//index 3 = url invoice
			MAINLOG_L1("Result is not null");
			MAINLOG_L1("Status: %s", get_token(0));
			MAINLOG_L1("UUID: %s", get_token(1));
			MAINLOG_L1("Amount: %s", get_token(2));
			MAINLOG_L1("URLINVOICE: %s", get_token(3));

			MAINLOG_L1("DIA OK DONG");
			// formatRupiah(get_token(2), formattedNumber);
			// secscrPrint_lib(0, 0, 0, formattedNumber);
			ScrCls_Api();
			ScrBrush_Api();
			
			{
				char amtWords[256] = {0};
				const char *amtTok = get_token(2);
				if (amtTok && strlen(amtTok) > 0) {
					amountToWordsID(amtTok, amtWords);
				}
				
				if (!g_cardnfc_active) {
					if (amtWords[0]) {
						char sentence[384] = {0};
						snprintf(sentence, sizeof(sentence), "%s rupiah", amtWords);
						// AppPlayTip("Pembayaran Diterima");
						// AppPlayTip(sentence);
						play_pembayaran_diterima_mp3_or_tts();
						int aRet = AppPlayTipviaMP3FromDir("/ext/tts5", sentence);
						MAINLOG_L1("[TTS-MP3] splitStringPOS: AppPlayTipviaMP3FromDir ret=%d", aRet);
						if (aRet != 0) {
							MAINLOG_L1("[TTS-MP3] splitStringPOS: nominal MP3 failed, fallback to TTS sentence");
							AppPlayTip(sentence);
						}
					} else {
						// AppPlayTip("Pembayaran Diterima");
						play_pembayaran_diterima_mp3_or_tts();
					}
				} else {
					MAINLOG_L1("[MQTT] Suppress tip during CardNFC");
				}
			}

		if (urlInvoice != NULL && strcmp(urlInvoice, "null") != 0 && strlen(urlInvoice) > 0) {
				char amtClean[64] = {0};
                const char *amtSrc = get_token(2);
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
			    int ret = QREncodeString(urlInvoice, 3, 3, QRBMP, 3);
					if (ret == 0) {
						ScrCls_Api();  
						MAINLOG_L1("Formatted number: %s", formattedNumber);
						snprintf(successMsg, sizeof(successMsg), "Pembayaran Diterima");
						snprintf(amountMsg, sizeof(amountMsg), "Rp. %s", formattedNumber);
   						 ScrDisp_Api(LINE1, 0, successMsg, CDISP);
						 ScrDisp_Api(LINE2, 0, amountMsg, CDISP);
						 secscrCls_lib();

						 snprintf(secDisplay, sizeof(secDisplay), "Rp. %s", formattedNumber);
   						 secscrPrint_lib(0, 0, 0, secDisplay);

						ScrDisp_Api(LINE4, 0, "E-Receipt", CDISP);        // show title
						ScrDispImage_Api(QRBMP, 40, 70);         
						KBFlush_Api(); // drop residual key events before countdown starts
						for (int i = 30; i > 0; i--) {
								char buf[4];  // to hold "30" + '\0'
								if (i >= 100) {
										// We never hit this, but it's safe
										buf[0] = '9';
										buf[1] = '9';
										buf[2] = '\0';
								} else if (i >= 10) {
										buf[0] = '0' + (i / 10);
										buf[1] = '0' + (i % 10);
										buf[2] = '\0';
								} else {
										buf[0] = '0' + i;
										buf[1] = '\0';
								}
								ScrDisp_Api(LINE3, 0, "          ", CDISP);        
								ScrDisp_Api(LINE3, 0, buf, CDISP);                
								int key = WaitAnyKey_Api(1); // allow exit while keeping a real 1s cadence
								if (key == ESC || key == ENTER) {
									MAINLOG_L1("QR closed early by key: %d", key);
									break;
								}
						}
						KBFlush_Api();
						secscrCls_lib();
						G_sys_param.con = 1;
						return;
					} 
					else {
						MAINLOG_L1("RET BUKAN 0 FIX SOMETHING BAD HAPPENED");
						secscrCls_lib();

						ScrDisp_Api(LINE4, 0, "Gagal generate QR", CDISP);
					}
					// QRpos("POS2");
			} else {
				ScrCls_Api();
				// ScrDisp_Api(LINE2, 0, "Payment Success", CDISP);
				ScrDisp_Api(LINE2, 0, "Pembayaran Diterima", CDISP);
			}
		}
		else
		{
				//index 0 = Content
				//index 1 = Amount
				//index 2 = UUID
				
			MAINLOG_L1("Result is not null");
			MAINLOG_L1("QRContent: %s", get_token(0));
			MAINLOG_L1("Amount: %s", get_token(1));
			MAINLOG_L1("UUID: %s", get_token(2));
			MAINLOG_L1("PARNTER REFERENCE: %s", get_token(4));
			MAINLOG_L1("INVOICE: %s", get_token(3));
			QRDispTestNobu(get_token(0), get_token(1), "qr");
		}
	} else {
		MAINLOG_L1("Result is null");
	}
}

static void onTopicMessageArrivedQR(MessageData *md)
{
	unsigned char buf[1024];

	MQTTMessage *m = md->message;

	MAINLOG_L1("MQTT message arrived isomedik registrasi/discharge");

	memcpy(buf, md->topicName->lenstring.data, md->topicName->lenstring.len);
	buf[md->topicName->lenstring.len] = 0;
	MAINLOG_L1("MQTT recv topic:%s", buf);

	memcpy(buf, m->payload, m->payloadlen);
	buf[m->payloadlen] = 0;
	MAINLOG_L1("MQTT recv message:%s", buf);

	MAINLOG_L1("qr_title = %s", qr_title);

	struct _LCDINFO lcdInfo;

	memset(&lcdInfo, 0, sizeof(lcdInfo));
	ScrGetInfo_Api(&lcdInfo);

	QREncodeString(buf, 4, 3, QRBMP, 5);
	ScrCls_Api();
	ScrDisp_Api(LINE1, 0, qr_title, CDISP);
	scrSetBackLightMode_lib(2, 1000);
	ScrDispImage_Api(QRBMP, 40, 90);
}

// kalo semuanya udh update ke versi V.0.0.16, onTopicMessageArrivedQR yang lama boleh dihapus
static void onTopicMessageArrivedQRV2(MessageData *md)
{
	unsigned char buf[1024];

	MQTTMessage *m = md->message;

	MAINLOG_L1("MQTT message arrived display QR");

	memcpy(buf, md->topicName->lenstring.data, md->topicName->lenstring.len);
	buf[md->topicName->lenstring.len] = 0;
	MAINLOG_L1("MQTT recv topic:%s", buf);

	memcpy(buf, m->payload, m->payloadlen);
	buf[m->payloadlen] = 0;
	MAINLOG_L1("MQTT recv message:%s", buf);

	struct _LCDINFO lcdInfo;

	memset(&lcdInfo, 0, sizeof(lcdInfo));
	ScrGetInfo_Api(&lcdInfo);

	// tampilin QR
	// struktur JSON
	// {
  //   "title": "ini title", // maksimal 19 karakter, default "QR Code"
  //   "qr": "Ini dari set display QR" // maksimal 84 karakter
	// }
	cJSON *json = cJSON_Parse(buf);

	if (json == NULL) {
		MAINLOG_L1("Failed to parse JSON");
		return 1;
	}

	cJSON *title = cJSON_GetObjectItem(json, "title");
	cJSON *qr = cJSON_GetObjectItem(json, "qr");

	QREncodeString(qr->valuestring, 15, 3, QRBMP, 2);
	ScrCls_Api();
	ScrDisp_Api(LINE2, 0, title->valuestring, CDISP);
	scrSetBackLightMode_lib(2, 1000);
	ScrDispImage_Api(QRBMP, 40, 90);
}


static unsigned char pSendBuf[1024];
static unsigned char pReadBuf[1024];
int mQTTMainThread(char *param, int *singleRun)
{
 	u8 Key;
	int ret, err;
	Network n;        
    MQTTClient c;
	g_mqttClient = c;
	g_network = n;

	char string[200] = "";

	
	MQTTPacket_connectData data = MQTTPacket_connectData_initializer;
	char TempBuf2[1025];
	int Len2 = 0, ret4 = 0, loc2 = 0;
	int fileLen2 = 0;
	int diff2 = 0;

	char merchant_id_nobu[128] = {0};
    char external_store_id[128] = {0};
    int fileLenMerchant = GetFileSize_Api("/ext/merchant_id_nobu.txt");
    int fileLenStore = GetFileSize_Api("/ext/external_store_id.txt");
    ReadFile_Api("/ext/merchant_id_nobu.txt", merchant_id_nobu, 0, &fileLenMerchant);
    ReadFile_Api("/ext/external_store_id.txt", external_store_id, 0, &fileLenStore);
    merchant_id_nobu[fileLenMerchant] = '\0';
    external_store_id[fileLenStore] = '\0';
	MAINLOG_L1("merchant_id_nobu: %s", merchant_id_nobu);
	MAINLOG_L1("external_store_id: %s", external_store_id);

	// Prevent double start: keep existing connection alive
	if (mqtt_connection_active) {
		MAINLOG_L1("[MQTT] Session already active, skip mQTTMainThread");
		return 0;
	}
	mqtt_connection_active = 1;

	memset(TempBuf2, 0, sizeof(TempBuf2));
	portClose_lib(10);
	portOpen_lib(10, NULL);
	portFlushBuf_lib(10);
	fileLen2 = GetFileSize_Api("/ext/serial.txt");
	MAINLOG_L1("readfile = %d", fileLen2);
	memset(TempBuf2, 0, sizeof(TempBuf2));
	ret4 = ReadFile_Api("/ext/serial.txt", TempBuf2, loc2, &fileLen2);
	MAINLOG_L1("readfile function mQTTMainThread  = %d", ret4);
	MAINLOG_L1("readfile function mQTTMainThread = %s", TempBuf2);
	MAINLOG_L1("MQTT Param function mQTTMainThread = %s", param);
	if (ret4 == 3)
	{
		mqtt_connection_active = 0; // abort, serial number missing
		dev_disconnect();
		ScrCls_Api();
		ScrDisp_Api(LINE1, 0, "Tidak Ada Serial Number Harap ", CDISP);
		ScrDisp_Api(LINE2, 0, "Sync Terlebih Dahulu", CDISP);
		WaitEnterAndEscKey_Api(12);
		return;
	}

	if (strcmp((char *)param, "payment-pos") == 0)
	{
		MAINLOG_L1("masuk if");
		strcpy(G_sys_param.mqtt_topic, "aisino/dynamicQR/payment-pos/");
	}

	// if (strcmp((char *)param, "payment-pos") == 0) {

	// 	sprintf(G_sys_param.mqtt_topic, "aisino/dynamicQR/payment-pos/");
	// 	MAINLOG_L1("MQTT topic (serial) = %s", G_sys_param.mqtt_topic);
	// 	// ret = MQTTSubscribe(&c, G_sys_param.mqtt_topic, G_sys_param.mqtt_qos, onTopicMessageArrivedPOS);
	// 	MAINLOG_L1("MQTTSubscribe serial topic result: %d", ret);

	// 	if (strlen(merchant_id_nobu) > 0 && strlen(external_store_id) > 0) {
	// 		char custom_topic[256] = {0};
	// 		sprintf(custom_topic, "aisino/dynamicQR/payment-pos/%s-%s",
	// 				merchant_id_nobu, external_store_id);
	// 		MAINLOG_L1("MQTT topic (merchant-store) = %s", custom_topic);
	// 		ret = MQTTSubscribe(&c, custom_topic, G_sys_param.mqtt_qos, onTopicMessageArrivedPOS);
	// 		MAINLOG_L1("MQTTSubscribe merchant-store topic result: %d", ret);
	// 	} else {
	// 		MAINLOG_L1("ERROR: merchant_id_nobu atau external_store_id kosong, topic custom tidak di-subscribe");
	// 	}
	// }


	else if (strcmp((char *)param, "payment") == 0)
	{
		MAINLOG_L1("masuk else if");
		strcpy(G_sys_param.mqtt_topic, "aisino/dynamicQR/payment/");
	}
	else if (strcmp((char *)param, "static") == 0)
	{
		MAINLOG_L1("masuk else if");
		strcpy(G_sys_param.mqtt_topic, "aisino/staticQR/payment/");
	}
	else if (strcmp((char *)param, "isomedik-registrasi") == 0)
	{
		MAINLOG_L1("masuk else if");
		strcpy(G_sys_param.mqtt_topic, "aisino/dynamicQR/isomedik-registrasi/");
		strcpy(qr_title, "QR Registrasi");
	}
	else if (strcmp((char *)param, "isomedik-discharge") == 0)
	{
		MAINLOG_L1("masuk else if");
		strcpy(G_sys_param.mqtt_topic, "aisino/dynamicQR/isomedik-discharge/");
		strcpy(qr_title, "QR Discharge");
	}
	else
	{
		MAINLOG_L1("masuk else");
		strcpy(G_sys_param.mqtt_topic, "aisino/dynamicQR/payment/");
	}
	strcat(G_sys_param.mqtt_topic, TempBuf2);
	G_sys_param.con = 0;
	MAINLOG_L1("MQTT topic = %s", G_sys_param.mqtt_topic);

	MAINLOG_L1("MQTT Connecting to server");

	memset(&c, 0, sizeof(MQTTClient));
	MQTTClientInit(&c, &n, 20000, pSendBuf, 1024, pReadBuf, 1024);

	c.defaultMessageHandler = onDefaultMessageArrived;

	n.mqttconnect = net_connect;
	n.mqttclose = net_close;
	n.mqttread = net_read;
	n.mqttwrite = net_write;

	n.netContext = n.mqttconnect(NULL, G_sys_param.mqtt_server, G_sys_param.mqtt_port, 5000, 0, &err);
	if (n.netContext == NULL)
	{
		MAINLOG_L1("MQTT n.netContext == NUL, err = %d", err);
		MQTTDisconnect(&c);
		n.mqttclose(n.netContext);
		mqtt_connection_active = 0;
		dev_disconnect();
		ScrCls_Api();
		ScrDisp_Api(LINE1, 0, "Tidak Ada Koneksi", CDISP);
		ScrDisp_Api(LINE2, 0, "Internet", CDISP);
		WaitEnterAndEscKey_Api(5);
		//		ScrCls_Api();
		//		ScrDisp_Api(LINE1, 0, "Connecting ...", CDISP);
		//		connectWifi();
		//		WaitEnterAndEscKey_Api(10);
		return;
	}

	data.willFlag = 0;
	data.MQTTVersion = 4; // 3.1.1
	data.clientID.cstring = G_sys_param.mqtt_client_id;
	data.username.cstring = "aisino";
	data.password.cstring = "uruzaisino@123";
	data.keepAliveInterval = G_sys_param.mqtt_keepalive;
	data.cleansession = 1;

	MAINLOG_L1("MQTT cleansession : %d", data.cleansession);
	ret = MQTTConnect(&c, &data);
	MAINLOG_L1("MQTTConnect : %d", ret);
	MAINLOG_L1("Ini Paramsnya : %d", (char *)param);
	if (ret != 0)
	{
		MQTTDisconnect(&c);
		n.mqttclose(n.netContext);
		mqtt_connection_active = 0;
		dev_disconnect();
		ScrCls_Api();
		ScrDisp_Api(LINE1, 0, "Gagal Konek Ke", CDISP);
		ScrDisp_Api(LINE2, 0, "Server", CDISP);
		WaitEnterAndEscKey_Api(12);
		return;
	}
	if (strcmp((char *)param, "payment-pos") == 0)
	{
		MAINLOG_L1("if payment-pos mqttMainThread");
		ret = MQTTSubscribe(&c, G_sys_param.mqtt_topic, G_sys_param.mqtt_qos, onTopicMessageArrivedPOS);
	}
	else if (strcmp((char *)param, "payment") == 0)
	{
		MAINLOG_L1("MQTT subscribe : %s", G_sys_param.mqtt_topic);
		ret = MQTTSubscribe(&c, G_sys_param.mqtt_topic, G_sys_param.mqtt_qos, onTopicMessageArrived);
	}
	else if (strcmp((char *)param, "static") == 0)
	{
		ret = MQTTSubscribe(&c, G_sys_param.mqtt_topic, G_sys_param.mqtt_qos, onTopicMessageArrivedStatic);
	}
	else if (strcmp((char *)param, "isomedik-registrasi") == 0)
	{
		ret = MQTTSubscribe(&c, G_sys_param.mqtt_topic, G_sys_param.mqtt_qos, onTopicMessageArrivedQR);
	}
	else if (strcmp((char *)param, "isomedik-discharge") == 0)
	{
		ret = MQTTSubscribe(&c, G_sys_param.mqtt_topic, G_sys_param.mqtt_qos, onTopicMessageArrivedQR);
	}
	else
	{
		ret = MQTTSubscribe(&c, G_sys_param.mqtt_topic, G_sys_param.mqtt_qos, onTopicMessageArrivedStatic);
	}
	MAINLOG_L1("MQTTSubscribe : %d", ret);
	if (ret != 0)
	{
		MQTTDisconnect(&c);
		n.mqttclose(n.netContext);
		mqtt_connection_active = 0;
		dev_disconnect();
		ScrCls_Api();
		ScrDisp_Api(LINE1, 0, "Gagal Konek Ke", CDISP);
		ScrDisp_Api(LINE2, 0, "Server", CDISP);
		WaitEnterAndEscKey_Api(12);
		return;
	}

	if( singleRun == 1 ){
		int retYield = MQTTYield(&c, 1000);
		MAINLOG_L1("MQTTYield(singleRun): %d", retYield);
		MQTTDisconnect(&c);
		n.mqttclose(n.netContext);
		mqtt_connection_active = 0;
		return;
	}

	MAINLOG_L1("MQTT Connected");
	int limit = 90;
	char str[256];
	while (1)
	{
		//		ScrBrush_Api();
		//		ScrCls_Api();
		if (strcmp((char *)param, "payment") == 0)
		{
			MAINLOG_L1("Checkpoint 1");
			sprintf(str, "%d", limit);
			sprintf(str + strlen(str), "s");
			ScrDisp_Api(LINE1, 0, str, CDISP);
			limit--;
			if (limit == 0)
			{
				MAINLOG_L1("MQTTYield: %d", ret);
				mqtt_connection_active = 0;
				dev_disconnect();
				ScrCls_Api();
				ScrDisp_Api(LINE1, 0, "Timeout", CDISP);
				WaitEnterAndEscKey_Api(5);
				return;
				break;
			}
		}

		MAINLOG_L1("G_sys_param.con: %d", G_sys_param.con);

		if (G_sys_param.con == 0)
		{
			int Result = 0;
			Result = GetKey_Api();
			if (Result == 0x1B)
			{
				MAINLOG_L1("Checkpoint 2");
				ScrCls_Api();
				MQTTDisconnect(&c);
				n.mqttclose(n.netContext);
				mqtt_connection_active = 0;
				return;
				break;
			}
			ret = MQTTYield(&c, 1000); // set heartbeat time
			if (ret < 0)
			{
				MAINLOG_L1("Checkpoint 3");
				MAINLOG_L1("MQTTYield: %d", ret);
				mqtt_connection_active = 0;
				dev_disconnect();
				ScrCls_Api();
				ScrDisp_Api(LINE1, 0, "Koneksi Terputus", CDISP);
				WaitEnterAndEscKey_Api(12);
				return;
				break;
			}
			// TODO: Check SMS message
			Delay_Api(10);
		}
		else if (G_sys_param.con == 1)
		{
			ScrCls_Api();
			MQTTDisconnect(&c);
			n.mqttclose(n.netContext);
			mqtt_connection_active = 0;
			return;
			break;
		}
	}

	MQTTDisconnect(&c);
	n.mqttclose(n.netContext);
	mqtt_connection_active = 0;
	return 0;
	
}

char receivedTopic[256];
char specificTopic[256] = {0};	// if specific contains non null string, only listen to this topic
// ini buat mqtt yang ada di sebelum menu utama
int mqttMainThreadV2()
{
	u8 Key;
	int ret, err;
	MQTTClient client;
	char string[200] = "";
	int exitReason = 0;
	MQTTPacket_connectData data = MQTTPacket_connectData_initializer;
	char TempBuf2[1025];
	int Len2 = 0, ret4 = 0, loc2 = 0;
	int fileLen2 = 0;
	int diff2 = 0;

	memset(TempBuf2, 0, sizeof(TempBuf2));
	portClose_lib(10);
	portOpen_lib(10, NULL);
	portFlushBuf_lib(10);
	fileLen2 = GetFileSize_Api("/ext/serial.txt");
	MAINLOG_L1("readfile = %d", fileLen2);
	memset(TempBuf2, 0, sizeof(TempBuf2));
	ret4 = ReadFile_Api("/ext/serial.txt", TempBuf2, loc2, &fileLen2);
	MAINLOG_L1("readfile = %d", ret4);
	MAINLOG_L1("readfile = %s", TempBuf2);
	if (ret4 == 3)
	{
		mqtt_connection_active = 0;
		dev_disconnect();
		ScrCls_Api();
		ScrDisp_Api(LINE1, 0, "Tidak Ada Serial Number Harap ", CDISP);
		ScrDisp_Api(LINE2, 0, "Sync Terlebih Dahulu", CDISP);
		WaitEnterAndEscKey_Api(12);
		return 0;
	}

	strcpy(G_sys_param.mqtt_topic, "aisino/dynamicQR/+/");
	strcat(G_sys_param.mqtt_topic, TempBuf2);
	G_sys_param.con = 0;
	MAINLOG_L1("MQTT topic = %s", G_sys_param.mqtt_topic);
	MAINLOG_L1("MQTT Connecting to server");

	memset(&client, 0, sizeof(MQTTClient));
	MQTTClientInit(&client, &network, 20000, pSendBuf, 1024, pReadBuf, 1024);

	client.defaultMessageHandler = onDefaultMessageArrived;

	network.mqttconnect = net_connect;
	network.mqttclose   = net_close;
	network.mqttread    = net_read;
	network.mqttwrite   = net_write;

	network.netContext = network.mqttconnect(NULL, G_sys_param.mqtt_server, G_sys_param.mqtt_port, 5000, 0, &err);
	if (network.netContext == NULL)
	{
		MAINLOG_L1("MQTT network.netContext == NUL, err = %d", err);
		MQTTDisconnect(&client);
		network.mqttclose(network.netContext);
		mqtt_connection_active = 0;
		dev_disconnect();
		ScrCls_Api();
		ScrDisp_Api(LINE1, 0, "Tidak Ada Koneksi", CDISP);
		ScrDisp_Api(LINE2, 0, "Internet", CDISP);
		WaitEnterAndEscKey_Api(5);
		return 0;
	}

	data.willFlag = 0;
	data.MQTTVersion = 4; // 3.1.1
	data.clientID.cstring = G_sys_param.mqtt_client_id;
	data.username.cstring = "aisino";
	data.password.cstring = "uruzaisino@123";
	data.keepAliveInterval = G_sys_param.mqtt_keepalive;
	data.cleansession = 1;

	MAINLOG_L1("MQTT cleansession : %d", data.cleansession);
	ret = MQTTConnect(&client, &data);
	MAINLOG_L1("MQTTConnect : %d", ret);
	if (ret != 0)
	{
		MQTTDisconnect(&client);
		network.mqttclose(network.netContext);
		mqtt_connection_active = 0;
		dev_disconnect();
		ScrCls_Api();
		ScrDisp_Api(LINE1, 0, "Gagal Konek Ke", CDISP);
		ScrDisp_Api(LINE2, 0, "Server", CDISP);
		WaitEnterAndEscKey_Api(12);
		return 0;
	}

	ret = MQTTSubscribe(&client, G_sys_param.mqtt_topic, G_sys_param.mqtt_qos, mqttTopicRouter);
	MAINLOG_L1("mqtt topic return");

	MAINLOG_L1("MQTTSubscribe : %d", ret);
	if (ret != 0)
	{
		MQTTDisconnect(&client);
		network.mqttclose(network.netContext);
		mqtt_connection_active = 0;
		dev_disconnect();
		ScrCls_Api();
		ScrDisp_Api(LINE1, 0, "Gagal Konek Ke", CDISP);
		ScrDisp_Api(LINE2, 0, "Server", CDISP);
		WaitEnterAndEscKey_Api(12);
		return 0;
	}

	MAINLOG_L1("MQTT Connected");

	
	int limit = 90;
	char str[256];
	while (1)
	{
		if (strcmp((char *)receivedTopic, "payment") == 0)
		{
			MAINLOG_L1("Checkpoint 1");
			sprintf(str, "%d", limit);
			sprintf(str + strlen(str), "s");
			ScrDisp_Api(LINE1, 0, str, CDISP);
			limit--;
			if (limit == 0)
			{
				MAINLOG_L1("MQTTYield : %d", ret);
				ScrCls_Api();
				ScrDisp_Api(LINE1, 0, "Timeout", CDISP);
				WaitEnterAndEscKey_Api(5);
				break;
			}
		}

		if (G_sys_param.con == 0)
		{
			int Result = 0;
			Result = GetKey_Api();
			if (Result == ESC || Result == ENTER)
			{
				MAINLOG_L1("Checkpoint 2");
				
				ScrCls_Api();
				MAINLOG_L1("Call mqttclose");
				exitReason = 1; // user requested to exit MQTT loop
				break;
			}
			ret = MQTTYield(&client, 1000); // set heartbeat time
			if (ret < 0)
			{
				MAINLOG_L1("MQTTYield : Koneksi Terputus");
				exitReason = 0;
				// ScrCls_Api();
				// ScrDisp_Api(LINE1, 0, "Koneksi Terputus", CDISP);
				// WaitEnterAndEscKey_Api(12);
				break;
			}
			Delay_Api(10);
		}
		else if (G_sys_param.con == 1)
		{
			MAINLOG_L1("Checkpoint 3");
			ScrCls_Api();
			exitReason = 0; // internal request (e.g., NFC/POS flow) to leave MQTT loop
			break;
		}
	}
	
	mqtt_connection_active = 0;
	dev_disconnect();
	MQTTDisconnect(&client);
	network.mqttclose(network.netContext);
	MAINLOG_L1("Call mqttclose");

	// If an NFC request was queued, handle it now (after MQTT is closed).
	if (g_nfc_req_pending) {
		MAINLOG_L1("[NFC] Running CardNFC from mqttMainThreadV2");
		KBFlush_Api();
		CardNFC(g_nfc_partner_ref, g_nfc_amount, g_nfc_invoice_url);
		g_nfc_req_pending = 0;
		g_cardnfc_active = 0;
	}
	return exitReason;
}

// extract third segment of given topic
// aisino/dynamicQR/payment/<serial_number>
// aisino/dynamicQR/pos/<serial_number>
// aisino/dynamicQR/registration/<serial_number>
// aisino/dynamicQR/nobu_nfc/<serial_number>

// int extract_third_segment(const char *topic, char *third_segment) {
//     if (!topic || !third_segment) {
//         MAINLOG_L1("[TOK3] NULL input pointer");
//         return 1;
//     }

//     char copy[512];
//     strncpy(copy, topic, sizeof(copy) - 1);
//     copy[sizeof(copy) - 1] = '\0';

//     MAINLOG_L1("[TOK3] Original Topic: [%s]", copy);

//     // Optional: Print hex of topic string to debug hidden characters
//     for (int i = 0; copy[i] != '\0'; i++) {
//         MAINLOG_L1("[TOK3] char[%d] = 0x%02X (%c)", i, (unsigned char)copy[i], copy[i]);
//     }

//     char *token = strtok(copy, "/");
//     int count = 0;

//     while (token != NULL) {
//         count++;
//         MAINLOG_L1("[TOK3] Token %d: %s", count, token);

//         if (count == 3) {
//             strncpy(third_segment, token, 99);
//             third_segment[99] = '\0';
//             MAINLOG_L1("[TOK3] ✅ Third segment extracted: %s", third_segment);
//             return 0;
//         }

//         token = strtok(NULL, "/");
//     }

//     MAINLOG_L1("[TOK3] Not enough segments in topic");
//     return 1;
// }


int extract_third_segment_len(const char *topic, int topic_len, char *third_segment) {
    if (!topic || !third_segment || topic_len <= 0) {
        MAINLOG_L1("[TOK3] NULL input pointer atau length invalid");
        return 1;
    }

    int count = 0;
    const char *start = NULL;
    const char *end   = NULL;

    for (int i = 0; i < topic_len; i++) {
        if (topic[i] == '/') {
            count++;
            if (count == 2) {
                start = topic + i + 1;  
            } else if (count == 3) {
                end = topic + i;  
                break;
            }
        }
    }

    if (count < 2) {
        MAINLOG_L1("[TOK3] Not enough segments in topic");
        return 1;
    }

    if (!end) {
        end = topic + topic_len;
    }

    int len = end - start;
    if (len > 99) len = 99;

    memcpy(third_segment, start, len);
    third_segment[len] = '\0';

    MAINLOG_L1("[TOK3] ✅ Third segment extracted: %s", third_segment);
    return 0;
}

void onTopicMessageArrivedNFC(MessageData *md) {
	// network.mqttclose(network.netContext);
	// Jangan tutup socket di dalam callback agar MQTT tetap bisa listen
	MAINLOG_L1("MQTT NFC Arrived");
	unsigned char buf[512];
	MQTTMessage *m = md->message;

	size_t copy_len = m->payloadlen;
	if (copy_len >= sizeof(buf)) {
		copy_len = sizeof(buf) - 1;
	}
	memcpy(buf, m->payload, copy_len);
	buf[copy_len] = 0;
	MAINLOG_L1("NFC payload len: %d", m->payloadlen);
	MAINLOG_L1("NFC payload raw: %s", buf);

	cJSON *mqttBody = cJSON_Parse((char *)buf);
	if (mqttBody == NULL) {
		MAINLOG_L1("MQTT parse json failed");
		return;
	}

	cJSON *amount = cJSON_GetObjectItem(mqttBody, "amount");
	int amountValue = 0;
	if (!amount) {
		MAINLOG_L1("MQTT parse amount failed: missing field");
		cJSON_Delete(mqttBody);
		return;
	}
	if (cJSON_IsNumber(amount)) {
		long long rawAmount = amount->valueint64; // prefer extended integer if available
		if (rawAmount == 0) {
			/* fallback in case library doesn't populate valueint64 properly */
			rawAmount = (long long)amount->valuedouble;
		}
		amountValue = (int)rawAmount;
	} else if (cJSON_IsString(amount) && amount->valuestring != NULL) {
		amountValue = atoi(amount->valuestring); // fallback if server sends string
	} else {
		/* As a last resort, print the node unformatted and parse digits */
		char *amtRaw = cJSON_PrintUnformatted(amount);
		if (amtRaw) {
			char *p = amtRaw;
			size_t len = strlen(p);
			if (len >= 2 && p[0] == '"' && p[len-1] == '"') {
				p[len-1] = '\0';
				p++;
			}
			long long parsed = strtoll(p, NULL, 10);
			amountValue = (int)parsed;
			MAINLOG_L1("amount parsed via fallback: %d (raw: %s)", amountValue, p);
			free(amtRaw);
		} else {
			MAINLOG_L1("MQTT parse amount failed: unsupported type");
			cJSON_Delete(mqttBody);
			return;
		}
	}
	MAINLOG_L1("amount = %d", amountValue);

	cJSON *partnerReferenceNo = cJSON_GetObjectItem(mqttBody, "partnerReferenceNo");
	if (!partnerReferenceNo || !cJSON_IsString(partnerReferenceNo) || partnerReferenceNo->valuestring == NULL) {
		MAINLOG_L1("MQTT parse partnerReferenceNo failed");
		cJSON_Delete(mqttBody);
		return;
	}
	MAINLOG_L1("partnerReferenceNo = %s", partnerReferenceNo->valuestring);

	cJSON *invoiceUrl = cJSON_GetObjectItem(mqttBody, "invoiceUrl");
	if (!invoiceUrl || !cJSON_IsString(invoiceUrl) || invoiceUrl->valuestring == NULL) {
		MAINLOG_L1("MQTT parse invoiceUrl failed");
		cJSON_Delete(mqttBody);
		return;
	}
	MAINLOG_L1("invoiceUrl = %s", invoiceUrl->valuestring);

	// Queue request; do NOT run CardNFC here.
	if (g_nfc_req_pending) {
		MAINLOG_L1("[NFC] Request pending, ignore new one");
		cJSON_Delete(mqttBody);
		return;
	}

	strncpy(g_nfc_partner_ref, partnerReferenceNo->valuestring, sizeof(g_nfc_partner_ref) - 1);
	g_nfc_partner_ref[sizeof(g_nfc_partner_ref) - 1] = '\0';
	strncpy(g_nfc_invoice_url, invoiceUrl->valuestring, sizeof(g_nfc_invoice_url) - 1);
	g_nfc_invoice_url[sizeof(g_nfc_invoice_url) - 1] = '\0';
	g_nfc_amount = amountValue;
	g_nfc_req_pending = 1;
	g_cardnfc_active = 1;

	// Ask main loop to exit gracefully so we can run CardNFC in the same thread.
	G_sys_param.con = 1;
	MAINLOG_L1("[NFC] Request queued, exiting MQTT loop");

	cJSON_Delete(mqttBody);
}

// int mqttTopicRouter(MessageData *md) {
// 	MAINLOG_L1("mqtt Topic Router Run");

// 	unsigned char buf[512];
// 	MQTTMessage *m = md->message;
// 	memcpy(buf, md->topicName->lenstring.data, md->topicName->lenstring.len);
// 	buf[md->topicName->lenstring.len] = 0;
// 	MAINLOG_L1("MQTT recv topic:%s", buf);

// 	memcpy(buf, m->payload, m->payloadlen);
// 	buf[m->payloadlen] = 0;
// 	MAINLOG_L1("MQTT recv message:%s", buf);

// 	char third_segment[256];
// 	MAINLOG_L1("AKU DISINIII >>>>>>>");
// 	int ret = extract_third_segment(md->topicName->lenstring.data, third_segment);
// 	MAINLOG_L1("ret: %d", ret);
// 	if (ret != 0) {
// 		return -1;
// 	}
// 	MAINLOG_L1("third_segment23: %s", third_segment);

// 	strcpy(receivedTopic, third_segment);

// 	if (strcmp(third_segment, "payment-pos") == 0) {
// 		MAINLOG_L1("if payment-pos mqttTopicRouter");
// 		onTopicMessageArrivedPOS(md);
// 	} else if (strcmp(third_segment, "static") == 0) {
// 		onTopicMessageArrivedStatic(md);
// 	} else if (strcmp(third_segment, "display-qr") == 0) {
// 		onTopicMessageArrivedQRV2(md);
// 	} else if (strcmp(third_segment, "nobu_nfc") == 0) {
// 		onTopicMessageArrivedNFC(md);
// 	} 

// 	return 0;
// }




// int mqttTopicRouter(MessageData *md) {
// 	MAINLOG_L1("mqtt start Topic Router Run");

// 	unsigned char buf[512];
// 	MQTTMessage *m = md->message;

// 	memcpy(buf, md->topicName->lenstring.data, md->topicName->lenstring.len);
// 	buf[md->topicName->lenstring.len] = 0;
// 	MAINLOG_L1("MQTT recv topic:%s", buf);

// 	memcpy(buf, m->payload, m->payloadlen);
// 	buf[m->payloadlen] = 0;
// 	MAINLOG_L1("MQTT recv message:%s", buf);

// 	char third_segment[256];
// 	MAINLOG_L1("AKU DISINIII >>>>>>>");
// 	int ret = extract_third_segment(md->topicName->lenstring.data, third_segment);
// 	MAINLOG_L1("ret: %d", ret);
// 	if (ret != 0) {
// 		return -1;
// 	}
// 	MAINLOG_L1("third_segment23: %s", third_segment);

// 	strcpy(receivedTopic, third_segment);

// 	if (strcmp(third_segment, "payment-pos") == 0) {
// 		int found = 0;

// 		if (enabled_menu != NULL) {
// 			char *menu_str = cJSON_Print(enabled_menu);
// 			MAINLOG_L1("enabled_menu content = %s", menu_str);
// 			free(menu_str); 
// 			cJSON *arr = cJSON_GetObjectItem(enabled_menu, "enabled_menu");
// 			if (arr && cJSON_IsArray(arr)) {
// 				int count = cJSON_GetArraySize(arr);
// 				for (int i = 0; i < count; i++) {
// 					cJSON *item = cJSON_GetArrayItem(arr, i);
// 					if (item && strcmp(item->valuestring, "POS QR") == 0) {
// 						found = 1;
// 						break;
// 					}
// 				}
// 			}
// 		}

// 		if (found) {
// 			MAINLOG_L1("POS QR ditemukan di enabled_menu");
// 			onTopicMessageArrivedPOS(md);
// 		} else {
// 			MAINLOG_L1("POS QR tidak ditemukan di enabled_menu. Abaikan.");
// 		}
// 	}
// 	else if (strcmp(third_segment, "static") == 0) {
// 		onTopicMessageArrivedStatic(md);
// 	}
// 	else if (strcmp(third_segment, "display-qr") == 0) {
// 		onTopicMessageArrivedQRV2(md);
// 	}
// 	else if (strcmp(third_segment, "nobu_nfc") == 0) {
// 		onTopicMessageArrivedNFC(md);
// 	}

// 	return 0;
// }



int mqttTopicRouter(MessageData *md) {
    MAINLOG_L1("mqtt start Topic Router Run");

    unsigned char buf[512];
    MQTTMessage *m = md->message;

    // Buat topic string untuk log (null-terminated)
    memcpy(buf, md->topicName->lenstring.data, md->topicName->lenstring.len);
    buf[md->topicName->lenstring.len] = 0;
    MAINLOG_L1("MQTT recv topic: %s", buf);

    // Buat payload string untuk log
    memcpy(buf, m->payload, m->payloadlen);
    buf[m->payloadlen] = 0;
    MAINLOG_L1("MQTT recv message: %s", buf);

    // Ambil segmen ke-3
    char third_segment[100];
    MAINLOG_L1("AKU DISINIII >>>>>>>");
    int ret = extract_third_segment_len(
        md->topicName->lenstring.data,
        md->topicName->lenstring.len,
        third_segment
    );
    MAINLOG_L1("ret: %d", ret);
    if (ret != 0) {
        return -1;
    }
    MAINLOG_L1("third_segment23: %s", third_segment);

    strcpy(receivedTopic, third_segment);

    // Routing berdasarkan topic
    if (strcmp(third_segment, "payment-pos") == 0) {
        int found = 0;

        if (enabled_menu != NULL) {
            char *menu_str = cJSON_Print(enabled_menu);
            MAINLOG_L1("enabled_menu content = %s", menu_str);
            free(menu_str);

            cJSON *arr = cJSON_GetObjectItem(enabled_menu, "enabled_menu");
            if (arr && cJSON_IsArray(arr)) {
                int count = cJSON_GetArraySize(arr);
                for (int i = 0; i < count; i++) {
                    cJSON *item = cJSON_GetArrayItem(arr, i);
                    if (item && strcmp(item->valuestring, "POS QR") == 0) {
                        found = 1;
                        break;
                    }
                }
            }
        }

        if (found) {
            MAINLOG_L1("POS QR ditemukan di enabled_menu");
            onTopicMessageArrivedPOS(md);
        } else {
            MAINLOG_L1("POS QR tidak ditemukan di enabled_menu. Abaikan.");
        }
    }
    else if (strcmp(third_segment, "static") == 0) {
        onTopicMessageArrivedStatic(md);
    }
    else if (strcmp(third_segment, "display-qr") == 0) {
        onTopicMessageArrivedQRV2(md);
    }
    else if (strcmp(third_segment, "nobu_nfc") == 0) {
		MAINLOG_L1("masuk nobu_nfc");
        onTopicMessageArrivedNFC(md);
    }

    return 0;
}