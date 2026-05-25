#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <unistd.h>
#include <pthread.h>
#include <time.h>
#include <signal.h>
#include <arpa/inet.h>
#include <sys/socket.h>
#include <modbus/modbus.h>
#include <cjson/cJSON.h>
#include <mosquitto.h>


// ---------------------------- 配置参数 ---------------------------------
#define MODBUS_DEVICE    "/dev/ttyUSB0"      // 实际硬件改为 "/dev/ttyUSB0"
#define MODBUS_BAUDRATE  115200
#define MODBUS_PARITY    'N'
#define MODBUS_DATA_BIT  8
#define MODBUS_STOP_BIT  1
#define MODBUS_SLAVE_ID  1
#define MODBUS_TIMEOUT_S 1
#define MODBUS_RETRIES   3
#define COLLECT_INTERVAL 2                 // 采集周期（秒）

#define TCP_PORT         8888
#define MQTT_HOST        "localhost"       // MQTT Broker 地址
#define MQTT_PORT        1883
#define MQTT_KEEPALIVE   60
#define MQTT_TOPIC       "sensor/data"

#define LOG_FILE         "data.log"

// ---------------------------- 共享数据结构 ----------------------------
typedef struct {
    float temperature;
    float humidity;
    uint16_t regs[4];
    pthread_mutex_t lock;
} shared_data_t;

static shared_data_t g_shared_data = {0};
static volatile int g_running = 1;// 程序退出标志，volatile这个变量会被别的线程修改，不要优化它，每次都要重新读取！

 

// ---------------------------- 日志写入（在采集线程中完成） ----------------------------
void write_log(const char *time_str, float temp, float humi, uint16_t *regs) {
    FILE *fp = fopen("data.log", "a");
    if (fp == NULL) {
        perror("fopen log");
        return;
    }
    fprintf(fp, "%s,%.1f,%.1f,0x%04X,0x%04X,0x%04X,0x%04X\n",
            time_str, temp, humi, regs[0], regs[1], regs[2], regs[3]);
    fclose(fp);
}

// ---------------------------- 采集线程 ----------------------------
void *collector_thread(void *arg) {
    modbus_t *ctx;
    uint16_t regs[4];
    int rc, retry;

    ctx = modbus_new_rtu(MODBUS_DEVICE, MODBUS_BAUDRATE, MODBUS_PARITY,
                         MODBUS_DATA_BIT, MODBUS_STOP_BIT);
    if (ctx == NULL) {
        fprintf(stderr, "Collector: Unable to create modbus context\n");
        return NULL;
    }
    modbus_set_slave(ctx, MODBUS_SLAVE_ID);
    modbus_set_response_timeout(ctx, MODBUS_TIMEOUT_S, 0);
    if (modbus_connect(ctx) == -1) {
        fprintf(stderr, "Collector: Modbus connect failed: %s\n", modbus_strerror(errno));
        modbus_free(ctx);
        return NULL;
    }
    printf("Collector thread started, reading Modbus...\n");

    while (g_running) {
        retry = 0;
        rc = -1;
        while (retry < MODBUS_RETRIES && rc != 4) {
            rc = modbus_read_registers(ctx, 0, 4, regs);
            if (rc == 4) break;
            retry++;
            if (retry < MODBUS_RETRIES) {
                printf("Collector: read attempt %d failed: %s. Retrying...\n",
                       retry, modbus_strerror(errno));
                sleep(1);
            }
        }

        time_t now = time(NULL);
        struct tm *tm_info = localtime(&now);
        char time_str[64];
        strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M:%S", tm_info);

        if (rc == 4) {
            float temp = regs[0] / 10.0f;
            float humi = regs[1] / 10.0f;

            pthread_mutex_lock(&g_shared_data.lock);
            g_shared_data.temperature = temp;
            g_shared_data.humidity = humi;
            memcpy(g_shared_data.regs, regs, sizeof(regs));
            pthread_mutex_unlock(&g_shared_data.lock);

            write_log(time_str, temp, humi, regs);
            printf("[%s] Collector: temp=%.1f°C, humi=%.1f%%\n", time_str, temp, humi);
        } else {
            printf("[%s] Collector: read failed after %d attempts\n", time_str, MODBUS_RETRIES);
        }
        sleep(COLLECT_INTERVAL);
    }

    modbus_close(ctx);
    modbus_free(ctx);
    return NULL;
}

// ---------------------------- TCP 服务器线程 ----------------------------
// 处理单个客户端连接的线程函数（长连接定时推送）
// 客户端处理线程函数
void *client_handler(void *arg) {
    int client_fd = *(int *)arg;
    free(arg);   // 释放传入的文件描述符指针

    while (g_running) {
        // 获取共享数据（加锁）
        pthread_mutex_lock(&g_shared_data.lock);
        float temp = g_shared_data.temperature;
        float humi = g_shared_data.humidity;
        uint16_t regs[4];
        memcpy(regs, g_shared_data.regs, sizeof(regs));
        pthread_mutex_unlock(&g_shared_data.lock);

        // 获取当前时间
        time_t now = time(NULL);
        struct tm *tm_info = localtime(&now);
        char time_str[64];
        strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M:%S", tm_info);

        // 构建 JSON
        cJSON *root = cJSON_CreateObject();
        if (root == NULL) {
            close(client_fd);
            break;
        }
        cJSON_AddStringToObject(root, "timestamp", time_str);
        cJSON_AddNumberToObject(root, "temperature", temp);
        cJSON_AddNumberToObject(root, "humidity", humi);
        cJSON *regs_array = cJSON_CreateArray();
        for (int i = 0; i < 4; i++) {
            cJSON_AddItemToArray(regs_array, cJSON_CreateNumber(regs[i]));
        }
        cJSON_AddItemToObject(root, "registers", regs_array);
        char *json_str = cJSON_PrintUnformatted(root);
        cJSON_Delete(root);

        if (json_str) {
            // 发送数据，末尾加换行符便于客户端区分
            int len = strlen(json_str);
            int ret = send(client_fd, json_str, len, 0);
            free(json_str);
            if (ret <= 0) {
                // 客户端断开或错误
                break;
            }
            // 可选：发送换行符
            send(client_fd, "\n", 1, 0);
        }

        sleep(2);   // 每2秒推送一次，与采集周期一致
    }

    close(client_fd);
    return NULL;
}

void *tcp_server_thread(void *arg) {
    int server_fd, client_fd;
    struct sockaddr_in server_addr, client_addr;
    socklen_t addr_len = sizeof(client_addr);
    int opt = 1;

    server_fd = socket(AF_INET, SOCK_STREAM, 0);
    if (server_fd == -1) {
        perror("socket");
        return NULL;
    }

    if (setsockopt(server_fd, SOL_SOCKET, SO_REUSEADDR, &opt, sizeof(opt)) == -1) {
        perror("setsockopt");
        close(server_fd);
        return NULL;
    }

    server_addr.sin_family = AF_INET;
    server_addr.sin_addr.s_addr = INADDR_ANY;
    server_addr.sin_port = htons(TCP_PORT);
    if (bind(server_fd, (struct sockaddr*)&server_addr, sizeof(server_addr)) == -1) {
        perror("bind");
        close(server_fd);
        return NULL;
    }

    if (listen(server_fd, 10) == -1) {
        perror("listen");
        close(server_fd);
        return NULL;
    }

    // 设置 accept 超时 1 秒，使 Ctrl+C 能正常退出
    struct timeval tv;
    tv.tv_sec = 1;
    tv.tv_usec = 0;
    setsockopt(server_fd, SOL_SOCKET, SO_RCVTIMEO, &tv, sizeof(tv));

    printf("TCP server thread started (multi-client, long polling), listening on port 8888\n");

    while (g_running) {
        client_fd = accept(server_fd, (struct sockaddr*)&client_addr, &addr_len);
        if (client_fd == -1) {
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;  // 超时，正常重试
            if (!g_running) break;
            perror("accept");
            continue;
        }

        // 为每个客户端创建独立线程
        int *pclient = malloc(sizeof(int));
        if (pclient == NULL) {
            close(client_fd);
            continue;
        }
        *pclient = client_fd;
        pthread_t tid;
        if (pthread_create(&tid, NULL, client_handler, pclient) != 0) {
            perror("pthread_create client_handler");
            free(pclient);
            close(client_fd);
            continue;
        }
        pthread_detach(tid);   // 分离线程，自动回收资源
    }

    close(server_fd);
    return NULL;
}
// ---------------------------- MQTT 上传线程 ----------------------------
void *mqtt_thread(void *arg) {
    struct mosquitto *mosq = NULL;
    int rc;

    mosquitto_lib_init();
    mosq = mosquitto_new(NULL, true, NULL);
    if (!mosq) {
        fprintf(stderr, "MQTT: out of memory\n");
        return NULL;
    }

    printf("MQTT thread connecting to %s:%d...\n", MQTT_HOST, MQTT_PORT);
    rc = mosquitto_connect(mosq, MQTT_HOST, MQTT_PORT, MQTT_KEEPALIVE);
    if (rc != MOSQ_ERR_SUCCESS) {
        fprintf(stderr, "MQTT: connect failed: %s\n", mosquitto_strerror(rc));
        // 继续运行，稍后重连
    } else {
        printf("MQTT: connected\n");
    }

    while (g_running) {
        // 如果未连接，尝试重连
        if (!mosquitto_socket(mosq)) {
            rc = mosquitto_reconnect(mosq);
            if (rc == MOSQ_ERR_SUCCESS)
                printf("MQTT: reconnected\n");
            else {
                sleep(5);
                continue;
            }
        }

        pthread_mutex_lock(&g_shared_data.lock);
        float temp = g_shared_data.temperature;
        float humi = g_shared_data.humidity;
        uint16_t regs[4];
        memcpy(regs, g_shared_data.regs, sizeof(regs));
        pthread_mutex_unlock(&g_shared_data.lock);

        time_t now = time(NULL);
        struct tm *tm_info = localtime(&now);
        char time_str[64];
        strftime(time_str, sizeof(time_str), "%Y-%m-%d %H:%M:%S", tm_info);

        //把数据拼成各种格式
        cJSON *root = cJSON_CreateObject();
        cJSON_AddStringToObject(root, "timestamp", time_str);//添加字符串（文本、时间）
        cJSON_AddNumberToObject(root, "temperature", temp);//添加数字（int/float 都能用）
        cJSON_AddNumberToObject(root, "humidity", humi);
        cJSON *arr = cJSON_CreateArray();
        for (int i = 0; i < 4; i++) cJSON_AddItemToArray(arr, cJSON_CreateNumber(regs[i]));
        cJSON_AddItemToObject(root, "registers", arr);//JSON 转为普通字符串（用于 send / 打印）
        char *payload = cJSON_PrintUnformatted(root);//把刚才组装好的 JSON → 变成一段字符串
        cJSON_Delete(root);

        if (payload && mosquitto_publish(mosq, NULL, MQTT_TOPIC, strlen(payload), payload, 0, false) != MOSQ_ERR_SUCCESS) {
            fprintf(stderr, "MQTT: publish failed\n");
        } else if (payload) {
            printf("MQTT: published to %s\n", MQTT_TOPIC);
        }
        free(payload);

        sleep(COLLECT_INTERVAL);
    }

    mosquitto_destroy(mosq);
    mosquitto_lib_cleanup();
    return NULL;
}

// ---------------------------- 信号处理 ----------------------------
void sigint_handler(int sig) {
    printf("\nReceived SIGINT, exiting...\n");
    g_running = 0;
}

// ---------------------------- 主函数 ----------------------------
int main() {
    pthread_t tid_collector, tid_tcp, tid_mqtt;

    signal(SIGINT, sigint_handler);

    pthread_mutex_init(&g_shared_data.lock, NULL);

    pthread_create(&tid_collector, NULL, collector_thread, NULL);
    pthread_create(&tid_tcp, NULL, tcp_server_thread, NULL);
    pthread_create(&tid_mqtt, NULL, mqtt_thread, NULL);

    pthread_join(tid_collector, NULL);
    pthread_join(tid_tcp, NULL);
    pthread_join(tid_mqtt, NULL);

    pthread_mutex_destroy(&g_shared_data.lock);
    printf("All threads stopped.\n");
    return 0;
}