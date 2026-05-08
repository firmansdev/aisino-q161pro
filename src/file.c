#include <string.h>

#include "../inc/def.h"
#include <coredef.h>
#include <struct.h>
#include <poslib.h>

#define ZIPPATH "/ext/"


u8* filename(u8* file)
{
	return file;
}

void filegetlistcbtesting(const char *pchDirName, uint32 size, uint8 filetype, void *arg)
{
	char *pChar;
	int ret,num;

//	MAINLOG_L1("[%s] -%s- Line=%d: size = %d,filetype=%d,pchDirName:%s, arg=%s\r\n", filename(__FILE__), __FUNCTION__, __LINE__,size, filetype, pchDirName, arg);

	//delete all mp3 files
	if (fileFilter==1) {
		pChar = strstr(pchDirName,".mp3");
		if (pChar!=NULL) {
			DelFile_Api(pchDirName);
		}
	}

	//delete all .img files
	if (fileFilter==2) {
		pChar = strstr(pchDirName,".img");
		if (pChar!=NULL) {
			DelFile_Api(pchDirName);
		}
	}

	//search app to update
	if (fileFilter==3) {
		pChar = strstr(pchDirName,".img");
		if (pChar!=NULL) {
			num = 9;
			memset(updateAppName,0,sizeof(updateAppName));
			memcpy(updateAppName,pchDirName,strlen(pchDirName));
			MAINLOG_L1("pchDirName = %s",pchDirName);
			needUpdate = 1;
		}
	}

}

static void filegetlistcblog(const char *pchDirName, uint32 size, uint8 filetype, void *arg)
{
	(void)arg;
	MAINLOG_L1("[FS] %s size=%lu type=%u", pchDirName, (unsigned long)size, (unsigned int)filetype);
}

void folderFileLog(unsigned char *filePath)
{
	(void)fileGetFileListCB_lib(filePath, filegetlistcblog, NULL);
}
void folderFileDisplay(unsigned char *filePath)
{
	int iRet = -1;

	uint8 *rP = NULL;

	iRet = fileGetFileListCB_lib(filePath, filegetlistcbtesting, rP);

}

static void log_file_magic_and_size(const char *path)
{
	unsigned char head[32];
	unsigned int readLen;
	int sz;

	if (path == NULL)
		return;

	sz = GetFileSize_Api((unsigned char *)path);
	MAINLOG_L1("[TMS] file probe: %s size=%d", path, sz);
	if (sz <= 0)
		return;

	memset(head, 0, sizeof(head));
	readLen = (unsigned int)sizeof(head);
	if (ReadFile_Api((unsigned char *)path, head, 0, &readLen) == 0 && readLen >= 4) {
		MAINLOG_L1("[TMS] file head: %02X %02X %02X %02X (len=%u)", head[0], head[1], head[2], head[3], (unsigned int)readLen);
	}

	if (sz >= 22) {
		unsigned char tail[4];
		unsigned int tailLen = 4;
		memset(tail, 0, sizeof(tail));
		if (ReadFile_Api((unsigned char *)path, tail, (unsigned int)(sz - 22), &tailLen) == 0 && tailLen >= 4) {
			MAINLOG_L1("[TMS] file tail@-22: %02X %02X %02X %02X", tail[0], tail[1], tail[2], tail[3]);
		}
	}
}

static unsigned short u16le(const unsigned char *p)
{
	return (unsigned short)((unsigned short)p[0] | ((unsigned short)p[1] << 8));
}

static unsigned int u32le(const unsigned char *p)
{
	return (unsigned int)((unsigned int)p[0] | ((unsigned int)p[1] << 8) | ((unsigned int)p[2] << 16) | ((unsigned int)p[3] << 24));
}

static void log_zip_first_entry_info(const char *path)
{
	// ZIP local file header is at least 30 bytes.
	unsigned char hdr[64];
	unsigned int readLen = (unsigned int)sizeof(hdr);
	int ret;
	int sz;
	unsigned int sig;
	unsigned short flags;
	unsigned short method;
	unsigned short nameLen;
	unsigned short extraLen;

	if (path == NULL)
		return;

	sz = GetFileSize_Api((unsigned char *)path);
	if (sz <= 0)
		return;

	memset(hdr, 0, sizeof(hdr));
	ret = ReadFile_Api((unsigned char *)path, hdr, 0, &readLen);
	if (ret != 0 || readLen < 30)
		return;

	sig = u32le(hdr);
	if (sig != 0x04034B50) {
		MAINLOG_L1("[TMS] zip local header signature mismatch: 0x%08X", sig);
		return;
	}

	flags = u16le(hdr + 6);
	method = u16le(hdr + 8);
	nameLen = u16le(hdr + 26);
	extraLen = u16le(hdr + 28);

	MAINLOG_L1("[TMS] zip entry0 flags=0x%04X method=%u nameLen=%u extraLen=%u", (unsigned int)flags, (unsigned int)method, (unsigned int)nameLen, (unsigned int)extraLen);
	if (flags & 0x0001) {
		MAINLOG_L1("[TMS] zip appears ENCRYPTED (flag bit0 set) -> fileunZip_lib likely cannot unzip");
	}
}

static int has_zip_eocd_signature_near_end(const char *path)
{
	// EOCD signature: 0x06054B50 ("PK\x05\x06")
	// It can be within the last 65535+22 bytes (zip comment).
	unsigned char buf[4096];
	int sz;
	int start;
	int off;
	const int window = 4096;

	if (path == NULL)
		return 0;

	sz = GetFileSize_Api((unsigned char *)path);
	if (sz <= 0)
		return 0;

	start = sz - (65535 + 22);
	if (start < 0) start = 0;

	// Scan backwards in overlapping windows.
	off = sz;
	while (off > start) {
		int readStart = off - window;
		int readSize;
		unsigned int len;
		int ret;

		if (readStart < start)
			readStart = start;
		readSize = off - readStart;
		if (readSize <= 0)
			break;

		memset(buf, 0, sizeof(buf));
		len = (unsigned int)readSize;
		ret = ReadFile_Api((unsigned char *)path, buf, (unsigned int)readStart, &len);
		if (ret != 0 || (int)len <= 0)
			break;

		for (int i = (int)len - 4; i >= 0; --i) {
			if (buf[i] == 'P' && buf[i+1] == 'K' && buf[i+2] == 0x05 && buf[i+3] == 0x06) {
				MAINLOG_L1("[TMS] zip EOCD found at offset=%d", readStart + i);
				return 1;
			}
		}

		// Move back but keep 3-byte overlap.
		off = readStart + 3;
	}

	MAINLOG_L1("[TMS] zip EOCD NOT found near end (may be truncated/invalid)");
	return 0;
}

static int looks_like_zip_file(const char *path)
{
	unsigned char head[4];
	unsigned int headLen = 4;
	int sz;

	if (path == NULL)
		return 0;

	sz = GetFileSize_Api((unsigned char *)path);
	if (sz <= 0)
		return 0;

	memset(head, 0, sizeof(head));
	if (ReadFile_Api((unsigned char *)path, head, 0, &headLen) != 0 || headLen < 4)
		return 0;

	// ZIP local header starts with "PK\x03\x04". Some zips can also start with
	// "PK\x05\x06" (empty zip) or "PK\x07\x08" (spanned), but local header
	// is expected for normal archives.
	if (head[0] == 'P' && head[1] == 'K') {
		if ((head[2] == 0x03 && head[3] == 0x04) || (head[2] == 0x05 && head[3] == 0x06) || (head[2] == 0x07 && head[3] == 0x08))
			return 1;
	}

	return 0;
}

// static int unzip_nested_zip_to_ext_if_present(const char *zipPath, const char *targetDirToRefresh)
// {
// 	int sz;
// 	int ret;
// 	char badPath[160];

// 	if (zipPath == NULL || zipPath[0] == '\0')
// 		return -1;

// 	sz = GetFileSize_Api((unsigned char *)zipPath);
// 	if (sz <= 0)
// 		return 1; 

// 	MAINLOG_L1("[TMS] nested zip found: %s size=%d", zipPath, sz);

// 	if (targetDirToRefresh != NULL && targetDirToRefresh[0] != '\0') {
// 		int rr = fileRmdirAndContent_lib((unsigned char *)targetDirToRefresh);
// 		MAINLOG_L1("[TMS] refresh '%s' ret=%d", targetDirToRefresh, rr);
// 	}

// 	ret = fileunZip_lib((unsigned char *)zipPath, (unsigned char *)"/ext/");
// 	MAINLOG_L1("[TMS] fileunZip_lib('%s','/ext/') ret=%d", zipPath, ret);

// 	if (ret == 0) {
// 		int d = DelFile_Api((unsigned char *)zipPath);
// 		MAINLOG_L1("[TMS] DelFile_Api nested zip ret=%d (%s)", d, zipPath);
// 		return 0;
// 	}

// 	memset(badPath, 0, sizeof(badPath));
// 	strncpy(badPath, zipPath, sizeof(badPath) - 1);
// 	if (strlen(badPath) + 4 < sizeof(badPath)) {
// 		strcat(badPath, ".bad");
// 		(void)ReNameFile_Api((unsigned char *)zipPath, (unsigned char *)badPath);
// 		MAINLOG_L1("[TMS] nested unzip failed; renamed to %s", badPath);
// 	} else {
// 		MAINLOG_L1("[TMS] nested unzip failed; path too long for .bad rename");
// 	}

// 	return ret;
// }

static int unzip_nested_zip_to_ext_if_present(const char *zipPath, const char *targetDirToRefresh)
{
    int sz;
    int ret;
    char badPath[160];

    if (zipPath == NULL || zipPath[0] == '\0')
        return -1;

    sz = GetFileSize_Api((unsigned char *)zipPath);
    if (sz <= 0)
        return 1;

    MAINLOG_L1("[TMS] nested zip found: %s size=%d", zipPath, sz);

    if (targetDirToRefresh != NULL && targetDirToRefresh[0] != '\0') {
        // int rr = fileRmdirAndContent_lib((unsigned char *)targetDirToRefresh);
        MAINLOG_L1("[TMS] refresh '%s'", targetDirToRefresh);
    }

    ret = fileunZip_lib((unsigned char *)zipPath, (unsigned char *)"/ext/");
    MAINLOG_L1("[TMS] fileunZip_lib('%s','/ext/') ret=%d", zipPath, ret);

    if (ret == 0) {
        int d = DelFile_Api((unsigned char *)zipPath);
        MAINLOG_L1("[TMS] DelFile_Api nested zip ret=%d (%s)", d, zipPath);
        return 0;
    }

    // FIX: amankan penyalinan string dan pastikan null-terminated
    memset(badPath, 0, sizeof(badPath));
    strncpy(badPath, zipPath, sizeof(badPath) - 1);
    badPath[sizeof(badPath) - 1] = '\0'; // paksa null-terminated

    if (strlen(badPath) + 4 < sizeof(badPath)) {
        strcat(badPath, ".bad");
        (void)ReNameFile_Api((unsigned char *)zipPath, (unsigned char *)badPath);
        MAINLOG_L1("[TMS] nested unzip failed; renamed to %s", badPath);
    } else {
        MAINLOG_L1("[TMS] nested unzip failed; path too long for .bad rename");
    }
    return ret;
}

int unzipDownFile(unsigned char *fileName){
    int ret;
    int nestedRet;
    int successMp3Size;
    int ttsReadyBeforeUnzip;
    static int successSoundPlayAttempt = 0;

    // FIX: validasi pointer input
    if (fileName == NULL || fileName[0] == '\0') {
        MAINLOG_L1("[TMS] Error: fileName is NULL or empty");
        return -1;
    }

    // Cek apakah folder tts5 sudah ada (dengan mengecek salah satu file)
    ttsReadyBeforeUnzip = GetFileSize_Api((unsigned char *)"/ext/tts5/dua.mp3");
    MAINLOG_L1("[TTS-MP3] pre-unzip probe: /ext/tts5/dua.mp3 size=%d", ttsReadyBeforeUnzip);

    // ret = fileRmdirAndContent_lib("/ext/myfile");
    // ret = fileRmdirAndContent_lib("/ext/myfile_tts");
    // MAINLOG_L1("Q161Demo: fileRmdirAndContent_lib = %d", ret);

    ScrCls_Api();
    ScrDisp_Api(LINE4, 0, "Extracting...", CDISP);

    if (ttsReadyBeforeUnzip > 0) {
        int ret2 = PlayMP3FileFromDir("/ext/tts5", "sedang_mengekstrak");
        MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir ret=%d", ret2);
        if (ret2 < 0) {
            MAINLOG_L1("[TTS-MP3] MP3 play failed, fallback to AppPlayTip");
            AppPlayTip("Extracting");
        }
    } else {
        AppPlayTip("Extracting");
    }

    // Validasi file ZIP
    log_file_magic_and_size((const char *)fileName);
    log_zip_first_entry_info((const char *)fileName);
    if (!looks_like_zip_file((const char *)fileName)) {
        MAINLOG_L1("[TMS] Downloaded file is not a ZIP (magic mismatch). Skip unzip.");
        folderFileLog((unsigned char *)"/ext/");
        return -1;
    }
    if (!has_zip_eocd_signature_near_end((const char *)fileName)) {
        MAINLOG_L1("[TMS] Downloaded ZIP appears incomplete/corrupt (no EOCD). Skip unzip.");
        return -1;
    }

    ret = fileunZip_lib(fileName, ZIPPATH);
    MAINLOG_L1("Q161Demo: unzip = %d", ret);
    if(ret != 0){
        MAINLOG_L1("[TMS] unzip failed; keeping zip for debug");
        log_file_magic_and_size((const char *)fileName);

        if (ttsReadyBeforeUnzip > 0) {
            int ret2 = PlayMP3FileFromDir("/ext/tts5", "gagal_mengekstrak");
            MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir ret=%d", ret2);
            if (ret2 < 0) {
                MAINLOG_L1("[TTS-MP3] MP3 play failed, fallback to AppPlayTip");
                AppPlayTip("Extract file fail");
            }
        } else {
            AppPlayTip("Extract file fail");
        }
        return -1;
    }

    // Unzip nested zip (misal tts5.zip)
    nestedRet = unzip_nested_zip_to_ext_if_present("/ext/q161pro/tts5.zip", "/ext/tts5");
    MAINLOG_L1("[TTS-MP3] nested unzip ret: myfile/tts5.zip=%d", nestedRet);
    if (nestedRet == 1) {
        MAINLOG_L1("[TTS-MP3] /ext/q161pro/tts5.zip not found in package");
    }

    // Cek file sukses setelah unzip
    successMp3Size = GetFileSize_Api((unsigned char *)"/ext/tts5/berhasil_mengekstrak.mp3");
    MAINLOG_L1("[TTS-MP3] success mp3 probe: /ext/tts5/berhasil_mengekstrak.mp3 size=%d", successMp3Size);

    // Putar notifikasi sukses
    if (ttsReadyBeforeUnzip <= 0) {
        MAINLOG_L1("[TTS-MP3] fresh install detected (tts not ready before unzip), skip success mp3 to avoid first-run crash");
        AppPlayTip("Extract file success");
    }
    else if (successMp3Size > 0) {
        successSoundPlayAttempt++;
        MAINLOG_L1("[TTS-MP3] about to play success mp3, attempt=%d", successSoundPlayAttempt);
        int ret3 = PlayMP3FileFromDir("/ext/tts5", "berhasil_mengekstrak");
        MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir ret=%d", ret3);
        MAINLOG_L1("[TTS-MP3] play success mp3 finished, ret=%d, attempt=%d", ret3, successSoundPlayAttempt);
        if (ret3 < 0) {
            MAINLOG_L1("[TTS-MP3] MP3 play failed, fallback to AppPlayTip");
            AppPlayTip("Extract file success");
        }
    } else {
        MAINLOG_L1("[TTS-MP3] success mp3 missing, fallback to AppPlayTip");
        AppPlayTip("Extract file success");
    }

    // Hapus file zip utama
    ret = DelFile_Api(fileName);
    MAINLOG_L1("[TMS] DelFile_Api(%s) ret=%d", fileName, ret);

    return 0;
}

// int unzipDownFile(unsigned char *fileName){
//     int ret;
//     int nestedRet;
//     int successMp3Size;
//     int ttsReadyBeforeUnzip;
//     static int successSoundPlayAttempt = 0;

//     // Cek apakah folder tts5 sudah ada (dengan mengecek salah satu file)
//     ttsReadyBeforeUnzip = GetFileSize_Api((unsigned char *)"/ext/tts5/dua.mp3");
//     MAINLOG_L1("[TTS-MP3] pre-unzip probe: /ext/tts5/dua.mp3 size=%d", ttsReadyBeforeUnzip);

//     ret = fileRmdirAndContent_lib("/ext/myfile");
//     MAINLOG_L1("Q161Demo: fileRmdirAndContent_lib = %d", ret);

//     ScrCls_Api();
//     ScrDisp_Api(LINE4, 0, "Extracting...", CDISP);

//     if (ttsReadyBeforeUnzip > 0) {
//         int ret2 = PlayMP3FileFromDir("/ext/tts5", "sedang_mengekstrak");
//         MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir ret=%d", ret2);
//         if (ret2 < 0) {
//             MAINLOG_L1("[TTS-MP3] MP3 play failed, fallback to AppPlayTip");
//             AppPlayTip("Extracting");
//         }
//     } else {
//         AppPlayTip("Extracting");
//     }

//     // Validasi file ZIP (tetap sama)
//     log_file_magic_and_size((const char *)fileName);
//     log_zip_first_entry_info((const char *)fileName);
//     if (!looks_like_zip_file((const char *)fileName)) {
//         MAINLOG_L1("[TMS] Downloaded file is not a ZIP (magic mismatch). Skip unzip.");
//         folderFileLog((unsigned char *)"/ext/");
//         return -1;
//     }
//     if (!has_zip_eocd_signature_near_end((const char *)fileName)) {
//         MAINLOG_L1("[TMS] Downloaded ZIP appears incomplete/corrupt (no EOCD). Skip unzip.");
//         return -1;
//     }

//     ret = fileunZip_lib(fileName, ZIPPATH);
//     MAINLOG_L1("Q161Demo: unzip = %d", ret);
//     if(ret != 0){
//         MAINLOG_L1("[TMS] unzip failed; keeping zip for debug");
//         log_file_magic_and_size((const char *)fileName);

//         // === MODIFIKASI: Putar "gagal_mengekstrak" hanya jika TTS sudah ada ===
//         if (ttsReadyBeforeUnzip > 0) {
//             int ret2 = PlayMP3FileFromDir("/ext/tts5", "gagal_mengekstrak");
//             MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir ret=%d", ret2);
//             if (ret2 < 0) {
//                 MAINLOG_L1("[TTS-MP3] MP3 play failed, fallback to AppPlayTip");
//                 AppPlayTip("Extract file fail");
//             }
//         } else {
//             AppPlayTip("Extract file fail");
//         }
//         return -1;
//     }

//     // Unzip nested zip (misal tts5.zip)
//     nestedRet = unzip_nested_zip_to_ext_if_present("/ext/myfile/tts5.zip", "/ext/tts5");
//     MAINLOG_L1("[TTS-MP3] nested unzip ret: myfile/tts5.zip=%d", nestedRet);
//     if (nestedRet == 1) {
//         MAINLOG_L1("[TTS-MP3] /ext/myfile/tts5.zip not found in package");
//     }

//     // Cek file sukses setelah unzip
//     successMp3Size = GetFileSize_Api((unsigned char *)"/ext/tts5/berhasil_mengekstrak.mp3");
//     MAINLOG_L1("[TTS-MP3] success mp3 probe: /ext/tts5/berhasil_mengekstrak.mp3 size=%d", successMp3Size);

//     // Bagian ini sudah aman (pengecekan fresh install)
//     if (ttsReadyBeforeUnzip <= 0) {
//         MAINLOG_L1("[TTS-MP3] fresh install detected (tts not ready before unzip), skip success mp3 to avoid first-run crash");
//         AppPlayTip("Extract file success");
//     }
//     else if (successMp3Size > 0) {
//         successSoundPlayAttempt++;
//         MAINLOG_L1("[TTS-MP3] about to play success mp3, attempt=%d", successSoundPlayAttempt);
//         int ret3 = PlayMP3FileFromDir("/ext/tts5", "berhasil_mengekstrak");
//         MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir ret=%d", ret3);
//         MAINLOG_L1("[TTS-MP3] play success mp3 finished, ret=%d, attempt=%d", ret3, successSoundPlayAttempt);
//         if (ret3 < 0) {
//             MAINLOG_L1("[TTS-MP3] MP3 play failed, fallback to AppPlayTip");
//             AppPlayTip("Extract file success");
//         }
//     } else {
//         MAINLOG_L1("[TTS-MP3] success mp3 missing, fallback to AppPlayTip");
//         AppPlayTip("Extract file success");
//     }

//     // Hapus file zip utama
//     ret = DelFile_Api(fileName);
//     MAINLOG_L1("[TMS] DelFile_Api(%s) ret=%d", fileName, ret);

//     return 0;
// }

// static void local_delay_ms(unsigned int ms) {
//     volatile unsigned int i, j;
//     for (i = 0; i < ms; i++) {
//         for (j = 0; j < 10000; j++);
//     }
// }

// int unzipDownFile(unsigned char *fileName){
//     int ret;
//     int nestedRet;
//     int successMp3Size;
//     int ttsReadyBeforeUnzip;
//     static int successSoundPlayAttempt = 0;

//     ttsReadyBeforeUnzip = GetFileSize_Api((unsigned char *)"/ext/tts5/dua.mp3");
//     MAINLOG_L1("[TTS-MP3] pre-unzip probe: /ext/tts5/dua.mp3 size=%d", ttsReadyBeforeUnzip);

//     // Bersihkan direktori myfile sebelumnya
//     ret = fileRmdirAndContent_lib("/ext/myfile");
//     MAINLOG_L1("Q161Demo: fileRmdirAndContent_lib = %d", ret);

//     ScrCls_Api();
//     ScrDisp_Api(LINE4, 0, "Extracting...", CDISP);

//     // Putar suara "sedang mengekstrak"
//     int ret2 = PlayMP3FileFromDir("/ext/tts5", "sedang_mengekstrak");
//     MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir ret=%d", ret2);
//     if (ret2 < 0) {
//         MAINLOG_L1("[TTS-MP3] MP3 play failed, fallback to AppPlayTip");
//         AppPlayTip("Extracting");
//     }

//     // Log info file
//     log_file_magic_and_size((const char *)fileName);
//     log_zip_first_entry_info((const char *)fileName);

//     // Validasi file ZIP
//     if (!looks_like_zip_file((const char *)fileName)) {
//         MAINLOG_L1("[TMS] Downloaded file is not a ZIP (magic mismatch). Skip unzip.");
//         folderFileLog((unsigned char *)"/ext/");
//         return -1;
//     }
//     if (!has_zip_eocd_signature_near_end((const char *)fileName)) {
//         MAINLOG_L1("[TMS] Downloaded ZIP appears incomplete/corrupt (no EOCD). Skip unzip.");
//         return -1;
//     }

//     // Ekstrak file utama
//     ret = fileunZip_lib(fileName, ZIPPATH);
//     MAINLOG_L1("Q161Demo: unzip = %d", ret);
//     if(ret != 0){
//         MAINLOG_L1("[TMS] unzip failed; keeping zip for debug");
//         log_file_magic_and_size((const char *)fileName);
//         int ret2 = PlayMP3FileFromDir("/ext/tts5", "gagal_mengekstrak");
//         MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir ret=%d", ret2);
//         if (ret2 < 0) {
//             MAINLOG_L1("[TTS-MP3] MP3 play failed, fallback to AppPlayTip");
//             AppPlayTip("Extract file fail");
//         }
//         return -1;
//     }

//     // Ekstrak nested zip (misal tts5.zip)
//     nestedRet = unzip_nested_zip_to_ext_if_present("/ext/myfile/tts5.zip", "/ext/tts5");
//     MAINLOG_L1("[TTS-MP3] nested unzip ret: myfile/tts5.zip=%d", nestedRet);
//     if (nestedRet == 1) {
//         MAINLOG_L1("[TTS-MP3] /ext/myfile/tts5.zip not found in package");
//     }

//     // ============ PERBAIKAN: TAMBAHKAN DELAY DAN SINKRONISASI ============
//     // Fungsi delay sederhana jika tidak ada Delay_ms
//     // Gantikan dengan fungsi yang tersedia, misalnya usleep atau loop
//     // Di sini kita gunakan loop kosong sebagai ganti (perlu disesuaikan)
//     {
//         volatile int i;
//         for (i = 0; i < 500000; i++); // Delay kasar, sesuaikan dengan kecepatan CPU
//     }
//     // Jika ada fungsi sync, panggil
//     #ifdef SYNC_AVAILABLE
//     sync();
//     #endif

//     // Cek ukuran file sukses
//     successMp3Size = GetFileSize_Api((unsigned char *)"/ext/tts5/berhasil_mengekstrak.mp3");
//     MAINLOG_L1("[TTS-MP3] success mp3 probe: /ext/tts5/berhasil_mengekstrak.mp3 size=%d", successMp3Size);

//     // Validasi tambahan: coba buka file untuk membaca beberapa byte pertama
//     int fileValid = 0;
//     if (successMp3Size > 0) {
//         unsigned char testBuf[4];
//         unsigned int readLen = 4;
//         memset(testBuf, 0, sizeof(testBuf));
//         if (ReadFile_Api((unsigned char *)"/ext/tts5/berhasil_mengekstrak.mp3", testBuf, 0, &readLen) == 0 && readLen == 4) {
//             // Cek magic MP3 (sync word 0xFF dan bit 3-4 set)
//             if ((testBuf[0] == 0xFF) && ((testBuf[1] & 0xE0) == 0xE0)) {
//                 fileValid = 1;
//             } else {
//                 MAINLOG_L1("[TTS-MP3] success mp3 header invalid: %02X %02X %02X %02X", testBuf[0], testBuf[1], testBuf[2], testBuf[3]);
//             }
//         } else {
//             MAINLOG_L1("[TTS-MP3] failed to read first 4 bytes of success mp3");
//         }
//     }

//     // Logika pemutaran dengan pengecekan fresh install
//     if (ttsReadyBeforeUnzip <= 0) {
//         MAINLOG_L1("[TTS-MP3] fresh install detected (tts not ready before unzip), skip success mp3 to avoid first-run crash");
//         AppPlayTip("Extract file success");
//     }
//     else if (successMp3Size > 0 && fileValid) {
//         successSoundPlayAttempt++;
//         MAINLOG_L1("[TTS-MP3] about to play success mp3, attempt=%d", successSoundPlayAttempt);
//         int ret3 = PlayMP3FileFromDir("/ext/tts5", "berhasil_mengekstrak");
//         MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir ret=%d", ret3);
//         MAINLOG_L1("[TTS-MP3] play success mp3 finished, ret=%d, attempt=%d", ret3, successSoundPlayAttempt);
//         if (ret3 < 0) {
//             MAINLOG_L1("[TTS-MP3] MP3 play failed, fallback to AppPlayTip");
//             AppPlayTip("Extract file success");
//         }
//     } else {
//         MAINLOG_L1("[TTS-MP3] success mp3 missing or invalid, fallback to AppPlayTip");
//         AppPlayTip("Extract file success");
//     }

//     // Hapus file zip utama
//     ret = DelFile_Api(fileName);
//     MAINLOG_L1("[TMS] DelFile_Api(%s) ret=%d", fileName, ret);

//     return 0;
// }

void CheckAppFile(){
    int fileSize;
    unsigned char buf[64];          // perbesar sedikit, tapi tetap batasi
    unsigned int readLen;

    fileSize = GetFileSize_Api(SAVE_UPDATE_FILE_NAME);
    MAINLOG_L1("GetFileSize_Api = %d", fileSize);
    if (fileSize <= 0) return;

    // Batasi jumlah byte yang dibaca agar tidak melebihi buffer
    readLen = (fileSize < (int)(sizeof(buf) - 1)) ? fileSize : (sizeof(buf) - 1);

    memset(buf, 0, sizeof(buf));
    if (ReadFile_Api(SAVE_UPDATE_FILE_NAME, buf, 0, &readLen) == 0) {
        // Pastikan null-terminated
        buf[readLen] = '\0';
        MAINLOG_L1("buf = %s", buf);

        // Hapus file yang namanya ada di buf (pastikan buf berisi path valid)
        if (buf[0] != '\0') {
            DelFile_Api(buf);
        }
    }

    // Hapus file penanda update
    DelFile_Api(SAVE_UPDATE_FILE_NAME);
}




