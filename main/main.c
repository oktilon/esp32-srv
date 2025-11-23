#include <esp_wifi.h>
#include <esp_mac.h>
#include <esp_event.h>
#include <esp_log.h>
#include <esp_system.h>
#include <nvs_flash.h>
#include <sys/param.h>
#include "nvs_flash.h"
#include "esp_netif.h"
#include "esp_eth.h"
#include "driver/gpio.h"
#include "driver/uart.h"
#include <esp_http_server.h>
#include "lwip/dhcp.h"
#include "lwip/netif.h"

#include "index.h"
#include "favicon.h"

#define LED                 22
#define UART_STM            UART_NUM_1
#define UART_TX_PIN         GPIO_NUM_4
#define UART_RX_PIN         GPIO_NUM_5
#define UART_BUFFER_SIZE    128

static const char *TAG = "esp-server";

typedef struct uartPacketStruct {
    uint8_t *data;
    size_t len;
} uartPacket_t;

uint8_t ledIsOn = 0;
uint8_t waitCmd = 0;
uint8_t lastCard[10] = {0};

QueueHandle_t queueTx;
QueueHandle_t queueRx;
SemaphoreHandle_t mutexUart;

#ifdef CONFIG_ESP_WIFI_STA
esp_netif_t *sta_netif = NULL; // WiFi Station network interface
#endif

void uart_init(void);

static void tx_task(void *arg) {
    static const char *TX_TASK_TAG = "TX_task";
    esp_log_level_set(TX_TASK_TAG, ESP_LOG_INFO);
    uartPacket_t pack = {NULL, 0};
    while (1) {
        if(xQueueReceive(queueTx, &pack, portMAX_DELAY) == pdPASS) {
            if(xSemaphoreTake(mutexUart, portMAX_DELAY)) {
                const int txBytes = uart_write_bytes(UART_STM, pack.data, pack.len);
                xSemaphoreGive(mutexUart);
                ESP_LOGI(TX_TASK_TAG, "Wrote %d bytes: '%s'", txBytes, pack.data);
                ESP_LOG_BUFFER_HEXDUMP(TX_TASK_TAG, pack.data, pack.len, ESP_LOG_INFO);
            } else {
                ESP_LOGE(TX_TASK_TAG, "Could not take UART mutex");
            }
            free(pack.data);
        }
    }
}

static void rx_task(void *arg) {
    static const char *RX_TASK_TAG = "RX_task";
    esp_log_level_set(RX_TASK_TAG, ESP_LOG_INFO);
    uint8_t bufRx[UART_BUFFER_SIZE + 1];
    uartPacket_t pPack;
    int rxBytes;
    while (1) {
        if(xSemaphoreTake(mutexUart, portMAX_DELAY)) {
            rxBytes = uart_read_bytes(UART_STM, bufRx, UART_BUFFER_SIZE, 100 / portTICK_PERIOD_MS);
            xSemaphoreGive(mutexUart);
            if (rxBytes > 0) {
                bufRx[rxBytes] = 0;

                ESP_LOGI(RX_TASK_TAG, "Got %d bytes: '%s'", rxBytes, bufRx);
                ESP_LOG_BUFFER_HEXDUMP(RX_TASK_TAG, bufRx, rxBytes, ESP_LOG_INFO);

                pPack.data = malloc(rxBytes + 1);
                pPack.len = rxBytes;
                memcpy(pPack.data, bufRx, rxBytes + 1);
                if(xQueueSend(queueRx, &pPack, portMAX_DELAY) != pdPASS) {
                    free(pPack.data);
                }
            }
        } else {
            ESP_LOGE(RX_TASK_TAG, "Could not take UART mutex");
        }
    }
}

static void clean_task(void *arg) {
    static const char *CLEAN_TASK_TAG = "clean_task";
    esp_log_level_set(CLEAN_TASK_TAG, ESP_LOG_INFO);
    uartPacket_t pack = {NULL, 0};
    char dump[24];
    uint8_t card[10];
    uint8_t cardLen, lsb = 0, msb = 0, sum, i;
    char c;
    while (1) {
        if(waitCmd == 0) {
            if(xQueueReceive(queueRx, &pack, portMAX_DELAY) == pdPASS) {
                if(pack.len > 4 && pack.data[0] == 2 && pack.data[pack.len - 1] == 3) {
                    cardLen = 0;
                    sum = 0;
                    for(i = 1; i < pack.len - 3; i++) {
                        c = pack.data[i];
                        lsb = c > '9' ? (c - 'A' + 10) : (c - '0');
                        if(i % 2 == 1) {
                            msb = lsb << 4;
                        } else {
                            card[cardLen++] = msb | lsb;
                            sum ^= (msb | lsb);
                        }
                    }
                    c = pack.data[i++];
                    msb = c > '9' ? (c - 'A' + 10) : (c - '0');
                    msb <<= 4;
                    c = pack.data[i];
                    lsb = c > '9' ? (c - 'A' + 10) : (c - '0');
                    if (sum == (msb | lsb)) {
                        char *p = dump;
                        for(i = 0; i < 10; i++) {
                            if(i < cardLen) {
                                lastCard[i] = card[i];
                                sprintf(p, "%02X", card[i]);
                                p += 2;
                                *p = 0;
                            }
                        }
                        ESP_LOGW(CLEAN_TASK_TAG, "Card: %s", dump);
                    } else {
                        ESP_LOGW(CLEAN_TASK_TAG, "Checksum error: calculated 0x%02X, received 0x%02X", sum, (msb | lsb));
                    }
                } else {
                    ESP_LOGI(CLEAN_TASK_TAG, "Dequeued old packet");
                }
                free(pack.data);
            }
        } else {
            vTaskDelay(100 / portTICK_PERIOD_MS);
        }
    }
}

/* An HTTP GET handler */
static esp_err_t index_get_handler(httpd_req_t *req) {
    int i;
    int lvl = gpio_get_level(LED);
    ESP_LOGI(TAG, "LED level: %d", lvl);
    char *buf = calloc(1, index_htm_len+1);
    const char *led_lvl = lvl ? "ON " : "OFF";
    const char *led_cls = lvl ? "on " : "off";
    for(i = 0; i < index_htm_len; i++) {
        buf[i] = index_htm[i];
        if(i > 3 && buf[i-2] == 'C' && buf[i-1] == 'C' && buf[i] == 'C') {
            buf[i-2] = led_cls[0];
            buf[i-1] = led_cls[1];
            buf[i] = led_cls[2];
        }
        if(i > 3 && buf[i-2] == 'T' && buf[i-1] == 'T' && buf[i] == 'T') {
            buf[i-2] = led_lvl[0];
            buf[i-1] = led_lvl[1];
            buf[i] = led_lvl[2];
        }
    }
    buf[i] = 0;
    httpd_resp_set_hdr(req, "Cache-Control", "no-store");
    httpd_resp_set_hdr(req, "Content-Type", "text/html; charset=UTF-8");
    httpd_resp_send(req, buf, HTTPD_RESP_USE_STRLEN);
    free(buf);
    return ESP_OK;
}

static const httpd_uri_t uri_index = {
    .uri       = "/",
    .method    = HTTP_GET,
    .handler   = index_get_handler,
    .user_ctx  = NULL
};

static esp_err_t icon_get_handler(httpd_req_t *req) {
    ESP_LOGI(TAG, "Got icon uri: [%s]", req->uri);
    httpd_resp_set_hdr(req, "Content-Type", "image/vnd.microsoft.icon");
    httpd_resp_send(req, favicon_ico, favicon_ico_len);
    return ESP_OK;
}

static const httpd_uri_t uri_icon = {
    .uri       = "/favicon.ico",
    .method    = HTTP_GET,
    .handler   = icon_get_handler,
    .user_ctx  = NULL
};

static void queue_uart_command(uint8_t cmd) {
    uartPacket_t *pack = malloc(sizeof(uartPacket_t));
    pack->data = malloc(4);
    pack->len = 4;
    pack->data[0] = 'c'; //0xAA;
    pack->data[1] = 'm'; //0x55;
    pack->data[2] = cmd;
    pack->data[3] = 'd'; //0x55;

    xQueueSend(queueTx, pack, portMAX_DELAY);
}

static esp_err_t query_handler(httpd_req_t *req) {
    char server_string[16] = "error\0";
    char queryCode = 0;
    uint8_t cmd = 0;
    int i, sz, dx;
    TickType_t t = xTaskGetTickCount();
    TickType_t wait = t + pdMS_TO_TICKS(500);
    uartPacket_t pack = {NULL, 0};

    ESP_LOGI(TAG, "Got query uri: [%s]", req->uri);

    queryCode = req->uri[7];

    switch(queryCode) {
    case '0': cmd = 0x30; break; // 0x30 = 0, Led OFF
    case '1': cmd = 0x31; break; // 0x31 = 1, Led ON
    case '2': cmd = 0x74; break; // 0x74 = t, Get Temp string
    case '3': cmd = 0x68; break; // 0x68 = h, Get Humidity string
    case '4': cmd = 0x70; break; // 0x70 = p, Get Pressure string
    }

    if(cmd) {
        ESP_LOGI(TAG, "Send command 0x%X", cmd);
        waitCmd = 1;
        queue_uart_command(cmd);
        while(t < wait) {
            if(xQueueReceive(queueRx, &pack, pdMS_TO_TICKS(100)) == pdPASS) {
                if(pack.len > 3 && pack.data[0] == 0xAA && pack.data[1] == 0x55 && pack.data[pack.len - 1] == 0x55) {
                    dx = 2;
                    sz = pack.len - 3;
                } else {
                    dx = 0;
                    sz = pack.len;
                }
                for(i = 0; i < sz; i++) {
                    if(i == 14) {
                        server_string[i] = '~';
                        break;
                    }
                    server_string[i] = pack.data[dx + i];
                }
                if(i > 14) i = 14;
                server_string[i] = 0;
                free(pack.data);
                break;
            }
            t = xTaskGetTickCount();
        }
        waitCmd = 0;
    }

    httpd_resp_send(req, server_string, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;
}

static const httpd_uri_t uri_query = {
    .uri       = "/query/*",
    .method    = HTTP_GET,
    .handler   = query_handler,
    .user_ctx  = NULL
};

static esp_err_t led_handler(httpd_req_t *req) {
    ESP_LOGI(TAG, "Got led uri: [%s]", req->uri);

    char queryCode = 0;
    char resp_str[2] = { 0, 0 };
    queryCode = req->uri[5]; //    /led/0
    ESP_LOGI(TAG, "Led code = %c", queryCode);
    if(queryCode == '1') {
        resp_str[0] = '1';
        gpio_set_level(LED, 1);
        ESP_LOGI(TAG, "Led ON");
    } else if(queryCode == '0') {
        resp_str[0] = '0';
        gpio_set_level(LED, 0);
        ESP_LOGI(TAG, "Led OFF");
    } else {
        resp_str[0] = '?';
    }

    httpd_resp_send(req, resp_str, HTTPD_RESP_USE_STRLEN);
    return ESP_OK;

}

static const httpd_uri_t uri_led = {
    .uri       = "/led/*",
    .method    = HTTP_GET,
    .handler   = led_handler,
    .user_ctx  = NULL
};


esp_err_t http_404_error_handler(httpd_req_t *req, httpd_err_code_t err) {
    httpd_resp_send_err(req, HTTPD_404_NOT_FOUND, "Requested url is not found!");
    return ESP_OK;
}

static httpd_handle_t start_webserver(void) {
    httpd_handle_t server = NULL;
    httpd_config_t config = HTTPD_DEFAULT_CONFIG();
    config.lru_purge_enable = true;
    config.max_uri_handlers = 8; // it's default
    config.uri_match_fn = httpd_uri_match_wildcard; // wildcard uri


    // Start the httpd server
    ESP_LOGI(TAG, "Starting server on port: '%d'", config.server_port);
    if (httpd_start(&server, &config) == ESP_OK) {
        // Set URI handlers
        ESP_LOGI(TAG, "Registering URI handlers");
        httpd_register_uri_handler(server, &uri_index);
        httpd_register_uri_handler(server, &uri_icon);
        httpd_register_uri_handler(server, &uri_query);
        httpd_register_uri_handler(server, &uri_led);

        httpd_register_err_handler(server, HTTPD_404_NOT_FOUND, http_404_error_handler);
        return server;
    }

    ESP_LOGI(TAG, "Error starting server!");
    return NULL;
}

static void wifi_event_handler(void* arg, esp_event_base_t event_base,
                                    int32_t event_id, void* event_data) {
    // AP events
    if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_AP_STACONNECTED) {
        wifi_event_ap_staconnected_t* event = (wifi_event_ap_staconnected_t*) event_data;
        ESP_LOGI(TAG, "station "MACSTR" join, AID=%d",
                 MAC2STR(event->mac), event->aid);
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_AP_STADISCONNECTED) {
        wifi_event_ap_stadisconnected_t* event = (wifi_event_ap_stadisconnected_t*) event_data;
        ESP_LOGI(TAG, "station "MACSTR" leave, AID=%d",
                 MAC2STR(event->mac), event->aid);
    // STA events
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_START) {
        esp_wifi_connect();
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_CONNECTED) {
        ESP_LOGI(TAG, "WiFi connected");
    } else if (event_base == WIFI_EVENT && event_id == WIFI_EVENT_STA_DISCONNECTED) {
        esp_wifi_connect();
    } else if (event_base == IP_EVENT && event_id == IP_EVENT_STA_GOT_IP) {
        ip_event_got_ip_t* event = (ip_event_got_ip_t*) event_data;
        ESP_LOGI(TAG, "got ip:" IPSTR, IP2STR(&event->ip_info.ip));
    }
}


#ifdef CONFIG_ESP_WIFI_AP
void wifi_init_softap(void) {
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());
    esp_netif_create_default_wifi_ap();

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT,
                                                        ESP_EVENT_ANY_ID,
                                                        &wifi_event_handler,
                                                        NULL,
                                                        NULL));

    wifi_config_t wifi_config = {
        .ap = {
            .ssid       = CONFIG_ESP_WIFI_SSID,
            .ssid_len   = strlen(CONFIG_ESP_WIFI_SSID),
            .channel    = CONFIG_ESP_WIFI_CHANNEL,
            .password   = CONFIG_ESP_WIFI_PASSWORD,
            .max_connection = CONFIG_ESP_MAXIMUM_CONNECTIONS,
            .authmode   = WIFI_AUTH_WPA_WPA2_PSK
        },
    };
    if (strlen(CONFIG_ESP_WIFI_PASSWORD) == 0) {
        wifi_config.ap.authmode = WIFI_AUTH_OPEN;
    }

    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_AP));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_AP, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());

    ESP_LOGI(TAG, "wifi_init_softap finished. SSID:%s password:%s channel:%d",
             CONFIG_ESP_WIFI_SSID,
             CONFIG_ESP_WIFI_PASSWORD,
             CONFIG_ESP_WIFI_CHANNEL);
}
#endif

#ifdef CONFIG_ESP_WIFI_STA
/* Initialize Wi-Fi as sta and set scan method */
static void wifi_init_sta(void)
{
    ESP_ERROR_CHECK(esp_netif_init());
    ESP_ERROR_CHECK(esp_event_loop_create_default());

    wifi_init_config_t cfg = WIFI_INIT_CONFIG_DEFAULT();
    ESP_ERROR_CHECK(esp_wifi_init(&cfg));

    ESP_ERROR_CHECK(esp_event_handler_instance_register(WIFI_EVENT,
                                                        ESP_EVENT_ANY_ID,
                                                        &wifi_event_handler,
                                                        NULL,
                                                        NULL));
    ESP_ERROR_CHECK(esp_event_handler_instance_register(IP_EVENT,
                                                        IP_EVENT_STA_GOT_IP,
                                                        &wifi_event_handler,
                                                        NULL,
                                                        NULL));

    // Initialize default station as network interface instance (esp-netif)
    sta_netif = esp_netif_create_default_wifi_sta();
    assert(sta_netif);

    wifi_auth_mode_t authMode = WIFI_AUTH_WPA2_PSK;
    #if defined(CONFIG_ESP_WIFI_AUTH_OPEN)
        authMode = WIFI_AUTH_OPEN;
    #elif defined(CONFIG_ESP_WIFI_AUTH_WEP)
        authMode = WIFI_AUTH_WEP;
    #elif defined(CONFIG_ESP_WIFI_AUTH_WPA_PSK)
        authMode = WIFI_AUTH_WPA_PSK;
    #elif defined(CONFIG_ESP_WIFI_AUTH_WPA_WPA2_PSK)
        authMode = WIFI_AUTH_WPA_WPA2_PSK
    #elif defined(CONFIG_ESP_WIFI_AUTH_WPA3_PSK)
        authMode = WIFI_AUTH_WPA3_PSK;
    #elif defined(CONFIG_ESP_WIFI_AUTH_WPA2_WPA3_PSK)
        authMode = WIFI_AUTH_WPA2_WPA3_PSK;
    #elif defined(CONFIG_ESP_WIFI_AUTH_WAPI_PSK)
        authMode = WIFI_AUTH_WPAI_PSK;
    #endif

    wifi_scan_method_t scanMethod = WIFI_FAST_SCAN;
    #if defined(CONFIG_ESP_WIFI_SCAN_ALL)
        scanMethod = WIFI_ALL_CHANNEL_SCAN;
    #endif

    // Initialize and start WiFi
    wifi_config_t wifi_config = {
        .sta = {
            .ssid               = CONFIG_ESP_WIFI_SSID,
            .password           = CONFIG_ESP_WIFI_PASSWORD,
            .scan_method        = scanMethod,
            .sort_method        = WIFI_CONNECT_AP_BY_SIGNAL,
            .threshold.rssi     = -127,
            .threshold.authmode = authMode,
        },
    };
    ESP_ERROR_CHECK(esp_wifi_set_mode(WIFI_MODE_STA));
    ESP_ERROR_CHECK(esp_wifi_set_config(WIFI_IF_STA, &wifi_config));
    ESP_ERROR_CHECK(esp_wifi_start());
}
#endif

void uart_init() {
    const uart_config_t uart_config = {
        .baud_rate  = 9600,
        .data_bits  = UART_DATA_8_BITS,
        .parity     = UART_PARITY_DISABLE,
        .stop_bits  = UART_STOP_BITS_1,
        .flow_ctrl  = UART_HW_FLOWCTRL_DISABLE,
        .source_clk = UART_SCLK_APB
    };
    int rx_buf_size = UART_BUFFER_SIZE * 2;
    uart_driver_install(UART_STM, rx_buf_size, 0, 20, NULL, 0);
    uart_param_config(UART_STM, &uart_config);
    //                          TX = 4       RX = 5
    uart_set_pin(UART_STM, UART_TX_PIN, UART_RX_PIN, UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
}

void app_main(void) {
    ESP_ERROR_CHECK(nvs_flash_init());
    queueRx = xQueueCreate(10, sizeof(uartPacket_t));
    queueTx = xQueueCreate(10, sizeof(uartPacket_t));
    mutexUart = xSemaphoreCreateMutex();

    // GPIO Init
    gpio_set_direction(LED, GPIO_MODE_OUTPUT);
    gpio_set_level(LED, 0);
    uart_init();

    xTaskCreate(rx_task, "rx_task", 3072, NULL, configMAX_PRIORITIES - 1, NULL);
    xTaskCreate(tx_task, "tx_task", 3072, NULL, configMAX_PRIORITIES - 2, NULL);
    xTaskCreate(clean_task, "clean_task", 1024, NULL, configMAX_PRIORITIES - 3, NULL);

    #if defined(CONFIG_ESP_WIFI_AP)
    wifi_init_softap();
    #elif defined(CONFIG_ESP_WIFI_STA)
    wifi_init_sta();
    #endif

    /* Start the server for the first time */
    (void)start_webserver();
}
