/*
 * sound.c
 *
 *  Created on: 2021Äê10ÔÂ15ÈÕ
 *      Author: vanstone
 */
#include "../inc/def.h"
#include "../inc/number_helper.h"

#include <stdio.h>
#include <string.h>
#include <stddef.h>

#include <coredef.h>
#include <struct.h>
#include <poslib.h>

void AppPlayTip(char *tip)
{
	// Suppress audible tips when sound level is 0 (muted).
	if (G_sys_param.sound_level == 0) {
		MAINLOG_L1("[VOL] Muted, suppress AppPlayTip: %s", tip ? tip : "(null)");
		return;
	}

	PlaySound_Api((unsigned char *)tip, G_sys_param.sound_level*2-1, 0); // pakai ini kalo ubah volume suara di asino udh diimplementasiin
//	PlaySound_Api((unsigned char *)tip, 1, 0);
}

static int audio_play_with_retry(const char *filePath)
{
	int ret;
	while (1) {
		MAINLOG_L1("audioFilePlayPath_lib: calling %s", filePath);
		ret = audioFilePlayPath_lib((char *)filePath);
		MAINLOG_L1("audioFilePlayPath_lib:%s ret:%d ", filePath, ret);

		switch (ret) {
		case 0:
			return 0;
		case -1:
			MAINLOG_L1("Play failed, please check if the file is damaged");
			return ret;
		case -2:
			MAINLOG_L1("File [%s] is not present", filePath);
			return ret;
		case -3:
			MAINLOG_L1("TSS is occupied");
			// Delay_Api(100);
			break;
		default:
			return ret;
		}
	}
}

int PlayMP3File(char *audioFileName){
	char filePath[128];

	memset(filePath,0,sizeof(filePath));
	if(PMflag == PLAYMP3_ENGLISH)
		sprintf(filePath,"/ext/en/%s",audioFileName);
	else
		sprintf(filePath,"/ext/arabic/%s",audioFileName);
	strcat( filePath, ".mp3");
	MAINLOG_L1("MP3 Path is %s",filePath);

	if (G_sys_param.sound_level == 0) {
		MAINLOG_L1("[VOL] Muted, skip PlayMP3File: %s", filePath);
		return 0;
	}

	return audio_play_with_retry(filePath);
}

int PlayMP3FileFromDir(const char *dir, const char *baseName)
{
	char filePath[192];

	if (dir == NULL || baseName == NULL || baseName[0] == '\0')
		return -2;

	memset(filePath, 0, sizeof(filePath));
	snprintf(filePath, sizeof(filePath), "%s/%s.mp3", dir, baseName);
	MAINLOG_L1("MP3 Path is %s", filePath);

	if (G_sys_param.sound_level == 0) {
		MAINLOG_L1("[VOL] Muted, skip PlayMP3FileFromDir: %s", filePath);
		return 0;
	}

	return audio_play_with_retry(filePath);
}

int AppPlayTipviaMP3FromDir(const char *dir, const char *sentence)
{
	if (dir == NULL || sentence == NULL) return -1;

	if (G_sys_param.sound_level == 0) {
		MAINLOG_L1("[VOL] Muted, suppress AppPlayTipviaMP3FromDir");
		return 0;
	}

	char buf[384];
	size_t n = strlen(sentence);
	if (n >= sizeof(buf)) n = sizeof(buf) - 1;
	memcpy(buf, sentence, n);
	buf[n] = '\0';

	for (char *p = buf; *p; ++p) {
		if (*p >= 'A' && *p <= 'Z') {
			*p = (char)(*p - 'A' + 'a');
		}
	}

	for (char *tok = strtok(buf, " \t\r\n"); tok != NULL; tok = strtok(NULL, " \t\r\n")) {
		int ret = PlayMP3FileFromDir(dir, tok);
		if (ret != 0) {
			MAINLOG_L1("AppPlayTipviaMP3FromDir: stop at token='%s' ret=%d", tok, ret);
			return ret;
		}
	}

	return 0;
}

int PlayMP3Num(char *audioFileName){
	char buf[16];
	strcpy( buf, "_" );	// number files with prefix _
	strcat( buf, audioFileName );
	PlayMP3File( buf );
	return 0;
}


int PlayMP3Num9(char *audioFileName){
	// play a single digit directly.
	PlayMP3Num( audioFileName );
	return 0;
}


int PlayMP3Num99(char *audioFileName){
	char buf[4];
	char c;
	if ( strlen(audioFileName) >= 2 ) {
		if(PMflag == PLAYMP3_ENGLISH)
		{
			memset( buf, 0, 4 );
			// copy the last 2 digits to play
			strncpy( buf, audioFileName+strlen(audioFileName)-2 , 2  );
			if( buf[0] != '0' ) {
				if( buf[0] == '1' ) {
					// 11 ~ 19
					PlayMP3Num( buf );
				} else {
					// 20 ~ 99
					c = buf[1];
					buf[1] = '0';
					PlayMP3Num( buf ); // 20, 30, n0
					buf[0] = c;
					buf[1] = 0;
					PlayMP3Num9( buf ); // single number
				}
			} else {
				// 01 ~ 09
				PlayMP3Num9( buf+1 ); // single number
			}
		}
		else
		{
			memset( buf, 0, 4 );
			memcpy(buf, audioFileName, 2);
			if( buf[1] != '0' )
				PlayMP3Num9( buf+1 );

			if( buf[0] != '0' )
			{
				buf[1] = '0';
				PlayMP3Num( buf );
			}
		}
	} else {
		// single number to play
			PlayMP3Num9( audioFileName );
	}

	return 0;
}

int PlayMP3Num999(char *audioFileName){
	char *p = audioFileName;
	char buf[4];

	// remove 0 from the left
	while( (*p) == '0' && (*p) != 0 ) {
		++p;
	}
	if( strlen(p) > 3 )
		{
			MAINLOG_L1( "Invlid input: %s", p );
			return -1;
		}
	if ( strlen(p) == 3 ) {
		// 100 ~ 999
		memset( buf, 0, 4);
		strncpy( buf, p, 1  );
		PlayMP3Num( buf );
		PlayMP3Num( "100" );

		if( p[1] == '0' && p[2] == '0' ) {
			// n00, no more to play
			return 0;
		} else {
			// play and with remain digits
			if(PMflag == PLAYMP3_ENGLISH)
				PlayMP3File( "and" );
		}
		++p;
	}

	// remove 0 from the left
	while( (*p) == '0' && (*p) != 0 ) {
		++p;
	}

	if ( strlen(p) == 2 ) {
		// 123
			// play the last 2 digits
			PlayMP3Num99( p );
	} else if( strlen(p) ==1 ) {
		// play the single digit directly
			PlayMP3Num9( p );
	}
}


int PlayMP3Numbers(char *audioFileName){
	// 987,654,321
	char *p = audioFileName;
	char buf[12];

	// remove 0 from the left
	while( (*p) == '0' && (*p) != 0 ) {
		++p;
	}
	if( strlen( p ) > 9 ){
		// too big to play, skip
		MAINLOG_L1( "number is too large to play: %s", p );
		return -1;
	}

	// remove 0 from the left
	while( (*p) == '0' && (*p) != 0 ) {
		++p;
	}

	if(strlen(p) > 4)
		PMflag = PLAYMP3_ENGLISH;
	else
		PMflag = PLAYMP3_ARABIC; //only support maximum number 9,999

	if( strlen(p) <= 9 && strlen(p) > 6 )
	{
		// 999,---,---
		memset( buf, 0, 12);
		strncpy( buf, audioFileName, strlen(audioFileName)-6 );
		PlayMP3Num999( buf );
		PlayMP3File("_1000000");

		p += (strlen(audioFileName)-6); // move the p to the last 6 digits to play.
	}

	// remove 0 from the left
	while( (*p) == '0' && (*p) != 0 ) {
		++p;
	}
	if( strlen(p) <= 6 && strlen(p) > 3 ){
		// 999,---
		memset( buf, 0, 12);
		strncpy( buf, p, strlen(p)-3 );
		PlayMP3Num999( buf );
		PlayMP3File("_1000");

		p += (strlen(p)-3);
  }

	// remove 0 from the left
	while( (*p) == '0' && (*p) != 0 ) {
		++p;
	}
	if ( strlen(p) != 0 ) {
		memset( buf, 0, 12);
		strncpy( buf, p, strlen(p) );
		PlayMP3Num999( buf );
	}

	return 0;
}

void AppPlayTipviaMP3(char *tip)
{
	// read each word from the tip and play the mp3 file one by one.
	// actually, you could define any code to a work / sentence to play them.
	MAINLOG_L1( "playing: %s", tip );

	char mp3file[256];
	char* pCharStart = mp3file;
	char* pCharEnd = mp3file;
	char c;
	int ret = 0;

	int end = 0;
	int isnumber = 0;

	if( strlen( tip ) < 256 ) {
		strcpy( mp3file, tip);
	} else {
		strncpy( mp3file, tip, 255 );
		mp3file[255] = 0;
	}

	isnumber = 1;

	while( 0 == (end & 2) && (ret == 0) ){
		if( 0 == (*pCharEnd) ){
			// end of the input.
			end = 3;	// 2+1
			c = 0;
		} else if( ' ' == (*pCharEnd) ) {
			// space to split a word.
			end = 1;
		} else if( '.' == (*pCharEnd) ) {
			if( isnumber == 1 ) {
				end = 1;
			}
		} else if( (*pCharEnd) >= 'A' && (*pCharEnd) <= 'Z' ) {
			(*pCharEnd) = (*pCharEnd) + 'a' -'A';	// to lower case
			isnumber = 0;
		} else if( (*pCharEnd) >= '0' && (*pCharEnd) <= '9' ) {
//			isnumber = 1;

		} else {
			isnumber = 0;
		}

		if( 0 == end ){
			++pCharEnd;
		} else {
			c = (*pCharEnd);
			(*pCharEnd) = 0;
			if( isnumber == 1 ){
				//
				MAINLOG_L1( "got number: %s", pCharStart );
				ret = PlayMP3Numbers(pCharStart);
			} else {
				ret = PlayMP3File(pCharStart);

			}

			isnumber = 1;
		}

		if( 1 == end ) {
			(*pCharEnd) = c;
			++pCharEnd;

			pCharStart = pCharEnd;

			end = 0;
		}
	}
	if( ret != 0 ) {
		PlaySound_Api((unsigned char *)"Cannot play", G_sys_param.sound_level, 0);
		PlaySound_Api((unsigned char *)tip, G_sys_param.sound_level, 0);
	}

}

void PlayEnArabicAmt(char *amt)
{
	int iamt, i;
	u8 tmp[64];

	MAINLOG_L1( "PlayEnArabicAmt :%s ", amt);
	memset(tmp, 0, sizeof(tmp));
	for(i=0; i<strlen(amt); i++)
	{
		if(amt[i] != '.')
			tmp[i] = amt[i];
	}

	iamt = (int)AscToLong_Api(tmp, strlen(tmp));MAINLOG_L1( "iamt:%d",  iamt);
	memset(tmp, 0, sizeof(tmp));
	sprintf(tmp, "%d", iamt); MAINLOG_L1( "AppPlayTipviaMP3- Arabic Amount:%s",  tmp);
	AppPlayTipviaMP3( tmp);  Delay_Api(2000);

	MAINLOG_L1( "PlayArabicAmt- Dolor Amount:%s",  amt);
	AppPlayTip(amt);
}




