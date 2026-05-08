/*
 * tms.c
 *
 *      Author: vanstone
 */
#include "stdio.h"
#include "../inc/def.h"
#include <coredef.h>
#include <struct.h>
#include <poslib.h>
#include "../inc/httpDownload.h"

int tms_download_flag = 0;
static int tmsPlayTimer = -1;
static int tmsTotleTime = TMSMAXTIME;

int fileFilter = -1;
int needUpdate = -1;
unsigned char updateAppName[32];

int tmsRestTimer()
{
	tmsPlayTimer = TimerSet_Api();
}
int tmsCheckOnceTimer()
{
	if(tmsPlayTimer == -1)
	{
		tmsRestTimer();
		return 0;
	}

	return TimerCheck_Api(tmsPlayTimer, TMSPLAYONCETIME*1000);
}
int tmsCheckUpdate()
{
	char tips[128];

	if(tmsCheckOnceTimer())
	{
		if(tmsTotleTime == TMSMAXTIME)
		{
			tmsTotleTime -= TMSPLAYONCETIME;

			int ret = PlayMP3FileFromDir("/ext/tts5", "aplikasi_ditemukan");
			MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir ret=%d", ret);
			if (ret < 0) {
				sprintf(tips, "New app found, update in %d seconds", tmsTotleTime);
				AppPlayTip(tips);
			}
		
		}
		else
		{
			tmsTotleTime -= TMSPLAYONCETIME;
			if(tmsTotleTime <= 0){
				return 0; // time is up, start updating
			}
			if(tmsTotleTime%10 == 0)
			{
				int ret = PlayMP3FileFromDir("/ext/tts5", "waktu_update");
				MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir ret=%d", ret);
				if (ret < 0) {	
				sprintf(tips, "%d Seconds to update", tmsTotleTime);
				AppPlayTip(tips);
				}
			}
		}
		tmsRestTimer();
	}
	return 2;
}

int checkAppUpdate(){
	int ret = -1;

	CheckAppFile();

	fileFilter = 3;
	folderFileDisplay("/ext/q161pro/appfile");

	MAINLOG_L1("needUpdate == %d",needUpdate);
	if(needUpdate==1){
		while(1){
			ret = tmsCheckUpdate();
			if(ret==0)
				break;
		}

		// ret = WriteFile_Api(SAVE_UPDATE_FILE_NAME, updateAppName, 0, strlen(updateAppName));
		// AppPlayTip("start updating");
		int ret2 = PlayMP3FileFromDir("/ext/tts5", "memulai_pembaruan");
		MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir ret=%d", ret2);
		if (ret2 < 0) {
			MAINLOG_L1("[TTS-MP3] MP3 play failed, fallback to AppPlayTip");
			AppPlayTip("Start Updating");
		}
		ret = tmsUpdateFile_lib(TMS_FLAG_APP, updateAppName, NULL);
		MAINLOG_L1("tmsUpdateFile_lib = %d, file name = %s", ret, updateAppName);
		MAINLOG_L1("tmsUpdateFile_lib = %d, file name = %s", TMS_FLAG_APP, updateAppName);

		if(ret<0)
			DelFile_Api(SAVE_UPDATE_FILE_NAME);

	}else {
		return 2; //without app to update
	}
	return ret;
}

// type is to be defined for different download tasks.
// here we just use non-zero value to indicate a download action.
void set_tms_download_flag(int type)
{
	tms_download_flag = type;
}

int get_tms_download_flag(){
	return tms_download_flag;
}

void TMSThread(void)
{
	int ret;
	long long tick1, tick2;

	while (1) {
		while (tms_download_flag == 0) {
			MAINLOG_L1("no tms task yet");
			Delay_Api(1000);
		}

		DelFile_Api(TMS_DOWN_FILE);
		// fileRmdirAndContent_lib("/ext/images");
		// fileRmdirAndContent_lib("/ext/hindi");
		// fileRmdirAndContent_lib("/ext/myfile");

		tick1 = sysGetTicks_lib(); //ms
//		ret = httpDownload("https://support-f.vanstone.com.cn/resource/r_f318b0f7833e440cb81342a66a0cca32/English.zip", METHOD_GET, TMS_DOWN_FILE);
//		ret = httpDownload("https://demo1.ezetap.com/portal/device/firmware/download/ff3a2d4e-f2f0-4af2-83ac-6f396df90e0d", METHOD_GET, TMS_DOWN_FILE);
		ret = httpDownload("http://cool.uruz.id/q161pro.zip", METHOD_GET, TMS_DOWN_FILE);

		MAINLOG_L1("Q161Pro: httpDownload ret:%d  downFile.zip size = %d  tick time:%lld", ret, GetFileSize_Api(TMS_DOWN_FILE), sysGetTicks_lib()-tick1);

		if (ret > 0) {
			int zipSize = GetFileSize_Api(TMS_DOWN_FILE);
			if ((zipSize <= 0) || (zipSize != ret)) {
				MAINLOG_L1("Q161Demo: download reported success but zip size invalid (ret=%d, size=%d)", ret, zipSize);
				int ret2 = PlayMP3FileFromDir("/ext/tts5", "unduhan_gagal");
				MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir ret=%d", ret2);
				if (ret2 < 0) {
					MAINLOG_L1("[TTS-MP3] MP3 play failed, fallback to AppPlayTip");
					AppPlayTip("Download Failed");
				}
				DelFile_Api(TMS_DOWN_FILE);
				tms_download_flag = 0;
				continue;
			}
			
			// Prepare for update after reboot, may need to prompt user
			ret = unzipDownFile(TMS_DOWN_FILE);
			MAINLOG_L1("Q161Demo: unzipDownFile ret=%d", ret);
			if (ret != 0) {
				MAINLOG_L1("Q161Demo: unzip failed, skip checkAppUpdate");
				tms_download_flag = 0;
				continue;
			}

			//or check update app when terminal power on
			ret = checkAppUpdate();
			// DelFile_Api(TMS_DOWN_FILE);

			if (ret==2) {
				MAINLOG_L1("without new app to update");
			}
		}else{
			// AppPlayTip("Download fail");
			int ret2 = PlayMP3FileFromDir("/ext/tts5", "unduhan_gagal");
			MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir ret=%d", ret2);
			if (ret2 < 0) {
				MAINLOG_L1("[TTS-MP3] MP3 play failed, fallback to AppPlayTip");
				AppPlayTip("Download Failed");
			}
			DelFile_Api(TMS_DOWN_FILE);
		}

		MAINLOG_L1("[TMSThread] TMS task finished");
		tms_download_flag = 0;
	}
}
