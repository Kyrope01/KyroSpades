/*
	Copyright (c) 2017-2020 ByteBit

	This file is part of KyroSpades.

	KyroSpades is free software: you can redistribute it and/or modify
	it under the terms of the GNU General Public License as published by
	the Free Software Foundation, either version 3 of the License, or
	(at your option) any later version.

	KyroSpades is distributed in the hope that it will be useful,
	but WITHOUT ANY WARRANTY; without even the implied warranty of
	MERCHANTABILITY or FITNESS FOR A PARTICULAR PURPOSE.  See the
	GNU General Public License for more details.

	You should have received a copy of the GNU General Public License
	along with KyroSpades.  If not, see <http://www.gnu.org/licenses/>.
*/

#include "httpclient.h"
#include "log.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <stdarg.h>
#include <errno.h>
#include <time.h>

#ifdef _WIN32
	#define _CRT_NONSTDC_NO_DEPRECATE
	#define _CRT_SECURE_NO_WARNINGS
	#include <winsock2.h>
	#include <ws2tcpip.h>
	#pragma comment(lib, "Ws2_32.lib")
	typedef SOCKET httpclient_socket;
	#define HTTPCLIENT_INVALID_SOCKET INVALID_SOCKET
	#define httpclient_close_socket(s) closesocket(s)
	#define httpclient_socket_errno() WSAGetLastError()
	#define HTTPCLIENT_EWOULDBLOCK WSAEWOULDBLOCK
	#define HTTPCLIENT_EINTR WSAEINTR
#else
	#include <unistd.h>
	#include <fcntl.h>
	#include <sys/types.h>
	#include <sys/socket.h>
	#include <netdb.h>
	#include <netinet/in.h>
	#include <netinet/tcp.h>
	typedef int httpclient_socket;
	#define HTTPCLIENT_INVALID_SOCKET (-1)
	#define httpclient_close_socket(s) close(s)
	#define httpclient_socket_errno() errno
	#define HTTPCLIENT_EWOULDBLOCK EWOULDBLOCK
	#define HTTPCLIENT_EINTR EINTR
#endif

#include <mbedtls/ctr_drbg.h>
#include <mbedtls/entropy.h>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/sha256.h>
#include <mbedtls/ssl.h>
#include <mbedtls/x509_crt.h>

#define HTTPCLIENT_DEFAULT_CONNECT_TIMEOUT_MS 15000
#define HTTPCLIENT_DEFAULT_IO_TIMEOUT_MS 30000
#define HTTPCLIENT_DEFAULT_MAX_REDIRECTS 5
#define HTTPCLIENT_MAX_HEADER_SIZE (64 * 1024)
#define HTTPCLIENT_MAX_BODY_SIZE ((size_t)512 * 1024 * 1024)
#define HTTPCLIENT_READ_CHUNK (32 * 1024)
#define HTTPCLIENT_BUFFER_SIZE (16 * 1024)

/* How long a single wait for the socket may last. The waiting is done in
   slices of this length, so that a transfer that is not wanted any more
   is given up quickly, even when the server says nothing at all. */
#define HTTPCLIENT_ABORT_SLICE_MS 250

/* The certificate authorities the updater and the news fetch need.

   api.github.com is signed by "Sectigo Public Server Authentication Root E46"
   and release-assets.githubusercontent.com by the ISRG root, so those two are
   embedded. The news strip fetches its book from raw.githubusercontent.com,
   whose leaf chains through DigiCert's 2020 intermediates to
   "DigiCert Global Root CA" and "DigiCert Global Root G2" - both embedded,
   so whichever of the two intermediates GitHub serves verifies on every
   platform. The USERTrust ECC root is embedded too: some of the endpoints
   behind GitHub's CDN chain to it, and on Windows and Android the system
   bundle is not readable. The system trust store is loaded on top of them
   when it can be found, which keeps the updater working when GitHub moves
   to another authority. */
static const char* httpclient_builtin_ca_pem =
	"-----BEGIN CERTIFICATE-----\n"
	"MIICOjCCAcGgAwIBAgIQQvLM2htpN0RfFf51KBC49DAKBggqhkjOPQQDAzBfMQsw\n"
	"CQYDVQQGEwJHQjEYMBYGA1UEChMPU2VjdGlnbyBMaW1pdGVkMTYwNAYDVQQDEy1T\n"
	"ZWN0aWdvIFB1YmxpYyBTZXJ2ZXIgQXV0aGVudGljYXRpb24gUm9vdCBFNDYwHhcN\n"
	"MjEwMzIyMDAwMDAwWhcNNDYwMzIxMjM1OTU5WjBfMQswCQYDVQQGEwJHQjEYMBYG\n"
	"A1UEChMPU2VjdGlnbyBMaW1pdGVkMTYwNAYDVQQDEy1TZWN0aWdvIFB1YmxpYyBT\n"
	"ZXJ2ZXIgQXV0aGVudGljYXRpb24gUm9vdCBFNDYwdjAQBgcqhkjOPQIBBgUrgQQA\n"
	"IgNiAAR2+pmpbiDt+dd34wc7qNs9Xzjoq1WmVk/WSOrsfy2qw7LFeeyZYX8QeccC\n"
	"WvkEN/U0NSt3zn8gj1KjAIns1aeibVvjS5KToID1AZTc8GgHHs3u/iVStSBDHBv+\n"
	"6xnOQ6OjQjBAMB0GA1UdDgQWBBTRItpMWfFLXyY4qp3W7usNw/upYTAOBgNVHQ8B\n"
	"Af8EBAMCAYYwDwYDVR0TAQH/BAUwAwEB/zAKBggqhkjOPQQDAwNnADBkAjAn7qRa\n"
	"qCG76UeXlImldCBteU/IvZNeWBj7LRoAasm4PdCkT0RHlAFWovgzJQxC36oCMB3q\n"
	"4S6ILuH5px0CMk7yn2xVdOOurvulGu7t0vzCAxHrRVxgED1cf5kDW21USAGKcw==\n"
	"-----END CERTIFICATE-----\n"
	/* The USERTrust ECC root, exactly as published: the copy that used to
	   sit here carried a stray space in its base64 and did not parse at
	   all, which silently dropped the root from every trust store. */
	"-----BEGIN CERTIFICATE-----\n"
	"MIICjzCCAhWgAwIBAgIQXIuZxVqUxdJxVt7NiYDMJjAKBggqhkjOPQQDAzCBiDEL\n"
	"MAkGA1UEBhMCVVMxEzARBgNVBAgTCk5ldyBKZXJzZXkxFDASBgNVBAcTC0plcnNl\n"
	"eSBDaXR5MR4wHAYDVQQKExVUaGUgVVNFUlRSVVNUIE5ldHdvcmsxLjAsBgNVBAMT\n"
	"JVVTRVJUcnVzdCBFQ0MgQ2VydGlmaWNhdGlvbiBBdXRob3JpdHkwHhcNMTAwMjAx\n"
	"MDAwMDAwWhcNMzgwMTE4MjM1OTU5WjCBiDELMAkGA1UEBhMCVVMxEzARBgNVBAgT\n"
	"Ck5ldyBKZXJzZXkxFDASBgNVBAcTC0plcnNleSBDaXR5MR4wHAYDVQQKExVUaGUg\n"
	"VVNFUlRSVVNUIE5ldHdvcmsxLjAsBgNVBAMTJVVTRVJUcnVzdCBFQ0MgQ2VydGlm\n"
	"aWNhdGlvbiBBdXRob3JpdHkwdjAQBgcqhkjOPQIBBgUrgQQAIgNiAAQarFRaqflo\n"
	"I+d61SRvU8Za2EurxtW20eZzca7dnNYMYf3boIkDuAUU7FfO7l0/4iGzzvfUinng\n"
	"o4N+LZfQYcTxmdwlkWOrfzCjtHDix6EznPO/LlxTsV+zfTJ/ijTjeXmjQjBAMB0G\n"
	"A1UdDgQWBBQ64QmG1M8ZwpZ2dEl23OA1xmNjmjAOBgNVHQ8BAf8EBAMCAQYwDwYD\n"
	"VR0TAQH/BAUwAwEB/zAKBggqhkjOPQQDAwNoADBlAjA2Z6EWCNzklwBBHU6+4WMB\n"
	"zzuqQhFkoJ2UOQIReVx7Hfpkue4WQrO/isIJxOzksU0CMQDpKmFHjFJKS04YcPbW\n"
	"RNZu9YO6bVi9JNlWSOrvxKJGgYhqOkbRqZtNyWHa0V1Xahg=\n"
	"-----END CERTIFICATE-----\n"
	"-----BEGIN CERTIFICATE-----\n"
	"MIIFazCCA1OgAwIBAgIRAIIQz7DSQONZRGPgu2OCiwAwDQYJKoZIhvcNAQELBQAw\n"
	"TzELMAkGA1UEBhMCVVMxKTAnBgNVBAoTIEludGVybmV0IFNlY3VyaXR5IFJlc2Vh\n"
	"cmNoIEdyb3VwMRUwEwYDVQQDEwxJU1JHIFJvb3QgWDEwHhcNMTUwNjA0MTEwNDM4\n"
	"WhcNMzUwNjA0MTEwNDM4WjBPMQswCQYDVQQGEwJVUzEpMCcGA1UEChMgSW50ZXJu\n"
	"ZXQgU2VjdXJpdHkgUmVzZWFyY2ggR3JvdXAxFTATBgNVBAMTDElTUkcgUm9vdCBY\n"
	"MTCCAiIwDQYJKoZIhvcNAQEBBQADggIPADCCAgoCggIBAK3oJHP0FDfzm54rVygc\n"
	"h77ct984kIxuPOZXoHj3dcKi/vVqbvYATyjb3miGbESTtrFj/RQSa78f0uoxmyF+\n"
	"0TM8ukj13Xnfs7j/EvEhmkvBioZxaUpmZmyPfjxwv60pIgbz5MDmgK7iS4+3mX6U\n"
	"A5/TR5d8mUgjU+g4rk8Kb4Mu0UlXjIB0ttov0DiNewNwIRt18jA8+o+u3dpjq+sW\n"
	"T8KOEUt+zwvo/7V3LvSye0rgTBIlDHCNAymg4VMk7BPZ7hm/ELNKjD+Jo2FR3qyH\n"
	"B5T0Y3HsLuJvW5iB4YlcNHlsdu87kGJ55tukmi8mxdAQ4Q7e2RCOFvu396j3x+UC\n"
	"B5iPNgiV5+I3lg02dZ77DnKxHZu8A/lJBdiB3QW0KtZB6awBdpUKD9jf1b0SHzUv\n"
	"KBds0pjBqAlkd25HN7rOrFleaJ1/ctaJxQZBKT5ZPt0m9STJEadao0xAH0ahmbWn\n"
	"OlFuhjuefXKnEgV4We0+UXgVCwOPjdAvBbI+e0ocS3MFEvzG6uBQE3xDk3SzynTn\n"
	"jh8BCNAw1FtxNrQHusEwMFxIt4I7mKZ9YIqioymCzLq9gwQbooMDQaHWBfEbwrbw\n"
	"qHyGO0aoSCqI3Haadr8faqU9GY/rOPNk3sgrDQoo//fb4hVC1CLQJ13hef4Y53CI\n"
	"rU7m2Ys6xt0nUW7/vGT1M0NPAgMBAAGjQjBAMA4GA1UdDwEB/wQEAwIBBjAPBgNV\n"
	"HRMBAf8EBTADAQH/MB0GA1UdDgQWBBR5tFnme7bl5AFzgAiIyBpY9umbbjANBgkq\n"
	"hkiG9w0BAQsFAAOCAgEAVR9YqbyyqFDQDLHYGmkgJykIrGF1XIpu+ILlaS/V9lZL\n"
	"ubhzEFnTIZd+50xx+7LSYK05qAvqFyFWhfFQDlnrzuBZ6brJFe+GnY+EgPbk6ZGQ\n"
	"3BebYhtF8GaV0nxvwuo77x/Py9auJ/GpsMiu/X1+mvoiBOv/2X/qkSsisRcOj/KK\n"
	"NFtY2PwByVS5uCbMiogziUwthDyC3+6WVwW6LLv3xLfHTjuCvjHIInNzktHCgKQ5\n"
	"ORAzI4JMPJ+GslWYHb4phowim57iaztXOoJwTdwJx4nLCgdNbOhdjsnvzqvHu7Ur\n"
	"TkXWStAmzOVyyghqpZXjFaH3pO3JLF+l+/+sKAIuvtd7u+Nxe5AW0wdeRlN8NwdC\n"
	"jNPElpzVmbUq4JUagEiuTDkHzsxHpFKVK7q4+63SM1N95R1NbdWhscdCb+ZAJzVc\n"
	"oyi3B43njTOQ5yOf+1CceWxG1bQVs5ZufpsMljq4Ui0/1lvh+wjChP4kqKOJ2qxq\n"
	"4RgqsahDYVvTH9w7jXbyLeiNdd8XM2w9U/t7y0Ff/9yi0GE44Za4rF2LN9d11TPA\n"
	"mRGunUHBcnWEvgJBQl9nJEiU0Zsnvgc/ubhPgXRR4Xq37Z0j4r7g1SgEEzwxA57d\n"
	"emyPxgcYxn/eR44/KJ4EBs+lVDR3veyJm+kXQ99b21/+jh5Xos1AnX5iItreGCc=\n"
	"-----END CERTIFICATE-----\n"
	"-----BEGIN CERTIFICATE-----\n"
	"MIIDrzCCApegAwIBAgIQCDvgVpBCRrGhdWrJWZHHSjANBgkqhkiG9w0BAQUFADBh\n"
	"MQswCQYDVQQGEwJVUzEVMBMGA1UEChMMRGlnaUNlcnQgSW5jMRkwFwYDVQQLExB3\n"
	"d3cuZGlnaWNlcnQuY29tMSAwHgYDVQQDExdEaWdpQ2VydCBHbG9iYWwgUm9vdCBD\n"
	"QTAeFw0wNjExMTAwMDAwMDBaFw0zMTExMTAwMDAwMDBaMGExCzAJBgNVBAYTAlVT\n"
	"MRUwEwYDVQQKEwxEaWdpQ2VydCBJbmMxGTAXBgNVBAsTEHd3dy5kaWdpY2VydC5j\n"
	"b20xIDAeBgNVBAMTF0RpZ2lDZXJ0IEdsb2JhbCBSb290IENBMIIBIjANBgkqhkiG\n"
	"9w0BAQEFAAOCAQ8AMIIBCgKCAQEA4jvhEXLeqKTTo1eqUKKPC3eQyaKl7hLOllsB\n"
	"CSDMAZOnTjC3U/dDxGkAV53ijSLdhwZAAIEJzs4bg7/fzTtxRuLWZscFs3YnFo97\n"
	"nh6Vfe63SKMI2tavegw5BmV/Sl0fvBf4q77uKNd0f3p4mVmFaG5cIzJLv07A6Fpt\n"
	"43C/dxC//AH2hdmoRBBYMql1GNXRor5H4idq9Joz+EkIYIvUX7Q6hL+hqkpMfT7P\n"
	"T19sdl6gSzeRntwi5m3OFBqOasv+zbMUZBfHWymeMr/y7vrTC0LUq7dBMtoM1O/4\n"
	"gdW7jVg/tRvoSSiicNoxBN33shbyTApOB6jtSj1etX+jkMOvJwIDAQABo2MwYTAO\n"
	"BgNVHQ8BAf8EBAMCAYYwDwYDVR0TAQH/BAUwAwEB/zAdBgNVHQ4EFgQUA95QNVbR\n"
	"TLtm8KPiGxvDl7I90VUwHwYDVR0jBBgwFoAUA95QNVbRTLtm8KPiGxvDl7I90VUw\n"
	"DQYJKoZIhvcNAQEFBQADggEBAMucN6pIExIK+t1EnE9SsPTfrgT1eXkIoyQY/Esr\n"
	"hMAtudXH/vTBH1jLuG2cenTnmCmrEbXjcKChzUyImZOMkXDiqw8cvpOp/2PV5Adg\n"
	"06O/nVsJ8dWO41P0jmP6P6fbtGbfYmbW0W5BjfIttep3Sp+dWOIrWcBAI+0tKIJF\n"
	"PnlUkiaY4IBIqDfv8NZ5YBberOgOzW6sRBc4L0na4UU+Krk2U886UAb3LujEV0ls\n"
	"YSEY1QSteDwsOoBrp+uvFRTp2InBuThs4pFsiv9kuXclVzDAGySj4dzp30d8tbQk\n"
	"CAUw7C29C79Fv1C5qfPrmAESrciIxpg0X40KPMbp1ZWVbd4=\n"
	"-----END CERTIFICATE-----\n"
	"-----BEGIN CERTIFICATE-----\n"
	"MIIDjjCCAnagAwIBAgIQAzrx5qcRqaC7KGSxHQn65TANBgkqhkiG9w0BAQsFADBh\n"
	"MQswCQYDVQQGEwJVUzEVMBMGA1UEChMMRGlnaUNlcnQgSW5jMRkwFwYDVQQLExB3\n"
	"d3cuZGlnaWNlcnQuY29tMSAwHgYDVQQDExdEaWdpQ2VydCBHbG9iYWwgUm9vdCBH\n"
	"MjAeFw0xMzA4MDExMjAwMDBaFw0zODAxMTUxMjAwMDBaMGExCzAJBgNVBAYTAlVT\n"
	"MRUwEwYDVQQKEwxEaWdpQ2VydCBJbmMxGTAXBgNVBAsTEHd3dy5kaWdpY2VydC5j\n"
	"b20xIDAeBgNVBAMTF0RpZ2lDZXJ0IEdsb2JhbCBSb290IEcyMIIBIjANBgkqhkiG\n"
	"9w0BAQEFAAOCAQ8AMIIBCgKCAQEAuzfNNNx7a8myaJCtSnX/RrohCgiN9RlUyfuI\n"
	"2/Ou8jqJkTx65qsGGmvPrC3oXgkkRLpimn7Wo6h+4FR1IAWsULecYxpsMNzaHxmx\n"
	"1x7e/dfgy5SDN67sH0NO3Xss0r0upS/kqbitOtSZpLYl6ZtrAGCSYP9PIUkY92eQ\n"
	"q2EGnI/yuum06ZIya7XzV+hdG82MHauVBJVJ8zUtluNJbd134/tJS7SsVQepj5Wz\n"
	"tCO7TG1F8PapspUwtP1MVYwnSlcUfIKdzXOS0xZKBgyMUNGPHgm+F6HmIcr9g+UQ\n"
	"vIOlCsRnKPZzFBQ9RnbDhxSJITRNrw9FDKZJobq7nMWxM4MphQIDAQABo0IwQDAP\n"
	"BgNVHRMBAf8EBTADAQH/MA4GA1UdDwEB/wQEAwIBhjAdBgNVHQ4EFgQUTiJUIBiV\n"
	"5uNu5g/6+rkS7QYXjzkwDQYJKoZIhvcNAQELBQADggEBAGBnKJRvDkhj6zHd6mcY\n"
	"1Yl9PMWLSn/pvtsrF9+wX3N3KjITOYFnQoQj8kVnNeyIv/iPsGEMNKSuIEyExtv4\n"
	"NeF22d+mQrvHRAiGfzZ0JFrabA0UWTW98kndth/Jsw1HKj2ZL7tcu7XUIOGZX1NG\n"
	"Fdtom/DzMNU+MeKNhJ7jitralj41E6Vf8PlwUHBHQRFXGU7Aj64GxJUTFy8bJZ91\n"
	"8rGOmaFvE7FBcf6IKshPECBV1/MUReXgRPTqh5Uykw7+U0b6LJ3/iyK5S9kJRaTe\n"
	"pLiaWN0bfVKfjllDiIGknibVb63dDcY3fe0Dkhvld1927jyNxF1WW6LZZm6zNTfl\n"
	"MrY=\n"
	"-----END CERTIFICATE-----\n";

static void httpclient_set_error(char* err, size_t err_size, const char* fmt, ...) {
	if(!err || err_size == 0)
		return;
	va_list args;
	va_start(args, fmt);
	vsnprintf(err, err_size, fmt, args);
	va_end(args);
}

void httpclient_options_init(httpclient_options* opts) {
	if(!opts)
		return;
	memset(opts, 0, sizeof(*opts));
	opts->user_agent = "KyroSpades";
	opts->max_redirects = HTTPCLIENT_DEFAULT_MAX_REDIRECTS;
	opts->connect_timeout_ms = HTTPCLIENT_DEFAULT_CONNECT_TIMEOUT_MS;
	opts->io_timeout_ms = HTTPCLIENT_DEFAULT_IO_TIMEOUT_MS;
}

void httpclient_response_init(httpclient_response* res) {
	if(res)
		memset(res, 0, sizeof(*res));
}

void httpclient_response_free(httpclient_response* res) {
	if(!res)
		return;
	free(res->body);
	res->body = NULL;
	res->body_size = 0;
}

/* ── URL handling ──────────────────────────────────────────────────────── */

typedef struct {
	char scheme[8];
	char host[256];
	char port[8];
	char* path;
} httpclient_url;

static void httpclient_url_free(httpclient_url* url) {
	free(url->path);
	url->path = NULL;
}

static int httpclient_parse_url(const char* url, httpclient_url* out, char* err, size_t err_size) {
	memset(out, 0, sizeof(*out));

	const char* rest = NULL;
	if(!strncmp(url, "https://", 8)) {
		memcpy(out->scheme, "https", 6);
		rest = url + 8;
	} else if(!strncmp(url, "http://", 7)) {
		memcpy(out->scheme, "http", 5);
		rest = url + 7;
	} else {
		httpclient_set_error(err, err_size, "unsupported URL scheme in '%s'", url);
		return -1;
	}

	const char* host_end = rest;
	while(*host_end && *host_end != ':' && *host_end != '/' && *host_end != '?' && *host_end != '#')
		host_end++;
	size_t host_len = (size_t)(host_end - rest);
	if(host_len == 0 || host_len >= sizeof(out->host)) {
		httpclient_set_error(err, err_size, "invalid host in '%s'", url);
		return -1;
	}
	memcpy(out->host, rest, host_len);
	out->host[host_len] = 0;

	if(*host_end == ':') {
		host_end++;
		const char* port_end = host_end;
		while(*port_end && *port_end != '/' && *port_end != '?' && *port_end != '#')
			port_end++;
		size_t port_len = (size_t)(port_end - host_end);
		if(port_len == 0 || port_len >= sizeof(out->port)) {
			httpclient_set_error(err, err_size, "invalid port in '%s'", url);
			return -1;
		}
		memcpy(out->port, host_end, port_len);
		out->port[port_len] = 0;
		host_end = port_end;
	} else {
		strcpy(out->port, strcmp(out->scheme, "https") == 0 ? "443" : "80");
	}

	if(*host_end == '?') {
		/* A query without a path still needs the leading slash. */
		size_t len = strlen(host_end) + 2;
		out->path = (char*) malloc(len);
		if(!out->path) {
			httpclient_set_error(err, err_size, "out of memory");
			return -1;
		}
		out->path[0] = '/';
		memcpy(out->path + 1, host_end, strlen(host_end) + 1);
	} else {
		size_t len = strlen(host_end);
		/* One byte beyond the copy: a URL that stops at the host has no
		   path and has to be replaced with "/", which needs room for the
		   slash and its terminator. */
		out->path = (char*) malloc(len + 2);
		if(!out->path) {
			httpclient_set_error(err, err_size, "out of memory");
			return -1;
		}
		memcpy(out->path, host_end, len + 1);
		if(len == 0) {
			out->path[0] = '/';
			out->path[1] = 0;
		}
	}
	return 0;
}

/* Whether a URL is encrypted. */
static int httpclient_url_is_secure(const char* url) {
	return url && strncmp(url, "https://", 8) == 0;
}

/* Whether a redirect may be followed. An encrypted answer must not be
   answered in plaintext: the release JSON decides which archive is
   downloaded and which checksum it has to match, so it has to stay
   encrypted from the first request to the last. */
static int httpclient_redirect_is_allowed(const char* current_url, const char* next_url) {
	if(httpclient_url_is_secure(current_url) && !httpclient_url_is_secure(next_url))
		return 0;
	return 1;
}

/* Turns a Location header into an absolute URL. Handles absolute URLs,
   protocol relative URLs ("//host/path"), absolute paths ("/path"), query
   only references ("?x=1") and relative paths ("other/file"). */
static char* httpclient_resolve_url(const char* base, const char* location) {
	if(!location || !*location)
		return NULL;
	if(!strncmp(location, "http://", 7) || !strncmp(location, "https://", 8)) {
		char* out = (char*) malloc(strlen(location) + 1);
		if(out)
			strcpy(out, location);
		return out;
	}

	const char* scheme_end = strstr(base, "://");
	if(!scheme_end)
		return NULL;
	const char* authority_start = scheme_end + 3;
	const char* path_start = strchr(authority_start, '/');
	size_t prefix_len = path_start ? (size_t)(path_start - base) : strlen(base);

	/* A protocol relative URL ("//host/path") keeps the scheme but
	   names another host. */
	if(location[0] == '/' && location[1] == '/') {
		/* The scheme of the base including "://", and the rest of
		   the location without its two leading slashes. */
		size_t scheme_len = (size_t)(scheme_end - base) + 3;
		char* out = (char*) malloc(scheme_len + strlen(location) + 1);
		if(!out)
			return NULL;
		memcpy(out, base, scheme_len);
		strcpy(out + scheme_len, location + 2);
		return out;
	}

	if(location[0] == '/') {
		char* out = (char*) malloc(prefix_len + strlen(location) + 1);
		if(!out)
			return NULL;
		memcpy(out, base, prefix_len);
		strcpy(out + prefix_len, location);
		return out;
	}

	if(!path_start)
		path_start = base + strlen(base);

	if(location[0] == '?') {
		size_t path_len = strcspn(path_start, "?#");
		char* out = (char*) malloc(prefix_len + path_len + strlen(location) + 1);
		if(!out)
			return NULL;
		memcpy(out, base, prefix_len + path_len);
		strcpy(out + prefix_len + path_len, location);
		return out;
	}

	/* A relative path is put behind the last part of the path of the
	   base. When the base has no path at all ("https://host"), the
	   relative path still needs its separator, otherwise it would be
	   read as part of the host name. */
	const char* last_slash = strrchr(path_start, '/');
	size_t keep = last_slash ? (size_t)(last_slash - base) + 1 : prefix_len;
	char* out;
	if(last_slash) {
		out = (char*) malloc(keep + strlen(location) + 1);
		if(!out)
			return NULL;
		memcpy(out, base, keep);
		strcpy(out + keep, location);
	} else {
		out = (char*) malloc(prefix_len + 1 + strlen(location) + 1);
		if(!out)
			return NULL;
		memcpy(out, base, prefix_len);
		out[prefix_len] = '/';
		strcpy(out + prefix_len + 1, location);
	}
	return out;
}

/* ── Socket helpers ────────────────────────────────────────────────────── */

static int httpclient_net_start(char* err, size_t err_size) {
#ifdef _WIN32
	WSADATA wsa_data;
	if(WSAStartup(MAKEWORD(2, 2), &wsa_data) != 0) {
		httpclient_set_error(err, err_size, "WSAStartup failed");
		return -1;
	}
#else
	(void) err;
	(void) err_size;
#endif
	return 0;
}

static void httpclient_net_stop(void) {
#ifdef _WIN32
	WSACleanup();
#endif
}

static httpclient_socket httpclient_connect(const char* host, const char* port, int timeout_ms, int io_timeout_ms, const httpclient_options* opts, char* err, size_t err_size) {
	struct addrinfo hints;
	memset(&hints, 0, sizeof(hints));
	hints.ai_family = AF_UNSPEC;
	hints.ai_socktype = SOCK_STREAM;
	hints.ai_protocol = IPPROTO_TCP;

	if(opts && opts->should_abort && opts->should_abort(opts->abort_user)) {
		httpclient_set_error(err, err_size, "the transfer was cancelled");
		return HTTPCLIENT_INVALID_SOCKET;
	}
	struct addrinfo* results = NULL;
	int error = getaddrinfo(host, port, &hints, &results);
	if(opts && opts->should_abort && opts->should_abort(opts->abort_user)) {
		/* The lookup itself is a blocking libc call; at least stop before
		   the connect when the transfer was cancelled while it ran. */
		if(results)
			freeaddrinfo(results);
		httpclient_set_error(err, err_size, "the transfer was cancelled");
		return HTTPCLIENT_INVALID_SOCKET;
	}
	if(error != 0) {
		httpclient_set_error(err, err_size, "cannot resolve %s:%s", host, port);
		return HTTPCLIENT_INVALID_SOCKET;
	}

	httpclient_socket sock = HTTPCLIENT_INVALID_SOCKET;
	for(struct addrinfo* ai = results; ai; ai = ai->ai_next) {
		if(opts && opts->should_abort && opts->should_abort(opts->abort_user)) {
			httpclient_set_error(err, err_size, "the transfer was cancelled");
			break;
		}

		sock = socket(ai->ai_family, ai->ai_socktype, ai->ai_protocol);
		if(sock == HTTPCLIENT_INVALID_SOCKET)
			continue;

		/* Connect with a timeout: a blocking connect can hang for minutes
		   when a firewall drops the packets. */
#ifdef _WIN32
		u_long nonblocking = 1;
		ioctlsocket(sock, FIONBIO, &nonblocking);
#else
		int flags = fcntl(sock, F_GETFL, 0);
		fcntl(sock, F_SETFL, flags | O_NONBLOCK);
#endif

		int connected = connect(sock, ai->ai_addr, (int) ai->ai_addrlen);
		if(connected != 0) {
			int so_error = 0;
#ifdef _WIN32
			if(httpclient_socket_errno() != WSAEWOULDBLOCK && httpclient_socket_errno() != WSAEINPROGRESS)
#else
			if(errno != EINPROGRESS && errno != EWOULDBLOCK && errno != EAGAIN)
#endif
			{
				httpclient_close_socket(sock);
				sock = HTTPCLIENT_INVALID_SOCKET;
				continue;
			}

			time_t deadline = time(NULL) + timeout_ms / 1000;
			int connected = 0;
			int cancelled = 0;
			while(1) {
				fd_set write_set;
				FD_ZERO(&write_set);
				FD_SET(sock, &write_set);
				struct timeval timeout;
				timeout.tv_sec = HTTPCLIENT_ABORT_SLICE_MS / 1000;
				timeout.tv_usec = (HTTPCLIENT_ABORT_SLICE_MS % 1000) * 1000;

#ifdef _WIN32
				int ready = select(0, NULL, &write_set, NULL, &timeout);
#else
				int ready = select(sock + 1, NULL, &write_set, NULL, &timeout);
#endif
				if(ready == 1) {
					connected = 1;
					break;
				}
				if(opts && opts->should_abort && opts->should_abort(opts->abort_user)) {
					httpclient_set_error(err, err_size, "the transfer was cancelled");
					cancelled = 1;
					break;
				}
				if(time(NULL) >= deadline)
					break;
			}
			if(cancelled) {
				httpclient_close_socket(sock);
				sock = HTTPCLIENT_INVALID_SOCKET;
				break;
			}
			if(!connected) {
				httpclient_close_socket(sock);
				sock = HTTPCLIENT_INVALID_SOCKET;
				continue;
			}

			socklen_t len = sizeof(so_error);
			if(getsockopt(sock, SOL_SOCKET, SO_ERROR, (char*) &so_error, &len) != 0 || so_error != 0) {
				httpclient_close_socket(sock);
				sock = HTTPCLIENT_INVALID_SOCKET;
				continue;
			}
		}

		/* Back to blocking mode, but with a receive/send timeout so a
		   stalled server cannot freeze the worker thread forever. The
		   timeout of the socket is the one of reading and writing;
		   the timeout of connecting is only for the connect itself. */
#ifdef _WIN32
		u_long blocking = 0;
		ioctlsocket(sock, FIONBIO, &blocking);
		DWORD tv = (DWORD) io_timeout_ms;
		setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, (const char*) &tv, sizeof(tv));
		setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, (const char*) &tv, sizeof(tv));
#else
		flags = fcntl(sock, F_GETFL, 0);
		fcntl(sock, F_SETFL, flags & ~O_NONBLOCK);
		struct timeval tv;
		tv.tv_sec = io_timeout_ms / 1000;
		tv.tv_usec = (io_timeout_ms % 1000) * 1000;
		setsockopt(sock, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));
		setsockopt(sock, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof(tv));
#endif

		int one = 1;
		setsockopt(sock, IPPROTO_TCP, TCP_NODELAY, (const char*) &one, sizeof(one));
		break;
	}

	freeaddrinfo(results);
	if(sock == HTTPCLIENT_INVALID_SOCKET && err && !err[0])
		httpclient_set_error(err, err_size, "cannot connect to %s:%s", host, port);
	return sock;
}

/* ── TLS ───────────────────────────────────────────────────────────────── */

typedef struct {
	mbedtls_ssl_context ssl;
	mbedtls_ssl_config conf;
	mbedtls_x509_crt cacert;
	mbedtls_ctr_drbg_context ctr_drbg;
	mbedtls_entropy_context entropy;
	httpclient_socket fd;
	int active;
} httpclient_tls;

static int httpclient_tls_send(void* ctx, const unsigned char* buf, size_t len);
static int httpclient_tls_recv(void* ctx, unsigned char* buf, size_t len);

static void httpclient_tls_error(char* err, size_t err_size, const char* what, int ret) {
	char text[192];
	mbedtls_strerror(ret, text, sizeof(text));
	httpclient_set_error(err, err_size, "%s failed: %s", what, text);
}

/* How many roots the trust store holds. The chain is a linked list of
   parsed certificates; an entry that never filled in has no version. */
static int httpclient_ca_count(const mbedtls_x509_crt* cacert) {
	int count = 0;
	for(const mbedtls_x509_crt* crt = cacert; crt; crt = crt->next)
		if(crt->version != 0)
			count++;
	return count;
}

static int httpclient_load_ca(mbedtls_x509_crt* cacert, char* err, size_t err_size) {
	int ret = mbedtls_x509_crt_parse(cacert, (const unsigned char*) httpclient_builtin_ca_pem, strlen(httpclient_builtin_ca_pem) + 1);
	if(ret < 0) {
		/* The built in bundle did not parse at all. The system store may
		   still hold roots, so this is a warning for now and not the end
		   of the road. */
		log_warn("The built in certificate authorities could not be parsed: %d", ret);
	} else if(ret > 0) {
		/* Some blocks did not parse. The trust store is thinner than it
		   looks, so say so instead of shipping a broken bundle quietly. */
		log_warn("%d built in certificate authorities could not be parsed", ret);
	}

	/* The system trust store is optional: on top of the embedded roots it
	   keeps the updater working when GitHub switches to another authority.
	   A missing or unreadable store is not an error. */
#ifndef _WIN32
	static const char* bundle_paths[] = {
		"/etc/ssl/certs/ca-certificates.crt",
		"/etc/ssl/cert.pem",
		"/etc/pki/tls/certs/ca-bundle.crt",
		"/etc/ssl/ca-bundle.pem",
	};
	for(size_t i = 0; i < sizeof(bundle_paths) / sizeof(bundle_paths[0]); i++) {
		int file_ret = mbedtls_x509_crt_parse_file(cacert, bundle_paths[i]);
		if(file_ret >= 0)
			break;
	}
#ifdef __ANDROID__
	/* Android keeps its trust store as a directory of hashed PEM files. */
	mbedtls_x509_crt_parse_path(cacert, "/system/etc/security/cacerts");
#endif
#endif
	/* Without a single root no TLS connection can be verified, so the
	   handshake would fail on every host. Say so plainly instead of
	   letting it fail later with an opaque error. */
	if(httpclient_ca_count(cacert) <= 0) {
		httpclient_set_error(err, err_size, "no certificate authorities could be loaded");
		return -1;
	}
	return 0;
}

static void httpclient_tls_stop(httpclient_tls* tls);

static int httpclient_tls_start(httpclient_tls* tls, httpclient_socket fd, const char* host, int timeout_ms, const httpclient_options* opts, char* err, size_t err_size) {
	memset(tls, 0, sizeof(*tls));
	tls->fd = fd;

	mbedtls_ssl_init(&tls->ssl);
	mbedtls_ssl_config_init(&tls->conf);
	mbedtls_x509_crt_init(&tls->cacert);
	mbedtls_ctr_drbg_init(&tls->ctr_drbg);
	mbedtls_entropy_init(&tls->entropy);

	int ret = httpclient_load_ca(&tls->cacert, err, err_size);
	if(ret != 0)
		goto fail;

	ret = mbedtls_ctr_drbg_seed(&tls->ctr_drbg, mbedtls_entropy_func, &tls->entropy, (const unsigned char*) "kyrospades", 12);
	if(ret != 0) {
		httpclient_tls_error(err, err_size, "seeding the random generator", ret);
		goto fail;
	}

	ret = mbedtls_ssl_config_defaults(&tls->conf, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT);
	if(ret != 0) {
		httpclient_tls_error(err, err_size, "configuring TLS", ret);
		goto fail;
	}

	mbedtls_ssl_conf_ca_chain(&tls->conf, &tls->cacert, NULL);
	mbedtls_ssl_conf_authmode(&tls->conf, MBEDTLS_SSL_VERIFY_REQUIRED);
	mbedtls_ssl_conf_rng(&tls->conf, mbedtls_ctr_drbg_random, &tls->ctr_drbg);
	/* Short read slices from the start, so a cancelled transfer is noticed
	   during the handshake instead of sitting in one 30 s recv. The overall
	   timeout is still enforced by handshake_deadline below. */
	mbedtls_ssl_conf_read_timeout(&tls->conf, HTTPCLIENT_ABORT_SLICE_MS);

	ret = mbedtls_ssl_setup(&tls->ssl, &tls->conf);
	if(ret != 0) {
		httpclient_tls_error(err, err_size, "setting up TLS", ret);
		goto fail;
	}

	/* Enables SNI and verifies that the certificate matches the host. */
	ret = mbedtls_ssl_set_hostname(&tls->ssl, host);
	if(ret != 0) {
		httpclient_tls_error(err, err_size, "setting the TLS host name", ret);
		goto fail;
	}

	mbedtls_ssl_set_bio(&tls->ssl, &tls->fd, httpclient_tls_send, httpclient_tls_recv, NULL);

	time_t handshake_deadline = time(NULL) + timeout_ms / 1000;
	while(1) {
		if(opts && opts->should_abort && opts->should_abort(opts->abort_user)) {
			httpclient_set_error(err, err_size, "the transfer was cancelled");
			goto fail;
		}
		ret = mbedtls_ssl_handshake(&tls->ssl);
		if(ret == 0)
			break;
		if(ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
			if(time(NULL) >= handshake_deadline) {
				httpclient_set_error(err, err_size, "the TLS handshake timed out");
				goto fail;
			}
			continue;
		}
		httpclient_tls_error(err, err_size, "the TLS handshake", ret);
		goto fail;
	}

	/* The handshake is done. From here on the read timeout is a short
	   slice, so that a transfer that is not wanted any more is given up
	   quickly: the read is tried again when nothing came in. The
	   context keeps a pointer to the configuration, so the change
	   takes effect here. */
	mbedtls_ssl_conf_read_timeout(&tls->conf, HTTPCLIENT_ABORT_SLICE_MS);

	tls->active = 1;
	return 0;

fail:
	/* Every *_init above has been called, so the teardown is safe even
	   when the structure is only partly built up. Without this the caller's
	   cleanup (which is gated on tls->active) never runs. */
	httpclient_tls_stop(tls);
	return ret;
}

static void httpclient_tls_stop(httpclient_tls* tls) {
	if(!tls)
		return;
	if(tls->active) {
		mbedtls_ssl_close_notify(&tls->ssl);
		tls->active = 0;
	}
	mbedtls_ssl_free(&tls->ssl);
	mbedtls_ssl_config_free(&tls->conf);
	mbedtls_x509_crt_free(&tls->cacert);
	mbedtls_ctr_drbg_free(&tls->ctr_drbg);
	mbedtls_entropy_free(&tls->entropy);
}

static int httpclient_tls_send(void* ctx, const unsigned char* buf, size_t len) {
	httpclient_socket fd = *(httpclient_socket*) ctx;
	int sent = 0;
	while(sent < (int) len) {
		int n = (int) send(fd, (const char*) buf + sent, (int) (len - sent), 0);
		if(n < 0) {
			int err = httpclient_socket_errno();
			if(err == HTTPCLIENT_EINTR)
				continue;
			if(err == HTTPCLIENT_EWOULDBLOCK)
				return MBEDTLS_ERR_SSL_WANT_WRITE;
			return MBEDTLS_ERR_NET_SEND_FAILED;
		}
		sent += n;
	}
	return sent;
}

static int httpclient_wait_readable(httpclient_socket fd, int slice_ms);

static int httpclient_tls_recv(void* ctx, unsigned char* buf, size_t len) {
	httpclient_socket fd = *(httpclient_socket*) ctx;
	int received = 0;
	while(received < (int) len) {
		if(httpclient_wait_readable(fd, HTTPCLIENT_ABORT_SLICE_MS) == 0) {
			/* Never discard bytes already read into buf: returning WANT_READ
			   after a partial read would corrupt the TLS record stream. */
			if(received > 0)
				return received;
			return MBEDTLS_ERR_SSL_WANT_READ;
		}
		int n = (int) recv(fd, (char*) buf + received, (int) (len - received), 0);
		if(n < 0) {
			int err = httpclient_socket_errno();
			if(err == HTTPCLIENT_EINTR)
				continue;
			if(err == HTTPCLIENT_EWOULDBLOCK)
				return received > 0 ? received : MBEDTLS_ERR_SSL_WANT_READ;
			return received > 0 ? received : MBEDTLS_ERR_NET_RECV_FAILED;
		}
		if(n == 0)
			return received > 0 ? received : 0;
		received += n;
	}
	return received;
}

/* ── Connection abstraction ────────────────────────────────────────────── */

typedef struct {
	httpclient_socket fd;
	httpclient_tls* tls;
	unsigned char buffer[HTTPCLIENT_BUFFER_SIZE];
	size_t buffer_size;
	size_t buffer_position;
	/* Whether the caller wants the transfer to stop. */
	int (*should_abort)(void* user);
	void* abort_user;
	/* When the transfer gives up because nothing has come in for the
	   whole read timeout. It is an idle deadline: it is pushed forward
	   every time a piece of the answer arrives, so a transfer that
	   keeps making its slow way is not cut off, while one that has
	   nothing more to say ends. */
	int timeout_ms;
	time_t deadline;
} httpclient_conn;

/* The value a read returns when the caller gave the transfer up. */
#define HTTPCLIENT_READ_ABORTED (-2)

static void httpclient_conn_init(httpclient_conn* conn, httpclient_socket fd, httpclient_tls* tls, const httpclient_options* opts) {
	conn->fd = fd;
	conn->tls = tls;
	conn->buffer_size = 0;
	conn->buffer_position = 0;
	conn->should_abort = NULL;
	conn->abort_user = NULL;
	conn->timeout_ms = HTTPCLIENT_DEFAULT_IO_TIMEOUT_MS;
	if(opts) {
		conn->should_abort = opts->should_abort;
		conn->abort_user = opts->abort_user;
		if(opts->io_timeout_ms > 0)
			conn->timeout_ms = opts->io_timeout_ms;
	}
	/* The transfer gives up when nothing has come in for the whole
	   read timeout, so a server that says nothing cannot hold the
	   worker forever. The deadline is a wall clock time because the
	   wait is done in slices, and a slice may be interrupted. */
	conn->deadline = time(NULL) + conn->timeout_ms / 1000;
}

/* Whether the read timeout of the connection has run out. */
static int httpclient_conn_timed_out(const httpclient_conn* conn) {
	return time(NULL) >= conn->deadline;
}

/* Whether the caller wants the transfer to stop. */
static int httpclient_conn_aborted(const httpclient_conn* conn) {
	if(!conn->should_abort)
		return 0;
	return conn->should_abort(conn->abort_user);
}

/* Waits for the socket to become readable, but not for longer than the
   slice. The waiting is done in slices so that a transfer that is not
   wanted any more is given up quickly, even when the server says
   nothing at all. */
static int httpclient_wait_readable(httpclient_socket fd, int slice_ms) {
	fd_set read_set;
	FD_ZERO(&read_set);
	FD_SET(fd, &read_set);
	struct timeval timeout;
	timeout.tv_sec = slice_ms / 1000;
	timeout.tv_usec = (slice_ms % 1000) * 1000;
#ifdef _WIN32
	int ready = select(0, &read_set, NULL, NULL, &timeout);
#else
	int ready = select((int) fd + 1, &read_set, NULL, NULL, &timeout);
#endif
	return ready > 0 ? 1 : 0;
}

/* Reads up to `len` bytes. Returns the number of bytes read, 0 at the end of
   the stream and a negative value on an error. */
static int httpclient_conn_read(httpclient_conn* conn, unsigned char* buf, size_t len) {
	if(len == 0)
		return 0;

	if(conn->buffer_position < conn->buffer_size) {
		size_t available = conn->buffer_size - conn->buffer_position;
		size_t take = available < len ? available : len;
		memcpy(buf, conn->buffer + conn->buffer_position, take);
		conn->buffer_position += take;
		return (int) take;
	}

	if(httpclient_conn_aborted(conn))
		return HTTPCLIENT_READ_ABORTED;

	if(conn->tls) {
		while(1) {
			int ret = mbedtls_ssl_read(&conn->tls->ssl, buf, len);
			if(ret == MBEDTLS_ERR_SSL_CONN_EOF)
				return 0;
			if(ret == MBEDTLS_ERR_SSL_TIMEOUT || ret == MBEDTLS_ERR_SSL_WANT_READ || ret == MBEDTLS_ERR_SSL_WANT_WRITE) {
				/* Nothing came in yet. The transfer is given up
				   when it is not wanted any more, and it gives up
				   when the read timeout has run out -- the read is
				   tried again only in between. */
				if(httpclient_conn_aborted(conn))
					return HTTPCLIENT_READ_ABORTED;
				if(httpclient_conn_timed_out(conn))
					return -1;
				continue;
			}
			if(ret < 0)
				return -1;
			conn->deadline = time(NULL) + conn->timeout_ms / 1000;
			return ret;
		}
	}

	int received = 0;
	while(received < (int) len) {
		if(httpclient_wait_readable(conn->fd, HTTPCLIENT_ABORT_SLICE_MS) == 0) {
			if(httpclient_conn_aborted(conn))
				return HTTPCLIENT_READ_ABORTED;
			/* Nothing came in within the slice. The transfer goes
			   on until the read timeout of the connection has run
			   out, so a server that says nothing cannot hold the
			   worker forever. */
			if(httpclient_conn_timed_out(conn))
				return -1;
			continue;
		}
		int n = (int) recv(conn->fd, (char*) buf + received, (int) (len - received), 0);
		if(n < 0) {
			int err = httpclient_socket_errno();
			if(err == HTTPCLIENT_EINTR)
				continue;
			return -1;
		}
		if(n == 0)
			break;
		received += n;
		conn->deadline = time(NULL) + conn->timeout_ms / 1000;
	}
	return received;
}

/* Reads one more block into the internal buffer, so that reading a header
   line does not cost one system call per character. Only one block is read
   at a time: waiting for the buffer to fill completely would stall on a
   server that keeps the connection open after sending its headers. */
static int httpclient_conn_fill(httpclient_conn* conn) {
	if(conn->buffer_position < conn->buffer_size)
		return (int) (conn->buffer_size - conn->buffer_position);

	conn->buffer_position = 0;
	conn->buffer_size = 0;

	int n = httpclient_conn_read(conn, conn->buffer, sizeof(conn->buffer));
	if(n == HTTPCLIENT_READ_ABORTED)
		return HTTPCLIENT_READ_ABORTED;
	if(n <= 0)
		return 0;

	conn->buffer_size = (size_t) n;
	return (int) n;
}

static int httpclient_conn_write(httpclient_conn* conn, const unsigned char* buf, size_t len) {
	size_t written = 0;
	while(written < len) {
		int n;
		if(conn->tls) {
			n = mbedtls_ssl_write(&conn->tls->ssl, buf + written, len - written);
			if(n == MBEDTLS_ERR_SSL_WANT_READ || n == MBEDTLS_ERR_SSL_WANT_WRITE)
				continue;
			if(n < 0)
				return -1;
		} else {
			n = (int) send(conn->fd, (const char*) buf + written, (int) (len - written), 0);
			if(n < 0) {
				int err = httpclient_socket_errno();
				if(err == HTTPCLIENT_EINTR)
					continue;
				return -1;
			}
		}
		written += (size_t) n;
	}
	return (int) written;
}

/* ── Body sink ─────────────────────────────────────────────────────────── */

typedef struct {
	FILE* file;
	unsigned char* memory;
	size_t memory_size;
	size_t memory_capacity;
	mbedtls_sha256_context sha;
	int sha_active;
	size_t total;
	size_t expected;
	const httpclient_options* opts;
} httpclient_sink;

static int httpclient_sink_write(httpclient_sink* sink, const unsigned char* data, size_t len) {
	if(len == 0)
		return 0;

	if(sink->sha_active)
		mbedtls_sha256_update(&sink->sha, data, len);

	if(sink->file) {
		if(fwrite(data, 1, len, sink->file) != len)
			return -1;
	} else {
		size_t needed = sink->memory_size + len + 1;
		if(needed < sink->memory_size) {
			/* The size wrapped around. */
			return -1;
		}
		if(needed > sink->memory_capacity) {
			size_t capacity = sink->memory_capacity ? sink->memory_capacity : 4096;
			while(capacity < needed) {
				if(capacity > (size_t) -1 / 2)
					return -1;
				capacity *= 2;
			}
			unsigned char* grown = (unsigned char*) realloc(sink->memory, capacity);
			if(!grown)
				return -1;
			sink->memory = grown;
			sink->memory_capacity = capacity;
		}
		memcpy(sink->memory + sink->memory_size, data, len);
		sink->memory_size += len;
	}

	sink->total += len;
	if(sink->opts && sink->opts->progress)
		sink->opts->progress(sink->opts->progress_user, sink->total, sink->expected);
	return 0;
}

/* Whether the caller wants the transfer to stop. */
static int httpclient_should_abort(const httpclient_sink* sink) {
	if(!sink || !sink->opts || !sink->opts->should_abort)
		return 0;
	return sink->opts->should_abort(sink->opts->abort_user);
}

/* ── HTTP plumbing ─────────────────────────────────────────────────────── */

static int httpclient_str_ieq(const char* a, const char* b) {
	while(*a && *b) {
		char ca = *a;
		char cb = *b;
		if(ca >= 'A' && ca <= 'Z')
			ca = (char) (ca - 'A' + 'a');
		if(cb >= 'A' && cb <= 'Z')
			cb = (char) (cb - 'A' + 'a');
		if(ca != cb)
			return 0;
		a++;
		b++;
	}
	return *a == 0 && *b == 0;
}

/* Reads a single line (without the line ending) into a growable buffer. */
static int httpclient_read_line(httpclient_conn* conn, char** buffer, size_t* length, size_t* capacity, char* err, size_t err_size) {
	if(!*buffer) {
		*capacity = 256;
		*buffer = (char*) malloc(*capacity);
		if(!*buffer) {
			httpclient_set_error(err, err_size, "out of memory");
			return -1;
		}
	}
	*length = 0;

	while(1) {
		/* Take whatever is already buffered. */
		if(conn->buffer_position < conn->buffer_size) {
			unsigned char* start = conn->buffer + conn->buffer_position;
			size_t available = conn->buffer_size - conn->buffer_position;
			unsigned char* newline = (unsigned char*) memchr(start, '\n', available);
			size_t take = newline ? (size_t) (newline - start) + 1 : available;

			/* A header line without a terminator would otherwise grow this
			   buffer without limit; the body path is capped below too. */
			if(*length + take + 1 > HTTPCLIENT_MAX_HEADER_SIZE) {
				httpclient_set_error(err, err_size, "the response header is too large");
				return -1;
			}
			if(*length + take + 1 >= *capacity) {
				size_t grown_capacity = *capacity;
				while(grown_capacity < *length + take + 1)
					grown_capacity *= 2;
				char* grown = (char*) realloc(*buffer, grown_capacity);
				if(!grown) {
					httpclient_set_error(err, err_size, "out of memory");
					return -1;
				}
				*buffer = grown;
				*capacity = grown_capacity;
			}

			memcpy(*buffer + *length, start, take);
			*length += take;
			conn->buffer_position += take;

			if(newline) {
				/* Strip the line ending. */
				size_t end = *length;
				while(end > 0 && ((*buffer)[end - 1] == '\n' || (*buffer)[end - 1] == '\r'))
					end--;
				(*buffer)[end] = 0;
				*length = end;
				return 0;
			}
		}

		int filled = httpclient_conn_fill(conn);
		if(filled == HTTPCLIENT_READ_ABORTED) {
			httpclient_set_error(err, err_size, "the transfer was cancelled");
			return -1;
		}
		if(filled <= 0) {
			httpclient_set_error(err, err_size, "the connection closed in the middle of the response");
			return -1;
		}
	}
}

typedef struct {
	int status_code;
	char content_type[128];
	long long content_length;
	int chunked;
	/* Whether a Content-Length header was seen, and whether it was
	   malformed. A body whose length is not stated exactly cannot be
	   read with certainty. */
	int have_content_length;
	int bad_content_length;
	/* Whether a Transfer-Encoding header was seen. */
	int have_transfer_encoding;
	char* location;
} httpclient_headers;

static void httpclient_headers_free(httpclient_headers* headers) {
	free(headers->location);
	headers->location = NULL;
}

/* Reads the status line and the headers. */
static int httpclient_read_headers(httpclient_conn* conn, httpclient_headers* headers, char* err, size_t err_size) {
	memset(headers, 0, sizeof(*headers));
	headers->content_length = -1;

	char* line = NULL;
	size_t line_length = 0;
	size_t line_capacity = 0;
	size_t total_header_bytes = 0;

	if(httpclient_read_line(conn, &line, &line_length, &line_capacity, err, err_size) != 0) {
		/* The buffer grows with every line; a failed read must release it
		   like the success paths below do. */
		free(line);
		return -1;
	}

	/* "HTTP/1.1 200 OK" */
	const char* space = strchr(line, ' ');
	if(!space) {
		httpclient_set_error(err, err_size, "malformed status line: %s", line);
		free(line);
		return -1;
	}
	headers->status_code = atoi(space + 1);
	free(line);
	line = NULL;

	while(1) {
		if(httpclient_read_line(conn, &line, &line_length, &line_capacity, err, err_size) != 0) {
			/* The buffer grows with every line; a failed read must release it
			   like the success paths below do. */
			free(line);
			return -1;
		}
		total_header_bytes += line_length + 1;
		if(total_header_bytes > 256 * 1024) {
			httpclient_set_error(err, err_size, "the response headers are too large");
			free(line);
			return -1;
		}
		if(line_length == 0) {
			free(line);
			break;
		}

		char* colon = strchr(line, ':');
		if(!colon) {
			free(line);
			continue;
		}
		*colon = 0;
		const char* value = colon + 1;
		while(*value == ' ' || *value == '\t')
			value++;

		if(httpclient_str_ieq(line, "Content-Type")) {
			snprintf(headers->content_type, sizeof(headers->content_type), "%s", value);
		} else if(httpclient_str_ieq(line, "Content-Length")) {
			/* The length has to be a number and nothing else.
			   atoll() would accept "5abc" as 5 and quietly cut
			   the body short, and it would accept "abc" as 0 and
			   report an empty body as a complete one. */
			if(headers->have_content_length) {
				/* Two different lengths: the body cannot be
				   read with certainty. */
				headers->bad_content_length = 1;
			} else {
				char* end = NULL;
				errno = 0;
				long long length = strtoll(value, &end, 10);
				while(end && (*end == ' ' || *end == '\t'))
					end++;
				/* The whole value has to be the number, and nothing
				   else may follow it. */
				if(errno != 0 || !end || end == value || *end != 0 || length < 0) {
					headers->bad_content_length = 1;
				} else {
					headers->content_length = length;
					headers->have_content_length = 1;
				}
			}
		} else if(httpclient_str_ieq(line, "Transfer-Encoding")) {
			headers->have_transfer_encoding = 1;
			if(strstr(value, "chunked"))
				headers->chunked = 1;
		} else if(httpclient_str_ieq(line, "Location")) {
			free(headers->location);
			headers->location = (char*) malloc(strlen(value) + 1);
			if(headers->location)
				strcpy(headers->location, value);
		}
		free(line);
		line = NULL;
	}

	/* A body that is framed twice is framed ambiguously. */
	if(headers->bad_content_length || (headers->have_content_length && headers->have_transfer_encoding)) {
		httpclient_set_error(err, err_size, "the server sent an unusable Content-Length");
		return -1;
	}
	return 0;
}

static int httpclient_read_exact(httpclient_conn* conn, unsigned char* buf, size_t len, char* err, size_t err_size) {
	size_t total = 0;
	while(total < len) {
		int n = httpclient_conn_read(conn, buf + total, len - total);
		if(n == HTTPCLIENT_READ_ABORTED) {
			httpclient_set_error(err, err_size, "the transfer was cancelled");
			return -1;
		}
		if(n < 0) {
			httpclient_set_error(err, err_size, "the connection failed while reading the body");
			return -1;
		}
		if(n == 0) {
			httpclient_set_error(err, err_size, "the connection closed after %zu of %zu bytes", total, len);
			return -1;
		}
		total += (size_t) n;
	}
	return 0;
}

static int httpclient_read_chunked(httpclient_conn* conn, httpclient_sink* sink, char* err, size_t err_size) {
	char* line = NULL;
	size_t line_length = 0;
	size_t line_capacity = 0;

	while(1) {
		if(httpclient_should_abort(sink)) {
			httpclient_set_error(err, err_size, "the transfer was cancelled");
			return -1;
		}
		if(httpclient_read_line(conn, &line, &line_length, &line_capacity, err, err_size) != 0) {
			/* The buffer grows with every line; a failed read must release it
			   like the success paths below do. */
			free(line);
			return -1;
		}

		/* A chunk size may carry extensions after a semicolon. */
		char* end = NULL;
		unsigned long long size = strtoull(line, &end, 16);
		int malformed = (end == line);
		free(line);
		line = NULL;

		if(malformed) {
			httpclient_set_error(err, err_size, "malformed chunk size");
			return -1;
		}
		if(size == 0)
			break;

		if(sink->total + size > HTTPCLIENT_MAX_BODY_SIZE) {
			httpclient_set_error(err, err_size, "the response is larger than the supported maximum");
			return -1;
		}

		unsigned char* chunk = (unsigned char*) malloc((size_t) size);
		if(!chunk) {
			httpclient_set_error(err, err_size, "out of memory");
			return -1;
		}
		int ret = httpclient_read_exact(conn, chunk, (size_t) size, err, err_size);
		if(ret == 0)
			ret = httpclient_sink_write(sink, chunk, (size_t) size);
		free(chunk);
		if(ret != 0)
			return -1;

		/* Every chunk is followed by CRLF. */
		char terminator[2];
		if(httpclient_read_exact(conn, (unsigned char*) terminator, 2, err, err_size) != 0)
			return -1;
	}

	/* The trailer section ends with an empty line. */
	while(1) {
		if(httpclient_read_line(conn, &line, &line_length, &line_capacity, err, err_size) != 0) {
			/* The buffer grows with every line; a failed read must release it
			   like the success paths below do. */
			free(line);
			return -1;
		}
		int empty = line_length == 0;
		free(line);
		line = NULL;
		if(empty)
			break;
	}
	return 0;
}

static int httpclient_read_body(httpclient_conn* conn, httpclient_sink* sink, const httpclient_headers* headers, char* err, size_t err_size) {
	if(headers->chunked)
		return httpclient_read_chunked(conn, sink, err, err_size);

	if(headers->content_length >= 0) {
		size_t remaining = (size_t) headers->content_length;
		if(remaining > HTTPCLIENT_MAX_BODY_SIZE) {
			httpclient_set_error(err, err_size, "the response is larger than the supported maximum");
			return -1;
		}
		unsigned char buffer[HTTPCLIENT_READ_CHUNK];
		while(remaining > 0) {
			if(httpclient_should_abort(sink)) {
				httpclient_set_error(err, err_size, "the transfer was cancelled");
				return -1;
			}
			size_t want = remaining < sizeof(buffer) ? remaining : sizeof(buffer);
			if(httpclient_read_exact(conn, buffer, want, err, err_size) != 0)
				return -1;
			if(httpclient_sink_write(sink, buffer, want) != 0) {
				httpclient_set_error(err, err_size, "could not store the response body");
				return -1;
			}
			remaining -= want;
		}
		return 0;
	}

	/* No length announced: the body ends when the server closes the
	   connection. */
	unsigned char buffer[HTTPCLIENT_READ_CHUNK];
	while(1) {
		if(httpclient_should_abort(sink)) {
			httpclient_set_error(err, err_size, "the transfer was cancelled");
			return -1;
		}
		int n = httpclient_conn_read(conn, buffer, sizeof(buffer));
		if(n == HTTPCLIENT_READ_ABORTED) {
			httpclient_set_error(err, err_size, "the transfer was cancelled");
			return -1;
		}
		if(n < 0) {
			httpclient_set_error(err, err_size, "the connection failed while reading the body");
			return -1;
		}
		if(n == 0)
			break;
		if(sink->total + (size_t) n > HTTPCLIENT_MAX_BODY_SIZE) {
			httpclient_set_error(err, err_size, "the response is larger than the supported maximum");
			return -1;
		}
		if(httpclient_sink_write(sink, buffer, (size_t) n) != 0) {
			httpclient_set_error(err, err_size, "could not store the response body");
			return -1;
		}
	}
	return 0;
}

/* ── The request loop ──────────────────────────────────────────────────── */

static int httpclient_is_redirect(int status_code) {
	return status_code == 301 || status_code == 302 || status_code == 303 || status_code == 307 || status_code == 308;
}

/* Performs one request, following redirects. `sink` receives the body of the
   final response. */
static int httpclient_run(const char* url, const httpclient_options* opts, httpclient_sink* sink, httpclient_headers* final_headers, char* final_url, size_t final_url_size, char* err, size_t err_size) {
	/* Work on a copy so the defaults can be filled in without changing the
	   caller's settings. */
	httpclient_options effective;
	if(opts) {
		effective = *opts;
	} else {
		httpclient_options_init(&effective);
	}
	if(!effective.user_agent || !*effective.user_agent)
		effective.user_agent = "KyroSpades";
	if(effective.max_redirects <= 0)
		effective.max_redirects = HTTPCLIENT_DEFAULT_MAX_REDIRECTS;
	if(effective.connect_timeout_ms <= 0)
		effective.connect_timeout_ms = HTTPCLIENT_DEFAULT_CONNECT_TIMEOUT_MS;
	if(effective.io_timeout_ms <= 0)
		effective.io_timeout_ms = HTTPCLIENT_DEFAULT_IO_TIMEOUT_MS;
	opts = &effective;

	char* current_url = (char*) malloc(strlen(url) + 1);
	if(!current_url) {
		httpclient_set_error(err, err_size, "out of memory");
		return -1;
	}
	strcpy(current_url, url);

	int result = -1;

	for(int redirect = 0; redirect <= opts->max_redirects; redirect++) {
		httpclient_url parsed;
		httpclient_headers headers;
		httpclient_tls tls;
		char* request = NULL;
		int request_length = 0;
		int use_tls = 0;
		/* Only a redirect is worth another request. Every other
		   failure is the end of the transfer: repeating it would
		   spend the rate limit of the API for nothing. */
		int followed_redirect = 0;
		httpclient_socket sock = HTTPCLIENT_INVALID_SOCKET;

		memset(&headers, 0, sizeof(headers));
		memset(&tls, 0, sizeof(tls));

		if(httpclient_parse_url(current_url, &parsed, err, err_size) != 0)
			break;

		if(httpclient_net_start(err, err_size) != 0) {
			httpclient_url_free(&parsed);
			break;
		}

		sock = httpclient_connect(parsed.host, parsed.port, opts->connect_timeout_ms, opts->io_timeout_ms, opts, err, err_size);
		if(sock == HTTPCLIENT_INVALID_SOCKET) {
			httpclient_net_stop();
			httpclient_url_free(&parsed);
			break;
		}

		use_tls = strcmp(parsed.scheme, "https") == 0;
		if(use_tls && httpclient_tls_start(&tls, sock, parsed.host, opts->io_timeout_ms, opts, err, err_size) != 0) {
			httpclient_close_socket(sock);
			httpclient_net_stop();
			httpclient_url_free(&parsed);
			break;
		}

		httpclient_conn conn;
		httpclient_conn_init(&conn, sock, use_tls ? &tls : NULL, opts);

		/* The request. HTTP/1.1 with "Connection: close" keeps the framing
		   simple, but Content-Length and chunked are still handled because
		   a server may ignore it. The redirect target of GitHub carries a
		   signed query string that is nearly a kilobyte long, so the
		   request line cannot use a fixed size buffer. */
		int default_port = strcmp(parsed.port, strcmp(parsed.scheme, "https") == 0 ? "443" : "80") == 0;
		const char* user_agent = opts->user_agent;
		size_t request_size = strlen(parsed.path) + strlen(parsed.host) + strlen(parsed.port) + strlen(user_agent) + 128;
		request = (char*) malloc(request_size);
		if(!request) {
			httpclient_set_error(err, err_size, "out of memory");
			goto done;
		}
		request_length = snprintf(request, request_size,
			"GET %s HTTP/1.1\r\n"
			"Host: %s%s%s\r\n"
			"User-Agent: %s\r\n"
			"Accept: */*\r\n"
			"Connection: close\r\n"
			"\r\n",
			parsed.path,
			parsed.host,
			default_port ? "" : ":",
			default_port ? "" : parsed.port,
			user_agent);
		if(request_length < 0 || (size_t) request_length >= request_size) {
			httpclient_set_error(err, err_size, "the request is too long");
			goto done;
		}

		if(httpclient_conn_write(&conn, (const unsigned char*) request, (size_t) request_length) != request_length) {
			httpclient_set_error(err, err_size, "could not send the request");
			goto done;
		}

		if(httpclient_read_headers(&conn, &headers, err, err_size) != 0)
			goto done;

		if(httpclient_is_redirect(headers.status_code) && headers.location && redirect < opts->max_redirects) {
			char* next_url = httpclient_resolve_url(current_url, headers.location);
			httpclient_headers_free(&headers);
			if(!next_url) {
				httpclient_set_error(err, err_size, "could not resolve the redirect target");
				goto done;
			}

			/* A redirect that drops the encryption would let anyone
			   on the way change the answer. */
			if(!httpclient_redirect_is_allowed(current_url, next_url)) {
				free(next_url);
				httpclient_set_error(err, err_size, "refused a redirect from https to http");
				goto done;
			}

			free(current_url);
			current_url = next_url;
			followed_redirect = 1;
			goto done;
		}

		if(headers.status_code < 200 || headers.status_code >= 300) {
			httpclient_set_error(err, err_size, "the server answered with HTTP %d", headers.status_code);
			goto done;
		}

		if(final_headers) {
			final_headers->status_code = headers.status_code;
			snprintf(final_headers->content_type, sizeof(final_headers->content_type), "%s", headers.content_type);
			final_headers->content_length = headers.content_length;
		}
		if(final_url && final_url_size)
			snprintf(final_url, final_url_size, "%s", current_url);

		sink->expected = headers.content_length > 0 ? (size_t) headers.content_length : 0;
		if(httpclient_read_body(&conn, sink, &headers, err, err_size) != 0)
			goto done;

		result = 0;

done:
		free(request);
		httpclient_headers_free(&headers);
		if(use_tls)
			httpclient_tls_stop(&tls);
		httpclient_close_socket(sock);
		httpclient_net_stop();
		httpclient_url_free(&parsed);
		if(result == 0 || !followed_redirect)
			break;
	}

	free(current_url);
	return result;
}

static void httpclient_sink_init(httpclient_sink* sink, const httpclient_options* opts) {
	memset(sink, 0, sizeof(*sink));
	sink->opts = opts;
}

static void httpclient_sink_start_sha(httpclient_sink* sink) {
	mbedtls_sha256_init(&sink->sha);
	mbedtls_sha256_starts(&sink->sha, 0);
	sink->sha_active = 1;
}

static void httpclient_sink_finish_sha(httpclient_sink* sink, char* out) {
	if(!sink->sha_active)
		return;
	unsigned char digest[32];
	mbedtls_sha256_finish(&sink->sha, digest);
	mbedtls_sha256_free(&sink->sha);
	sink->sha_active = 0;
	for(int i = 0; i < 32; i++)
		snprintf(out + i * 2, 3, "%02x", digest[i]);
}

int httpclient_get(const char* url, const httpclient_options* opts, httpclient_response* res, char* err, size_t err_size) {
	if(!url || !res) {
		httpclient_set_error(err, err_size, "invalid arguments");
		return -1;
	}
	httpclient_response_init(res);

	httpclient_sink sink;
	httpclient_sink_init(&sink, opts);
	if(opts && opts->want_sha256)
		httpclient_sink_start_sha(&sink);

	httpclient_headers headers;
	int ret = httpclient_run(url, opts, &sink, &headers, res->final_url, sizeof(res->final_url), err, err_size);
	if(ret != 0) {
		free(sink.memory);
		/* A partial body has no meaningful digest; the response keeps the
		   documented "empty unless the transfer succeeded" shape. */
		res->sha256[0] = 0;
		return ret;
	}

	res->status_code = headers.status_code;
	snprintf(res->content_type, sizeof(res->content_type), "%s", headers.content_type);
	res->content_length = headers.content_length;
	res->body = sink.memory;
	res->body_size = sink.memory_size;
	if(!res->body) {
		/* An empty body still gets a valid, zero terminated buffer. */
		res->body = (unsigned char*) malloc(1);
		if(res->body)
			res->body[0] = 0;
	} else {
		res->body[res->body_size] = 0;
	}

	httpclient_sink_finish_sha(&sink, res->sha256);
	return 0;
}

int httpclient_download(const char* url, const char* dest_path, const httpclient_options* opts, httpclient_response* res, char* err, size_t err_size) {
	if(!url || !dest_path || !res) {
		httpclient_set_error(err, err_size, "invalid arguments");
		return -1;
	}
	httpclient_response_init(res);

	/* The body is written to a temporary file and moved into place at the
	   end, so an interrupted download never leaves a truncated file that
	   looks complete. */
	size_t temp_length = strlen(dest_path) + 16;
	char* temp_path = (char*) malloc(temp_length);
	if(!temp_path) {
		httpclient_set_error(err, err_size, "out of memory");
		return -1;
	}
	snprintf(temp_path, temp_length, "%s.part", dest_path);

	FILE* file = fopen(temp_path, "wb");
	if(!file) {
		httpclient_set_error(err, err_size, "could not create '%s'", temp_path);
		free(temp_path);
		return -1;
	}

	httpclient_sink sink;
	httpclient_sink_init(&sink, opts);
	sink.file = file;
	if(opts && opts->want_sha256)
		httpclient_sink_start_sha(&sink);

	httpclient_headers headers;
	int ret = httpclient_run(url, opts, &sink, &headers, res->final_url, sizeof(res->final_url), err, err_size);

	if(ret == 0)
		httpclient_sink_finish_sha(&sink, res->sha256);
	else
		res->sha256[0] = 0;

	if(fclose(file) != 0 && ret == 0) {
		httpclient_set_error(err, err_size, "could not write '%s'", temp_path);
		ret = -1;
	}

	if(ret != 0) {
		remove(temp_path);
		free(temp_path);
		return ret;
	}

	/* Move the finished download into place. */
	remove(dest_path);
	if(rename(temp_path, dest_path) != 0) {
		httpclient_set_error(err, err_size, "could not move '%s' to '%s'", temp_path, dest_path);
		remove(temp_path);
		free(temp_path);
		return -1;
	}
	free(temp_path);

	res->status_code = headers.status_code;
	snprintf(res->content_type, sizeof(res->content_type), "%s", headers.content_type);
	res->content_length = headers.content_length;
	return 0;
}
