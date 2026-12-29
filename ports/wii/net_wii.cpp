// What the Wii has none of, standing in for src/platform/tls_http.cpp (HTTPS: skins, the session server), src/platform/dialog.cpp
// (system dialogs) and the few libc calls libogc declares but does not have. Plain sockets are libogc's (socket, connect, send, recv: the
// IOS network stack, started by net_init on the first lookup); HTTPS is mbedTLS over them (below), for the skins and the session server.
#include "falcon/platform/dialog.hpp"
#include "falcon/platform/tls_http.hpp"
#include "falcon/util/log.hpp"

#include <atomic>
#include <chrono>
#include <mutex>
#include <optional>
#include <mbedtls/error.h>
#include <mbedtls/net_sockets.h>
#include <mbedtls/ssl.h>

#include <arpa/inet.h>
#include <netdb.h>
#include <network.h>
#include <ogc/lwp_watchdog.h>
#include <fcntl.h>
#include <poll.h>
#include <sys/select.h>
#include <unistd.h>

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <cstring>
#include <cstdio>
#include <strings.h>
#include <string>
#include <vector>

namespace falcon::net {
int wiiRandom(void*, unsigned char* out, size_t n);  // (crypto_wii.cpp)
}

namespace falcon {

// ---- HTTPS: TLS 1.2 on mbedTLS over libogc's sockets ---------------------------------------------------------------------------------

namespace {
std::atomic<int> g_networkError{0};  // what net_init said last (0: it is up, or was not asked)

// The roots the hosts Falcon asks chain up to (the session server, the skins, the account services: all DigiCert Global Root G2 in
// 2026; Microsoft's 2017 root is where Azure hosts move). The rest are for the hosts of servers' resource packs (Let's Encrypt,
// Google, Cloudflare, Amazon, Sectigo, GlobalSign). ponytail: not a whole bundle; add one here if a host is refused.
const char kRoots[] =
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
    "-----END CERTIFICATE-----\n"
    "-----BEGIN CERTIFICATE-----\n"
    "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\n"
    "RA+GsCyRxj3qrg+E\n"
    "-----END CERTIFICATE-----\n"
    // Amazon Root CA 1
    "-----BEGIN CERTIFICATE-----\n"
    "MIIDQTCCAimgAwIBAgITBmyfz5m/jAo54vB4ikPmljZbyjANBgkqhkiG9w0BAQsF\n"
    "ADA5MQswCQYDVQQGEwJVUzEPMA0GA1UEChMGQW1hem9uMRkwFwYDVQQDExBBbWF6\n"
    "b24gUm9vdCBDQSAxMB4XDTE1MDUyNjAwMDAwMFoXDTM4MDExNzAwMDAwMFowOTEL\n"
    "MAkGA1UEBhMCVVMxDzANBgNVBAoTBkFtYXpvbjEZMBcGA1UEAxMQQW1hem9uIFJv\n"
    "b3QgQ0EgMTCCASIwDQYJKoZIhvcNAQEBBQADggEPADCCAQoCggEBALJ4gHHKeNXj\n"
    "ca9HgFB0fW7Y14h29Jlo91ghYPl0hAEvrAIthtOgQ3pOsqTQNroBvo3bSMgHFzZM\n"
    "9O6II8c+6zf1tRn4SWiw3te5djgdYZ6k/oI2peVKVuRF4fn9tBb6dNqcmzU5L/qw\n"
    "IFAGbHrQgLKm+a/sRxmPUDgH3KKHOVj4utWp+UhnMJbulHheb4mjUcAwhmahRWa6\n"
    "VOujw5H5SNz/0egwLX0tdHA114gk957EWW67c4cX8jJGKLhD+rcdqsq08p8kDi1L\n"
    "93FcXmn/6pUCyziKrlA4b9v7LWIbxcceVOF34GfID5yHI9Y/QCB/IIDEgEw+OyQm\n"
    "jgSubJrIqg0CAwEAAaNCMEAwDwYDVR0TAQH/BAUwAwEB/zAOBgNVHQ8BAf8EBAMC\n"
    "AYYwHQYDVR0OBBYEFIQYzIU07LwMlJQuCFmcx7IQTgoIMA0GCSqGSIb3DQEBCwUA\n"
    "A4IBAQCY8jdaQZChGsV2USggNiMOruYou6r4lK5IpDB/G/wkjUu0yKGX9rbxenDI\n"
    "U5PMCCjjmCXPI6T53iHTfIUJrU6adTrCC2qJeHZERxhlbI1Bjjt/msv0tadQ1wUs\n"
    "N+gDS63pYaACbvXy8MWy7Vu33PqUXHeeE6V/Uq2V8viTO96LXFvKWlJbYK8U90vv\n"
    "o/ufQJVtMVT8QtPHRh8jrdkPSHCa2XV4cdFyQzR1bldZwgJcJmApzyMZFo6IQ6XU\n"
    "5MsI+yMRQ+hDKXJioaldXgjUkK642M4UwtBV8ob2xJNDd2ZhwLnoQdeXeGADbkpy\n"
    "rqXRfboQnoZsG4q5WTP468SQvvG5\n"
    "-----END CERTIFICATE-----\n"
    // DigiCert Global Root CA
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
    // GlobalSign Root CA
    "-----BEGIN CERTIFICATE-----\n"
    "MIIDdTCCAl2gAwIBAgILBAAAAAABFUtaw5QwDQYJKoZIhvcNAQEFBQAwVzELMAkG\n"
    "A1UEBhMCQkUxGTAXBgNVBAoTEEdsb2JhbFNpZ24gbnYtc2ExEDAOBgNVBAsTB1Jv\n"
    "b3QgQ0ExGzAZBgNVBAMTEkdsb2JhbFNpZ24gUm9vdCBDQTAeFw05ODA5MDExMjAw\n"
    "MDBaFw0yODAxMjgxMjAwMDBaMFcxCzAJBgNVBAYTAkJFMRkwFwYDVQQKExBHbG9i\n"
    "YWxTaWduIG52LXNhMRAwDgYDVQQLEwdSb290IENBMRswGQYDVQQDExJHbG9iYWxT\n"
    "aWduIFJvb3QgQ0EwggEiMA0GCSqGSIb3DQEBAQUAA4IBDwAwggEKAoIBAQDaDuaZ\n"
    "jc6j40+Kfvvxi4Mla+pIH/EqsLmVEQS98GPR4mdmzxzdzxtIK+6NiY6arymAZavp\n"
    "xy0Sy6scTHAHoT0KMM0VjU/43dSMUBUc71DuxC73/OlS8pF94G3VNTCOXkNz8kHp\n"
    "1Wrjsok6Vjk4bwY8iGlbKk3Fp1S4bInMm/k8yuX9ifUSPJJ4ltbcdG6TRGHRjcdG\n"
    "snUOhugZitVtbNV4FpWi6cgKOOvyJBNPc1STE4U6G7weNLWLBYy5d4ux2x8gkasJ\n"
    "U26Qzns3dLlwR5EiUWMWea6xrkEmCMgZK9FGqkjWZCrXgzT/LCrBbBlDSgeF59N8\n"
    "9iFo7+ryUp9/k5DPAgMBAAGjQjBAMA4GA1UdDwEB/wQEAwIBBjAPBgNVHRMBAf8E\n"
    "BTADAQH/MB0GA1UdDgQWBBRge2YaRQ2XyolQL30EzTSo//z9SzANBgkqhkiG9w0B\n"
    "AQUFAAOCAQEA1nPnfE920I2/7LqivjTFKDK1fPxsnCwrvQmeU79rXqoRSLblCKOz\n"
    "yj1hTdNGCbM+w6DjY1Ub8rrvrTnhQ7k4o+YviiY776BQVvnGCv04zcQLcFGUl5gE\n"
    "38NflNUVyRRBnMRddWQVDf9VMOyGj/8N7yy5Y0b2qvzfvGn9LhJIZJrglfCm7ymP\n"
    "AbEVtQwdpf5pLGkkeB6zpxxxYu7KyJesF12KwvhHhm4qxFYxldBniYUr+WymXUad\n"
    "DKqC5JlR3XC321Y9YeRq4VzW9v493kHMB65jUr9TU/Qr6cf9tveCX4XSQRjbgbME\n"
    "HMUfpIBvFSDJ3gyICh3WZlXi/EjJKSZp4A==\n"
    "-----END CERTIFICATE-----\n"
    // GTS Root R1
    "-----BEGIN CERTIFICATE-----\n"
    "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\n"
    "bP6MvPJwNQzcmRk13NfIRmPVNnGuV/u3gm3c\n"
    "-----END CERTIFICATE-----\n"
    // GTS Root R4
    "-----BEGIN CERTIFICATE-----\n"
    "MIICCTCCAY6gAwIBAgINAgPlwGjvYxqccpBQUjAKBggqhkjOPQQDAzBHMQswCQYD\n"
    "VQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZpY2VzIExMQzEUMBIG\n"
    "A1UEAxMLR1RTIFJvb3QgUjQwHhcNMTYwNjIyMDAwMDAwWhcNMzYwNjIyMDAwMDAw\n"
    "WjBHMQswCQYDVQQGEwJVUzEiMCAGA1UEChMZR29vZ2xlIFRydXN0IFNlcnZpY2Vz\n"
    "IExMQzEUMBIGA1UEAxMLR1RTIFJvb3QgUjQwdjAQBgcqhkjOPQIBBgUrgQQAIgNi\n"
    "AATzdHOnaItgrkO4NcWBMHtLSZ37wWHO5t5GvWvVYRg1rkDdc/eJkTBa6zzuhXyi\n"
    "QHY7qca4R9gq55KRanPpsXI5nymfopjTX15YhmUPoYRlBtHci8nHc8iMai/lxKvR\n"
    "HYqjQjBAMA4GA1UdDwEB/wQEAwIBhjAPBgNVHRMBAf8EBTADAQH/MB0GA1UdDgQW\n"
    "BBSATNbrdP9JNqPV2Py1PsVq8JQdjDAKBggqhkjOPQQDAwNpADBmAjEA6ED/g94D\n"
    "9J+uHXqnLrmvT/aDHQ4thQEd0dlq7A/Cr8deVl5c1RxYIigL9zC2L7F8AjEA8GE8\n"
    "p/SgguMh1YQdc4acLa/KNJvxn7kjNuK8YAOdgLOaVsjh4rsUecrNIdSUtUlD\n"
    "-----END CERTIFICATE-----\n"
    // ISRG Root X1
    "-----BEGIN CERTIFICATE-----\n"
    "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\n"
    "-----END CERTIFICATE-----\n"
    // ISRG Root X2
    "-----BEGIN CERTIFICATE-----\n"
    "MIICGzCCAaGgAwIBAgIQQdKd0XLq7qeAwSxs6S+HUjAKBggqhkjOPQQDAzBPMQsw\n"
    "CQYDVQQGEwJVUzEpMCcGA1UEChMgSW50ZXJuZXQgU2VjdXJpdHkgUmVzZWFyY2gg\n"
    "R3JvdXAxFTATBgNVBAMTDElTUkcgUm9vdCBYMjAeFw0yMDA5MDQwMDAwMDBaFw00\n"
    "MDA5MTcxNjAwMDBaME8xCzAJBgNVBAYTAlVTMSkwJwYDVQQKEyBJbnRlcm5ldCBT\n"
    "ZWN1cml0eSBSZXNlYXJjaCBHcm91cDEVMBMGA1UEAxMMSVNSRyBSb290IFgyMHYw\n"
    "EAYHKoZIzj0CAQYFK4EEACIDYgAEzZvVn4CDCuwJSvMWSj5cz3es3mcFDR0HttwW\n"
    "+1qLFNvicWDEukWVEYmO6gbf9yoWHKS5xcUy4APgHoIYOIvXRdgKam7mAHf7AlF9\n"
    "ItgKbppbd9/w+kHsOdx1ymgHDB/qo0IwQDAOBgNVHQ8BAf8EBAMCAQYwDwYDVR0T\n"
    "AQH/BAUwAwEB/zAdBgNVHQ4EFgQUfEKWrt5LSDv6kviejM9ti6lyN5UwCgYIKoZI\n"
    "zj0EAwMDaAAwZQIwe3lORlCEwkSHRhtFcP9Ymd70/aTSVaYgLXTWNLxBo1BfASdW\n"
    "tL4ndQavEi51mI38AjEAi/V3bNTIZargCyzuFJ0nN6T5U6VR5CmD1/iQMVtCnwr1\n"
    "/q4AaOeMSQ+2b1tbFfLn\n"
    "-----END CERTIFICATE-----\n"
    // USERTrust ECC Certification Authority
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
    // USERTrust RSA Certification Authority
    "-----BEGIN CERTIFICATE-----\n"
    "MIIF3jCCA8agAwIBAgIQAf1tMPyjylGoG7xkDjUDLTANBgkqhkiG9w0BAQwFADCB\n"
    "iDELMAkGA1UEBhMCVVMxEzARBgNVBAgTCk5ldyBKZXJzZXkxFDASBgNVBAcTC0pl\n"
    "cnNleSBDaXR5MR4wHAYDVQQKExVUaGUgVVNFUlRSVVNUIE5ldHdvcmsxLjAsBgNV\n"
    "BAMTJVVTRVJUcnVzdCBSU0EgQ2VydGlmaWNhdGlvbiBBdXRob3JpdHkwHhcNMTAw\n"
    "MjAxMDAwMDAwWhcNMzgwMTE4MjM1OTU5WjCBiDELMAkGA1UEBhMCVVMxEzARBgNV\n"
    "BAgTCk5ldyBKZXJzZXkxFDASBgNVBAcTC0plcnNleSBDaXR5MR4wHAYDVQQKExVU\n"
    "aGUgVVNFUlRSVVNUIE5ldHdvcmsxLjAsBgNVBAMTJVVTRVJUcnVzdCBSU0EgQ2Vy\n"
    "dGlmaWNhdGlvbiBBdXRob3JpdHkwggIiMA0GCSqGSIb3DQEBAQUAA4ICDwAwggIK\n"
    "AoICAQCAEmUXNg7D2wiz0KxXDXbtzSfTTK1Qg2HiqiBNCS1kCdzOiZ/MPans9s/B\n"
    "3PHTsdZ7NygRK0faOca8Ohm0X6a9fZ2jY0K2dvKpOyuR+OJv0OwWIJAJPuLodMkY\n"
    "tJHUYmTbf6MG8YgYapAiPLz+E/CHFHv25B+O1ORRxhFnRghRy4YUVD+8M/5+bJz/\n"
    "Fp0YvVGONaanZshyZ9shZrHUm3gDwFA66Mzw3LyeTP6vBZY1H1dat//O+T23LLb2\n"
    "VN3I5xI6Ta5MirdcmrS3ID3KfyI0rn47aGYBROcBTkZTmzNg95S+UzeQc0PzMsNT\n"
    "79uq/nROacdrjGCT3sTHDN/hMq7MkztReJVni+49Vv4M0GkPGw/zJSZrM233bkf6\n"
    "c0Plfg6lZrEpfDKEY1WJxA3Bk1QwGROs0303p+tdOmw1XNtB1xLaqUkL39iAigmT\n"
    "Yo61Zs8liM2EuLE/pDkP2QKe6xJMlXzzawWpXhaDzLhn4ugTncxbgtNMs+1b/97l\n"
    "c6wjOy0AvzVVdAlJ2ElYGn+SNuZRkg7zJn0cTRe8yexDJtC/QV9AqURE9JnnV4ee\n"
    "UB9XVKg+/XRjL7FQZQnmWEIuQxpMtPAlR1n6BB6T1CZGSlCBst6+eLf8ZxXhyVeE\n"
    "Hg9j1uliutZfVS7qXMYoCAQlObgOK6nyTJccBz8NUvXt7y+CDwIDAQABo0IwQDAd\n"
    "BgNVHQ4EFgQUU3m/WqorSs9UgOHYm8Cd8rIDZsswDgYDVR0PAQH/BAQDAgEGMA8G\n"
    "A1UdEwEB/wQFMAMBAf8wDQYJKoZIhvcNAQEMBQADggIBAFzUfA3P9wF9QZllDHPF\n"
    "Up/L+M+ZBn8b2kMVn54CVVeWFPFSPCeHlCjtHzoBN6J2/FNQwISbxmtOuowhT6KO\n"
    "VWKR82kV2LyI48SqC/3vqOlLVSoGIG1VeCkZ7l8wXEskEVX/JJpuXior7gtNn3/3\n"
    "ATiUFJVDBwn7YKnuHKsSjKCaXqeYalltiz8I+8jRRa8YFWSQEg9zKC7F4iRO/Fjs\n"
    "8PRF/iKz6y+O0tlFYQXBl2+odnKPi4w2r78NBc5xjeambx9spnFixdjQg3IM8WcR\n"
    "iQycE0xyNN+81XHfqnHd4blsjDwSXWXavVcStkNr/+XeTWYRUc+ZruwXtuhxkYze\n"
    "Sf7dNXGiFSeUHM9h4ya7b6NnJSFd5t0dCy5oGzuCr+yDZ4XUmFF0sbmZgIn/f3gZ\n"
    "XHlKYC6SQK5MNyosycdiyA5d9zZbyuAlJQG03RoHnHcAP9Dc1ew91Pq7P8yF1m9/\n"
    "qS3fuQL39ZeatTXaw2ewh0qpKJ4jjv9cJ2vhsE/zB+4ALtRZh8tSQZXq9EfX7mRB\n"
    "VXyNWQKV3WKdwrnuWih0hKWbt5DHDAff9Yk2dDLWKMGwsAvgnEzDHNb842m1R0aB\n"
    "L6KCq9NjRHDEjf8tM7qtj3u1cIiuPhnPQCjY/MiQu12ZIvVS5ljFH4gxQ+6IHdfG\n"
    "jjxDah2nGN59PRbxYvnKkKj9\n"
    "-----END CERTIFICATE-----\n"
    // Starfield Root G2 (Certainly: the files of Modrinth, cdn.modrinth.com)
    "-----BEGIN CERTIFICATE-----\n"
    "MIID3TCCAsWgAwIBAgIBADANBgkqhkiG9w0BAQsFADCBjzELMAkGA1UEBhMCVVMx\n"
    "EDAOBgNVBAgTB0FyaXpvbmExEzARBgNVBAcTClNjb3R0c2RhbGUxJTAjBgNVBAoT\n"
    "HFN0YXJmaWVsZCBUZWNobm9sb2dpZXMsIEluYy4xMjAwBgNVBAMTKVN0YXJmaWVs\n"
    "ZCBSb290IENlcnRpZmljYXRlIEF1dGhvcml0eSAtIEcyMB4XDTA5MDkwMTAwMDAw\n"
    "MFoXDTM3MTIzMTIzNTk1OVowgY8xCzAJBgNVBAYTAlVTMRAwDgYDVQQIEwdBcml6\n"
    "b25hMRMwEQYDVQQHEwpTY290dHNkYWxlMSUwIwYDVQQKExxTdGFyZmllbGQgVGVj\n"
    "aG5vbG9naWVzLCBJbmMuMTIwMAYDVQQDEylTdGFyZmllbGQgUm9vdCBDZXJ0aWZp\n"
    "Y2F0ZSBBdXRob3JpdHkgLSBHMjCCASIwDQYJKoZIhvcNAQEBBQADggEPADCCAQoC\n"
    "ggEBAL3twQP89o/8ArFvW59I2Z154qK3A2FWGMNHttfKPTUuiUP3oWmb3ooa/RMg\n"
    "nLRJdzIpVv257IzdIvpy3Cdhl+72WoTsbhm5iSzchFvVdPtrX8WJpRBSiUZV9Lh1\n"
    "HOZ/5FSuS/hVclcCGfgXcVnrHigHdMWdSL5stPSksPNkN3mSwOxGXn/hbVNMYq/N\n"
    "Hwtjuzqd+/x5AJhhdM8mgkBj87JyahkNmcrUDnXMN/uLicFZ8WJ/X7NfZTD4p7dN\n"
    "dloedl40wOiWVpmKs/B/pM293DIxfJHP4F8R+GuqSVzRmZTRouNjWwl2tVZi4Ut0\n"
    "HZbUJtQIBFnQmA4O5t78w+wfkPECAwEAAaNCMEAwDwYDVR0TAQH/BAUwAwEB/zAO\n"
    "BgNVHQ8BAf8EBAMCAQYwHQYDVR0OBBYEFHwMMh+n2TB/xH1oo2Kooc6rB1snMA0G\n"
    "CSqGSIb3DQEBCwUAA4IBAQARWfolTwNvlJk7mh+ChTnUdgWUXuEok21iXQnCoKjU\n"
    "sHU48TRqneSfioYmUeYs0cYtbpUgSpIB7LiKZ3sx4mcujJUDJi5DnUox9g61DLu3\n"
    "4jd/IroAow57UvtruzvE03lRTs2Q9GcHGcg8RnoNAX3FWOdt5oUwF5okxBDgBPfg\n"
    "8n/Uqgr/Qh037ZTlZFkSIHc40zI+OIF1lnP6aI+xy84fxez6nH7PfrHxBy22/L/K\n"
    "pL/QlwVKvOoYKAKQvVR4CSFx09F9HdkWsKlhPdAKACL8x3vLCWRFCztAgfd9fDL1\n"
    "mMpYjn0q7pBZc2T5NnReJaH1ZgUufzkVqSr7UIuOhWn0\n"
    "-----END CERTIFICATE-----\n";

const mbedtls_x509_crt* roots() {
    static mbedtls_x509_crt chain;
    static const bool ok = [] {
        mbedtls_x509_crt_init(&chain);
        return mbedtls_x509_crt_parse(&chain, reinterpret_cast<const unsigned char*>(kRoots), sizeof kRoots) == 0;
    }();
    return ok ? &chain : nullptr;
}
}  // namespace

struct TlsStream::Impl {
    int descriptor = -1;
    bool open = false, plain = false;  // (plain: no TLS, the socket itself)
    mbedtls_ssl_context ssl;
    mbedtls_ssl_config config;
    Impl() {
        mbedtls_ssl_init(&ssl);
        mbedtls_ssl_config_init(&config);
    }
    ~Impl() {
        mbedtls_ssl_free(&ssl);
        mbedtls_ssl_config_free(&config);
    }
    // Up to `size` bytes of the decrypted stream: how many, 0 at its end, -1 when it broke or timed out.
    int read(char* buffer, std::size_t size) {
        if (!open) return -1;
        if (plain) return static_cast<int>(::recv(descriptor, buffer, std::min<std::size_t>(size, 16384), 0));
        for (;;) {
            const int got = mbedtls_ssl_read(&ssl, reinterpret_cast<unsigned char*>(buffer), size);
            if (got >= 0) return got;
            if (got == MBEDTLS_ERR_SSL_PEER_CLOSE_NOTIFY) return 0;
            if (got != MBEDTLS_ERR_SSL_WANT_READ && got != MBEDTLS_ERR_SSL_WANT_WRITE && got != MBEDTLS_ERR_SSL_RECEIVED_NEW_SESSION_TICKET) return -1;
        }
    }
};

TlsStream::TlsStream() : impl_(std::make_unique<Impl>()) {}
TlsStream::~TlsStream() { close(); }
bool TlsStream::isOpen() const { return impl_->open; }

void TlsStream::close() {
    if (impl_->open && !impl_->plain) mbedtls_ssl_close_notify(&impl_->ssl);
    impl_->open = false;
    if (impl_->descriptor >= 0) ::close(impl_->descriptor);
    impl_->descriptor = -1;
    buffered_.clear();
    bufferedAt_ = 0;
}

// (connectTimeoutMs and ioTimeoutMs unused: the IOS decides how long a connect or a read waits)
bool TlsStream::dial(const std::string& host, int port, int, int, std::string& error) {
    close();
    impl_ = std::make_unique<Impl>();  // (an mbedTLS context is not used twice: a fresh one for each connection)
    addrinfo hints{};
    hints.ai_family = AF_INET;
    hints.ai_socktype = SOCK_STREAM;
    addrinfo* found = nullptr;
    if (getaddrinfo(host.c_str(), std::to_string(port).c_str(), &hints, &found) != 0) {
        const int why = g_networkError;
        error = why != 0 ? "the Wii could not join its network (error " + std::to_string(why) + "). Try again, or see Internet in the Wii Settings"
                         : "no internet connection (could not find " + host + ")";
        return false;
    }
    Impl& m = *impl_;
    m.descriptor = ::socket(AF_INET, SOCK_STREAM, 0);
    const bool connected = m.descriptor >= 0 && ::connect(m.descriptor, found->ai_addr, found->ai_addrlen) == 0;
    freeaddrinfo(found);
    if (!connected) {
        error = "could not connect to " + host;
        close();
        return false;
    }
    return true;
}

bool TlsStream::connectPlain(const std::string& host, int port, int connectTimeoutMs, int ioTimeoutMs, std::string& error) {
    if (!dial(host, port, connectTimeoutMs, ioTimeoutMs, error)) return false;
    return impl_->open = impl_->plain = true;
}

bool TlsStream::connect(const std::string& host, int port, int connectTimeoutMs, int ioTimeoutMs, std::string& error) {
    if (!dial(host, port, connectTimeoutMs, ioTimeoutMs, error)) return false;
    Impl& m = *impl_;
    const mbedtls_x509_crt* trusted = roots();
    if (trusted == nullptr || mbedtls_ssl_config_defaults(&m.config, MBEDTLS_SSL_IS_CLIENT, MBEDTLS_SSL_TRANSPORT_STREAM, MBEDTLS_SSL_PRESET_DEFAULT) != 0) {
        error = "the secure connection cannot start";
        close();
        return false;
    }
    mbedtls_ssl_conf_authmode(&m.config, MBEDTLS_SSL_VERIFY_REQUIRED);
    mbedtls_ssl_conf_ca_chain(&m.config, const_cast<mbedtls_x509_crt*>(trusted), nullptr);
    mbedtls_ssl_conf_rng(&m.config, net::wiiRandom, nullptr);
    if (mbedtls_ssl_setup(&m.ssl, &m.config) != 0 || mbedtls_ssl_set_hostname(&m.ssl, host.c_str()) != 0) {  // (the name is what the certificate is checked against)
        error = "the secure connection cannot start";
        close();
        return false;
    }
    const auto sendTo = [](void* context, const unsigned char* data, size_t size) {
        const int sent = static_cast<int>(::send(static_cast<Impl*>(context)->descriptor, data, size, 0));
        return sent >= 0 ? sent : MBEDTLS_ERR_NET_SEND_FAILED;
    };
    // ponytail: a plain blocking recv, no read timeout (libogc's poll never reported the socket readable here); a socket timeout if a host ever hangs a worker.
    const auto receiveFrom = [](void* context, unsigned char* data, size_t size) {
        const int got = static_cast<int>(::recv(static_cast<Impl*>(context)->descriptor, data, size, 0));
        return got >= 0 ? got : MBEDTLS_ERR_NET_RECV_FAILED;  // (0: the server closed the connection)
    };
    mbedtls_ssl_set_bio(&m.ssl, &m, sendTo, receiveFrom, nullptr);
    const u64 started = gettime();
    int r;
    while ((r = mbedtls_ssl_handshake(&m.ssl)) == MBEDTLS_ERR_SSL_WANT_READ || r == MBEDTLS_ERR_SSL_WANT_WRITE) {}
    if (r != 0) {
        const uint32_t verify = mbedtls_ssl_get_verify_result(&m.ssl);
        char text[160];
        mbedtls_strerror(r, text, sizeof text);
        error = verify != 0 && verify != static_cast<uint32_t>(-1) ? "the certificate of " + host + " is not accepted (check the Wii's date and time)"
                                                                   : "the secure connection to " + host + " failed (" + text + ")";
        std::printf("[tls] %s: %s\n", host.c_str(), error.c_str());
        close();
        return false;
    }
    std::printf("[tls] %s: secure in %u ms\n", host.c_str(), static_cast<unsigned>(ticks_to_millisecs(gettime() - started)));
    m.open = true;
    return true;
}

bool TlsStream::writeAll(const char* data, std::size_t size) {
    if (!impl_->open) return false;
    std::size_t sent = 0;
    while (sent < size) {
        const int written = impl_->plain ? static_cast<int>(::send(impl_->descriptor, data + sent, std::min<std::size_t>(size - sent, 16384), 0)) : mbedtls_ssl_write(&impl_->ssl, reinterpret_cast<const unsigned char*>(data + sent), size - sent);
        if (written == MBEDTLS_ERR_SSL_WANT_READ || written == MBEDTLS_ERR_SSL_WANT_WRITE) continue;
        if (written <= 0) return false;
        sent += static_cast<std::size_t>(written);
    }
    return true;
}

int TlsStream::read(char* buffer, std::size_t size) {
    if (size == 0) return 0;
    if (bufferedAt_ < buffered_.size()) {
        const std::size_t n = std::min(size, buffered_.size() - bufferedAt_);
        buffered_.copy(buffer, n, bufferedAt_);
        bufferedAt_ += n;
        return static_cast<int>(n);
    }
    return impl_->read(buffer, size);
}

bool TlsStream::readLine(std::string& line) {
    line.clear();
    for (;;) {
        for (; bufferedAt_ < buffered_.size(); ++bufferedAt_) {
            const char c = buffered_[bufferedAt_];
            if (c == '\n') {
                ++bufferedAt_;
                if (!line.empty() && line.back() == '\r') line.pop_back();
                return true;
            }
            line.push_back(c);
            if (line.size() > 65536) return false;
        }
        buffered_.clear();
        bufferedAt_ = 0;
        char chunk[4096];
        const int got = impl_->read(chunk, sizeof chunk);
        if (got <= 0) return false;
        buffered_.assign(chunk, static_cast<std::size_t>(got));
    }
}

void showErrorDialog(const std::string& title, const std::string& message) { std::printf("%s: %s\n", title.c_str(), message.c_str()); }
void openFolderInFileManager(const std::string&) {}
void attachParentConsole() {}

}  // namespace falcon

extern "C" int socInit(void);

namespace {
// The IOS network stack, brought up at the first lookup (DHCP and all: a few seconds). False when the Wii has no network: then it is tried
// again at a later lookup, 3 s on at the earliest (a failure kept for good made every address, even a dotted one, "cannot resolve"; one kept
// for 15 s made the pack browser fail at every press after a start that failed once, as a real Wii's does now and then).
bool networkUp() {
    static std::mutex mutex;
    static bool up = false;
    static std::optional<std::chrono::steady_clock::time_point> failedAt;
    const std::lock_guard lock(mutex);
    if (up || (failedAt && std::chrono::steady_clock::now() - *failedAt < std::chrono::seconds(3))) return up;
    s32 r = -EAGAIN;
    for (int start = 0; start < 3 && r < 0; ++start) {  // (a wireless network that was not ready in time is there at the second or third start)
        if (start > 0) {
            falcon::log::line("[net] the network did not start (error %d): once more\n", static_cast<int>(r));
            net_deinit();
            usleep(500000);
        }
        r = -EAGAIN;
        for (int tries = 0; r == -EAGAIN && tries < 400; ++tries) {
            r = net_init();
            if (r == -EAGAIN) usleep(25000);
        }
    }
    // socket(), connect() and the rest go through libogc's "soc" device, which socInit (in libogc, no header) adds.
    const int soc = r >= 0 ? socInit() : -1;
    falcon::g_networkError = r < 0 ? static_cast<int>(r) : soc < 0 ? soc : 0;
    falcon::log::line("[net] net_init: %d, socInit: %d, IOS %d\n", static_cast<int>(r), soc, static_cast<int>(IOS_GetVersion()));
    up = r >= 0 && soc >= 0;
    if (!up) failedAt = std::chrono::steady_clock::now();
    return up;
}
}  // namespace

namespace {
// ---- a DNS question of our own: IOS has no call for an SRV record, and its resolver gives up on some names ----
using Message = std::vector<unsigned char>;
// A name in the answer, which may point back into the message (compression); returns the offset after it, or 0 when it is broken.
std::size_t readName(const Message& m, std::size_t at, std::string* out) {
    const std::size_t size = m.size();
    std::size_t end = 0;
    for (int jumps = 0; at < size && jumps < 16;) {
        const unsigned len = m[at];
        if (len == 0) return end != 0 ? end : at + 1;
        if ((len & 0xC0) == 0xC0) {
            if (at + 1 >= size) return 0;
            if (end == 0) end = at + 2;
            at = ((len & 0x3F) << 8) | m[at + 1];
            ++jumps;
            continue;
        }
        if (at + 1 + len > size) return 0;
        if (out != nullptr) {
            if (!out->empty()) out->push_back('.');
            out->append(reinterpret_cast<const char*>(m.data() + at + 1), len);
        }
        at += 1 + len;
    }
    return 0;
}
// The answer to one UDP question (empty: none, or no such name). The router is tried first (the Wii's address with .1 at the end), then two
// public resolvers. ponytail: the router is a guess (IOS's DHCP DNS servers are not read); 1.5 s a server, blocking.
Message askDns(const std::string& name, int type) {
    if (!networkUp() || name.size() > 250) return {};
    std::vector<unsigned char> q = {0x46, 0x4c, 0x01, 0x00, 0, 1, 0, 0, 0, 0, 0, 0};  // id "FL", recursion wanted, one question
    for (std::size_t at = 0; at <= name.size();) {
        const std::size_t dot = std::min(name.find('.', at), name.size());
        if (dot - at > 63) return {};
        if (dot > at) {
            q.push_back(static_cast<unsigned char>(dot - at));
            q.insert(q.end(), name.begin() + static_cast<long>(at), name.begin() + static_cast<long>(dot));
        }
        at = dot + 1;
    }
    q.insert(q.end(), {0, 0, static_cast<unsigned char>(type), 0, 1});  // (the end of the name; the type; class IN)
    const u32 self = net_gethostip();
    const u32 servers[] = {(self & 0xFFFFFF00u) | 1u, 0x01010101u, 0x08080808u};
    for (const u32 server : servers) {
        if (server == 1u) continue;  // (no address of its own: no router to guess)
        const s32 s = net_socket(AF_INET, SOCK_DGRAM, 0);  // (IOS takes 0 for the protocol, as for its stream sockets)
        if (s < 0) {
            std::printf("[net] DNS: no UDP socket (%d)\n", static_cast<int>(s));
            return {};
        }
        net_fcntl(s, F_SETFL, 4);  // (IOS's own non-blocking flag: net_fcntl hands the flags to IOS as they are)
        sockaddr_in to{};
        to.sin_len = sizeof to;
        to.sin_family = AF_INET;
        to.sin_port = htons(53);
        to.sin_addr.s_addr = server;
        Message m(1024);
        s32 got = -1;
        const s32 sent = net_sendto(s, q.data(), static_cast<s32>(q.size()), 0, reinterpret_cast<sockaddr*>(&to), 8);
        if (sent < 0) std::printf("[net] DNS: sendto %d\n", static_cast<int>(sent));
        if (sent >= 0) {
            const u64 started = gettime();
            while (ticks_to_millisecs(gettime() - started) < 1500 && (got = net_recvfrom(s, m.data(), m.size(), 0, nullptr, nullptr)) < 0) usleep(20000);
        }
        net_close(s);
        if (got < 12 || m[0] != 0x46 || m[1] != 0x4c) continue;
        if ((m[3] & 0x0F) == 3) return {};  // (the name does not exist: no record anywhere)
        m.resize(static_cast<std::size_t>(got));
        return m;
    }
    return {};
}
// Each record of the answer: its type, where its data starts and how long it is.
template <typename Visit>
void eachAnswer(const Message& m, Visit visit) {
    if (m.size() < 12) return;
    std::size_t at = readName(m, 12, nullptr) + 4;  // (past the question)
    for (int i = 0, answers = (m[6] << 8) | m[7]; i < answers && at > 4; ++i) {
        at = readName(m, at, nullptr);
        if (at == 0 || at + 10 > m.size()) return;
        const int type = (m[at] << 8) | m[at + 1];
        const std::size_t length = (m[at + 8] << 8) | m[at + 9], data = at + 10;
        at = data + length;
        if (at > m.size()) return;
        visit(type, data, length);
    }
}
// The IPv4 address of `name`. A server that answers with the name's alias alone is asked for that.
bool lookupAddress(std::string name, in_addr& address) {
    for (int aliases = 0; aliases < 4; ++aliases) {
        const Message m = askDns(name, 1);
        bool found = false;
        std::string alias;
        eachAnswer(m, [&](int type, std::size_t data, std::size_t length) {
            if (type == 1 && length == 4 && !found) std::memcpy(&address, m.data() + data, 4), found = true;
            if (type == 5) alias.clear(), (void)readName(m, data, &alias);
        });
        if (found) return true;
        if (alias.empty()) return false;
        name = alias;
    }
    return false;
}
}  // namespace

namespace falcon {
// The best SRV record of `name`.
bool wiiLookupSrv(const std::string& name, std::string& target, int& port) {
    const Message m = askDns(name, 33);
    if (m.empty()) return false;
    int bestPriority = 0x10000, bestWeight = -1;
    bool found = false;
    eachAnswer(m, [&](int type, std::size_t data, std::size_t length) {
        if (type != 33 || length < 7) return;
        const int priority = (m[data] << 8) | m[data + 1], weight = (m[data + 2] << 8) | m[data + 3];
        std::string host;
        if (readName(m, data + 6, &host) == 0 || host.empty()) return;
        if (priority < bestPriority || (priority == bestPriority && weight > bestWeight)) {
            bestPriority = priority, bestWeight = weight, found = true;
            target = host;
            port = (m[data + 4] << 8) | m[data + 5];
        }
    });
    std::printf("[net] %s: %s\n", name.c_str(), found ? (target + ":" + std::to_string(port)).c_str() : "no SRV record");
    return found;
}
}  // namespace falcon

extern "C" {
// IPv4 only: a dotted address as it is, else a name through the IOS resolver. One result, freed by freeaddrinfo.
int getaddrinfo(const char* host, const char* service, const struct addrinfo* hints, struct addrinfo** result) {
    *result = nullptr;
    if (host == nullptr || (hints != nullptr && hints->ai_family != AF_UNSPEC && hints->ai_family != AF_INET)) return EAI_FAMILY;
    if (!networkUp()) return EAI_FAIL;
    in_addr address{};
    if (inet_aton(host, &address) == 0) {
        static const bool ownOnly = std::getenv("FALCON_TEST_DNS") != nullptr;  // (a test aid: Dolphin's resolver knows every name)
        const hostent* h = ownOnly ? nullptr : gethostbyname(host);
        if (h != nullptr && h->h_addr_list != nullptr && h->h_addr_list[0] != nullptr) {
            std::memcpy(&address, h->h_addr_list[0], sizeof address);
        } else {  // (IOS's resolver gives up on some names, api.minecraftservices.com among them, which is an alias of an alias of an alias)
            const int why = errno;
            const bool found = lookupAddress(host, address);
            falcon::log::line("[net] IOS has no address for '%s' (errno %d); asked a DNS server: %s\n", host, why, found ? inet_ntoa(address) : "none");
            if (!found) return EAI_NONAME;
        }
    }
    auto* block = static_cast<unsigned char*>(std::calloc(1, sizeof(addrinfo) + sizeof(sockaddr_in)));
    if (block == nullptr) return EAI_MEMORY;
    auto* info = reinterpret_cast<addrinfo*>(block);
    auto* in = reinterpret_cast<sockaddr_in*>(block + sizeof(addrinfo));
    in->sin_len = sizeof(sockaddr_in);
    in->sin_family = AF_INET;
    in->sin_port = htons(static_cast<u16>(service != nullptr ? std::atoi(service) : 0));
    in->sin_addr = address;
    info->ai_family = AF_INET;
    info->ai_socktype = hints != nullptr && hints->ai_socktype != 0 ? hints->ai_socktype : SOCK_STREAM;
    info->ai_protocol = 0;  // (IOS takes IPPROTO_IP for a stream socket)
    info->ai_addrlen = sizeof(sockaddr_in);
    info->ai_addr = reinterpret_cast<sockaddr*>(in);
    *result = info;
    return 0;
}
void freeaddrinfo(struct addrinfo* info) { std::free(info); }
// select() through libogc's poll(): only what the server pinger asks (one socket, writable or failed after a non-blocking connect).
int select(int count, fd_set* readable, fd_set* writable, fd_set* failed, struct timeval* timeout) {
    pollfd fds[8];
    int n = 0;
    for (int fd = 0; fd < count && n < 8; ++fd) {
        short events = 0;
        if (readable != nullptr && FD_ISSET(fd, readable)) events |= POLLIN;
        if (writable != nullptr && FD_ISSET(fd, writable)) events |= POLLOUT;
        if (events == 0 && !(failed != nullptr && FD_ISSET(fd, failed))) continue;
        fds[n++] = {fd, events, 0};
    }
    const int ms = timeout == nullptr ? -1 : static_cast<int>(timeout->tv_sec * 1000 + timeout->tv_usec / 1000);
    const int r = poll(fds, static_cast<nfds_t>(n), ms);
    if (r < 0) return r;
    if (readable != nullptr) FD_ZERO(readable);
    if (writable != nullptr) FD_ZERO(writable);
    if (failed != nullptr) FD_ZERO(failed);
    int ready = 0;
    for (int i = 0; i < n; ++i) {
        const short got = fds[i].revents;
        bool any = false;
        if (readable != nullptr && (got & (POLLIN | POLLHUP))) FD_SET(fds[i].fd, readable), any = true;
        if (writable != nullptr && (got & (POLLOUT | POLLERR | POLLHUP))) FD_SET(fds[i].fd, writable), any = true;
        if (failed != nullptr && (got & POLLERR)) FD_SET(fds[i].fd, failed), any = true;
        ready += any ? 1 : 0;
    }
    return ready;
}
long sysconf(int) { return -1; }  // (platform/memory.cpp: the page size and clock ticks of /proc, which the Wii has not)
}
