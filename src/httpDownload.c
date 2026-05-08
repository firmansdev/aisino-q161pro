#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <ctype.h>      // for toupper

#include "../inc/def.h"
#include <coredef.h>
#include <struct.h>
#include <poslib.h>
#include "../inc/httpDownload.h"

// ================== Konfigurasi ==================
#define PROTOCOL_HTTP   0
#define PROTOCOL_HTTPS  1
#define MAX_REDIRECTS   5

// Batas waktu maksimum untuk satu chunk (ms) – jika lebih, dianggap error
#define MAX_CHUNK_TIME_MS   60000   // 60 detik

// Delay setelah sukses download satu chunk (ms) – untuk menghindari throttle
#define POST_CHUNK_DELAY_MS 100     // 100 ms

// ================== Variabel Global ==================
static int g_http_full_size = -1;

typedef struct {
    int protocol;
    char domain[MAX_DOMAIN_LENGTH];
    char path[MAX_PATH_LENGTH];
    char port[8];
} URL_ENTRY;

static void *s = NULL;   // socket handle

// ================== Prototipe Fungsi ==================
static int parseURL(char *url, URL_ENTRY *entry);
static void close_socket(void);
static int dev_connect(URL_ENTRY *entry, int timeout);
static int dev_send(unsigned char *buf, int length);
static int dev_recv(unsigned char *buf, int max, int timeout);
static int dev_recv_retry(unsigned char *buf, int max, int timeout);
static int dev_disconnect(void);
static int dev_savefile(char *filename, unsigned char *buf, int start, int len);
static char *trim(char *str);
static void notify_connection_error(void);
static int istrcmp(const char *s1, const char *s2);
static int __httpDownload(URL_ENTRY *entry, char *url, int method,
                          char *filename, int start, int end, int *redirect_count);

// ================== Implementasi ==================

static int parseURL(char *url, URL_ENTRY *entry)
{
    char *p, *p2;

    memset(entry, 0, sizeof(URL_ENTRY));

    p = strstr(url, "://");
    if (p == NULL) {
        MAINLOG_L1("Q161Demo: HTTP, p==NULL");
        entry->protocol = PROTOCOL_HTTP;
        p = url;
    }
    else {
        if (((p - url) == 5) && (memcmp(url, "https", 5) == 0)) {
            MAINLOG_L1("Q161Demo: HTTPS");
            entry->protocol = PROTOCOL_HTTPS;
        } else if (((p - url) == 4) && (memcmp(url, "http", 4) == 0)) {
            MAINLOG_L1("Q161Demo: HTTP");
            entry->protocol = PROTOCOL_HTTP;
        } else {
            MAINLOG_L1("Q161Demo: Unsupported URL");
            return UNSUPPORTED_URL;
        }
        p += 3;
    }

    p2 = strchr(p, '/');
    if (p2 == NULL) {
        if (strlen(p) >= MAX_DOMAIN_LENGTH) {
            MAINLOG_L1("Q161Demo: Fail to get domain");
            return URL_DOMAIN_TOO_LONG;
        }
        strcpy(entry->domain, p);
        MAINLOG_L1("Q161Demo: domain=%s", entry->domain);
    }
    else {
        if ((p2 - p) >= MAX_DOMAIN_LENGTH) {
            MAINLOG_L1("Q161Demo: Fail to get domain");
            return URL_DOMAIN_TOO_LONG;
        }
        memcpy(entry->domain, p, p2 - p);
        entry->domain[p2 - p] = 0;
        MAINLOG_L1("Q161Demo: domain=%s", entry->domain);
    }

    if (p2 == NULL) {
        strcpy(entry->path, "/");
        MAINLOG_L1("Q161Demo: path=%s", entry->path);
    } else {
        if (strlen(p2) >= MAX_PATH_LENGTH) {
            MAINLOG_L1("Q161Demo: Fail to get path, length=%d, p2=%s", strlen(p2), p2);
            return URL_PATH_TOO_LONG;
        }
        strcpy(entry->path, p2);
        MAINLOG_L1("Q161Demo: path=%s", entry->path);
    }

    p2 = strchr(entry->domain, ':');
    if (p2 == NULL) {
        if (entry->protocol == PROTOCOL_HTTP)
            strcpy(entry->port, "80");
        else if (entry->protocol == PROTOCOL_HTTPS)
            strcpy(entry->port, "443");
    }
    else {
        *p2 = 0;
        strcpy(entry->port, p2 + 1);
    }

    return 0;
}

static void close_socket(void)
{
    if (s != NULL) {
        net_close(s);
        s = NULL;
    }
}

static int dev_connect(URL_ENTRY *entry, int timeout)
{
    int err;
    close_socket();

    MAINLOG_L1("Q161Demo: dev_connect_domain = %s, port = %s", entry->domain, entry->port);

    if (entry->protocol == PROTOCOL_HTTP)
        s = net_connect(NULL, entry->domain, entry->port, timeout * 1000, 0, &err);
    else
        s = net_connect(NULL, entry->domain, entry->port, timeout * 1000, 1, &err);

    if (s == NULL) {
        MAINLOG_L1("Q161Demo: net_connect failed, err=%d", err);
        return CONNECT_ERROR;
    }

    return 0;
}

static int dev_send(unsigned char *buf, int length)
{
    if (s == NULL)
        return SEND_ERROR;

    int ret = net_write(s, buf, length, 0);
    if (ret < 0)
        return SEND_ERROR;

    return 0;
}

static int dev_recv(unsigned char *buf, int max, int timeout)
{
    if (s == NULL)
        return RECEIVE_ERROR;

    long long t1 = sysGetTicks_lib();
    int ret = net_read(s, buf, max, timeout * 1000);
    long long elapsed = sysGetTicks_lib() - t1;

    if (ret < 0) {
        MAINLOG_L1("dev_recv: error %d after %lld ms", ret, elapsed);
        return RECEIVE_ERROR;
    }
    if (ret == 0) {
        MAINLOG_L1("dev_recv: connection closed by peer after %lld ms", elapsed);
        // EOF – tidak perlu retry, langsung error
        return RECEIVE_ERROR;
    }
    // sukses
    if (elapsed > 1000) { // log hanya jika lambat (>1 detik)
        MAINLOG_L1("dev_recv: read %d bytes in %lld ms", ret, elapsed);
    }
    return ret;
}

static int dev_recv_retry(unsigned char *buf, int max, int timeout)
{
    int ret;
    int retry = 0;

    while (1) {
        ret = dev_recv(buf, max, timeout);
        if (ret > 0)
            return ret;

        if (retry++ >= 3)
            return RECEIVE_ERROR;

        Delay_Api(120);
    }
}

static int dev_disconnect(void)
{
    close_socket();
    return 0;
}

static int dev_savefile(char *filename, unsigned char *buf, int start, int len)
{
    long long t1 = sysGetTicks_lib();
    int ret = WriteFile_Api(filename, buf, start, len);
    long long elapsed = sysGetTicks_lib() - t1;
    MAINLOG_L1("Q161Demo: WriteFile_Api ret=%d, start=%d, len=%d, took %lld ms",
               ret, start, len, elapsed);
    if (ret < 0)
        return RECEIVE_ERROR;

    return 0;
}

static char *trim(char *str)
{
    int length, start, end;
    length = strlen(str);
    for (start = 0; start < length; start++) {
        if (str[start] != ' ')
            break;
    }
    for (end = length - 1; end > start; end--) {
        if (str[end] != ' ')
            break;
    }
    str[end + 1] = 0;
    return str + start;
}

static void notify_connection_error(void)
{
    int ret = -1;
    int sz = GetFileSize_Api((unsigned char *)"/ext/tts5/koneksi_gagal.mp3");
    MAINLOG_L1("[TTS-MP3] koneksi_gagal probe size=%d", sz);
    if (sz > 0) {
        ret = PlayMP3FileFromDir("/ext/tts5", "koneksi_gagal");
        MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir(koneksi_gagal) ret=%d", ret);
    }
    if (ret < 0) {
        MAINLOG_L1("[TTS-MP3] MP3 play failed/missing, fallback to AppPlayTip");
        AppPlayTip("Fail to connect to server");
    }
}

#ifdef __RECVLARGEBUF__
char *GlBuf = 0;
#endif

static int istrcmp(const char *s1, const char *s2)
{
    while (*s1 && *s2) {
        if (toupper((unsigned char)*s1) != toupper((unsigned char)*s2))
            return 1;
        s1++;
        s2++;
    }
    return (*s1 || *s2) ? 1 : 0;
}

static int __httpDownload(URL_ENTRY *entry, char *url, int method,
                          char *filename, int start, int end, int *redirect_count)
{
    int ret;
    int status_code;
    int length, total, offset;
    int chunked_total = 0;
    int payload_flag;
    int full_size = -1;
#ifdef __RECVLARGEBUF__
    char *buf = (char *)GlBuf;
#else
    unsigned char buf[RECEIVE_BUF_SIZE];
#endif
    char *p = NULL, *p1 = NULL, *p2 = NULL;
    int reblen = RECEIVE_BUF_SIZE;

    if (*redirect_count > MAX_REDIRECTS) {
        MAINLOG_L1("Q161Demo: Too many redirects");
        return RECEIVE_ERROR;
    }

relocate_301_302:
    memset(buf, 0, reblen);

    // Prepare request
    if (method == METHOD_GET)
        strcpy((char *)buf, "GET ");
    else
        strcpy((char *)buf, "POST ");

    MAINLOG_L1("Q161Demo: start-end = %d-%d", start, end);

    if (end < 0) {
        sprintf((char *)buf, "%s %s HTTP/1.1\r\nHost:%s\r\nRange:bytes=%d-\r\nConnection: close\r\n\r\n",
                (method == METHOD_GET) ? "GET" : "POST",
                entry->path,
                entry->domain,
                start);
    } else {
        sprintf((char *)buf, "%s %s HTTP/1.1\r\nHost:%s\r\nRange:bytes=%d-%d\r\nConnection: close\r\n\r\n",
                (method == METHOD_GET) ? "GET" : "POST",
                entry->path,
                entry->domain,
                start, end);
    }

    ret = dev_send(buf, strlen((char *)buf));
    if (ret != 0) {
        dev_disconnect();
        return ret;
    }

    memset(buf, 0, reblen);
    length = 0;
    while (1) {
        ret = dev_recv_retry(buf + length, RECEIVE_BUF_SIZE - 1 - length, RECEIVE_TIMEOUT);
        if (ret <= 0) {
            dev_disconnect();
            return RECEIVE_ERROR;
        }

        length += ret;
        buf[length] = 0;
#ifdef DEBUG_MSG
        MAINLOG_L1("===============================\n");
        MAINLOG_L1("%s\n", buf);
        MAINLOG_L1("===============================\n");
#endif

        p = strstr((char *)buf, "\r\n");
        if (p == NULL)
            continue;

        *p = 0;
        p += 2;
        length -= (p - (char *)buf);

        p1 = strchr((char *)buf, ' ');
        if (p1 == NULL) {
            dev_disconnect();
            return RECEIVE_ERROR;
        }

        p1[4] = 0;
        status_code = atoi(p1 + 1);

        if ((status_code != 200) && (status_code != 301) && (status_code != 302) && (status_code != 206)) {
            dev_disconnect();
            return -status_code;
        }

        break;
    }

    payload_flag = 0;
    while (1) {
        p1 = strstr(p, "\r\n");
        if (p1 == NULL) {
            int i;
            for (i = 0; i < length; i++)
                buf[i] = p[i];
            p = (char *)buf;

            ret = dev_recv_retry(buf + length, RECEIVE_BUF_SIZE - 1 - length, RECEIVE_TIMEOUT);
            if (ret <= 0) {
                dev_disconnect();
                return RECEIVE_ERROR;
            }

            length += ret;
            buf[length] = 0;
#ifdef DEBUG_MSG
            MAINLOG_L1("===============================\n");
            MAINLOG_L1("%s\n", buf);
            MAINLOG_L1("===============================\n");
#endif
            continue;
        }

        if (p1 == p) {
            p += 2;
            length -= 2;
            break;
        }

        *p1 = 0;
        p2 = p;
        p = p1 + 2;
        length -= (p - p2);

        p1 = strchr(p2, ':');
        if (p1 == NULL) {
            dev_disconnect();
            return RECEIVE_ERROR;
        }

        *p1 = 0;
        p2 = trim(p2);
        if (istrcmp(p2, "Location") == 0) {
            dev_disconnect();
            (*redirect_count)++;
            ret = parseURL(trim(p1 + 1), entry);
            if (ret != 0)
                return ret;
            ret = dev_connect(entry, CONNECT_TIMEOUT);
            if (ret != 0)
                return ret;
            goto relocate_301_302;
        }
        else if (istrcmp(p2, "Content-Length") == 0) {
            payload_flag = 1;
            total = atoi(trim(p1 + 1));
        }
        else if (istrcmp(p2, "Content-Range") == 0) {
            int rs = 0, re = 0, fs = 0;
            char *cr = trim(p1 + 1);
            if (sscanf(cr, "bytes %d-%d/%d", &rs, &re, &fs) == 3) {
                full_size = fs;
                if (fs > 0)
                    g_http_full_size = fs;
            }
        }
        else if (istrcmp(p2, "Transfer-Encoding") == 0) {
            if (strcmp(trim(p1 + 1), "chunked") == 0)
                payload_flag = 2;
        }
    }

    MAINLOG_L1("Q161Demo: HTTP status=%d payload=%d content_len=%d full_size=%d range=%d-%d",
               status_code, payload_flag, (payload_flag==1)?total:-1, full_size, start, end);

    // ===== Mulai menerima payload =====
    long long chunk_start_time = sysGetTicks_lib();

    if (payload_flag == 1) {
        if (length > 0) {
            ret = dev_savefile(filename, (unsigned char *)p, start, length);
            if (ret != 0) {
                dev_disconnect();
                return RECEIVE_ERROR;
            }
        }

        offset = length;

        while (offset < total) {
            // Cek timeout per chunk
            if (sysGetTicks_lib() - chunk_start_time > MAX_CHUNK_TIME_MS) {
                MAINLOG_L1("Q161Demo: Chunk timeout after %d ms", MAX_CHUNK_TIME_MS);
                dev_disconnect();
                return RECEIVE_ERROR;
            }

            length = total - offset;
            if (length > RECEIVE_BUF_SIZE)
                length = RECEIVE_BUF_SIZE;

            length = dev_recv_retry(buf, length, RECEIVE_TIMEOUT);
            if (length <= 0) {
                dev_disconnect();
                return RECEIVE_ERROR;
            }

#ifdef DEBUG_MSG
            buf[length] = 0;
            MAINLOG_L1("===============================\n");
            MAINLOG_L1("%s\n", buf);
            MAINLOG_L1("===============================\n");
#endif
            ret = dev_savefile(filename, buf, start + offset, length);
            if (ret != 0) {
                dev_disconnect();
                return RECEIVE_ERROR;
            }

            offset += length;
        }
    }
    else if (payload_flag == 2) {   // Chunked
        offset = 0;
        chunked_total = 0;
        while (1) {
            if (sysGetTicks_lib() - chunk_start_time > MAX_CHUNK_TIME_MS) {
                MAINLOG_L1("Q161Demo: Chunk timeout after %d ms", MAX_CHUNK_TIME_MS);
                dev_disconnect();
                return RECEIVE_ERROR;
            }

            p1 = strstr(p, "\r\n");
            if (p1 == NULL) {
                int i;
                for (i = 0; i < length; i++)
                    buf[i] = p[i];
                p = (char *)buf;

                ret = dev_recv_retry(buf + length, RECEIVE_BUF_SIZE - 1 - length, RECEIVE_TIMEOUT);
                if (ret <= 0) {
                    dev_disconnect();
                    return RECEIVE_ERROR;
                }

                length += ret;
                buf[length] = 0;
#ifdef DEBUG_MSG
                MAINLOG_L1("===============================\n");
                MAINLOG_L1("%s\n", buf);
                MAINLOG_L1("===============================\n");
#endif
                continue;
            }

            *p1 = 0;
            p1 += 2;
            length -= (p1 - p);

            if (sscanf(p, "%x", &total) != 1) {
                dev_disconnect();
                return RECEIVE_ERROR;
            }
            if (total == 0)
                break;

            chunked_total += total;

            while (length < total) {
                ret = dev_savefile(filename, (unsigned char *)p1, start + offset, length);
                if (ret != 0) {
                    dev_disconnect();
                    return RECEIVE_ERROR;
                }

                offset += length;
                total -= length;

                length = total;
                if (length > RECEIVE_BUF_SIZE - 1)
                    length = RECEIVE_BUF_SIZE - 1;

                length = dev_recv_retry(buf, length, RECEIVE_TIMEOUT);
                if (length <= 0) {
                    dev_disconnect();
                    return RECEIVE_ERROR;
                }

                buf[length] = 0;
                p1 = (char *)buf;
#ifdef DEBUG_MSG
                MAINLOG_L1("===============================\n");
                MAINLOG_L1("%s\n", buf);
                MAINLOG_L1("===============================\n");
#endif
            }

            ret = dev_savefile(filename, (unsigned char *)p1, start + offset, total);
            if (ret != 0) {
                dev_disconnect();
                return RECEIVE_ERROR;
            }

            offset += total;
            length -= total;
            p = p1 + total;

            if (length < 2) {
                int i;
                for (i = 0; i < length; i++)
                    buf[i] = p[i];
                p = (char *)buf;

                ret = dev_recv_retry(buf + length, RECEIVE_BUF_SIZE - 1 - length, RECEIVE_TIMEOUT);
                if (ret <= 0) {
                    dev_disconnect();
                    return RECEIVE_ERROR;
                }

                length += ret;
                buf[length] = 0;
#ifdef DEBUG_MSG
                MAINLOG_L1("===============================\n");
                MAINLOG_L1("%s\n", buf);
                MAINLOG_L1("===============================\n");
#endif
                if (length < 2) {
                    dev_disconnect();
                    return RECEIVE_ERROR;
                }
            }

            if (p[0] != '\r' || p[1] != '\n') {
                dev_disconnect();
                return RECEIVE_ERROR;
            }

            p += 2;
            length -= 2;
        }
    }
    else {
        dev_disconnect();
        return RECEIVE_ERROR;
    }

    long long chunk_elapsed = sysGetTicks_lib() - chunk_start_time;
    MAINLOG_L1("Q161Demo: Chunk completed in %lld ms", chunk_elapsed);

    // [TAMBAHAN LOG] Ukuran chunk yang berhasil ditulis
    int written = (payload_flag == 1) ? total : chunked_total;
    MAINLOG_L1("Q161Demo: File chunk successfully written, size=%d", written);

    dev_disconnect();

    if (payload_flag == 1)
        return total;
    else
        return chunked_total;

    return 0;
}

int httpDownload(char *url, int method, char *filename)
{
    int ret;
    int total;
    int last_req_len;
    int local_size;
    URL_ENTRY entry;
    int redirect_count = 0;

    g_http_full_size = -1;

    ret = parseURL(url, &entry);
    if (ret != 0)
        return ret;

    ScrCls_Api();
    ScrDisp_Api(LINE4, 0, "Connecting...", CDISP);
    int ret2 = PlayMP3FileFromDir("/ext/tts5", "menghubungkan");
    MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir ret=%d", ret2);
    if (ret2 < 0) {
        MAINLOG_L1("[TTS-MP3] MP3 play failed, fallback to AppPlayTip");
        AppPlayTip("Connecting");
    }

#if 0
    return __httpDownload(&entry, url, method, filename, 0, -1, &redirect_count);
#else
#ifdef __RECVLARGEBUF__
    GlBuf = malloc(RECEIVE_BUF_SIZE);
    if (GlBuf == NULL) {
        MAINLOG_L1("malloc failed!");
        return RECEIVE_ERROR;
    }
    MAINLOG_L1("malloc ok!");
#endif

    total = 0;

    ScrCls_Api();
    ScrDisp_Api(LINE4, 0, "Downloading...", CDISP);
    int ret3 = PlayMP3FileFromDir("/ext/tts5", "sedang_mengunduh");
    MAINLOG_L1("[TTS-MP3] PlayMP3FileFromDir ret=%d", ret3);
    if (ret3 < 0) {
        MAINLOG_L1("[TTS-MP3] MP3 play failed, fallback to AppPlayTip");
        AppPlayTip("Downloading");
    }

    while (1) {
        MAINLOG_L1("Q161Demo: === Top of main loop, total=%d, full_size=%d ===", total, g_http_full_size);

        int range_end;

        if ((g_http_full_size > 0) && (total >= g_http_full_size))
            break;

        range_end = total + RECEIVE_RANGE - 1;
        if ((g_http_full_size > 0) && (range_end >= g_http_full_size))
            range_end = g_http_full_size - 1;

        last_req_len = range_end - total + 1;
        if (last_req_len <= 0)
            break;

        int retry = 0;
        while (1) {
            MAINLOG_L1("Q161Demo: Calling dev_connect for range %d-%d", total, range_end);
            long long t_conn_start = sysGetTicks_lib();
            ret = dev_connect(&entry, CONNECT_TIMEOUT);
            long long t_conn = sysGetTicks_lib() - t_conn_start;
            MAINLOG_L1("Q161Demo: dev_connect returning %d, socket=%p, took %lld ms", ret, s, t_conn);

            if (ret != 0) {
                MAINLOG_L1("Q161Demo: dev_connect failed at offset=%d, retry=%d", total, retry);
                if (retry++ >= 3) {
                    MAINLOG_L1("Q161Demo: dev_connect retry exceeded");
#ifdef __RECVLARGEBUF__
                    free(GlBuf);
#endif
                    notify_connection_error();
                    return CONNECT_ERROR;
                }
                Delay_Api(500);
                continue;
            }

            long long t_dl_start = sysGetTicks_lib();
            ret = __httpDownload(&entry, url, method, filename, total, range_end, &redirect_count);
            long long t_dl = sysGetTicks_lib() - t_dl_start;
            MAINLOG_L1("Q161Demo: __httpDownload returned %d for range %d-%d, took %lld ms",
                       ret, total, range_end, t_dl);

            if (ret == CONNECT_ERROR || ret == SEND_ERROR || ret == RECEIVE_ERROR) {
                MAINLOG_L1("Q161Demo: __httpDownload transport error ret=%d at offset=%d, retry=%d", ret, total, retry);
                dev_disconnect();
                if (retry++ >= 3) {
                    ScrCls_Api();
                    MAINLOG_L1("Q161Demo: __httpDownload retry exceeded");
#ifdef __RECVLARGEBUF__
                    free(GlBuf);
#endif
                    notify_connection_error();
                    return ret;
                }
                Delay_Api(200);
                continue;
            }
            break;
        }

        MAINLOG_L1("ret = %d, rangenya = %d", ret, RECEIVE_RANGE);
        if (ret == -416)
            break;

        if (ret < 0) {
#ifdef __RECVLARGEBUF__
            free(GlBuf);
#endif
            return ret;
        }

        if (ret > last_req_len) {
            MAINLOG_L1("Q161Demo: invalid ret=%d > requested=%d at offset=%d", ret, last_req_len, total);
#ifdef __RECVLARGEBUF__
            free(GlBuf);
#endif
            return RECEIVE_ERROR;
        }

        total += ret;

        // [TAMBAHAN LOG] Akumulasi total byte yang berhasil ditulis
        MAINLOG_L1("Q161Demo: Total written so far: %d", total);

        local_size = GetFileSize_Api((unsigned char *)filename);
        if (local_size < total) {
            MAINLOG_L1("Q161Demo: local file size (%d) < downloaded total (%d)", local_size, total);
#ifdef __RECVLARGEBUF__
            free(GlBuf);
#endif
            return RECEIVE_ERROR;
        }

        if (g_http_full_size > 0) {
            MAINLOG_L1("Q161Demo: progress total=%d/%d", total, g_http_full_size);
        } else {
            MAINLOG_L1("Q161Demo: progress total=%d", total);
        }

        // Delay kecil antar chunk untuk mengurangi tekanan pada server/jaringan
        if (POST_CHUNK_DELAY_MS > 0) {
            Delay_Api(POST_CHUNK_DELAY_MS);
        }

        if (ret != RECEIVE_RANGE)
            break;

        MAINLOG_L1("Q161Demo: === End of iteration, total now %d ===", total);
    }

    local_size = GetFileSize_Api((unsigned char *)filename);
    if ((g_http_full_size > 0) && ((total != g_http_full_size) || (local_size != g_http_full_size))) {
        MAINLOG_L1("Q161Demo: download incomplete total=%d local_size=%d full_size=%d", total, local_size, g_http_full_size);
        dev_disconnect();
#ifdef __RECVLARGEBUF__
        free(GlBuf);
#endif
        return RECEIVE_ERROR;
    }

    // [TAMBAHAN LOG] Total byte yang berhasil ditulis
    MAINLOG_L1("Q161Demo: Download completed successfully, total bytes written: %d", total);
    dev_disconnect();

#ifdef __RECVLARGEBUF__
    free(GlBuf);
#endif
    return total;
#endif
}